// 功能：管理模块注册、依赖拓扑、采样调度、只读查询和退出回收。
// 职责：只持有运行时状态；格式校验、日志、硬件与计时器通过独立端口提供。
#include "runtime/ports.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace embfw {
namespace {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using Millis = std::chrono::milliseconds;
using Lock = std::lock_guard<std::mutex>;

std::uint64_t elapsed_ms(Time start, Time now) {
    // 多个采集器可能交错完成，时间差不可按无符号数下溢。
    return now <= start ? 0 : std::chrono::duration_cast<Millis>(now - start).count();
}

bool reasonable(const RuntimeLimits& l) {
    return l.modules && l.modules <= 32 && l.metrics && l.metrics <= 128 &&
           l.budget_bytes && l.log_entries && l.log_entries <= 512 &&
           l.log_bytes >= 1024 && l.log_bytes <= 256 * 1024 &&
           l.cursors && l.cursors <= 256;
}

std::string call(const std::function<std::string()>& f) noexcept {
    if (!f) return {};
    try { return detail::safe_reason(f()); }
    catch (...) { return "driver_error"; }
}

void finish(const std::function<void()>& f) noexcept {
    if (f) {
        try { f(); }
        catch (...) {} // 单个适配器抛错时仍要继续释放其余资源。
    }
}
} // namespace

