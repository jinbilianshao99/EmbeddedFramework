// 职责：将证书指纹映射到固定身份，控制会话时效、访问频率和授权撤销。
// TLS 证书本身由 server.cpp 验证；此处不读取请求正文，也不接触配置库。
#include "api_contract.hpp"

#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace embfw::web {
using namespace contract;
namespace {
void private_material(const std::string& path, bool dir=false) {
    struct stat info {};
    if (::lstat(path.c_str(),&info)<0 || info.st_uid!=::geteuid() || (info.st_mode & 077)!=0 ||
        (dir?!S_ISDIR(info.st_mode):(!S_ISREG(info.st_mode) || info.st_nlink!=1)))
        throw std::runtime_error("web_private_material_required");
}

bool module_id(const std::string& id) {
    auto pos=id.find('.');
    return pos>=1 && pos<=32 && pos+1<id.size() && id.size()<=pos+33
        && id.find('.',pos+1)==std::string::npos
        && id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.")==std::string::npos;
}

} // namespace

// 多读一个字节用于判断超限，不能把截断后的策略当作完整文件。
std::string read_file(const std::string& path, std::size_t max) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("web_input_missing");
    std::string data(max+1, '\0');
    in.read(data.data(), data.size());
    if (!in.eof() || in.bad() || in.gcount() <= 0) throw std::runtime_error("web_input_invalid");
    data.resize(static_cast<std::size_t>(in.gcount()));
    return data;
}
std::string hex(const unsigned char* bytes, std::size_t n) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out; out.reserve(n*2);
    for (std::size_t i=0; i<n; ++i) {
        out += digits[bytes[i] >> 4]; out += digits[bytes[i]&15];
    }
    return out;
}

std::string AccessPolicy::mac(const std::string& data) const {
    unsigned char out[EVP_MAX_MD_SIZE]; unsigned n = 0;
    if (!HMAC(EVP_sha256(), key_.data(), static_cast<int>(key_.size()),
              reinterpret_cast<const unsigned char*>(data.data()), data.size(), out, &n) || n != 32)
        throw std::runtime_error("web_mac");
    return hex(out, n);
}

AccessPolicy::AccessPolicy(const WebOptions& opts) : tls_dir_(opts.tls_dir) {
    if (!opts.trusted_clock || opts.port <= 0 || opts.port > 65535 ||
        opts.product_id.empty() || opts.device_id.empty() || opts.tls_dir.empty() || opts.ui_dir.empty())
        throw std::runtime_error("web_profile_incomplete");
    if (RAND_bytes(key_.data(), static_cast<int>(key_.size())) != 1)
        throw std::runtime_error("web_entropy_unavailable");
    origin_ = "https://127.0.0.1:" + std::to_string(opts.port);
    boot_ = mac("boot").substr(0,32);
    private_material(opts.tls_dir,true);
    for (auto* file : {"/acl.txt","/server.key","/server.crt","/ca.crt"})
        private_material(opts.tls_dir+file);
    acl_ = read_file(opts.tls_dir+"/acl.txt", 8192);
    version_ = mac("acl:"+acl_).substr(0,32);
    std::istringstream lines(acl_);
    std::string line;
    std::set<std::string> actors;
    while (std::getline(lines,line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream row(line);
        std::string fp, excess;
        Identity who;
        if (!(row >> fp >> who.actor >> who.role)
            || !opaque_id(who.actor) || !actors.insert(who.actor).second
            || fp.size()!=64 || fp.find_first_not_of("0123456789abcdef")!=std::string::npos
            || (!who.config_reader() && who.role!="observer"))
            throw std::runtime_error("web_acl_invalid");
        who.session = mac("session:"+fp+":"+version_).substr(0,32);
        who.scope = {who.actor, who.session, version_, {"*"}};
        // ACL 可用第四列限制观察者看到的模块实例；配置角色仍按完整产品声明授权。
        std::string modules;
        if (row >> modules) {
            if (who.role!="observer" || modules.back()==',' || (row >> excess))
                throw std::runtime_error("web_acl_scope");
            who.scope.allowed.clear();
            std::istringstream list(modules);
            std::string m;
            while (std::getline(list,m,',')) {
                if (!module_id(m) || !who.scope.allowed.insert(m).second || who.scope.allowed.size()>32)
                    throw std::runtime_error("web_acl_scope");
            }
        }
        if (!principals_.emplace(fp,who).second || principals_.size()>32)
            throw std::runtime_error("web_acl_invalid");
    }
    if (principals_.empty()) throw std::runtime_error("web_acl_empty");
}

std::unique_lock<std::timed_mutex> AccessPolicy::claim() {
    std::unique_lock<std::timed_mutex> lock(authority_,std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(250)))
        throw Refusal(503,"authority_busy");
    check_acl();
    return lock;
}

void AccessPolicy::check_acl() {
    if (closing_.load()) throw Refusal(503, "stopping");
    // 发现 ACL 变动后锁定本次运行，恢复文件也不能让旧会话重新有效。
    if (!revoked_.load()) {
        try {
            private_material(tls_dir_,true);
            private_material(tls_dir_+"/acl.txt");
            if (read_file(tls_dir_+"/acl.txt",8192)!=acl_) revoked_.store(true);
        }
        catch (...) { revoked_.store(true); }
    }
    if (revoked_.load()) throw Refusal(403,"authority_changed");
}

bool AccessPolicy::authenticate(const std::string& fingerprint, Identity& who) {
    auto lock=claim();
    auto it = principals_.find(fingerprint);
    if (it == principals_.end()) return false;
    who = it->second;
    // 在同一把授权锁下按单调时间补充全局令牌，避免并发请求重复消费。
    auto now = Clock::now();
    budget_ = std::min(64., budget_ + 16. * std::chrono::duration<double>(now-tick_).count());
    tick_ = now;
    if (budget_ < 1) throw Refusal(429,"rate_limit");
    --budget_;
    return true;
}

std::string AccessPolicy::token(const Identity& who) const {
    auto seconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now()-start_).count();
    const std::string expires = std::to_string(seconds + ttl);
    return expires+"."+mac("csrf:"+who.session+":"+expires);
}
bool AccessPolicy::check_token(const Identity& who, const std::string& supplied) const {
    std::size_t expiry = 0;
    auto s = supplied.substr(0, supplied.find('.'));
    if (s.size()>20 || !number(s,expiry)) return false;
    auto seconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now()-start_).count();
    return expiry > static_cast<std::size_t>(seconds)
        && equal(supplied, s+"."+mac("csrf:"+who.session+":"+s));
}
} // namespace embfw::web
