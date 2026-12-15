// 功能：把运行快照和新增日志投影为本机命令行的一帧 JSON。
// 职责：只读已发布的数据，不直接访问驱动。这里是本机受信视图，不能复用为网页响应。
#include "app/flow.hpp"
#include <utility>

namespace embfw::app {
using Json = nlohmann::json;

Json ConsoleReport::next(const std::string& id, const Arguments& a, Runtime& runtime,
                         const ConfigStore& store) {
    const RuntimeScope scope{"owner", "local", "1", {"*"}};
    const auto config = store.snapshot();
    Json metrics = Json::object();
    for (const auto& sample : runtime.status(scope)) {
        // 无有效样本时保留 null；64 位计数以十进制字符串返回，避免浮点精度损失。
        Json value = nullptr;
        if (const auto n = std::get_if<double>(&sample.value)) value = *n;
        if (const auto n = std::get_if<std::uint64_t>(&sample.value)) value = std::to_string(*n);
        if (const auto b = std::get_if<bool>(&sample.value)) value = *b;
        metrics[sample.id] = {{"value", value}, {"unit", sample.unit}, {"type", sample.type},
                              {"quality", sample.quality}, {"reason", sample.reason},
                              {"age_ms", sample.age_ms}, {"sample_revision", sample.sample_revision},
                              {"config_revision", sample.config_revision}};
    }
    Json entries = Json::array();
    // 每帧最多读取 16 条；游标失效或发生覆盖时，对调用方公开 log_gap。
    const auto page = runtime.logs(scope, {log_cursor_, "", "", 16});
    log_cursor_ = page.next_cursor;
    for (const auto& e : page.items)
        entries.push_back({{"seq", e.seq}, {"level", e.level}, {"module", e.module},
                           {"message", e.message}, {"uptime_ms", e.uptime_ms}});
    const auto hints = runtime.drain_hints();
    return {{"product_id", id}, {"device_id", a.device}, {"simulation", false}, {"development", true},
            {"web", a.port != 0}, {"display_name", config->display_name},
            {"uptime_ms", runtime.uptime_ms()}, {"revision", config->revision},
            {"values", config->values}, {"overrides", config->overrides},
            {"metrics", std::move(metrics)}, {"logs", std::move(entries)},
            {"log_gap", page.gap || !page.error.empty()}, {"hints_dropped", hints.dropped},
            {"writable", store.writable()}, {"storage_reason", store.reason()}};
}

} // namespace embfw::app
