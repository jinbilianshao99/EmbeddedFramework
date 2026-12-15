// 职责：Web 内部消息类型，以及访问策略和请求分发之间的边界。
// 这里不是产品扩展接口；新业务通过 SDK 描述能力，不在这里增加产品路由。
#pragma once

#include "http.hpp"
#include "sdk/config.hpp"
#include "sdk/runtime.hpp"

#include <atomic>
#include <array>
#include <chrono>
#include <map>
#include <mutex>
#include <utility>

namespace embfw::web {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Fields = std::map<std::string, std::string>;

// 只从已验证证书和受控 ACL 生成。业务 JSON 不能指定操作者或授权范围。
struct Identity {
    std::string actor, role, session;
    RuntimeScope scope;
    bool admin() const { return role == "admin"; }
    bool config_reader() const { return admin() || role == "maintainer"; }
};
struct Request {
    std::string method, path, body;
    Fields headers, query;
    std::size_t length = 0;
};
struct Response {
    int status = 200;
    std::string body;
    std::string mime = "application/json; charset=utf-8";
};
// 只把稳定的错误码和可定位字段交给客户端，不回传底层异常和路径。
struct Refusal {
    int status;
    std::string code, field;
    Refusal(int http, std::string name, std::string key = {})
        : status(http), code(std::move(name)), field(std::move(key)) {}
};
std::string read_file(const std::string& path, std::size_t max);
std::string hex(const unsigned char* bytes, std::size_t n);

// 与服务实例同寿命。拥有会话密钥、授权快照与限流状态，不引用驱动或数据库。
class AccessPolicy {
public:
    explicit AccessPolicy(const WebOptions&);
    bool authenticate(const std::string& fingerprint, Identity&);
    // 取得串行化令牌并重读授权快照；保留返回的锁直到这次受保护的操作结束。
    std::unique_lock<std::timed_mutex> claim();
    void close() { closing_.store(true); }

    const std::string& origin() const { return origin_; }
    const std::string& boot() const { return boot_; }
    const std::string& version() const { return version_; }
    std::string mac(const std::string& data) const;
    std::string token(const Identity& who) const;
    bool check_token(const Identity& who, const std::string& supplied) const;
    // 写线程的二次检查只能用内存状态，不能在事务中重新读 ACL 或取得同一把锁。
    bool still_authorized(const Identity& who, const std::string& csrf) const {
        return !closing_.load() && !revoked_.load() && (csrf.empty() || check_token(who,csrf));
    }
private:
    void check_acl();
    std::array<unsigned char, 32> key_{};
    std::string tls_dir_, origin_, boot_, acl_, version_;
    std::map<std::string, Identity> principals_;
    std::timed_mutex authority_;
    std::atomic<bool> closing_{false}, revoked_{false};
    const Clock::time_point start_ = Clock::now();
    Clock::time_point tick_ = start_;
    double budget_ = 64;
};

// HTTP 适配器只消费服务提供的快照和用例，不直接执行 SQL 或驱动调用。
class Api {
public:
    Api(Runtime&, ConfigStore&, const WebOptions&);
    bool authenticate(const std::string& fingerprint, Identity& who) {
        return access_.authenticate(fingerprint, who);
    }
    void preflight(const Request&, const Identity&) const;
    Response handle(const Request&, const Identity&);
    Response error(const Refusal&) const;
    void close() { access_.close(); }
private:
    Runtime& runtime_;
    ConfigStore& store_;
    const WebOptions opts_;
    AccessPolicy access_;
    std::map<std::string, Response> assets_;
    mutable std::atomic<unsigned long long> trace_{0};

    std::string cap_version(const Identity& who) const;
    Response finish(Json, const Identity&) const;
    Response page(const Request&, const Identity&, Json, const std::string& stamp) const;
    Response query(const Request&, const Identity&) const;
    Response configure(const Request&, const Identity&);
};
} // namespace embfw::web
