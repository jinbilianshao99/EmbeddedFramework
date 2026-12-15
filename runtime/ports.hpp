// 功能：声明调度、日志、模块准入和采样校验等内部端口。
// 职责：隔离具体计时器和环形缓冲区实现；业务模块只需包含 sdk/runtime.hpp。
#pragma once
#include "sdk/runtime.hpp"

namespace embfw { namespace detail {

// 调度器只投递采样任务，不执行驱动代码。生命周期所有者在停机时调用 shutdown，
// 返回后不得再有定时回调进入运行时。
class Scheduler {
public:
    virtual ~Scheduler() = default;
    virtual void run() = 0;
    virtual bool every(int interval_ms, std::function<void()> tick) = 0;
    virtual void shutdown() = 0;
};
std::unique_ptr<Scheduler> make_scheduler();

// 日志端口只接受预定义事件。读取方的作用域、过滤条件与游标在实现层绑定。
class EventLog {
public:
    virtual ~EventLog() = default;
    virtual bool append(const std::string&, RuntimeEvent, std::uint64_t uptime_ms) = 0;
    virtual LogPage page(const RuntimeScope&, const LogQuery&) = 0;
};
std::unique_ptr<EventLog> make_event_log(RuntimeLimits limits);
bool permitted(const RuntimeScope&, const std::string&);
bool valid_scope(const RuntimeScope&);
RuntimeError check_module(ModuleSpec& spec);
std::string safe_reason(const std::string& reason);

// 标准化后的完整批次与注册顺序一致。issue 非空时必须整批丢弃，不发布半份数据。
struct SampleBatch {
    std::vector<Reading> values;
    std::string issue;
    bool bad = false;
    bool warming = false;
};
SampleBatch collect_batch(const ModuleSpec& spec);

}} // namespace embfw::detail
