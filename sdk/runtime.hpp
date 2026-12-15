// 功能：提供模块描述、指标、生命周期和查询端口，供产品与服务层共同使用。
// 职责：这是公开的运行时边界；调度、存储、网络实现不进入模块契约。
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace embfw {

// 调用方在可信边界逐次鉴权后生成作用域，不能采用客户端自报的权限集合。
struct RuntimeScope {
    std::string principal, session, auth_version;
    std::set<std::string> allowed;  // {"*"} 或明确授权的 模块.实例
};

struct RuntimeError {
    std::string code, subject, hint;
    explicit operator bool() const { return !code.empty(); } // 非空错误码表示失败
};

// 类型和量程确定如何解释读数，展示控件不改变数据本身。单位和精度由产品声明。
struct MetricDef {
    std::string id, label, type, unit;
    std::string widget = "number"; // 允许 number、status、progress、trend
    int precision = 0;
    std::string threshold_key, goal_key;
    bool trend = false;
    int interval_ms = 2000, stale_ms = 6000;
    double minimum = -1e300, maximum = 1e300;
};

using MetricValue = std::variant<std::monostate, double, std::uint64_t, bool>;
// MetricDef、Reading 的 id 都使用“模块.实例.字段”。number 对应 double，boolean 对应 bool，
// uint64 对应 std::uint64_t（输出为十进制文本）。只有质量为 ok 时才带有效值。
struct Reading {
    std::string id;
    MetricValue value;
    std::string quality = "ok", reason, config_revision;
};

struct ModuleSpec {
    std::string module, label, description;  // module 已含实例名，例如 link.main
    std::vector<MetricDef> metrics;
    // 一次返回本实例的全部指标，推荐与 metrics 顺序一致；不要从此回调反向调用 stop。
    std::function<std::vector<Reading>()> sample;
    int interval_ms = 2000;
    int major = 1, minor = 0;
    bool required = true, enabled = true, board_allowed = true;
    std::size_t budget_bytes = 4096;
    std::vector<std::string> requires_modules, optional_modules;
    // probe/prepare/start 返回空字符串代表成功；HTTP 线程不直接调用模块回调。
    std::function<std::string()> probe, prepare, start;
    std::function<void()> stop, release;
    std::set<std::string> config_keys; // 供控件引用的本实例数值配置键
};

struct Capability {
    std::string id, module, label, description, state, reason;
    std::vector<MetricDef> metrics;
    std::vector<std::string> dependencies;
    int major = 1, minor = 0;
};

struct StatusReading : Reading {
    std::string unit, type, sample_revision;
    std::uint64_t age_ms = 0;
};

struct LogQuery {
    std::string cursor, level, module;   // 精确过滤，空串表示不限定
    std::size_t limit = 50;
};

struct LogEntry {
    std::string seq, level, module, message;
    std::uint64_t uptime_ms = 0;
    bool truncated = false;
};

struct LogPage {
    std::vector<LogEntry> items;
    std::string next_cursor;
    bool gap = false; // 授权范围内存在缺口，丢失条数未知
    std::string error; // cursor_reset, invalid_filter, unavailable
};

// 使用预定义事件模板记录日志，不把报文、口令等自由文本传入日志。
enum class RuntimeEvent {
    Started, Stopped, Unavailable, Sampling, Failed, Recovered,
    DataReady, CounterReset, ConfigChanged, StorageReadOnly
};

struct RuntimeLimits {
    std::size_t modules = 32, metrics = 128, budget_bytes = 1024 * 1024;
    std::size_t log_entries = 512, log_bytes = 256 * 1024, cursors = 256;
};

struct RuntimeHint { std::string module, revision; };
struct RuntimeHints {
    std::vector<RuntimeHint> items;
    bool resync = false;
    std::uint64_t dropped = 0;
};

// 生命周期由单一线程管理：注册 → 启动 → 多线程查询 → 停止。stop 是完成屏障，
// 它要等所有采样回调结束，因此不能由回调自身调用，也不能替代驱动的超时机制。
class Runtime {
public:
    explicit Runtime(RuntimeLimits limits = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    RuntimeError add(ModuleSpec spec);
    RuntimeError start();  // 首轮同步采样，同一实例只能启动一次
    void stop();

    std::vector<Capability> capabilities(const RuntimeScope&) const;
    std::vector<StatusReading> status(const RuntimeScope&) const;
    std::string capability_version() const; // 包含所有作用域，仅用于本机诊断
    std::string capability_version(const RuntimeScope&) const;
    std::uint64_t uptime_ms() const;
    LogPage logs(const RuntimeScope&, const LogQuery& = {}) const;
    bool log(const std::string& module, RuntimeEvent event);
    RuntimeHints drain_hints(); // 只供受信进程内消费者读取；丢失通知后应重读快照
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Linux 默认探针：处理器、内存、数据卷、接口数量和应用运行时间。
// 路径在受信组合阶段确定，不由 HTTP 客户端提供。
ModuleSpec linux_status(std::string volume, std::string proc_root = "/proc",
                        int interval_ms = 2000);
} // namespace embfw
