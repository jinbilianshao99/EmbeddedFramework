// 功能：用内存适配器验证状态时效、边界、背压和返回字节数契约。
// 职责：不打开设备或套接字；通过测试不代表任何实际网络链路可用。
#include "sdk/communication.hpp"

#include <array>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>
#include <type_traits>

namespace {
using namespace embfw::comm;
using namespace std::chrono_literals;
#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << "FAILED " << __FILE__ << ':' << __LINE__ << ": " #condition "\n"; \
    std::exit(EXIT_FAILURE); } } while (false)

class Mailbox final : public Link {
public:
    Mailbox() : Link({Framing::datagram, 4, 4}) {}
    unsigned opens = 0, stops = 0, writes = 0, reads = 0;
    Status snapshot;
    TimePoint seen{};
private:
    std::array<std::uint8_t, 4> slot{};
    std::size_t used = 0;
    Status observe() const noexcept override { return snapshot; }
    Code on_open(TimePoint end) noexcept override {
        ++opens;
        seen = end;
        snapshot.state = LinkState::online;
        snapshot.observed_at = Clock::now();
        return Code::ok;
    }
    void on_close() noexcept override { used = 0; ++stops; }

    Transfer on_send(const std::uint8_t* p, std::size_t n, TimePoint end) noexcept override {
        ++writes;
        seen = end;
        if (used) return {Code::would_block, 0};
        std::copy_n(p, n, slot.data());
        used = n;
        return {Code::ok, n};
    }
    Transfer on_receive(std::uint8_t* p, std::size_t n, TimePoint end) noexcept override {
        ++reads;
        seen = end;
        if (!used) return {Code::would_block, 0};
        if (used > n) return {Code::buffer_too_small, 0}; // 保留完整帧，不能截断出队
        const auto copied = used;
        std::copy_n(slot.data(), copied, p);
        used = 0;
        return {Code::ok, copied};
    }
};

class CountFixture final : public Link {
public:
    explicit CountFixture(Capabilities caps) : Link(caps) {}
    Transfer report{Code::ok, 1};
private:
    Code on_open(TimePoint) noexcept override { return Code::ok; }
    void on_close() noexcept override {}
    Status observe() const noexcept override { return {}; }
    Transfer on_send(const std::uint8_t*, std::size_t, TimePoint) noexcept override { return report; }
    Transfer on_receive(std::uint8_t*, std::size_t, TimePoint) noexcept override { return report; }
};

void observations() {
    static_assert(!std::is_copy_constructible_v<NoLink>);
    NoLink none;
    CHECK(none.capabilities().valid());
    CHECK(none.capabilities().framing == Framing::none);
    CHECK(none.open(TimePoint::max()) == Code::not_configured);
    const auto blank = none.status();
    CHECK(std::string_view(to_string(blank.state)) == "unconfigured");
    CHECK(!blank.rx_bytes && !blank.tx_bytes && !blank.rtt_ms && !blank.loss_permyriad);
    CHECK(!blank.snr_db && !blank.rx_level_dbm && !blank.fresh(Clock::now(), 1s));
    std::uint8_t one{};
    CHECK(none.send(&one, 1, TimePoint::max()).code == Code::unsupported);
    none.close();
    CHECK(none.status().state == LinkState::closed);

    Mailbox box;
    auto& input = box.snapshot;
    const TimePoint when = TimePoint{} + 100ms;
    input.observed_at = when;
    input.rx_bytes = 0;
    input.tx_bytes = std::numeric_limits<std::uint64_t>::max();
    input.loss_permyriad = 10000;
    input.snr_db = -1.5;
    input.rx_level_dbm = -68.;
    input.rtt_ms = 800;
    const auto s = box.status();
    CHECK(s.fresh(when + 50ms, 50ms));
    CHECK(s.fresh(when, 0ms));
    CHECK(!s.fresh(when - 1ms, 50ms));
    CHECK(!s.fresh(when + 51ms, 50ms));
    CHECK(!s.fresh(when, -1ms));
    CHECK(s.rx_bytes == 0 && s.tx_bytes == std::numeric_limits<std::uint64_t>::max());
    CHECK(s.loss_permyriad == 10000 && s.rtt_ms == 800);
    CHECK(s.snr_db == -1.5 && s.rx_level_dbm == -68.);
    input.observed_at = TimePoint::max() - 2ms;
    CHECK(box.status().fresh(TimePoint::max(), 5ms));
    input.loss_permyriad = 10001;
    input.snr_db = std::numeric_limits<double>::quiet_NaN();
    input.rx_level_dbm = std::numeric_limits<double>::infinity();
    auto missing = box.status();
    CHECK(!missing.loss_permyriad && !missing.snr_db && !missing.rx_level_dbm);
    box.close();
    CHECK(box.stops == 1);
}

