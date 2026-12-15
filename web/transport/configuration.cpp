// 职责：把配置列表、预览、提交和回执映射到 ConfigStore，转换前端字段名。
// 这里只验证 HTTP 载荷的形状；范围、原子性、去重及最终判权归配置服务。
#include "api_contract.hpp"
#include <cmath>
#include <set>
#include <vector>

namespace embfw::web {
using namespace contract;
namespace {
// 先流式检查层数、大小和重名项，再生成 JSON 对象；解析后才查重会丢失原始信息。
class Guard final : public nlohmann::json_sax<Json> {
    std::vector<std::set<std::string>> scopes_;
    std::set<std::string> keys_;
    bool key_ = false;
    int count_ = 0;
    bool next() { key_ = false; return ++count_ <= 400; }
public:
    std::string reason = "invalid_json";
    bool null() override { return next(); }
    bool boolean(bool) override { return next(); }
    bool number_integer(number_integer_t) override { return next(); }
    bool number_unsigned(number_unsigned_t) override { return next(); }
    bool number_float(number_float_t n, const string_t& raw) override {
        // 本版只支持整数和半步数；在浮点舍入前检查原文中的小数尾数。
        auto dot=raw.find('.');
        bool valid=std::isfinite(n) && raw.size()<=24 && dot!=std::string::npos
            && dot+1<raw.size() && (raw[dot+1]=='0' || raw[dot+1]=='5')
            && raw.find_first_not_of("0",dot+2)==std::string::npos;
        if (!valid) reason="invalid_numeric_precision";
        return valid && next();
    }
    bool string(string_t& s) override {
        if (key_ && !keys_.insert(s).second) { reason = "duplicate_key"; return false; }
        return s.size() <= 2048 && next();
    }
    bool binary(binary_t&) override { return false; }
    bool start_object(std::size_t) override {
        if (!next() || scopes_.size() >= 8) return false;
        scopes_.emplace_back(); return true;
    }
    bool key(string_t& s) override {
        if (s.size() > 96 || !next()) return false;
        if (!scopes_.back().insert(s).second) { reason = "duplicate_member"; return false; }
        key_ = (s == "key"); return true;
    }
    bool end_object() override { scopes_.pop_back(); return true; }
    bool start_array(std::size_t n) override { return start_object(n); }
    bool end_array() override { return end_object(); }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override {
        return false;
    }
};
Json parse_changes(const std::string& data) {
    Guard guard;
    if (data.find('\0') != std::string::npos || !Json::sax_parse(data, &guard))
        throw Refusal(422, guard.reason);
    auto j = Json::parse(data);
    if (!j.is_object() || j.size() != 3 || !j.contains("base") || !j["base"].is_object()
        || !j.contains("request_id") || !j["request_id"].is_string()
        || !opaque_id(j["request_id"].get<std::string>()) || !j.contains("changes")
        || !j["changes"].is_array() || j["changes"].empty() || j["changes"].size() > 32)
        throw Refusal(422,"invalid_batch");
    return j;
}
} // namespace

Response Api::configure(const Request& r, const Identity& who) {
    std::string csrf = get(r.headers,"x-csrf-token");
    ConfigActor actor{who.actor,who.role,[this,who,csrf] {
        return access_.still_authorized(who,csrf);
    }};
    auto require_ok=[](ConfigResult result) {
        if (result.status!=200) {
            auto& b=result.body;
            throw Refusal(result.status,b.value("code","configuration_error"),b.value("field",""));
        }
        return std::move(result.body);
    };
    if (r.path=="/api/v1/config") {
        auto out = require_ok(store_.list(actor));
        auto stamp = out.at("base").dump()+":"+std::to_string(store_.writable());
        for (auto& field:out.at("items")) {
            if (!opts_.allow_writes || !who.admin() || !store_.writable()) field["writable"]=false;
        }
        out["runtime_revision"]=out.at("running_revision");
        out.erase("running_revision");
        return page(r,who,std::move(out),stamp);
    }
    Json out;
    std::string id;
    if (receipt(r)) {
        id = r.path.substr(std::char_traits<char>::length(receipts));
        auto gen = get(r.query,"generation");
        if (!opaque_id(id) || !opaque_id(gen)) throw Refusal(422,"invalid_request_id");
        out = require_ok(store_.receipt(actor,gen,id));
    } else {
        auto body = parse_changes(r.body);
        id = body.at("request_id").get<std::string>();
        if (!write_path(r)) {
            out = require_ok(store_.validate(actor,body));
            auto diffs = Json::array();
            for (const auto& d:out.at("diffs"))
                diffs.push_back({{"key",d.at("key")},{"before",d.at("old")},{"after",d.at("new")},
                                 {"overridden",d.at("new_overridden")},
                                 {"old_overridden",d.at("old_overridden")}});
            return finish({{"base",body.at("base")},{"request_id",id},{"changed",!diffs.empty()},
                           {"changes",std::move(diffs)}},who);
        }
        // 授权变更与提交串行化。锁覆盖本次提交；写线程的授权回调只读内存。
        auto lock=access_.claim();
        out = require_ok(store_.commit(actor,body));
    }
    auto result = out.value("result","");
    out["request_id"]=id;
    // 以该次操作产生的快照为准，避免把下一次提交的运行修订拼进本次回执。
    out["runtime_revision"]=out.at("running_revision");
    out.erase("running_revision");
    out["changed"]=result!="unchanged";
    out["result"] = result=="applied"?"applied":result=="unchanged"?"no_change":"pending";
    if (!out.contains("committed_revision")) out["committed_revision"]=nullptr;
    if (!out.contains("operation_id")) out["operation_id"]=nullptr;
    if (!out.contains("replayed")) out["replayed"]=false;
    return finish(std::move(out),who);
}

} // namespace embfw::web