struct Runtime::Impl {
    // Node 由 nodes 独占持有。封存后不再更换节点，拓扑和任务队列只借用指针。
    struct Node {
        explicit Node(ModuleSpec s) : spec(std::move(s)) {}
        ModuleSpec spec;
        std::vector<Node*> dependencies; // 只用必需依赖决定能否采样
        std::vector<Reading> values;     // 索引与 spec.metrics 保持一致
        Time sampled{}, next_allowed{};
        std::uint64_t revision = 0, transitions = 0;
        std::string state, reason;
        bool visible = false, prepared = false, active = false, busy = false;
        bool stale = false, lost_dependency = false;
        bool data_ready = false; // 首批全有效的样本已发布；与采样序号、故障恢复分开记。
        void refresh(Time now) {
            if (!active) return;
            bool expired = false;
            for (const auto& metric : spec.metrics)
                if (elapsed_ms(sampled, now) >= unsigned(metric.stale_ms)) expired = true;
            const bool lost = !inputs_ready(now);
            if (expired != stale || lost != lost_dependency) {
                ++transitions;
                stale = expired;
                lost_dependency = lost;
            }
        }
        bool healthy(Time now) const {
            if (!active || values.size() != spec.metrics.size()) return false;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i].quality != "ok" ||
                    elapsed_ms(sampled, now) >= unsigned(spec.metrics[i].stale_ms)) return false;
            }
            return true;
        }
        bool inputs_ready(Time now) const {
            for (const auto* d : dependencies) if (!d->healthy(now)) return false;
            return true;
        }
    };

    explicit Impl(RuntimeLimits l) : limits(l), events(detail::make_event_log(l)) {}

    RuntimeLimits limits;
    std::unique_ptr<detail::EventLog> events;
    std::unique_ptr<detail::Scheduler> scheduler;
    Time origin = Clock::now();
    std::mutex mutex;
    std::condition_variable wake;
    bool sealed = false, online = false, stop_flag = false;
    std::size_t used_bytes = 0, used_metrics = 0;
    std::map<std::string, std::unique_ptr<Node>> nodes;
    std::vector<Node*> order;
    std::vector<Node*> work; // 启动时预留，每个采集器最多占一个位置
    std::vector<std::thread> workers;
    RuntimeHints hints;

    RuntimeError add(ModuleSpec s) {
        Lock lock(mutex);
        if (sealed) return {"sealed", s.module, "需在启动前完成注册"};
        if (!reasonable(limits)) return {"invalid_limits", s.module, "核对板级资源预算"};
        if (nodes.count(s.module)) return {"duplicate_module", s.module, "更换重复的实例标识"};
        if (auto e = detail::check_module(s)) return e;
        if (nodes.size() >= limits.modules || s.metrics.size() > limits.metrics - used_metrics ||
            s.budget_bytes > limits.budget_bytes - used_bytes)
            return {"budget_exceeded", s.module, "检查板级和实例预算"};
        auto name = s.module;
        auto it = nodes.emplace(name, std::make_unique<Node>(std::move(s))).first;
        used_bytes += it->second->spec.budget_bytes;
        used_metrics += it->second->spec.metrics.size();
        return {};
    }

    // 先拓扑排序并计算必需依赖闭包，再启动驱动；可选依赖只影响启动顺序。
    // 每个节点最多有一个在途采样，多余的定时触发由 post 合并。
    RuntimeError sort() {
        if (!reasonable(limits)) return {"invalid_limits", {}, "核对板级资源预算"};
        std::set<Node*> visiting, done;
        std::function<RuntimeError(Node*)> visit = [&](Node* n) -> RuntimeError {
            const auto& s = n->spec;
            if (!s.enabled || done.count(n)) return {};
            // 未获板级准入的可选节点不参加排序，也不占用递归栈。
            if (!s.board_allowed) {
                if (s.required) return {"board_denied", s.module, "核对板级绑定"};
                return {};
            }
            if (!visiting.insert(n).second)
                return {"dependency_cycle", s.module, "移除依赖环"};
            std::set<Node*> hard;
            for (auto list : {&s.requires_modules, &s.optional_modules}) {
                for (const auto& dep : *list) {
                    const auto found = nodes.find(dep);
                    const auto is_hard = list == &s.requires_modules;
                    if (found == nodes.end() || !found->second->spec.enabled ||
                        !found->second->spec.board_allowed) {
                        if (is_hard) {
                            if (s.required)
                                return {"missing_dependency", s.module + ":" + dep, "补齐必需模块"};
                            n->reason = "dependency_failed";
                        }
                        continue;
                    }
                    auto* d = found->second.get();
                    if (auto e = visit(d)) return e;
                    if (is_hard) {
                        hard.insert(d);
                        hard.insert(d->dependencies.begin(), d->dependencies.end());
                    }
                }
            }
            n->dependencies.assign(hard.begin(), hard.end());
            order.push_back(n);
            visiting.erase(n);
            done.insert(n);
            return {};
        };
        for (const auto& item : nodes)
            if (auto e = visit(item.second.get())) return e;
        return {};
    }

    bool emit(const std::string& module, RuntimeEvent event) noexcept {
        try { return events->append(module, event, elapsed_ms(origin, Clock::now())); }
        catch (...) { return false; }
    }

    // 只对已完成 prepare 的节点调用 release。可选模块失败时仍保留可解释的诊断，
    // 未安装或明确不支持的能力则不出现在查询结果里。
    RuntimeError prepare(Node& n) {
        auto& s = n.spec;
        for (const auto* d : n.dependencies)
            if (!d->active) n.reason = "dependency_failed";
        if (n.reason.empty()) {
            const auto start = Clock::now();
            n.reason = call(s.probe);
            if (Clock::now() - start > Millis(s.interval_ms)) n.reason = "timeout";
        }
        if (n.reason.empty()) {
            n.reason = call(s.prepare);
            n.prepared = n.reason.empty();
        }
        if (n.reason.empty()) {
            n.reason = call(s.start);
            n.active = n.reason.empty();
        }
        if (!n.active) {
            if (s.required) return {n.reason, s.module, "检查模块、依赖和板级驱动"};
            if (n.prepared) {
                finish(s.release);
                n.prepared = false;
            }
            if (n.reason == "unsupported" || n.reason == "not_installed") return {};
            { Lock lock(mutex); n.visible = true; }
            n.state = "unavailable";
            n.sampled = Clock::now();
            emit(s.module, RuntimeEvent::Unavailable);
            return {};
        }
        { Lock lock(mutex); n.visible = true; }
        n.state = "ready";
        emit(s.module, RuntimeEvent::Started);
        sample(n);
        if (s.required && (n.reason == "sample_error" || n.reason == "timeout"))
            return {n.reason, s.module, "检查首批采样与驱动实现"};
        return {};
    }

    void sample(Node& n) {
        const auto& s = n.spec;
        const auto began = Clock::now();
        detail::SampleBatch batch;
        {
            Lock lock(mutex);
            if (stop_flag) return;
            if (!n.inputs_ready(began)) batch.issue = "dependency_failed";
        }
        // 模块代码在锁外运行，慢采集不能阻塞其他读者提取已发布快照。
        if (batch.issue.empty()) batch = detail::collect_batch(s);
        auto& next = batch.values;
        auto& issue = batch.issue;
        bool bad = batch.bad;
        const auto ended = Clock::now();
        const bool late = ended - began > Millis(s.interval_ms);
        RuntimeEvent event = RuntimeEvent::Sampling;
        bool first_ready = false;
        {
            Lock lock(mutex);
            if (stop_flag) return; // 停止后丢弃迟到批次，不能覆盖最后有效快照
            // 驱动运行时上游可能失效。再次核对依赖，按同一临界区原子发布整批数据。
            if (!n.inputs_ready(ended)) issue = "dependency_failed";
            if (late) issue = "timeout";
            if (!issue.empty()) {
                next.clear();
                for (const auto& m : s.metrics)
                    next.push_back({m.id, {}, late ? "timeout" : "unavailable", issue, {}});
                bad = true;
            }
            const auto old = n.state;
            const auto prior_reason = n.reason;
            n.state = bad ? "degraded" : "ready";
            n.reason = issue.empty() && bad ? "invalid_sample" : issue;
            if (old != n.state || prior_reason != n.reason) ++n.transitions;
            if (old != n.state) {
                event = bad ? RuntimeEvent::Failed : RuntimeEvent::Recovered;
            }
            n.sampled = began;
            n.next_allowed = late ? ended + Millis(s.interval_ms) : Time{};
            n.values = std::move(next);
            ++n.revision;
            // waiting/reset 也会增加 revision。首批有效值若恰好伴随故障恢复，两项都要通知。
            if (!n.data_ready && !batch.warming && !bad) {
                n.data_ready = true;
                first_ready = true;
            }
            // 通知是提示，不是数据源。队列满时置 resync，消费者重读状态即可。
            if (hints.items.size() < 64) hints.items.push_back({s.module, std::to_string(n.revision)});
            else {
                hints.resync = true;
                ++hints.dropped;
            }
        }
        if (event != RuntimeEvent::Sampling) emit(s.module, event);
        if (first_ready) emit(s.module, RuntimeEvent::DataReady);
    }

    void post(Node& n) {
        {
            Lock lock(mutex);
            if (stop_flag || n.busy || Clock::now() < n.next_allowed) return;
            work.push_back(&n);
            n.busy = true;
        }
        wake.notify_one();
    }

    void consume() {
        for (;;) {
            Node* target;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [&] { return stop_flag || !work.empty(); });
                if (stop_flag) return;
                target = work.front();
                work.erase(work.begin());
            }
            try { sample(*target); }
            catch (...) { emit(target->spec.module, RuntimeEvent::Failed); }
            Lock lock(mutex);
            target->busy = false;
        }
    }

    RuntimeError run() {
        if (auto e = sort()) return e;
        for (auto* n : order)
            if (auto e = prepare(*n)) return e;
        work.reserve(order.size());
        const auto count = std::count_if(order.begin(), order.end(),
                                         [](const Node* n) { return n->active; });
        if (!count) return {"empty_runtime", {}, "至少启用一个可用的模块"};
        scheduler = detail::make_scheduler();
        scheduler->run();
        for (int i = 0; i < 2 && i < count; ++i) workers.emplace_back([this] { consume(); });
        for (auto* n : order) {
            if (n->active && !scheduler->every(n->spec.interval_ms, [this, n] { post(*n); }))
                return {"timer_failed", n->spec.module, "检查调度与资源上限"};
        }
        Lock lock(mutex);
        online = true;
        return {};
    }

    // 先关入口，再停计时器、等待工作线程，最后按拓扑逆序停模块并释放资源。
    // 回调若不遵守自身超时，将阻塞 join；不能强制释放仍在使用的设备。
    void shutdown() {
        {
            Lock lock(mutex);
            if (stop_flag) return;
            stop_flag = true;
            sealed = true;
            online = false;
            work.clear();
        }
        wake.notify_all();
        if (scheduler) scheduler->shutdown();
        for (auto& t : workers) if (t.joinable()) t.join();
        for (auto it = order.rbegin(); it != order.rend(); ++it) {
            auto& node = **it;
            if (node.active) {
                finish(node.spec.stop);
                emit(node.spec.module, RuntimeEvent::Stopped);
                node.active = false;
            }
            if (node.prepared) {
                finish(node.spec.release);
                node.prepared = false;
            }
        }
    }
};

