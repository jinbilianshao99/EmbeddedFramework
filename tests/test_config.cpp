// 功能：在独立临时目录验证配置 API、事务、单写队列、迁移和恢复。
// 边界：使用进程级文件与事务测试，不替代真实板卡的断电资格验证。
#if defined(NDEBUG)
#undef NDEBUG
#endif
#include "sdk/config.hpp"
#include "adapters/sqlite/state_directory.hpp"
#include <sqlite3.h>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <future>
#include <chrono>
#include <ftw.h>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>

using namespace embfw;
using Json=nlohmann::json;
namespace {
const std::string title = "project.display_name", threshold = "sensor.main.threshold";
const ConfigActor admin{"oper.01","admin",[]{return true;}};
const ConfigActor peer{"oper.02","admin",[]{return true;}};

struct Fixture {
    char root[48]="/tmp/embfw-config-XXXXXX";
    Fixture(){if (!mkdtemp(root)) throw std::runtime_error("temporary directory unavailable");}
    ~Fixture(){
        nftw(root,[](const char* path,const struct stat*,int,struct FTW*){return std::remove(path);},
             8,FTW_DEPTH|FTW_PHYS);
    }
    ConfigOptions init(std::string child="app") const {
        return {std::string(root)+"/"+child,"dev001",true,true,false};
    }
};
// 仅作测试夹具：用不同类型和热更新能力的字段覆盖边界，不注入产品模板。
ConfigSpec product() {
    ConfigSpec s;
    s.product_id="test.sensor";
    s.default_name="记录站";
    Field a;
    a.key=threshold;
    a.type="number"; a.min=-20; a.max=80; a.step=0.5;
    a.default_value=35; a.hot=true; a.label="提示线"; a.unit="°C";
    Field b=a;
    b.key="sensor.aux.threshold"; b.hot=false;
    Field c;
    c.key="display.main.digits";
    c.type="integer"; c.min=0; c.max=6; c.default_value=2; c.label="小数位"; c.hot=true;
    s.fields={a,b,c};
    return s;
}
template<class FN> void rejected(FN op) {
    try {op();} catch (const std::exception&){return;}
    throw std::runtime_error("operation should have been rejected");
}
Json change(std::string key,Json value) {return {{"op","set"},{"key",key},{"value",value}};}
Json reset(std::string key) {return {{"op","reset"},{"key",key}};}
Json request(const ConfigStore& c,std::string id,Json op) {
    return {{"base",c.snapshot()->base()},{"request_id",id},{"changes",Json::array({op})}};
}
// 初装、重启、同值固定、按身份去重、并发冲突、回执淘汰。
void verify_main(Fixture& f) {
    auto opt=f.init();
    const auto spec=product();
    Json prior;
    {
        auto unopened=opt;
        unopened.provision=false;
        rejected([&]{ConfigStore bad(spec,unopened);});
        ConfigStore cfg(spec,opt);
        const auto start=cfg.snapshot();
        assert(start->display_name==spec.default_name && start->revision=="1" && start->overrides.empty());
        assert(cfg.writable() && cfg.reason().empty());
        rejected([&]{ConfigStore busy(spec,unopened);});
        assert(cfg.list(admin).status==200);
        const ConfigActor observer{"viewer","observer",[]{return true;}};
        const ConfigActor tech{"tech","maintainer",[]{return true;}};
        assert(cfg.list(observer).status==403 && cfg.list({}).status==403);

        prior=request(cfg,"same",change(title,spec.default_name));
        assert(cfg.validate(tech,prior).body.at("diffs").at(0).at("new_overridden")==true);
        assert(cfg.commit(tech,prior).status==403);
        assert(cfg.snapshot()==start);
        auto r=cfg.commit(admin,prior);
        assert(r.status==200 && r.body["result"]=="applied" && r.body["committed_revision"]=="2");
        assert(cfg.snapshot()->overrides.contains(title) && !start->overrides.contains(title));
        assert(cfg.commit(admin,prior).body["replayed"]==true);
        auto modified=prior;
        modified["changes"][0]["value"]="B";
        assert(cfg.commit(admin,modified).body["code"]=="REQUEST_ID_REUSED");
        assert(cfg.commit(peer,prior).body["code"]=="STALE_BASE");
        assert(cfg.receipt(peer,start->generation,"same").status==404);
        assert(cfg.receipt(tech,start->generation,"same").status==403);
        auto no_op=request(cfg,"noop",change(title,spec.default_name));
        assert(cfg.commit(admin,no_op).body.at("result")=="unchanged");
        assert(cfg.receipt(admin,start->generation,"noop").status==404);
        assert(cfg.snapshot()->revision=="2");

        auto second=request(cfg,"same",change(title,"北区站点"));
        second["changes"].push_back(change(threshold,34.5));
        assert(cfg.commit(peer,second).status==200);
        std::swap(second["changes"][0],second["changes"][1]);
        assert(cfg.commit(peer,second).body.at("replayed")==true);
        assert(cfg.snapshot()->values.at("sensor.aux.threshold")==35);
        assert(cfg.snapshot()->revision=="3");
        assert(cfg.receipt(admin,start->generation,"same").body.at("committed_revision")=="2");
        assert(cfg.receipt(peer,start->generation,"same").body.at("committed_revision")=="3");
        auto dup=request(cfg,"reject",change(title,"X"));
        dup["changes"].push_back(reset(title));
        assert(cfg.commit(admin,dup).status==422);
        auto all=request(cfg,"reject",change(title,"Y"));
        all["changes"].push_back(change(threshold,23.4));
        assert(cfg.commit(admin,all).status==422);
        for (auto invalid : {change(title,""), change(title,"\t"),change(title,"　"),
                             change(title,"\x01"),change(title,std::string(97,'a')),
                             change(title,8),change(threshold,81),change(threshold,"50"),
                             change("display.main.digits",1.5),change("unknown.key",true)}) {
            auto bad=request(cfg,"bad",invalid);
            assert(cfg.validate(admin,bad).status==422 && cfg.commit(admin,bad).status==422);
        }
        assert(cfg.commit(admin,request(cfg,"bad",change("sensor.aux.threshold",10))).status==403);
        assert(cfg.snapshot()->revision=="3" && cfg.snapshot()->display_name=="北区站点");
        // 事务末尾的授权检查失败时，所有修改都必须回滚。
        std::atomic<int> calls{0};
        ConfigActor revoked{"op.disabled","admin",[&]{return ++calls<3;}};
        assert(cfg.commit(revoked,request(cfg,"revoked",reset(title))).status==403);
        assert(calls==3 && cfg.snapshot()->revision=="3");
    }
    rejected([&]{ConfigStore bad(spec,opt);}); // 即使已经停服，也不允许重复初始化
    opt.provision=false;
    {
        auto mismatch=opt;
        mismatch.device_id="dev002";
        rejected([&]{ConfigStore bad(spec,mismatch);});
        auto changed=spec;
        changed.default_name="新出厂名";
        rejected([&]{ConfigStore bad(changed,opt);});
        auto read=opt;
        read.writable=false;
        ConfigStore ro(spec,read);
        assert(!ro.writable() && !ro.reason().empty());
        assert(ro.snapshot()->display_name=="北区站点" && ro.snapshot()->revision=="3");
        assert(ro.validate(admin,request(ro,"new",reset(title))).status==200);
        assert(ro.commit(admin,request(ro,"new",reset(title))).status==503);
        assert(ro.receipt(admin,ro.snapshot()->generation,"same").status==200);
    }
    {
        auto offline=opt;
        offline.offline=true;
        ConfigStore cfg(spec,offline);
        auto q=request(cfg,"restore",reset(title));
        assert(cfg.commit(admin,q).status==403);
        const auto res=cfg.commit(cfg.local_actor(),q);
        assert(res.body.at("result")=="saved" && res.body.at("running_revision")=="");
    }
    {
        ConfigStore cfg(spec,opt);
        assert(cfg.snapshot()->display_name==spec.default_name && !cfg.snapshot()->overrides.contains(title));
        const auto replay=cfg.commit(admin,prior);
        assert(replay.body.at("committed_revision")=="2" && replay.body.at("running_revision")=="4");
        const auto a=request(cfg,"race-a",change(title,"A")),b=request(cfg,"race-b",change(title,"B"));
        int x=0,y=0;
        std::thread t([&]{x=cfg.commit(admin,a).status;});
        y=cfg.commit(peer,b).status;
        t.join();
        assert((x==200 && y==409)||(x==409 && y==200));
        assert(cfg.snapshot()->revision=="5");
        auto expired=request(cfg,"e-0",change(title,"事件0"));
        for (int i=0;i<257;++i) {
            auto id=std::to_string(i);
            assert(cfg.commit(admin,request(cfg,"e-"+id,change(title,"事件"+id))).status==200);
        }
        const auto gen=cfg.snapshot()->generation;
        assert(cfg.receipt(admin,gen,"e-0").status==404);
        assert(cfg.receipt(admin,gen,"e-1").status==200);
        assert(cfg.receipt(admin,gen,"e-256").status==200);
        assert(cfg.commit(admin,expired).status==409);
    }
    std::cout<<"PASS identity, exclusive lock, read-only, typed batches, replay, revocation, queue, receipt eviction\n";
}

// 注册时检查整组预算，预览和提交时检查组的完整性及跨字段约束。
void verify_groups(Fixture& f) {
    auto spec=product();
    spec.fields[0].group="pair";
    spec.fields[1].hot=true;
    spec.fields[1].group="pair";
    spec.constraint_id="min_max_v1";
    spec.constraint=[](const Json& vals)->std::string {
        return vals.at(threshold)>vals.at("sensor.aux.threshold") ? threshold : "";
    };
    ConfigStore cfg(spec,f.init("pair"));
    auto q=request(cfg,"both",change(threshold,37.5));
    assert(cfg.commit(admin,q).body.at("code")=="INCOMPLETE_GROUP");
    q["changes"].push_back(change("sensor.aux.threshold",15));
    assert(cfg.validate(admin,q).body.at("code")=="CONSTRAINT_FAILED");
    q["changes"][1]["value"]=40;
    assert(cfg.commit(admin,q).status==200);
    spec.fields.clear();
    spec.constraint={};
    for(int i=0;i<33;++i) {
        Field field;
        field.key="m.a.k"+std::to_string(i);
        field.label="item"; field.type="boolean"; field.default_value=false;
        field.group="big"; field.hot=true;
        spec.fields.push_back(field);
    }
    rejected([&]{ConfigStore oversize(spec,f.init("excess"));});
    std::cout<<"PASS group completeness, cross-field constraints, registration budget\n";
}
// 验证副本迁移：显式转换、冲突中止、保留旧配对、回退时切换世代。
void verify_migration(Fixture& f) {
    auto old=product();
    auto updated=old;
    updated.version=2; updated.default_name="新出厂名";
    const auto converted_key="sensor.main.half_ticks";
    updated.fields[0].key=converted_key;
    updated.fields[0].unit="0.5 °C"; updated.fields[0].type="integer";
    updated.fields[0].max=160; updated.fields[0].min=-40;
    updated.fields[0].step=1; updated.fields[0].default_value=64;
    auto opt=f.init("up");
    Json v1,original_action;
    {
        ConfigStore cfg(old,opt);
        original_action=request(cfg,"pin",change(title,old.default_name));
        original_action["changes"].push_back(change(threshold,40.5));
        assert(cfg.commit(admin,original_action).status==200);
        v1=cfg.snapshot()->base();
    }
    opt.provision=false;
    auto plan=std::vector<Migration>{{threshold,converted_key,[](const Json& v){
        return Json(static_cast<int>(v.get<double>()*2));
    }}};
    assert(ConfigStore::upgrade(opt,old,updated,"dev-v2",v1,plan).status==403);
    opt.offline=true;
    auto narrowed=updated;
    narrowed.fields[0].max=80;
    assert(ConfigStore::upgrade(opt,old,updated,"dev-v2",v1,{}).status==422);
    std::vector<Migration> missing{{threshold,converted_key,{}}};
    assert(ConfigStore::upgrade(opt,old,updated,"dev-v2",v1,missing).body.at("code")=="CONVERSION_NEEDED");
    auto failed=ConfigStore::upgrade(opt,old,narrowed,"dev-v2",v1,plan);
    assert(failed.status==422 && failed.body.at("field")==converted_key);
    {
        ConfigStore still_old(old,opt);
        assert(still_old.snapshot()->base()==v1);
        assert(ConfigStore::upgrade(opt,old,updated,"dev-v2",v1,plan).body.at("code")=="STATE_LOCKED");
    }
    auto up=ConfigStore::upgrade(opt,old,updated,"dev-v2",v1,plan);
    assert(up.status==200);
    rejected([&]{ ConfigStore wrong(old,opt); });
    opt.bundle_id="dev-v2";
    Json now;
    {
        ConfigStore cfg(updated,opt);
        assert(cfg.snapshot()->revision=="3" && cfg.snapshot()->values.at(converted_key)==81);
        assert(cfg.snapshot()->display_name==old.default_name && cfg.snapshot()->overrides.contains(title));
        assert(cfg.commit(cfg.local_actor(),request(cfg,"unpin",reset(title))).status==200);
        assert(cfg.snapshot()->display_name==updated.default_name);
        now=cfg.snapshot()->base();
    }
    assert(ConfigStore::restore_previous(opt,updated,old,"dev-v1",up.body.at("base")).status==409);
    auto restore=ConfigStore::restore_previous(opt,updated,old,"dev-v1",now);
    assert(restore.status==200 && restore.body["base"]["generation"]!=v1.at("generation"));
    opt.bundle_id="dev-v1"; opt.offline=false;
    {
        ConfigStore cfg(old,opt);
        assert(cfg.snapshot()->revision=="5" && cfg.snapshot()->values.at(threshold)==40.5);
        assert(cfg.snapshot()->overrides.contains(title));
        assert(cfg.commit(admin,original_action).status==409);
        assert(cfg.receipt(admin,cfg.snapshot()->generation,"pin").status==404);
    }
    std::cout<<"PASS copy-upgrade, explicit conversion, range conflict, pin, default reset, restore generation\n";
}

// 同一世代升级时保留历史回执。字段改名、删除与撤权应分别报告，不应重复落库。
void verify_prior_receipts(Fixture& f) {
    auto old = product();
    old.fields[1].hot = true;
    auto next = old;
    next.version = 2;
    const std::string renamed = "sensor.main.limit";
    const auto removed = old.fields[2].key, disabled = old.fields[1].key;
    next.fields[0].key = renamed;
    next.fields[1].enabled = false;
    next.fields.pop_back();
    auto opt = f.init("receipt_upgrade");
    Json kept, moved, erased, mixed, last;
    {
        ConfigStore cfg(old, opt);
        kept = request(cfg,"kept",change(title,"现场配置"));
        assert(cfg.commit(admin,kept).status == 200);
        moved = request(cfg,"moved",change(threshold,29));
        assert(cfg.commit(admin,moved).status == 200);
        erased = request(cfg,"erased",change(removed,3));
        assert(cfg.commit(admin,erased).status == 200);
        mixed = request(cfg,"mixed",change(removed,4));
        mixed["changes"].push_back(change(disabled,21));
        assert(cfg.commit(admin,mixed).status == 200);
        last = cfg.snapshot()->base();
    }
    opt.provision = false;
    opt.offline = true;
    assert(ConfigStore::upgrade(opt,old,next,"dev-v2",last,
        {{threshold,renamed,{}},{removed,"",{}}}).status == 200);
    opt.bundle_id = "dev-v2";
    opt.offline = false;
    ConfigStore cfg(next,opt);
    const auto pinned = cfg.snapshot();
    const auto& gen = pinned->generation;
    const ConfigActor downgraded{admin.operator_id,"maintainer",[]{return true;}};
    assert(gen == last.at("generation") && pinned->digest != last.at("digest"));
    for (const auto* op : {&moved,&erased}) {
        const auto id = op->at("request_id").get<std::string>();
        for (const auto& result : {cfg.receipt(admin,gen,id),cfg.validate(admin,*op),cfg.commit(admin,*op)}) {
            assert(result.status == 409 && result.body.at("code") == "STALE_BASE");
            assert(result.body.at("field") == "" && !result.body.contains("operation_id"));
        }
        assert(cfg.receipt(peer,gen,id).status == 404);
        assert(cfg.receipt(downgraded,gen,id).status == 403);
        assert(cfg.commit(downgraded,*op).status == 403);
        assert(cfg.validate(downgraded,*op).status == 403);
    }
    // 同批仍有字段被禁用时，权限限制优先。当前定义下提交未知字段仍是参数错误。
    assert(cfg.receipt(admin,gen,"mixed").status == 403);
    assert(cfg.commit(admin,mixed).status == 403);
    auto unknown = cfg.commit(admin,request(cfg,"wrong",change(removed,3)));
    assert(unknown.status == 422 && unknown.body.at("code") == "UNKNOWN_KEY");
    assert(cfg.receipt(admin,gen,"kept").body.at("committed_revision") == "2");
    assert(cfg.commit(admin,kept).body.at("replayed") == true);
    auto fresh = request(cfg,"moved",change(renamed,30));
    assert(cfg.commit(admin,fresh).status == 409);
    assert(cfg.snapshot() == pinned && pinned->values.at(renamed) == 29);
    fresh["request_id"] = "new";
    assert(cfg.commit(admin,fresh).status == 200 && cfg.snapshot()->values.at(renamed) == 30);
    std::cout << "PASS upgraded receipts: renamed, removed, disabled, actor scope, retained replay\n";
}

// 用确定性的短传输模拟信号中断，避免依赖宿主机信号时序或某种文件系统。
void verify_manifest_io() {
    constexpr std::size_t size = 4096;
    std::string data(size,' '), stored, readback(size,'\0');
    for (std::size_t i=0; i<size; ++i) data[i] = static_cast<char>('a' + i % 26);
    unsigned calls = 0;
    cfg::transfer_manifest(size,"MANIFEST_WRITE_FAILED",[&](std::size_t offset,std::size_t remaining)->ssize_t {
        assert(offset == stored.size() && offset+remaining == size);
        if (++calls == 2) { errno = EINTR; return -1; }
        const auto n = std::min<std::size_t>(remaining,19);
        stored.append(data,offset,n);
        return static_cast<ssize_t>(n);
    });
    assert(stored == data);
    calls = 0;
    cfg::transfer_manifest(size,"BAD_MANIFEST",[&](std::size_t offset,std::size_t remaining)->ssize_t {
        if (++calls == 1 || calls == 4) { errno = EINTR; return -1; }
        return static_cast<ssize_t>(stored.copy(readback.data()+offset,std::min<std::size_t>(remaining,7),offset));
    });
    assert(readback == data);
    for (int err : {0,EIO,EINTR}) {
        calls = 0;
        try {
            cfg::transfer_manifest(30,"BAD_MANIFEST",[&](std::size_t,std::size_t)->ssize_t {
                if (++calls == 1) return 5;
                errno = err;
                return err ? -1 : 0;
            });
            assert(false);
        } catch (const cfg::Error& e) {
            assert(e.code == "BAD_MANIFEST" && calls == (err==EINTR ? 66u : 2u));
        }
    }
    std::cout << "PASS manifest: short transfer, EINTR, EOF, I/O failure, bounded retries\n";
}

void verify_selection(Fixture& f) {
    auto o=f.init("selection");
    auto spec=product();
    { ConfigStore c(spec,o); }
    // 初装留下完整但尚未发布的槽位时，普通启动不得自动把它设为活动库。
    auto m=o.directory+"/current.json", p=o.directory+"/pending-pair";
    assert(std::rename(m.c_str(),p.c_str())==0);
    rejected([&]{ConfigStore no_reinstall(spec,o);});
    o.provision=false;
    rejected([&]{ConfigStore no_guess(spec,o);});
    assert(std::rename(p.c_str(),m.c_str())==0);
    { std::ofstream partial(p); partial << "unpublished"; }
    { ConfigStore c(spec,o); assert(c.snapshot()->revision=="1"); }
    std::cout<<"PASS unpublished initialization residue refused; active manifest is sole authority\n";
}
void verify_scope_and_queue(Fixture& f) {
    auto s=product();
    s.fields[0].maintainer_read=false;
    s.fields[2].maintainer_preview=false;
    ConfigStore cfg(s,f.init("scope"));
    const ConfigActor tech{"review","maintainer",[]{return true;}};
    auto visible=cfg.list(tech);
    assert(visible.body.at("items").size()+1==cfg.list(admin).body.at("items").size());
    assert(cfg.validate(tech,request(cfg,"q1",change(threshold,33))).status==403);
    assert(cfg.validate(tech,request(cfg,"q2",change("display.main.digits",1))).status==403);

    // 仅在测试中阻塞工作线程的事务前检查，以稳定复现“1 个执行、8 个等待、1 个拒绝”。
    // 生产环境的授权回调不得这样等待。
    std::promise<void> entered,release,full;
    auto held=release.get_future();
    std::atomic<int> checks{0},refused{0},conflicts{0};
    ConfigActor blocked{"queue-test","admin",[&]{
        if (++checks==2) { entered.set_value(); held.wait(); }
        return true;
    }};
    const auto old=cfg.snapshot();
    auto first=request(cfg,"first",change(title,"A"));
    std::thread owner([&]{assert(cfg.commit(blocked,first).status==200);});
    entered.get_future().wait();
    std::vector<std::thread> queue;
    for (int i=0;i<9;++i) {
        auto q=request(cfg,"wait-"+std::to_string(i),change(title,"B"));
        queue.emplace_back([&,q]{
            auto r=cfg.commit(admin,q);
            if (r.status==429 && ++refused==1) full.set_value();
            if (r.status==409) ++conflicts;
        });
    }
    auto ready=full.get_future().wait_for(std::chrono::seconds(5));
    assert(cfg.snapshot()==old); // 写入者暂停不影响读者拿到上一个已确认快照
    release.set_value();
    owner.join();
    for (auto& t:queue) t.join();
    assert(ready==std::future_status::ready && refused==1 && conflicts==8);
    assert(cfg.snapshot()->revision=="2" && cfg.snapshot()->display_name=="A");
    std::cout<<"PASS role-scoped fields, eight-slot backpressure and concurrent snapshot reads\n";
}
// 在落库末尾让授权回调抛出异常；验证回滚完整、单写线程继续工作以及重启后回执一致。
void verify_writer_recovery(Fixture& f) {
    auto opt = f.init("writer");
    const auto spec = product();
    std::shared_ptr<const ConfigSnapshot> pinned;
    Json accepted;
    {
        ConfigStore store(spec, opt);
        pinned = store.snapshot();
        std::atomic<int> checks{0};
        const ConfigActor interrupted{admin.operator_id, "admin", [&] {
            if (++checks == 3) throw std::runtime_error("test-only callback interruption");
            return true;
        }};
        auto canceled = request(store, "canceled", change(title, "暂未生效"));
        canceled["changes"].push_back(change(threshold, 36.5));
        auto failure = store.commit(interrupted, canceled);
        assert(checks == 3 && failure.status == 503 && failure.body.at("code") == "SERVICE_UNAVAILABLE");
        assert(store.snapshot() == pinned && store.writable());
        assert(store.receipt(admin, pinned->generation, "canceled").status == 404);

        accepted = request(store, "next", change(title, "已保存"));
        auto result = store.commit(admin, accepted);
        assert(result.status == 200 && result.body.at("committed_revision") == "2");
        assert(store.snapshot()->display_name == "已保存");
    }
    // 跨越 ConfigStore 生命周期持有的旧快照，仍应与创建时完全相同。
    assert(pinned->revision == "1" && pinned->display_name == spec.default_name);
    opt.provision = false;
    ConfigStore reopened(spec, opt);
    const auto live = reopened.snapshot();
    assert(live->generation == pinned->generation && live->revision == "2");
    assert(live->values.at(threshold) == pinned->values.at(threshold));
    assert(live->overrides.size() == 1 && live->overrides.at(title) == "已保存");
    assert(reopened.receipt(admin, live->generation, "canceled").status == 404);
    assert(reopened.commit(admin, accepted).body.at("replayed") == true);
    assert(reopened.snapshot() == live);
    std::cout << "PASS callback exception, atomic rollback, queue reuse and stable snapshot after reopen\n";
}
} // namespace

int main() {
    Fixture f;
    verify_main(f);
    verify_groups(f);
    verify_migration(f);
    verify_prior_receipts(f);
    verify_manifest_io();
    verify_selection(f);
    verify_scope_and_queue(f);
    verify_writer_recovery(f);
}
