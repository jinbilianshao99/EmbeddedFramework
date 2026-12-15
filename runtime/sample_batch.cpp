// 功能：在驱动和状态快照之间核验一整个采样批次，统一字段顺序、值、质量和原因。
// 职责：不持有运行时锁，不修改调度状态；依赖是否仍可用和超时判断由发布方复核。
#include "runtime/ports.hpp"
#include <algorithm>
#include <cmath>

namespace embfw::detail {
std::string safe_reason(const std::string& reason) {
    // 只透出约定的原因码，驱动原始报错可能带设备路径或现场敏感值。
    static const std::set<std::string> labels{
        "", "unsupported", "missing", "timeout", "denied", "not_available",
        "invalid", "invalid_value", "counter_reset", "first_sample",
        "no_delta", "driver_error", "unavailable", "dependency_failed",
        "sample_error", "stale", "invalid_sample", "out_of_range", "overflow",
        "read_error", "no_data", "no_sample", "not_installed", "counter_wrap", "waiting"
    };
    return labels.count(reason) ? reason : "driver_error";
}

namespace {
bool valid_value(const MetricDef& def, const MetricValue& value) {
    if (def.type == "boolean") return std::holds_alternative<bool>(value);
    if (def.type == "number") {
        auto n = std::get_if<double>(&value);
        return n && std::isfinite(*n) && *n >= def.minimum && *n <= def.maximum;
    }
    auto n = std::get_if<std::uint64_t>(&value);
    return n && static_cast<long double>(*n) >= def.minimum &&
                static_cast<long double>(*n) <= def.maximum;
}

void sanitize(const MetricDef& m, Reading& r) {
    auto& q = r.quality;
    if (q == "ok") {
        if (valid_value(m, r.value)) r.reason.clear();
        else {
            q = "invalid";
            r.reason = "out_of_range";
        }
    } else {
        if (q != "waiting" && q != "reset" && q != "timeout" && q != "denied" &&
            q != "unavailable" && q != "invalid" && q != "stale") q = "invalid";
        r.reason = r.reason.empty() ? q : safe_reason(r.reason);
    }
    if (q != "ok") r.value = std::monostate{};
    if (r.config_revision.size() > 20 ||
        r.config_revision.find_first_not_of("0123456789") != std::string::npos)
        r.config_revision.clear();
}

} // namespace

SampleBatch collect_batch(const ModuleSpec& spec) {
    SampleBatch result;
    std::vector<Reading> raw;
    try { raw = spec.sample(); }
    catch (...) {
        result.issue = "sample_error";
        return result;
    }
    if (raw.size() != spec.metrics.size()) {
        result.issue = "invalid_sample";
        return result;
    }
    result.values.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        // 正常适配器按声明顺序上报，直接比较当前位置；乱序时按完整 ID 回退查找。
        // 注册时已要求指标 ID 唯一，返回条数也相同，因此重复项必然导致另一项缺失。
        const auto& metric = spec.metrics[i];
        const auto* item = &raw[i];
        if (item->id != metric.id) {
            const auto found = std::find_if(raw.begin(), raw.end(),
                [&](const Reading& r) { return r.id == metric.id; });
            item = found == raw.end() ? nullptr : &*found;
        }
        if (!item || item->quality.size() > 24 || item->reason.size() > 64 ||
            item->config_revision.size() > 20) {
            result.values.clear();
            result.issue = "invalid_sample";
            return result;
        }
        // 按实际文本长度复制，避免把适配器预留的大缓冲区一同保留到常驻快照。
        result.values.push_back(*item);
        auto& reading = result.values.back();
        sanitize(metric, reading);
        if (reading.quality == "waiting" || reading.quality == "reset") result.warming = true;
        else if (reading.quality != "ok") result.bad = true;
    }
    return result;
}

} // namespace embfw::detail
