// 功能：解释受信字段定义，校验类型、范围、分组和预算，生成出厂默认值与定义摘要。
// 边界：产品声明 ConfigSpec 即可；此层不持有连接、线程或具体产品对象。
#pragma once
#include "sdk/config.hpp"
#include <Crypto/Hash.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <cstdint>
#include <utility>
#include <stdexcept>

namespace embfw::cfg {
using Json = nlohmann::json;
using Text = std::string;
constexpr auto name_key = "project.display_name";

struct Error : std::runtime_error {
    int status;
    Text code, field, message;
    Error(int s, const Text& c, const Text& m, const Text& f)
        : std::runtime_error(c + (f.empty() ? "" : ": " + f)), status(s), code(c), field(f), message(m) {}
    ConfigResult result() const {
        return {status, {{"code", code}, {"field", field}, {"message", message}}};
    }
};

inline void check(bool ok, int status, const Text& code, const Text& msg, const Text& field = {}) {
    if (!ok) throw Error(status, code, msg, field);
}
inline void require(bool ok, const Text& code) {
    check(ok, 503, code, "持久配置不可用，请停服核对配对清单、介质和身份。");
}
inline void valid(bool ok, const Text& key, const Text& code = "INVALID_VALUE") {
    check(ok, 422, code, "请核对参数名称、类型、取值范围及步长。", key);
}
inline void grant(bool ok) { check(ok,403,"FORBIDDEN","当前身份没有此项操作权限。"); }
inline void conflict(bool ok) { check(ok,409,"STALE_BASE","版本已变化，请重新读取配置。"); }
inline Text sha(const Text& value) { return LSX_LIB::Crypto::sha256Hex(value); }

inline bool token(const Text& s, std::size_t max = 96) {
    return !s.empty() && s.size() <= max && s.find_first_not_of(
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._:-") == Text::npos;
}
inline bool actor_id(const Text& s) {
    return !s.empty() && s.size() <= 128 && s.find_first_not_of(
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._:@+-") == Text::npos;
}
inline bool key_ok(const Text& k) {
    if (k.empty() || k.size() > 128 || k.front() == '.' || k.back() == '.' ||
        k.find("..") != Text::npos ||
        k.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.") != Text::npos) return false;
    return std::count(k.begin(),k.end(),'.') == (k.rfind("project.",0)==0 ? 1 : 2);
}
inline bool hex(const Text& s, std::size_t n) {
    return s.size() == n && s.find_first_not_of("0123456789abcdef") == Text::npos;
}
inline bool decimal(const Text& s) {
    return !s.empty() && s.size()<=19 && s.front()!='0' &&
           s.find_first_not_of("0123456789")==Text::npos &&
           (s.size()<19 || s <= "9223372036854775807");
}
inline bool human_text(const Text& s, std::size_t max) {
    if (s.empty() || s.size() > max) return false;
    // 严格序列化先排除无效 UTF-8，再按码点拒绝控制字符、不可见字符和全空白文本。
    try { (void)Json(s).dump(); } catch (const Json::exception&) { return false; }
    bool visible = false;
    for (std::size_t i=0; i<s.size();) {
        unsigned c = static_cast<unsigned char>(s[i++]);
        unsigned n = c < 128 ? 0 : (c < 224 ? 1 : (c < 240 ? 2 : 3));
        if (n) c &= (1u << (6u-n))-1;
        while (n--) c = (c<<6) | (static_cast<unsigned char>(s.at(i++)) & 63u);
        if (c<32 || (c>=127 && c<=159) || (c>=0x200b && c<=0x200f) ||
            (c>=0x2028 && c<=0x202e) || (c>=0x2060 && c<=0x206f) || c==0xfeff) return false;
        if (c != 32 && c != 160 && c != 0x1680 && !(c>=0x2000 && c<=0x200a) &&
            c!=0x202f && c!=0x205f && c!=0x3000) visible = true;
    }
    return visible;
}

inline Json normalized(const Field& f, const Json& x) {
    if (f.type == "string") {
        valid(x.is_string() && human_text(x.get_ref<const Text&>(),f.max_bytes),f.key);
        return x;
    }
    if (f.type == "boolean") { valid(x.is_boolean(),f.key); return x; }
    valid((f.type == "integer" && x.is_number_integer()) || (f.type == "number" && x.is_number()),f.key);
    // 只接受整数和半步，先乘二再用整数刻度校验；禁止截断或用误差掩盖越界。
    const auto v = x.get<double>();
    valid(std::isfinite(v) && v >= f.min && v <= f.max && std::floor(v*2) == v*2,f.key);
    const auto ticks = static_cast<std::int64_t>(v*2);
    valid((ticks-static_cast<std::int64_t>(f.min*2)) % static_cast<std::int64_t>(f.step*2) == 0,f.key);
    if (f.type == "integer") return ticks / 2;
    return ticks / 2.0;
}

inline Json describe(const Field& f) {
    return {{"key",f.key},{"type",f.type},{"unit",f.unit},{"label",f.label},
            {"default",f.default_value},{"description",f.description},{"hot",f.hot},
            {"group",f.group},{"max_bytes",f.max_bytes},{"enabled",f.enabled},
            {"min",f.min},{"max",f.max},{"step",f.step},
            {"maintainer_read",f.maintainer_read},{"maintainer_preview",f.maintainer_preview}};
}

struct Rules {
    ConfigSpec spec;
    std::map<Text,Field> fields;
    Json definitions = Json::object();
    Json defaults = Json::object();
    Text digest;

    // 字段描述、定义版本和跨字段约束编号共同参与摘要，修改规则时必须同步版本。
    Text checksum(const Json& defs) const {
        return sha(Json::array({1,spec.product_id,spec.version,spec.constraint_id,defs}).dump());
    }
    void cross_check(const Json& values) const {
        if (spec.constraint) {
            Text field = spec.constraint(values);
            valid(field.empty(),fields.count(field)?field:"","CONSTRAINT_FAILED");
        }
    }
    explicit Rules(ConfigSpec s) : spec(std::move(s)) {
        require(token(spec.product_id) && spec.version > 0 && spec.fields.size() < 256 &&
                (!spec.constraint || token(spec.constraint_id)), "INVALID_SPEC");
        // 项目显示名由框架统一注册，产品清单不能再重复声明此键。
        Field title;
        title.key = name_key; title.type = "string"; title.label = "项目名称";
        title.description = "只修改显示名称，不影响设备标识。";
        title.default_value = spec.default_name; title.hot = true;
        spec.fields.push_back(title);

        std::map<Text,std::pair<std::size_t,std::size_t>> budgets;
        std::map<Text,std::pair<bool,bool>> group_grants;
        for (auto f : spec.fields) {
            valid(key_ok(f.key) && !fields.count(f.key),f.key,"INVALID_OR_DUPLICATE_KEY");
            valid(human_text(f.label,192) && (f.unit.empty() || human_text(f.unit,64)) &&
                  (f.description.empty() || human_text(f.description,512)),f.key,"INVALID_LABEL");
            valid(f.max_bytes > 0 && f.max_bytes <= 2048 && (f.group.empty() || token(f.group)),f.key);
            valid(f.type=="number" || f.type=="integer" || f.type=="boolean" || f.type=="string",f.key);
            const auto scale = (f.type=="number") ? 2 : 1;
            for (const double d : {f.min,f.max,f.step})
                valid(std::isfinite(d) && std::abs(d) <= 2147483647 &&
                      std::floor(d*scale) == d*scale,f.key,"INVALID_RANGE");
            valid(f.min<=f.max && f.step>0, f.key,"INVALID_RANGE");
            f.default_value = normalized(f,f.default_value);
            valid(f.group.empty() || (f.hot && f.enabled),f.key,"UNAVAILABLE_GROUP_FIELD");

            if (!f.group.empty()) {
                const auto role=std::make_pair(f.maintainer_read,f.maintainer_preview);
                auto item=group_grants.emplace(f.group,role);
                valid(item.second || item.first->second==role,f.key,"GROUP_SCOPE_MISMATCH");
            }
            auto& b = budgets[f.group.empty() ? "/"+f.key : f.group];
            // 按最坏转义长度计算整组请求和前后差异，另留响应外壳预算。
            // 避免生成一个“允许填写、却永远无法整组提交”的表单。
            b.first++; b.second += 64+f.key.size()+(f.type=="string" ? 6*f.max_bytes : 32);
            valid(b.first<=32 && b.second+1024<=16384 && 2*b.second+4096<=65536,
                  f.key,"GROUP_TOO_LARGE");
            definitions[f.key] = describe(f);
            defaults[f.key] = f.default_value;
            fields.emplace(f.key,f);
        }
        cross_check(defaults);
        digest = checksum(definitions);
    }
};

// 身份由可信入口提供；这里每次重新判权，不能只看入队时的角色字符串。
inline void authorize(const ConfigActor& actor, bool admin) {
    grant(actor_id(actor.operator_id) && (actor.role=="admin" || (!admin && actor.role=="maintainer"))
          && actor.authorized && actor.authorized());
}

} // namespace embfw::cfg
