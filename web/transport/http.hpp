// 职责：可选 Web 服务的公开生命周期接口。只向应用组合根暴露选项和启停，
// 不把 TLS 库、工作线程或 HTTP 请求对象引入产品模块。
#pragma once

#include <memory>
#include <string>

namespace embfw {
class Runtime;
class ConfigStore;

// 这是本机双向 TLS 演示，不接管产品的数据链路，不提供管理网口绑定。
// trusted_clock 必须由调用者明确确认；即便管理员登录也不默认开放提交。
struct WebOptions {
    int port = 0;
    std::string tls_dir, ui_dir;
    bool allow_writes = false;
    bool trusted_clock = false;
    std::string product_id, device_id;
};

class WebServer {
public:
    WebServer();
    ~WebServer();
    WebServer(const WebServer&) = delete;
    WebServer& operator=(const WebServer&) = delete;
    // 由一个所有者顺序启停；stop() 回收工作线程之后，才能释放运行时和配置服务。
    bool start(Runtime& runtime, ConfigStore& config, WebOptions options, std::string& error);
    void stop();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace embfw
