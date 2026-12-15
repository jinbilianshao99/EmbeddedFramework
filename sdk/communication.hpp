// 功能：提供可选的 C++17 通信端口，抽象链路观测、能力声明和有界收发。
// 职责：只规定接口语义，不规定 IP 协议、终端厂商或业务格式。包含本头文件不会触发 I/O。
#pragma once

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace embfw::comm {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

enum class LinkState { unconfigured, offline, connecting, online, degraded, failed, closed };

constexpr const char* to_string(LinkState state) noexcept {
    switch (state) {
    case LinkState::unconfigured: return "unconfigured";
    case LinkState::offline:      return "offline";
    case LinkState::connecting:   return "connecting";
    case LinkState::online:       return "online";
    case LinkState::degraded:     return "degraded";
    case LinkState::failed:       return "failed";
    case LinkState::closed:       return "closed";
    }
    return "unknown";
}

// 各个可选值必须来自同一轮观测。空值表示未知，不等于 0。缺时间戳则不能当成新鲜样本。
// observed_at 是本机单调时间，不能持久化后跨重启比较，也不能与另一台设备直接比较。
struct Status {
    LinkState state = LinkState::unconfigured;
    std::optional<TimePoint> observed_at;
    std::optional<std::uint64_t> rx_bytes, tx_bytes; // 本次链路会话累计字节数
    std::optional<std::uint32_t> rtt_ms;
    std::optional<std::uint16_t> loss_permyriad;    // 万分比 0..10000，其中 100 表示 1%
    std::optional<double> snr_db, rx_level_dbm;

    bool fresh(TimePoint now, Clock::duration max_age) const noexcept {
        if (!observed_at || *observed_at > now || max_age < Clock::duration::zero())
            return false;
        // 先判断上界再加时间间隔，避免时间点溢出。
        return *observed_at > TimePoint::max() - max_age || now <= *observed_at + max_age;
    }
};

enum class Framing { none, stream, datagram };
struct Capabilities {
    Framing framing = Framing::none; // none 仅表示只读状态，不承诺支持收发
    std::size_t max_send_bytes = 0, max_receive_bytes = 0; // 某一方向为零表示不支持该方向
    bool valid() const noexcept {
        const bool data = max_send_bytes || max_receive_bytes;
        return framing == Framing::none ? !data
            : (framing == Framing::stream || framing == Framing::datagram) && data;
    }
};

enum class Code {
    ok, not_configured, not_ready, unsupported, invalid_argument,
    too_large, buffer_too_small, would_block, timeout, closed, failure, contract_error
};
struct Transfer {
    Code code = Code::failure;
    std::size_t bytes = 0; // ok 时为本端实际处理的字节数，不是对端送达回执
};

// 单一所有者串行调用 open → 观测或收发 → close，不提供内置队列或自动重试。
// 缓冲区仅在调用期间借用；派生类必须遵守绝对截止时间。包装层不能中断已阻塞的驱动。
// 若返回 would_block，是否稍后再试、何时放弃，由上层策略决定。
class Link {
public:
    virtual ~Link() = default; // 派生类仍应按 RAII 管理资源，不靠基类析构调用虚函数
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    Capabilities capabilities() const noexcept { return caps_; }

    Code open(TimePoint deadline) noexcept {
        if (closed_) return Code::closed;
        if (opened_) return Code::ok;
        if (!caps_.valid()) return Code::contract_error;
        if (deadline <= Clock::now()) return Code::timeout;
        const auto code = on_open(deadline);
        opened_ = code == Code::ok;
        return code;
    }

    Status status() const noexcept {
        if (closed_) {
            Status result;
            result.state = LinkState::closed;
            return result;
        }
        Status result = observe(); // 只读缓存，避免阻塞式设备读取
        if (result.loss_permyriad && *result.loss_permyriad > 10000)
            result.loss_permyriad.reset();
        if (result.snr_db && !std::isfinite(*result.snr_db)) result.snr_db.reset();
        if (result.rx_level_dbm && !std::isfinite(*result.rx_level_dbm)) result.rx_level_dbm.reset();
        return result;
    }

    // 字节流允许部分进度；数据报必须整帧提交，不能把剩余片段当成另一帧。
    Transfer send(const std::uint8_t* data, std::size_t size, TimePoint deadline) noexcept {
        const auto code = check(data, size, caps_.max_send_bytes, deadline);
        if (code != Code::ok) return {code, 0};
        return checked(on_send(data, size, deadline), size, caps_.framing == Framing::datagram);
    }

    Transfer receive(std::uint8_t* data, std::size_t capacity, TimePoint deadline) noexcept {
        const auto code = check(data, capacity, caps_.max_receive_bytes, deadline);
        if (code != Code::ok) return {code, 0};
        return checked(on_receive(data, capacity, deadline), capacity, false);
    }

    // 未打开、打开失败也应能安全关闭；重复关闭无副作用。关闭后的对象不再复用。
    void close() noexcept {
        if (closed_) return;
        closed_ = true;
        on_close();
    }

protected:
    explicit Link(Capabilities caps = {}) noexcept : caps_(caps) {}
    // 二次开发时覆盖这些钩子。即使底层 SDK 可能抛异常，也要在适配器内转换为状态码。
    virtual Status observe() const noexcept = 0;
    virtual Code on_open(TimePoint) noexcept = 0;
    virtual void on_close() noexcept = 0;
    virtual Transfer on_send(const std::uint8_t*, std::size_t, TimePoint) noexcept {
        return {Code::unsupported, 0};
    }
    virtual Transfer on_receive(std::uint8_t*, std::size_t, TimePoint) noexcept {
        return {Code::unsupported, 0};
    }

private:
    Code check(const void* data, std::size_t size, std::size_t limit, TimePoint deadline) const noexcept {
        if (closed_) return Code::closed;
        if (limit == 0) return Code::unsupported;
        if (!opened_) return Code::not_ready;
        if (!data || !size) return Code::invalid_argument;
        if (size > limit) return Code::too_large;
        return deadline <= Clock::now() ? Code::timeout : Code::ok;
    }
    static Transfer checked(Transfer result, std::size_t limit, bool atomic) noexcept {
        if (result.code == Code::ok) {
            if (!result.bytes || result.bytes > limit || (atomic && result.bytes != limit))
                return {Code::contract_error, 0};
        } else if (result.bytes) {
            return {Code::contract_error, 0};
        }
        return result;
    }

    const Capabilities caps_;
    bool opened_ = false, closed_ = false;
};

// 默认空绑定：没有接入真实适配器，不伪造在线或离线样本。
class NoLink final : public Link {
    Status observe() const noexcept override { return {}; }
    Code on_open(TimePoint) noexcept override { return Code::not_configured; }
    void on_close() noexcept override {}
};

} // namespace embfw::comm
