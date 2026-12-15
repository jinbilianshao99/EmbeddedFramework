// 功能：实现 ConfigStore 公共入口，协调开库、授权、预览、单写提交和原子快照发布。
// 边界：产品只依赖 sdk/config.hpp；校验规则、任务调度和事务细节分别交给专用对象。
#include "adapters/sqlite/commit_ledger.hpp"
#include "adapters/sqlite/migrations.hpp"
#include "adapters/sqlite/writer_queue.hpp"
#include <atomic>
#include <utility>

namespace embfw {
using namespace cfg;

namespace {
// 只向调用方返回约定的错误结构，不把数据库文件路径或异常原文写进响应。
template<class FN> ConfigResult respond(FN&& fn) {
    try { return fn(); }
    catch (const Error& e) { return e.result(); }
    catch (const Json::exception&) {
        return {422,{{"code","BAD_REQUEST"},{"field",""},{"message","请检查字段名称、格式及参数类型。"}}};
    }
    catch (...) {
        return {503,{{"code","SERVICE_UNAVAILABLE"},{"field",""},{"message","操作中断，请先核对当前值和回执。"}}};
    }
}

Text local_id() { return "uid:"+std::to_string(geteuid()); }

} // namespace

struct ConfigStore::Impl {
    Rules rules;
    ConfigOptions options;
    State state; // 持有进程级锁，生命周期覆盖开库、工作线程、关库
    ActivePair active;
    CommitLedger ledger;
    std::atomic<bool> fault{false};
    ConfigWriter writer; // 必须最后构造、最先析构；线程不能早于有效快照启动

    Impl(ConfigSpec spec, ConfigOptions opts)
        : rules(std::move(spec)), options(std::move(opts)), state(options),
          active(state, options, rules), ledger(active.db, rules) {}

    void auth(const ConfigActor& actor, bool admin) const {
        authorize(actor, admin);
        if (options.offline)
            grant(getuid() == geteuid() && actor.operator_id == local_id() && actor.role == "admin");
    }

    ConfigResult result(const ConfigSnapshot& s, const Recorded& r, bool replay) const {
        return {200,{{"operation_id",r.operation},{"result",r.result},{"replayed",replay},
                     {"base",s.base()},{"committed_revision",r.revision},
                     {"persisted_revision",s.revision},{"running_revision",options.offline?"":s.revision}}};
    }