void boundaries() {
    Mailbox box;
    const auto future = Clock::now() + 60s;
    const auto expired = TimePoint::min();
    std::uint8_t bytes[5]{1, 2, 3, 4, 5};
    CHECK(box.send(bytes, 1, future).code == Code::not_ready);
    CHECK(box.open(expired) == Code::timeout && box.opens == 0);
    CHECK(box.open(future) == Code::ok && box.seen == future);
    CHECK(box.open(future) == Code::ok && box.opens == 1);
    CHECK(box.send(nullptr, 1, future).code == Code::invalid_argument);
    CHECK(box.send(bytes, 0, future).code == Code::invalid_argument);
    CHECK(box.send(bytes, 5, future).code == Code::too_large);
    CHECK(box.receive(bytes, 5, future).code == Code::too_large);
    CHECK(box.receive(nullptr, 1, future).code == Code::invalid_argument);
    CHECK(box.send(bytes, 1, expired).code == Code::timeout);
    CHECK(box.receive(bytes, 1, expired).code == Code::timeout);
    CHECK(box.writes == 0 && box.reads == 0);
    CHECK(box.send(bytes, 4, future).bytes == 4 && box.seen == future);
    bytes[0] = 0;
    CHECK(box.send(bytes, 1, future).code == Code::would_block);
    CHECK(box.receive(bytes, 3, future).code == Code::buffer_too_small);
    CHECK(box.receive(bytes, 4, future).bytes == 4 && box.seen == future);
    CHECK(bytes[0] == 1 && bytes[3] == 4 && bytes[4] == 5);
    CHECK(box.receive(bytes, 4, future).code == Code::would_block);
    box.close();
    box.close();
    CHECK(box.stops == 1 && box.status().state == LinkState::closed);
    CHECK(!box.status().observed_at);
    CHECK(box.open(future) == Code::closed);
    CHECK(box.receive(bytes, 4, future).code == Code::closed);
    CHECK(box.send(bytes, 4, future).code == Code::closed);
    CHECK(box.reads == 3 && box.writes == 2);
}

void contract_results() {
    CountFixture broken({Framing::none, 2, 0});
    CHECK(broken.open(TimePoint::max()) == Code::contract_error);
    broken.close();
    std::uint8_t data[3]{};
    CountFixture stream({Framing::stream, 3, 0});
    CHECK(stream.open(TimePoint::max()) == Code::ok);
    CHECK(stream.send(data, 3, TimePoint::max()).bytes == 1); // 流式发送允许部分完成
    CHECK(stream.receive(data, 3, TimePoint::max()).code == Code::unsupported);
    stream.close();

    CountFixture frame({Framing::datagram, 3, 3});
    CHECK(frame.open(TimePoint::max()) == Code::ok);
    CHECK(frame.send(data, 3, TimePoint::max()).code == Code::contract_error); // 数据报不允许只提交部分帧
    CHECK(frame.receive(data, 3, TimePoint::max()).bytes == 1);
    frame.report = {Code::ok, 0};
    CHECK(frame.receive(data, 3, TimePoint::max()).code == Code::contract_error);
    frame.report = {Code::would_block, 2};
    CHECK(frame.send(data, 3, TimePoint::max()).code == Code::contract_error);
    frame.report = {Code::ok, 4};
    CHECK(frame.receive(data, 3, TimePoint::max()).code == Code::contract_error);
    frame.close();
}
} // namespace

int main() {
    observations();
    boundaries();
    contract_results();
    std::cout << "PASS 3 communication SDK groups (in-memory only)\n";
}
