// 功能：管理 status/run 会话的运行时、可选 Web、命令行输出与退出顺序。
// 职责：先启动采集再开放入口，先停止入口再回收采集。配置库由外层组合根持有。
#include "app/flow.hpp"
#ifdef EMBFW_WEB
#include "web/transport/http.hpp"
#endif
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <poll.h>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace embfw::app {
using namespace std::chrono_literals;
namespace {
// 只有本线程写标准输出。轮询时定期检查退出信号，一次最多写 Linux 管道的
// PIPE_BUF（4096）字节，避免下游暂停读取时整帧写入阻塞正常退出。
void output(const nlohmann::json& frame, const volatile std::sig_atomic_t& stopping) {
    const std::string bytes = frame.dump() + '\n';
    std::size_t sent = 0;
    while (!stopping && sent < bytes.size()) {
        pollfd d{STDOUT_FILENO, POLLOUT, 0};
        int r = ::poll(&d, 1, 100);
        if (!r || (r < 0 && errno == EINTR)) continue;
        if (r < 0 || !(d.revents & POLLOUT)) throw std::runtime_error("状态输出不可写");
        const auto n = ::write(d.fd, bytes.data() + sent,
                               std::min<std::size_t>(4096, bytes.size() - sent));
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) throw std::runtime_error("状态输出中断");
        sent += static_cast<std::size_t>(n);
    }
}

} // namespace

int run_session(const Arguments& a, const std::string& product_id,
                Runtime& runtime, ConfigStore& store, const volatile std::sig_atomic_t& stopping) {
    if (const auto e = runtime.start())
        throw std::runtime_error(e.code + ": " + e.subject + " " + e.hint);
#ifdef EMBFW_WEB
    WebServer web;
    if (a.port) {
        std::string error;
        if (!web.start(runtime, store,
            {a.port, a.tls, a.ui, a.allow_writes, a.trust_clock, product_id, a.device}, error))
            throw std::runtime_error("Web 启动失败：" + error);
    }
#endif
    ConsoleReport report;
    // status 只取一帧。run 未指定 --samples 时持续运行，直到外部请求停止。
    const int count = a.verb == "status" ? 1 : a.samples;
    for (int i = 0; !stopping;) {
        output(report.next(product_id, a, runtime, store), stopping);
        if (count && ++i >= count) break;
        for (int tick = 0; tick < 20 && !stopping; ++tick) std::this_thread::sleep_for(100ms);
    }
#ifdef EMBFW_WEB
    if (a.port) web.stop();
#endif
    runtime.stop();
    return 0;
}

} // namespace embfw::app