Runtime::Runtime(RuntimeLimits limits) : impl_(std::make_unique<Impl>(limits)) {}
Runtime::~Runtime() { stop(); }

RuntimeError Runtime::add(ModuleSpec spec) {
    try { return impl_->add(std::move(spec)); }
    catch (...) { return {"resource_error", {}, "检查可用内存"}; }
}
RuntimeError Runtime::start() {
    {
        Lock lock(impl_->mutex);
        if (impl_->sealed) return {"sealed", {}, "运行实例只能启动一次"};
        impl_->sealed = true;
    }
    RuntimeError e;
    try { e = impl_->run(); }
    catch (...) { e = {"resource_error", {}, "检查采样、线程和内存资源"}; }
    if (e) stop();
    return e;
}

void Runtime::stop() { impl_->shutdown(); }

std::vector<Capability> Runtime::capabilities(const RuntimeScope& scope) const {
    std::vector<Capability> result;
    Lock lock(impl_->mutex);
    if (!impl_->online || !detail::valid_scope(scope)) return result;
    const auto now = Clock::now();
    for (auto* n : impl_->order) {
        const auto& s = n->spec;
        if (!n->visible || !detail::permitted(scope, s.module)) continue;
        n->refresh(now);
        Capability c{s.module + ".status", s.module, s.label, s.description, n->state,
                     n->reason, s.metrics, {}, s.major, s.minor};
        if (n->stale || n->lost_dependency) {
            c.state = "degraded";
            c.reason = n->lost_dependency ? "dependency_failed" : "stale";
        }
        for (const auto& dep : s.requires_modules) {
            auto it = impl_->nodes.find(dep);
            if (it != impl_->nodes.end() && it->second->visible && detail::permitted(scope, dep))
                c.dependencies.push_back(dep);
        }
        result.push_back(std::move(c));
    }
    return result;
}

