// 功能：把单个通信适配器的只读状态转换为运行时的指标和生命周期回调。
// 职责：只定义展示语义与采样，不实现网络协议、重连策略或数据转发。
#pragma once

#include "sdk/communication.hpp"
#include "sdk/runtime.hpp"
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace embfw::project_link {

// 未接入、缺时间戳、过期或降级均不能推断为掉线。只有新鲜的确切离线观测才返回 false。
// 这一指标不证明业务报文已送达，命令行和网页都应同时检查 quality。
inline Reading online(const std::string& id, const comm::Status& status,
                      comm::TimePoint now, const std::string& revision) {
    using State = comm::LinkState;
    if (status.state == State::unconfigured) return {id, {}, "unavailable", "missing", revision};
    // close() 后不再产生观测时间；这是生命周期的终态，不是等待第一条数据。
    if (status.state == State::closed) return {id, {}, "unavailable", "not_available", revision};
    if (!status.observed_at) return {id, {}, "waiting", "no_sample", revision};
    if (*status.observed_at > now) return {id, {}, "invalid", "invalid_sample", revision};
    if (!status.fresh(now, std::chrono::seconds(6))) return {id, {}, "stale", "stale", revision};
    switch (status.state) {
    case State::online:     return {id, true, "ok", "", revision};
    case State::offline:    return {id, false, "ok", "", revision};
    case State::connecting: return {id, {}, "waiting", "waiting", revision};
    case State::failed:     return {id, {}, "unavailable", "driver_error", revision};
    default:                return {id, {}, "unavailable", "not_available", revision};
    }
}

// 生命周期和采样回调用 shared_ptr 延长同一 Link 的寿命，不代表允许并发操作。
// 同一个适配器只交给一个模块；其他线程只读运行时快照。
inline ModuleSpec module(std::unique_ptr<comm::Link> adapter,
                         std::function<std::string()> revision, const std::string& instance) {
    std::shared_ptr<comm::Link> link(std::move(adapter));
    ModuleSpec m;
    m.module = "link." + instance;
    m.label = "通信链路 · " + instance;
    m.description = "读取适配器状态；未接入时显示不可用，不代表网络已断开。";
    m.required = false; // 未接适配器时，保留系统诊断能力。
    MetricDef metric;
    metric.id = m.module + ".online";
    metric.type = "boolean";
    metric.widget = "status";
    metric.label = "链路在线";
    m.metrics.push_back(metric);

    m.start = [link]() -> std::string {
        if (!link) return "missing";
        switch (link->open(comm::Clock::now() + std::chrono::seconds(1))) {
        case comm::Code::ok: return {};
        case comm::Code::not_configured: return "missing";
        case comm::Code::timeout: return "timeout";
        default: return "driver_error";
        }
    };
    m.sample = [link, id = metric.id, revision = std::move(revision)] {
        const auto rev = revision();
        const auto status = link->status(); // 读取已缓存快照，不发送探测包。
        return std::vector<Reading>{online(id, status, comm::Clock::now(), rev)};
    };
    // 采样退出后回收资源；start 失败但已完成 prepare 时，同样需要 release。
    m.release = [link] { if (link) link->close(); };
    return m;
}
} // namespace embfw::project_link