    // 只由单写线程进入。重试先查同世代回执，再判断基线；不能把已成功的重试当新写入。
    ConfigResult submit(const ConfigActor& actor, const Request& req) {
        auth(actor, true);
        const auto s = active.snapshot();
        conflict(req.base.at("generation") == s->generation);
        const auto rec = ledger.lookup(*s, actor.operator_id, req.id);
        if (!rec.operation.empty()) {
            check(rec.request_sha == req.checksum, 409, "REQUEST_ID_REUSED", "请求编号已用于不同内容。");
            return result(*s, rec, true);
        }
        require(options.writable && !fault.load(), "STORAGE_READ_ONLY");
        Proposal proposed(rules, *s, req);
        if (proposed.diffs.empty()) return result(*s, {"","",s->revision,"unchanged"}, false);
        const auto rev = std::stoll(s->revision);
        require(rev < std::numeric_limits<std::int64_t>::max(), "REVISION_EXHAUSTED");
        proposed.next.revision = std::to_string(rev+1);
        Recorded record{random_id(), req.checksum, proposed.next.revision, options.offline ? "saved" : "applied"};
        // 快照与回复提前分配，尽量避免在数据库提交成功后才因内存不足而失败。
        std::shared_ptr<const ConfigSnapshot> next = std::make_shared<ConfigSnapshot>(proposed.next);
        auto reply = result(*next, record, false);
        try { ledger.persist(*s, req, proposed, record, actor); }
        catch (const Error& e) {
            // 事务结果不明时停写，待重新开库核对；不自动重试，也不退回临时库。
            if (e.status == 503 && e.code != "DATABASE_BUSY") fault.store(true);
            throw;
        }
        // 只有提交成功才整体替换指针。读者持有的旧版本仍有效。
        if (!active.publish(next)) {
            fault.store(true);
            reply.body["result"] = "saved";
            reply.body["running_revision"] = "";
        }
        return reply;
    }
};

ConfigStore::ConfigStore(ConfigSpec spec, ConfigOptions options) try
    : p_(std::make_unique<Impl>(std::move(spec), std::move(options))) {}
catch (const Json::exception&) { throw std::runtime_error("INVALID_CONFIG_DATA"); }

ConfigStore::~ConfigStore() = default;
std::shared_ptr<const ConfigSnapshot> ConfigStore::snapshot() const { return p_->active.snapshot(); }
bool ConfigStore::writable() const { return p_->options.writable && !p_->fault.load(); }
std::string ConfigStore::reason() const {
    return p_->fault.load() ? "STORAGE_RECHECK_REQUIRED" : (writable() ? "" : "STORAGE_READ_ONLY");
}
ConfigActor ConfigStore::local_actor() const {
    if (!p_->options.offline || getuid()!=geteuid()) return {};
    return {local_id(),"admin",[uid=geteuid()]{return getuid()==uid && geteuid()==uid;}};
}

// 对外查询先按身份过滤，不要将未过滤的内部快照直接序列化给客户端。
ConfigResult ConfigStore::list(const ConfigActor& actor) const {
    return respond([&]() -> ConfigResult {
        p_->auth(actor,false);
        auto s=snapshot();
        Json items=Json::array();
        for (const auto& [k,f] : p_->rules.fields) {
            if (actor.role=="maintainer" && !f.maintainer_read) continue;
            Json item=p_->rules.definitions.at(k);
            item.erase("maintainer_read");
            item.erase("maintainer_preview");
            item["value"]=s->values.at(k);
            item["overridden"]=s->overrides.contains(k);
            item["previewable"]=f.hot && f.enabled && (actor.role=="admin" || f.maintainer_preview);
            item["writable"]=f.hot && f.enabled && writable() && actor.role=="admin";
            items.push_back(std::move(item));
        }
        return {200,{{"items",std::move(items)},{"base",s->base()},
                     {"persisted_revision",s->revision},{"running_revision",p_->options.offline?"":s->revision}}};
    });
}

ConfigResult ConfigStore::validate(const ConfigActor& actor,const nlohmann::json& request) const {
    return respond([&]() -> ConfigResult {
        p_->auth(actor,false);
        const Request req(p_->rules,request,actor);
        const auto s=snapshot();
        // 维护员的跨字段校验失败时隐藏字段名，避免披露不可读的参数。
        const auto proposal=[&] {
            try { return Proposal(p_->rules,*s,req); }
            catch (const Error& e) {
                if (actor.role=="maintainer" && e.code=="CONSTRAINT_FAILED")
                    throw Error(e.status,e.code,e.message,"");
                throw;
            }
        };
        const auto proposed=proposal();
        return {200,{{"result",proposed.diffs.empty()?"unchanged":"preview"},{"base",s->base()},
                     {"diffs",proposed.diffs}}};
    });
}

ConfigResult ConfigStore::commit(const ConfigActor& actor,const nlohmann::json& request) {
    return respond([&]{
        p_->auth(actor,true);
        auto op=Request(p_->rules,request,actor);
        return p_->writer.serial([this,actor,op=std::move(op)]{ return p_->submit(actor,op); });
    });
}

ConfigResult ConfigStore::receipt(const ConfigActor& actor,const Text& generation,const Text& id) const {
    return respond([&]{
        p_->auth(actor,true);
        valid(token(id) && hex(generation,32),"request_id");
        // 与提交共用队列，避免从同一个数据库连接读取未提交的数据。
        return p_->writer.serial([this,actor,generation,id]{
            p_->auth(actor,true);
            const auto s=snapshot();
            conflict(generation==s->generation);
            const auto rec=p_->ledger.lookup(*s,actor.operator_id,id);
            check(!rec.operation.empty(),404,"RECEIPT_UNKNOWN","未找到回执，请人工核实当前值，勿自动重发。");
            return p_->result(*s,rec,true);
        });
    });
}

// 维护操作自行持有排他锁，不复用运行中的工作线程或连接。
ConfigResult ConfigStore::upgrade(ConfigOptions o,ConfigSpec from,ConfigSpec to,Text bundle,
                                  const Json& expected,const std::vector<Migration>& plan) {
    return respond([&]{
        return switch_pair(std::move(o),std::move(from),std::move(to),bundle,expected,plan,false);
    });
}
ConfigResult ConfigStore::restore_previous(ConfigOptions o,ConfigSpec from,ConfigSpec previous,
                                           Text bundle,const Json& expected) {
    return respond([&]{
        return switch_pair(std::move(o),std::move(from),std::move(previous),bundle,expected,{},true);
    });
}

} // namespace embfw
