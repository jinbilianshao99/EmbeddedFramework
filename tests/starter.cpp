// 功能：验证空项目的链路状态映射、实例隔离及资源回收。
// 职责：用纯内存快照区分未接入、确认离线、缺时间戳和样本过期。
#include "products/starter/link_port.hpp"
#include <iostream>
#include <stdexcept>

namespace {
using namespace embfw;

void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

// 该桩显式报告离线，和 NoLink 的“未接入”形成对照。
class TestLink final : public comm::Link {
    unsigned& closes;
public:
    explicit TestLink(unsigned& count) : closes(count) {}
private:
    comm::Code on_open(comm::TimePoint) noexcept override { return comm::Code::ok; }
    void on_close() noexcept override { ++closes; }
    comm::Status observe() const noexcept override {
        comm::Status status;
        status.state = comm::LinkState::offline;
        status.observed_at = comm::Clock::now();
        return status;
    }
};

void lifecycle() {
    unsigned closes = 0;
    Runtime rt;
    auto revision = [] { return std::string("23"); };
    check(!rt.add(project_link::module(std::make_unique<comm::NoLink>(), revision, "main")), "main");
    check(!rt.add(project_link::module(std::make_unique<TestLink>(closes), revision, "aux")), "aux");
    check(!rt.start(), "runtime start");
    auto rows = [&](const char* module) {
        return rt.status({"local", "test", "1", {module}});
    };
    const auto main = rows("link.main");
    check(main.size() == 1 && main[0].id == "link.main.online" &&
          main[0].quality == "unavailable" && main[0].reason == "missing" &&
          std::holds_alternative<std::monostate>(main[0].value), "no adapter is not offline");
    const auto aux = rows("link.aux");
    check(aux.size() == 1 && aux[0].id == "link.aux.online" && aux[0].quality == "ok" &&
          !std::get<bool>(aux[0].value) && aux[0].config_revision == "23", "offline observation");
    rt.stop();
    rt.stop();
    check(closes == 1, "link must close once");
}

void freshness() {
    const auto now = comm::Clock::now();
    comm::Status status;
    status.state = comm::LinkState::online;
    auto read = [&] { return project_link::online("link.main.online", status, now, "7"); };
    check(read().quality == "waiting", "timestamp required");
    status.observed_at = now + std::chrono::seconds(1);
    check(read().quality == "invalid", "future observation");
    status.observed_at = now - std::chrono::seconds(7);
    check(read().quality == "stale", "stale observation");
    status.observed_at = now;
    check(std::get<bool>(read().value), "confirmed online");
    status.state = comm::LinkState::degraded;
    check(std::holds_alternative<std::monostate>(read().value), "do not guess degraded");
    // 通过公共 close/status 路径拿到不带时间戳的终态，和未获得首份采样分开判断。
    unsigned closes = 0;
    TestLink link(closes);
    check(link.open(comm::Clock::now() + std::chrono::seconds(1)) == comm::Code::ok, "open");
    link.close();
    status = link.status();
    check(closes == 1 && !status.observed_at && status.state == comm::LinkState::closed, "closed");
    const auto closed = read();
    check(closed.quality == "unavailable" && closed.reason == "not_available" &&
          closed.config_revision == "7" && std::holds_alternative<std::monostate>(closed.value),
          "closed is neither a pending sample nor a measured offline link");
    status.observed_at = now - std::chrono::seconds(10);
    check(read().reason == "not_available", "closed takes precedence over an old observation");
}
} // namespace

int main() {
    lifecycle();
    freshness();
    std::cout << "starter: isolated links, lifecycle, freshness and closed state passed\n";
}
