// 职责：组装 bootstrap 和可见的状态、能力、日志快照；负责有界分页。
// 只用授权范围查询 Runtime，绝不在 Web 线程读取实际设备。
#include "api_contract.hpp"
#include <algorithm>
#include <variant>

namespace embfw::web {
using namespace contract;
std::string Api::cap_version(const Identity& who) const {
    return access_.mac("cap:"+who.session+":"+runtime_.capability_version(who.scope)).substr(0,32);
}

// 游标绑定授权会话、视图、筛选条件和版本，不能拼接来自不同快照的数据。
Response Api::page(const Request& req, const Identity& who, Json out, const std::string& stamp) const {
    std::string prefix = "page:"+who.session+":"+req.path+":"+get(req.query,"module")+":"+stamp+":";
    auto sign = [&](std::size_t n) {
        auto off = std::to_string(n);
        return off+"."+access_.mac(prefix+off);
    };
    auto cursor = get(req.query,"cursor");
    std::size_t start = 0;
    auto& items = out.at("items");
    if (!cursor.empty() &&
        (!number(cursor.substr(0,cursor.find('.')), start) || !equal(cursor, sign(start))
         || start >= items.size()))
        throw Refusal(409,"cursor_reset");
    auto stop = std::min(items.size(), start+limit(req));
    Json selected = Json::array();
    // 为页头和游标预留空间；finish() 对完整序列化结果再做一次上限检查。
    std::size_t bytes = 1024;
    std::size_t i=start;
    for (; i<stop; ++i) {
        bytes += items[i].dump().size()+1;
        if (bytes > page_bytes) {
            if (i==start) throw Refusal(503, "item_too_large", std::to_string(i));
            break;
        }
        selected.push_back(std::move(items[i]));
    }
    out["next_cursor"]= i<items.size()?sign(i):"";
    items=std::move(selected);
    return finish(std::move(out),who);
}

Response Api::query(const Request& r, const Identity& who) const {
    auto asset = assets_.find(r.path=="/index.html"?"/":r.path);
    if (asset != assets_.end()) return asset->second;
    if (r.path=="/api/v1/bootstrap") {
        auto snap = store_.snapshot();
        const bool writer = who.admin() && opts_.allow_writes;
        const bool writable = writer && store_.writable();
        std::string why;
        if (!who.admin()) why = "read_only_role";
        else if (!writer) why = "web_write_disabled";
        else if (!writable) why = store_.reason();
        Json out{{"api_version","1.0"},{"product_id",opts_.product_id},{"device_id",opts_.device_id},
                 {"display_name",snap->display_name},{"base",snap->base()},{"demo",true},
                 {"role",who.role},{"can_read_config",who.config_reader()},
                 {"can_preview",who.config_reader()},{"can_commit",writable},{"writable",writable},
                 {"reason",why},{"csrf",access_.token(who)},{"expires_in_s",ttl},
                 {"capability_version",cap_version(who)}};
        if (!who.config_reader()) out.erase("base");
        return finish(std::move(out),who);
    }
    auto filter = get(r.query,"module");
    Json items=Json::array();
    // 日志使用环缓冲自己的游标，覆盖时报告缺口，不推断不可见记录数量。
    if (r.path=="/api/v1/logs") {
        auto p = runtime_.logs(who.scope,{get(r.query,"cursor"),get(r.query,"level"),filter,limit(r)});
        if (!p.error.empty())
            throw Refusal(p.error=="cursor_reset"?409:p.error=="invalid_filter"?422:503,p.error);
        for (const auto& e:p.items)
            items.push_back({{"seq",e.seq},{"module",e.module},{"message",e.message},
                             {"level",e.level},{"uptime_ms",e.uptime_ms},{"truncated",e.truncated}});
        return finish({{"items",std::move(items)},{"gap",p.gap},{"dropped",p.gap?Json(nullptr):Json(0)},
                       {"next_cursor",p.next_cursor}},who);
    }
    const std::string version = cap_version(who);
    auto caps = runtime_.capabilities(who.scope);
    if (r.path=="/api/v1/capabilities") {
        for (const auto& c:caps) {
            Json metrics=Json::array();
            for (const auto& m:c.metrics) {
                metrics.push_back({{"id",m.id},{"label",m.label},{"type",m.type},{"unit",m.unit},
                    {"widget",m.widget},{"precision",m.precision},{"trend",m.trend},
                    {"threshold_key",who.config_reader()?m.threshold_key:""},
                    {"goal_key",who.config_reader()?m.goal_key:""},{"interval_ms",m.interval_ms},
                    {"stale_ms",m.stale_ms}});
            }
            items.push_back({{"id",c.id},{"module",c.module},{"label",c.label},
                {"description",c.description},{"state",c.state},{"reason",c.reason},
                {"dependencies",c.dependencies},{"scope",c.module=="system.main"?"system":"module"},
                {"major",c.major},{"minor",c.minor},{"metrics",std::move(metrics)}});
        }
        if (version!=cap_version(who)) throw Refusal(409,"cursor_reset");
        return page(r,who,{{"capability_version",version},{"items",std::move(items)}},version);
    }
    if (r.path!="/api/v1/status") throw Refusal(404,"unknown_route");
    bool healthy=!caps.empty();
    bool known = filter.empty();
    for (const auto& c:caps) {
        if (c.module==filter) known=true;
        if (c.state!="ready" && c.state!="ok" && c.state!="running") healthy=false;
    }
    if (!known) throw Refusal(422,"invalid_filter");
    for (const auto& e:runtime_.status(who.scope)) {
        auto module = e.id.substr(0,e.id.rfind('.'));
        if (!filter.empty() && module!=filter) continue;
        // 缺失数据保留 null；64 位计数用十进制字符串传输，避免浏览器损失精度。
        Json value=nullptr;
        if (auto num = std::get_if<double>(&e.value)) value=*num;
        else if (auto count = std::get_if<std::uint64_t>(&e.value)) value=std::to_string(*count);
        else if (auto flag = std::get_if<bool>(&e.value)) value=*flag;
        items.push_back({{"id",e.id},{"module",module},{"value",value},{"quality",e.quality},
                         {"reason",e.reason},{"unit",e.unit},{"type",e.type},{"age_ms",e.age_ms},
                         {"sample_revision",e.sample_revision},{"config_revision",e.config_revision}});
    }
    if (version!=cap_version(who)) throw Refusal(409,"cursor_reset");
    return page(r,who,{{"healthy",healthy},{"uptime_ms",runtime_.uptime_ms()},
                {"capability_version",version},{"items",std::move(items)}},version);
}

} // namespace embfw::web