std::vector<StatusReading> Runtime::status(const RuntimeScope& scope) const {
    std::vector<StatusReading> out;
    Lock lock(impl_->mutex);
    if (!impl_->online || !detail::valid_scope(scope)) return out;
    const auto now = Clock::now();
    for (auto* n : impl_->order) {
        const auto& s = n->spec;
        if (!n->visible || !detail::permitted(scope, s.module)) continue;
        const bool inputs = n->inputs_ready(now);
        for (std::size_t i = 0; i < s.metrics.size(); ++i) {
            const auto& m = s.metrics[i];
            StatusReading reading;
            auto& r = static_cast<Reading&>(reading);
            if (!n->active || i >= n->values.size()) r = {m.id, {}, "unavailable", n->reason, {}};
            else if (!inputs) r = {m.id, {}, "unavailable", "dependency_failed", {}};
            else r = n->values[i];
            reading.age_ms = elapsed_ms(n->sampled, now);
            reading.sample_revision = std::to_string(n->revision);
            reading.unit = m.unit;
            reading.type = m.type;
            if (n->active && inputs && reading.age_ms >= unsigned(m.stale_ms)) {
                r.value = std::monostate{};
                r.quality = "stale";
                r.reason = "stale";
            }
            out.push_back(std::move(reading));
        }
    }
    return out;
}

std::string Runtime::capability_version() const {
    return capability_version({"local","diagnostic","current",{"*"}});
}

std::string Runtime::capability_version(const RuntimeScope& scope) const {
    Lock lock(impl_->mutex);
    if (!impl_->online || !detail::valid_scope(scope)) return {};
    // 忽略无权限模块的状态变化。传输层还需将版本绑定到启动、身份及当前授权范围。
    std::uint64_t version = 1;
    const auto now = Clock::now();
    for (auto* n : impl_->order) {
        if (!n->visible || !detail::permitted(scope, n->spec.module)) continue;
        n->refresh(now);
        version += n->transitions;
    }
    return std::to_string(version);
}

std::uint64_t Runtime::uptime_ms() const { return elapsed_ms(impl_->origin, Clock::now()); }

LogPage Runtime::logs(const RuntimeScope& s, const LogQuery& q) const {
    {
        Lock lock(impl_->mutex);
        if (!impl_->online) return {{}, {}, false, "unavailable"};
        if (!q.module.empty()) {
            auto it = impl_->nodes.find(q.module);
            if (!detail::permitted(s, q.module) || it == impl_->nodes.end() || !it->second->visible)
                return {{}, {}, false, "invalid_filter"};
        }
    }
    try { return impl_->events->page(s, q); }
    catch (...) { return {{}, {}, false, "unavailable"}; }
}

bool Runtime::log(const std::string& module, RuntimeEvent event) {
    {
        Lock lock(impl_->mutex);
        const auto found = impl_->nodes.find(module);
        if (impl_->stop_flag || found == impl_->nodes.end() || !found->second->visible) return false;
    }
    return impl_->emit(module, event);
}

RuntimeHints Runtime::drain_hints() {
    Lock lock(impl_->mutex);
    RuntimeHints snapshot;
    std::swap(snapshot, impl_->hints);
    return snapshot;
}
} // namespace embfw
