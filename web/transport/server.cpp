// 职责：管理本机双向 TLS 监听、固定线程池和每个连接的 HTTP 读写生命周期。
// 面向开发演示，仅绑定回环地址，不承载产品通信数据，也不提供明文回退。
#include "detail.hpp"

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <arpa/inet.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <deque>
#include <sstream>
#include <thread>

namespace embfw {
namespace {
using namespace web;
using Deadline = Clock::time_point;
using TlsContext = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using TlsSocket = std::unique_ptr<SSL, decltype(&SSL_free)>;
struct Closed {};

struct Socket {
    int value = -1;
    ~Socket() { if (value >= 0) ::close(value); }
    Socket() = default;
    Socket(const Socket&) = delete;
    void take(int fd) { if (value >= 0) ::close(value); value = fd; }
};

TlsContext make_context(const WebOptions& opts) {
    TlsContext ctx(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
    auto* raw = ctx.get();
    if (!raw || !SSL_CTX_set_min_proto_version(raw, TLS1_3_VERSION)
        || !SSL_CTX_set_num_tickets(raw,0) ||
        !SSL_CTX_load_verify_locations(raw,(opts.tls_dir+"/ca.crt").c_str(),nullptr) ||
        !SSL_CTX_use_certificate_chain_file(raw,(opts.tls_dir+"/server.crt").c_str()))
        throw std::runtime_error("web_tls_material");
    SSL_CTX_set_default_passwd_cb(raw, [](char*,int,int,void*) { return 0; });
    if (!SSL_CTX_use_PrivateKey_file(raw,(opts.tls_dir+"/server.key").c_str(),SSL_FILETYPE_PEM)
        || !SSL_CTX_check_private_key(raw)) throw std::runtime_error("web_tls_key");
    SSL_CTX_set_options(raw,SSL_OP_NO_COMPRESSION|SSL_OP_NO_TICKET|SSL_OP_NO_RENEGOTIATION);
    SSL_CTX_set_session_cache_mode(raw,SSL_SESS_CACHE_OFF);
    SSL_CTX_set_verify(raw,SSL_VERIFY_PEER|SSL_VERIFY_FAIL_IF_NO_PEER_CERT,nullptr);
    SSL_CTX_set_verify_depth(raw,1);
    SSL_CTX_set_max_cert_list(raw,16384);
    auto* cert = SSL_CTX_get0_certificate(raw);
    std::unique_ptr<X509_STORE_CTX, decltype(&X509_STORE_CTX_free)>
        verify(X509_STORE_CTX_new(),X509_STORE_CTX_free);
    if (!cert || !verify ||
        !X509_STORE_CTX_init(verify.get(),SSL_CTX_get_cert_store(raw),cert,nullptr))
        throw std::runtime_error("web_tls_untrusted");
    // 回环 IP 是待验证的证书身份，与签发链和用途一起检查；不能只凭 CN 判定。
    auto* param = X509_STORE_CTX_get0_param(verify.get());
    if (!param || X509_VERIFY_PARAM_set1_ip_asc(param,"127.0.0.1")!=1 ||
        !X509_STORE_CTX_set_purpose(verify.get(),X509_PURPOSE_SSL_SERVER) ||
        X509_verify_cert(verify.get())!=1) throw std::runtime_error("web_tls_untrusted");
    return ctx;
}

void check_time(SSL* socket) {
    const std::time_t now=std::time(nullptr);
    if (now==static_cast<std::time_t>(-1)) throw Closed{};
    for (auto* c : {SSL_get_certificate(socket), SSL_get0_peer_certificate(socket)}) {
        if (!c || !X509_get0_notBefore(c) || !X509_get0_notAfter(c)) throw Closed{};
        // 使用同一个墙钟时刻，区间为 [notBefore, notAfter)。-2 表示解析失败，
        // 不是有效的“早于当前时刻”；绝不能把损坏的时间字段当有效证书。
        const int start=ASN1_TIME_cmp_time_t(X509_get0_notBefore(c),now);
        if ((start!=-1 && start!=0) || ASN1_TIME_cmp_time_t(X509_get0_notAfter(c),now)!=1)
            throw Closed{};
    }
}

std::string identity(SSL* socket) {
    check_time(socket);
    unsigned char bytes[EVP_MAX_MD_SIZE]; unsigned n=0;
    if (SSL_get_verify_result(socket)!=X509_V_OK ||
        X509_digest(SSL_get0_peer_certificate(socket),EVP_sha256(),bytes,&n)!=1 || n!=32)
        throw Closed{};
    return hex(bytes,n);
}

// 采用分阶段的单调时钟总期限；每次短读都沿用原截止时间，不会无限续期。
struct Connection {
    SSL* ssl;
    const std::atomic<bool>& stopping;

    void check(Deadline end) const {
        if (stopping.load() || Clock::now()>=end) throw Closed{};
    }
    template<class Fn> int io(Deadline end, Fn fn) const {
        while (true) {
            check(end);
            ERR_clear_error();
            int n=fn();
            if (n>0) return n;
            int error=SSL_get_error(ssl,n);
            if (error!=SSL_ERROR_WANT_READ && error!=SSL_ERROR_WANT_WRITE) throw Closed{};
            pollfd p{SSL_get_fd(ssl),static_cast<short>(error==SSL_ERROR_WANT_READ?POLLIN:POLLOUT),0};
            int ready = ::poll(&p,1,50);
            if (ready<0 && errno!=EINTR) throw Closed{};
        }
    }
    void read(Deadline end, char* data, int count) const {
        while (count>0) {
            int n=io(end,[&] { return SSL_read(ssl,data,count); });
            data+=n; count-=n;
        }
    }
    void write(Deadline end, const std::string& bytes) const {
        std::size_t sent=0;
        while (sent < bytes.size()) {
            int n=io(end,[&] { return SSL_write(ssl,bytes.data()+sent,static_cast<int>(bytes.size()-sent)); });
            sent+=static_cast<std::size_t>(n);
        }
    }
};

std::string decode_arg(const std::string& input) {
    auto digit=[](char c) -> int {
        if (c>='0' && c<='9') return c-'0';
        if (c>='a' && c<='f') return c-'a'+10;
        if (c>='A' && c<='F') return c-'A'+10;
        throw Refusal(400,"invalid_query");
    };
    std::string result;
    for (std::size_t p=0;p<input.size();++p) {
        unsigned char c=input[p];
        if (c=='%') {
            if (p+2>=input.size()) throw Refusal(400,"invalid_query");
            c=static_cast<unsigned char>(digit(input[p+1])*16 + digit(input[p+2]));
            p+=2;
        }
        if (c<33 || c>126 || result.size()>=1024) throw Refusal(400,"invalid_query");
        result+=static_cast<char>(c);
    }
    return result;
}

void target(const std::string& uri, Request& r) {
    if (uri.empty() || uri[0]!='/' || uri.size()>2048 || uri.find('#')!=std::string::npos)
        throw Refusal(400,"invalid_target");
    auto q=uri.find('?');
    r.path = uri.substr(0,q);
    if (q==std::string::npos) return;
    std::istringstream pairs(uri.substr(q+1));
    std::string p;
    while (std::getline(pairs,p,'&')) {
        auto eq=p.find('=');
        if (eq==std::string::npos || eq==0 || eq>32 || r.query.size()>=8 ||
            !r.query.emplace(p.substr(0,eq),decode_arg(p.substr(eq+1))).second)
            throw Refusal(400,"invalid_query");
    }
}

// 只从 TLS 流消费已解析的头字节。即使正文和头在同一条 TLS 记录内，
// 也会完整留在 OpenSSL 的读取队列中，直到权限预检通过才读入正文。
struct HeaderWindow {
    const Connection& conn;
    Deadline end;
    std::array<char,1024> bytes{};
    int pos=0, count=0, consumed=0;

    void consume() {
        if (pos>0) {
            conn.read(end,bytes.data(),pos);
            consumed+=pos;
            pos=count=0;
        }
    }
    char next() {
        constexpr int limit=8192;
        if (consumed+pos>=limit) throw Refusal(431,"header_limit");
        if (pos==count) {
            consume();
            const int remaining=std::min(static_cast<int>(bytes.size()),limit-consumed);
            count=conn.io(end,[&] { return SSL_peek(conn.ssl,bytes.data(),remaining); });
        }
        return bytes[pos++];
    }
};

// 每个连接只处理一次固定长度的请求，请求头和正文共享同一绝对截止时间。
Request headers(const Connection& conn, Deadline end) {
    HeaderWindow window{conn,end};
    auto line=[&] {
        std::string s;
        for (;;) {
            const char c=window.next();
            if (c=='\r') {
                if (window.next()!='\n') throw Refusal(400,"header_format");
                return s;
            }
            if (c<32 || c==127) throw Refusal(400,"header_format");
            s+=c;
        }
    };
    Request r;
    auto first=line();
    auto sep=first.find(' ');
    auto second=first.find(' ',sep==std::string::npos?0:sep+1);
    if (!sep || second==std::string::npos || first.substr(second)!=" HTTP/1.1")
        throw Refusal(400,"request_line");
    r.method=first.substr(0,sep);
    target(first.substr(sep+1,second-sep-1),r);
    for (;;) {
        auto h=line();
        if (h.empty()) break;
        if (r.headers.size()>=64) throw Refusal(431,"header_limit");
        auto colon=h.find(':');
        if (colon==std::string::npos || !colon) throw Refusal(400,"header_format");
        auto k=h.substr(0,colon);
        for (auto& c:k) {
            if (c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
            if (!((c>='a' && c<='z') || (c>='0' && c<='9') || c=='-'))
                throw Refusal(400,"header_format");
        }
        auto start=h.find_first_not_of(' ',colon+1);
        auto value = start==std::string::npos?"":h.substr(start,h.find_last_not_of(' ')-start+1);
        if (!r.headers.emplace(k,value).second) throw Refusal(400,"duplicate_header");
    }
    window.consume();
    if (r.headers.count("transfer-encoding") || r.headers.count("content-encoding")
        || r.headers.count("upgrade") || r.headers.count("expect")) throw Refusal(415,"unsupported_encoding");
    if (r.headers.count("content-length")) {
        auto& s=r.headers.at("content-length");
        auto result=std::from_chars(s.data(),s.data()+s.size(),r.length);
        if (result.ec!=std::errc{} || result.ptr!=s.data()+s.size()) throw Refusal(400,"invalid_length");
        if (r.length>16384) throw Refusal(413,"body_limit");
    }
    return r;
}

void reply(const Connection& conn, const Response& response) {
    auto end=Clock::now()+std::chrono::seconds(5);
    std::string head="HTTP/1.1 "+std::to_string(response.status);
    head+=response.status==200?" OK\r\n":" Error\r\n";
    head+="Content-Type: "+response.mime+"\r\nContent-Length: "+std::to_string(response.body.size());
    head+="\r\nConnection: close\r\nCache-Control: no-store\r\n"
          "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; "
          "img-src 'self'; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'\r\n"
          "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
          "Cross-Origin-Resource-Policy: same-origin\r\nReferrer-Policy: no-referrer\r\n\r\n";
    conn.write(end,head);
    conn.write(end,response.body);
    SSL_shutdown(conn.ssl); // 非阻塞地尝试发送关闭通知。
    if (response.status >= 400) {
        // 拒绝请求时，客户端可能仍在发送。直接关闭会使错误响应被复位掩盖。
        // 半关闭后限时、限量丢弃密文；不解析被拒正文，也不接收下一条请求。
        const int fd = SSL_get_fd(conn.ssl);
        ::shutdown(fd, SHUT_WR);
        auto until = std::min(end, Clock::now()+std::chrono::milliseconds(150));
        std::array<char,1024> discard{};
        std::size_t drained=0;
        while (!conn.stopping.load() && drained<32768 && Clock::now()<until) {
            auto n=::recv(fd,discard.data(),discard.size(),MSG_DONTWAIT);
            if (n>0) { drained+=static_cast<std::size_t>(n); continue; }
            if (!n || (errno!=EAGAIN && errno!=EINTR)) break;
            pollfd p{fd,POLLIN,0};
            ::poll(&p,1,10);
        }
    }
}

struct Job { int fd; Deadline deadline; };

} // namespace

struct WebServer::Impl {
    Api api;
    TlsContext ctx;
    Socket listener;
    std::atomic<bool> stopping{false};
    std::mutex guard;
    std::condition_variable ready;
    std::deque<Job> pending;
    std::thread dispatch;
    std::array<std::thread,4> workers;

    Impl(Runtime& rt, ConfigStore& cfg, const WebOptions& opts)
        : api(rt,cfg,opts), ctx(make_context(opts)) {
        listener.take(::socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0));
        sockaddr_in addr{};
        addr.sin_family=AF_INET;
        addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        addr.sin_port=htons(static_cast<std::uint16_t>(opts.port));
        int reuse=1;
        if (listener.value<0 ||
            ::setsockopt(listener.value,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse))<0 ||
            ::bind(listener.value,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0 ||
            ::listen(listener.value,8)<0) throw std::runtime_error("web_loopback_bind");
    }

    void start() {
        for (auto& worker:workers) worker=std::thread([this] { run(); });
        dispatch=std::thread([this] { accept_clients(); });
    }
    // 先关闭授权入口，再停止入队、回收排队套接字，最后等待所有在途回调结束。
    ~Impl() {
        api.close();
        {
            std::lock_guard<std::mutex> lk(guard);
            stopping.store(true);
            for (auto& job:pending) ::close(job.fd);
            pending.clear();
        }
        ready.notify_all();
        if (dispatch.joinable()) dispatch.join();
        for (auto& worker:workers) if (worker.joinable()) worker.join();
    }

    void accept_clients() {
        while (!stopping.load()) {
            pollfd p{listener.value,POLLIN,0};
            if (::poll(&p,1,100)<=0) continue;
            auto fd=::accept4(listener.value,nullptr,nullptr,SOCK_NONBLOCK|SOCK_CLOEXEC);
            if (fd<0) {
                if (errno!=EINTR && errno!=EAGAIN) std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            std::lock_guard<std::mutex> lk(guard);
            if (stopping.load() || pending.size()>=8) { ::close(fd); continue; }
            try { pending.push_back({fd,Clock::now()+std::chrono::seconds(5)}); }
            catch (...) { ::close(fd); continue; }
            ready.notify_one();
        }
    }
    void run() {
        sigset_t set;
        sigemptyset(&set); sigaddset(&set,SIGPIPE);
        if (pthread_sigmask(SIG_BLOCK,&set,nullptr)!=0) return;
        while (!stopping.load()) {
            Job job{};
            {
                std::unique_lock<std::mutex> lk(guard);
                ready.wait(lk,[this] { return stopping.load() || !pending.empty(); });
                if (stopping.load()) return;
                job=pending.front();
                pending.pop_front();
            }
            Socket fd; fd.take(job.fd);
            try { serve(job); } catch (...) { /* 不向客户端暴露底层异常。 */ }
        }
    }

    void serve(Job job) {
        TlsSocket ssl(SSL_new(ctx.get()),SSL_free);
        if (!ssl || !SSL_set_fd(ssl.get(),job.fd)) return;
        Connection conn{ssl.get(),stopping};
        conn.io(job.deadline,[&] { return SSL_accept(ssl.get()); });
        // 排队时间计入握手预算。请求头和正文共享接下来的读预算。
        auto end=Clock::now()+std::chrono::seconds(5);
        Response result;
        try {
            Identity who;
            if (!api.authenticate(identity(ssl.get()),who)) throw Refusal(403,"permission_denied");
            auto r=headers(conn,end);
            api.preflight(r,who);
            if (r.length) {
                r.body.resize(r.length);
                conn.read(end,r.body.data(),static_cast<int>(r.length));
            }
            conn.check(end);
            check_time(ssl.get());
            result=api.handle(r,who);
        } catch (const Closed&) { return; }
          catch (const Refusal& e) { result=api.error(e); }
          catch (...) { result=api.error(Refusal(503,"service_unavailable")); }
        reply(conn,result);
    }
};

WebServer::WebServer() = default;
WebServer::~WebServer() = default;
bool WebServer::start(Runtime& runtime, ConfigStore& config, WebOptions options, std::string& error) {
    if (impl_) { error="web_already_started"; return false; }
    try {
        auto server=std::make_unique<Impl>(runtime,config,options);
        server->start();
        impl_=std::move(server);
        error.clear();
        return true;
    } catch (const std::runtime_error& e) { error=e.what(); }
      catch (...) { error="web_start_failed"; }
    return false;
}
void WebServer::stop() { impl_.reset(); }
} // namespace embfw
