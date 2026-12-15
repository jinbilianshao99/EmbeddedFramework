// 职责：校验随程序发布的固定网页，执行请求预检、分发与统一应答。
// 无论扩展哪款产品，配置写入都走 configuration.cpp 的服务接口，不能绕过预检。
#include "api_contract.hpp"
#include "embfw_asset_hashes.hpp"
#include <openssl/sha.h>
#include <set>
#include <stdexcept>

namespace embfw::web {
using namespace contract;
namespace {
std::string digest(const std::string& bytes) {
    unsigned char buf[SHA256_DIGEST_LENGTH];
    if (!SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), buf))
        throw std::runtime_error("asset_digest");
    return hex(buf, sizeof(buf));
}
} // namespace

Api::Api(Runtime& rt, ConfigStore& store, const WebOptions& opts)
    : runtime_(rt), store_(store), opts_(opts), access_(opts) {
    // 只在启动时读取白名单中的三个资源；散列不符就拒绝启动，避免前后端混用。
    auto asset = [&](const char* path, const char* name, const char* sha, const char* mime) {
        auto data = read_file(opts.ui_dir+"/"+name, 256*1024);
        if (digest(data) != sha) throw std::runtime_error("web_asset_mismatch");
        assets_.emplace(path,Response{200,std::move(data),mime});
    };
    asset("/", "index.html", asset_hash::index_html, "text/html; charset=utf-8");
    asset("/app.js", "app.js", asset_hash::app_js, "text/javascript; charset=utf-8");
    asset("/style.css", "style.css", asset_hash::style_css, "text/css; charset=utf-8");
}

// 先按请求头、路径与身份判断是否可以接收正文；真正执行时还会再次核对。
void Api::preflight(const Request& req, const Identity& who) const {
    auto& h = req.headers;
    auto path = req.path;
    if ("https://"+get(h,"host") != access_.origin() || (h.count("origin") && get(h,"origin")!=access_.origin()))
        throw Refusal(403, "origin_denied");
    if (h.count("sec-fetch-site") && get(h,"sec-fetch-site")!="same-origin"
        && get(h,"sec-fetch-site")!="none") throw Refusal(403,"site_denied");
    if (req.method == "POST") {
        if (!write_path(req) && path!="/api/v1/config/validate")
            throw Refusal(404,"unknown_route");
        if (!req.query.empty()) throw Refusal(422,"unexpected_query");
        if (!who.config_reader() || (write_path(req) && (!who.admin() || !opts_.allow_writes)))
            throw Refusal(403, "permission_denied");
        if (get(h,"origin") != access_.origin() || !access_.check_token(who,get(h,"x-csrf-token")))
            throw Refusal(403, "csrf_expired");
        auto type = get(h,"content-type");
        if (type!="application/json" && type!="application/json; charset=utf-8")
            throw Refusal(415,"json_required");
        if (req.length == 0) throw Refusal(400,"empty_body");
        return;
    }
    if (req.method != "GET") throw Refusal(405, "method_denied");
    if (req.length) throw Refusal(400, "unexpected_body");
    std::set<std::string> keys;
    if (receipt(req)) {
        if (!who.admin() || !opts_.allow_writes) throw Refusal(403, "permission_denied");
        keys.insert("generation");
    } else if (path == "/api/v1/capabilities" || path == "/api/v1/status"
               || path == "/api/v1/logs" || path == "/api/v1/config") {
        if (path == "/api/v1/config" && !who.config_reader())
            throw Refusal(403,"permission_denied");
        keys = {"limit", "cursor"};
        if (path=="/api/v1/logs" || path=="/api/v1/status") keys.insert("module");
        if (path=="/api/v1/logs") keys.insert("level");
        limit(req);
    } else if (path!="/api/v1/bootstrap" && !assets_.count(path) && path!="/index.html")
        throw Refusal(404, "unknown_route");
    for (auto& arg : req.query)
        if (!keys.count(arg.first)) throw Refusal(422,"unexpected_query");
}

Response Api::error(const Refusal& e) const {
    const char* hint = "检查请求格式和字段。";
    switch(e.status) {
    case 401: case 403: hint="重新核对证书、权限或会话。"; break;
    case 409: hint="重新读取当前版本，比较后再操作。"; break;
    case 413: hint="减少本次提交的参数，不能拆分原子组。"; break;
    case 429: hint="降低访问频率，稍后再试。"; break;
    case 503: hint="核对服务与存储状态，提交结果未知时请先查回执。"; break;
    case 404: hint="核对资源；查不到回执不代表提交失败。"; break;
    }
    Json out{{"ok",false},{"code",e.code},{"field",e.field},
             {"message","请求未完成。"},{"hint",hint},{"trace",std::to_string(++trace_)}};
    return {e.status,out.dump()};
}

Response Api::finish(Json out, const Identity& who) const {
    out["ok"]=true; out["trace"]=std::to_string(++trace_); out["boot_id"]=access_.boot();
    out["auth_version"]=access_.version(); out["session"]=who.session;
    auto bytes = out.dump();
    if (bytes.size()>page_bytes) throw Refusal(503,"response_limit");
    return {200,std::move(bytes)};
}

// 读取授权时不长时间持锁；配置提交有独立的串行化区间，应答前再确认授权。
Response Api::handle(const Request& r, const Identity& who) {
    {
        auto lock=access_.claim();
    }
    preflight(r,who);
    auto reply = (r.method=="POST" || r.path=="/api/v1/config" || receipt(r))
               ? configure(r,who) : query(r,who);
    {
        auto lock=access_.claim();
    }
    return reply;
}
} // namespace embfw::web
