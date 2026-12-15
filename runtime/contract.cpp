// 功能：校验注册时的模块、依赖、指标和展示定义，以及读取时的可见范围。
// 职责：拒绝不完整或越界的声明，在模块启动前把默认采样周期写入各指标。
#include "runtime/ports.hpp"
#include <cmath>

namespace embfw { namespace detail {
namespace {

// 校验点分标识；这里限制的是每一段，不是整个字符串长度。
bool qualified(const std::string& s, unsigned segments) {
    std::size_t size = 0;
    for (char c : s) {
        if (c == '.') {
            if (!size || segments < 2) return false;
            --segments;
            size = 0;
        } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') {
            if (++size > 32) return false;
        } else {
            return false;
        }
    }
    return segments == 1 && size;
}

// UTF-8 文本按字节限定预算，同时排除非法序列、代理码点和控制字符。
// 声明上限同时限制了接口分页中单个模块的体积。
bool plain_text(const std::string& s, std::size_t max) {
    if (s.size() > max) return false;
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i++]);
        if (c < 0x80) {
            if (c < 0x20 || c == 0x7f || c == '<' || c == '>') return false;
            continue;
        }
        if (c < 0xc2 || c > 0xf4) return false;
        const unsigned count = (c <= 0xdf ? 1 : c <= 0xef ? 2 : 3);
        unsigned cp = c & (0x3fU >> count);
        for (unsigned a = 0; a < count; ++a) {
            if (i >= s.size()) return false;
            auto b = static_cast<unsigned char>(s[i++]);
            if ((b & 0xc0U) != 0x80) return false;
            cp = (cp << 6U) | (b & 0x3fU);
        }
        if ((count == 1 && cp < 0xa0) || (count == 2 && cp < 0x800) ||
            (count == 3 && cp < 0x10000) || cp > 0x10ffff ||
            (cp >= 0xd800 && cp <= 0xdfff)) return false;
    }
    return true;
}
} // namespace

bool valid_scope(const RuntimeScope& s) {
    if (s.principal.empty() || s.session.empty() || s.auth_version.empty() ||
        s.principal.size() > 128 || s.session.size() > 128 || s.auth_version.size() > 128 ||
        s.allowed.size() > 32) return false;
    for (const auto& m : s.allowed) if (m != "*" && !qualified(m, 2)) return false;
    return true;
}

bool permitted(const RuntimeScope& s, const std::string& module) {
    return s.allowed.count("*") || s.allowed.count(module);
}

RuntimeError check_module(ModuleSpec& spec) {
    const auto& id = spec.module;
    if (!qualified(id, 2) || id.find("project.") == 0 || spec.label.empty() ||
        !plain_text(spec.label, 96) || !plain_text(spec.description, 256)) {
        return {"invalid_module", id, "检查模块.实例标识、标题和说明"};
    }
    if (spec.major != 1 || spec.minor < 0)
        return {"incompatible_contract", id, "核对模块契约主版本"};
    if (!spec.sample || spec.metrics.empty() || spec.metrics.size() > 16 ||
        spec.interval_ms < 10 || spec.interval_ms > 3600000 || !spec.budget_bytes ||
        spec.config_keys.size() > 32 || spec.requires_modules.size() > 32 ||
        spec.optional_modules.size() > 32)
        return {"invalid_contract", id, "检查采样函数、指标数量、周期和预算"};

    std::set<std::string> deps;
    for (auto list : {&spec.requires_modules, &spec.optional_modules})
        for (const auto& dep : *list)
            if (!qualified(dep, 2) || !deps.insert(dep).second)
                return {"invalid_dependency", id, "检查依赖标识及其唯一性"};

    // 绑定必须使用本实例的完整键，避免名称相同的其他实例被误用。
    auto owns = [&](const std::string& key) {
        return qualified(key, 3) && key.find(id + ".") == 0;
    };
    for (const auto& key : spec.config_keys) {
        if (!owns(key)) return {"invalid_binding", key, "引用本实例已注册的数值配置"};
    }
    std::set<std::string> fields;
    for (auto& m : spec.metrics) {
        if (!owns(m.id) || m.label.empty() || !plain_text(m.label, 96) ||
            !plain_text(m.unit, 32) || !fields.insert(m.id).second)
            return {"invalid_metric", m.id, "核对完整指标标识、所属实例、唯一性及文本"};
        m.interval_ms = spec.interval_ms;
        if (m.stale_ms < m.interval_ms || m.precision < 0 || m.precision > 10 ||
            !std::isfinite(m.minimum) || !std::isfinite(m.maximum) || m.minimum > m.maximum ||
            (m.type != "number" && m.type != "boolean" && m.type != "uint64") ||
            (m.type != "number" && m.precision != 0))
            return {"invalid_metric_type", m.id, "检查类型、精度、量程和过期阈值"};
        if ((m.widget != "number" && m.widget != "status" &&
             m.widget != "progress" && m.widget != "trend") ||
            (m.type == "boolean" && (m.widget != "status" || m.trend ||
                                     !m.threshold_key.empty())) ||
            (m.widget == "progress") != !m.goal_key.empty() ||
            (!m.threshold_key.empty() && !spec.config_keys.count(m.threshold_key)) ||
            (!m.goal_key.empty() && !spec.config_keys.count(m.goal_key)))
            return {"invalid_widget", m.id, "检查控件类型和已授权的配置引用"};
    }
    return {};
}

}} // namespace embfw::detail
