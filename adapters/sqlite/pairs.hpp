// 功能：定义应用与配置库的配对格式，负责首次置备、逐项核验、快照装载与发布。
// 边界：只有配对清单、库元数据、当前程序定义三者吻合，才允许构造运行快照。
#pragma once
#include "adapters/sqlite/local_store.hpp"
#include <atomic>

namespace embfw::cfg {
inline Json manifest(const ConfigOptions& opt, const Rules& rules, const Text& gen) {
    return {{"format",1},{"product_id",rules.spec.product_id},{"device_id",opt.device_id},
            {"generation",gen},{"version",rules.spec.version},{"digest",rules.digest},
            {"owner_uid",std::uint64_t(geteuid())},{"slot","slot-"+random_id()},
            {"bundle_id",opt.bundle_id}};
}

inline void verify_identity(const Json& m, const ConfigOptions& o, const Rules& r) {
    require(m.at("format")==1 && m.at("product_id")==r.spec.product_id &&
            m.at("owner_uid")==std::uint64_t(geteuid()) && m.at("device_id")==o.device_id &&
            hex(m.at("generation").get<Text>(),32),"IDENTITY_MISMATCH");
    require(m.at("bundle_id")==o.bundle_id && m.at("version")==r.spec.version &&
            m.at("digest")==r.digest,"DEFINITION_MISMATCH");
}

// 表结构属于持久格式。调整字段时须配套迁移，不能在普通开库流程中自动建表。
inline void schema(const DB& db) {
    db.exec(R"sql(
      CREATE TABLE metadata(
        singleton INTEGER PRIMARY KEY CHECK(singleton=1),
        format INTEGER NOT NULL, product_id TEXT NOT NULL, device_id TEXT NOT NULL,
        generation TEXT NOT NULL, version INTEGER NOT NULL, digest TEXT NOT NULL,
        revision INTEGER NOT NULL CHECK(revision>0), bundle_id TEXT NOT NULL);
      CREATE TABLE definitions(
        key TEXT PRIMARY KEY NOT NULL, definition TEXT NOT NULL);
      CREATE TABLE overrides(
        key TEXT PRIMARY KEY NOT NULL REFERENCES definitions(key), value TEXT NOT NULL,
        revision INTEGER NOT NULL CHECK(revision>0), operator_id TEXT NOT NULL);
      CREATE TABLE receipts(
        generation TEXT NOT NULL, operator_id TEXT NOT NULL, request_id TEXT NOT NULL,
        operation_id TEXT UNIQUE NOT NULL, checksum TEXT NOT NULL,
        base_digest TEXT NOT NULL, base_revision INTEGER NOT NULL,
        revision INTEGER UNIQUE NOT NULL, outcome TEXT NOT NULL CHECK(outcome='committed'),
        mode TEXT NOT NULL CHECK(mode IN ('online','offline')), touched TEXT NOT NULL,
        PRIMARY KEY(generation,operator_id,request_id));
      CREATE TABLE transitions(
        generation TEXT NOT NULL, revision INTEGER NOT NULL, version INTEGER NOT NULL,
        digest TEXT NOT NULL, action TEXT NOT NULL, affected_keys TEXT NOT NULL,
        PRIMARY KEY(generation,revision));
    )sql");
}
inline void write_definitions(const DB& db, const Json& m, const Rules& r, std::int64_t revision,
                              const Text& action, const Json& keys) {
    db.query("INSERT INTO metadata VALUES(1,1,?,?,?,?,?,?,?)")
        .bind(1,r.spec.product_id).bind(2,m.at("device_id").get<Text>())
        .bind(3,m.at("generation").get<Text>()).bind(4,r.spec.version).bind(5,r.digest)
        .bind(6,revision).bind(7,m.at("bundle_id").get<Text>()).done();
    for (auto it=r.definitions.begin(); it!=r.definitions.end(); ++it) {
        db.query("INSERT INTO definitions VALUES(?,?)").bind(1,it.key()).bind(2,it->dump()).done();
    }
    db.query("INSERT INTO transitions VALUES(?,?,?,?,?,?)")
        .bind(1,m.at("generation").get<Text>()).bind(2,revision).bind(3,r.spec.version)
        .bind(4,r.digest).bind(5,action).bind(6,keys.dump()).done();
}

inline void write_override(const DB& db,const Text& k,const Json& v,std::int64_t rev,const Text& id) {
    db.query("INSERT INTO overrides VALUES(?,?,?,?) "
             "ON CONFLICT(key) DO UPDATE SET value=excluded.value,"
             " revision=excluded.revision,operator_id=excluded.operator_id")
        .bind(1,k).bind(2,v.dump()).bind(3,rev).bind(4,id).done();
}

inline ConfigSnapshot load_snapshot(const DB& db, const Json& m, const Rules& r) {
    db.inspect();
    ConfigSnapshot s;
    auto md=db.query("SELECT singleton,format,product_id,device_id,generation,version,digest,"
                     "revision,bundle_id FROM metadata");
    require(md.row() && md.integer(0)==1 && md.integer(1)==1 &&
            md.text(2)==r.spec.product_id && md.text(3)==m.at("device_id") &&
            md.text(4)==m.at("generation") && md.integer(5)==r.spec.version &&
            md.text(6)==r.digest && md.integer(7)>0 && md.text(8)==m.at("bundle_id"),"DATABASE_MISMATCH");
    s.generation=md.text(4);
    s.digest=md.text(6);
    const auto rev=md.integer(7);
    s.revision=std::to_string(rev);
    require(!md.row(),"METADATA_COUNT");

    // 重新计算定义摘要，既核对单项内容，也识别缺失字段。
    Json defs=Json::object();
    auto def=db.query("SELECT key,definition FROM definitions ORDER BY key");
    while (def.row()) {
        const auto key=def.text();
        require(r.fields.count(key) && !defs.contains(key),"UNEXPECTED_DEFINITION");
        const auto data=def.text(1);
        require(data==r.definitions.at(key).dump(),"DEFINITION_MISMATCH");
        defs[key]=Json::parse(data);
    }
    require(r.checksum(defs)==r.digest,"DEFINITION_MISMATCH");
    // 从出厂值起步，只叠加显式覆盖；与默认值相同的覆盖也不能丢失。
    s.values=r.defaults;
    s.overrides=Json::object();
    auto over=db.query("SELECT key,value,revision,operator_id FROM overrides");
    while (over.row()) {
        const auto k=over.text();
        require(r.fields.count(k) && !s.overrides.contains(k) && over.integer(2)>0 &&
                over.integer(2)<=rev && actor_id(over.text(3)),"INVALID_OVERRIDE");
        const auto value=over.text(1);
        const auto x=normalized(r.fields.at(k),Json::parse(value));
        require(x.dump()==value,"INVALID_OVERRIDE");
        s.values[k]=s.overrides[k]=x;
    }
    s.display_name=s.values.at(name_key).get<Text>();
    r.cross_check(s.values);
    // 读取旧回执之前先检查容量、世代和修订号关系，避免把不一致的记录当成历史结果。
    require(db.value("SELECT COUNT(*) FROM receipts")<=256,"INVALID_RECEIPT_COUNT");
    auto receipts=db.query("SELECT generation,operator_id,request_id,operation_id,checksum,"
                           "base_digest,base_revision,revision,outcome,mode,touched FROM receipts");
    while (receipts.row()) {
        require(receipts.text(0)==s.generation && actor_id(receipts.text(1)) && token(receipts.text(2))
                && hex(receipts.text(3),32) && hex(receipts.text(4),64) && hex(receipts.text(5),64)
                && receipts.integer(6)>0 && receipts.integer(6)<rev && receipts.integer(7)<=rev &&
                receipts.integer(6)+1==receipts.integer(7) &&
                receipts.text(8)=="committed" && (receipts.text(9)=="online" ||
                receipts.text(9)=="offline"),"INVALID_RECEIPT");
        auto keys=Json::parse(receipts.text(10));
        require(keys.is_array() && !keys.empty() && keys.size()<=32,"INVALID_RECEIPT");
        for (const auto& k:keys) require(key_ok(k.get<Text>()),"INVALID_RECEIPT");
    }
    return s;
}

// 新库先写入未启用的槽位，关库后再以只读方式验证，最后发布唯一的活动清单。
inline void provision(const State& state, const ConfigOptions& opt, const Rules& rules) {
    const auto m=manifest(opt,rules,random_id());
    state.stage(m);
    {
        DB db(state.slot_path(m),true);
        Transaction tx(db);
        schema(db);
        write_definitions(db,m,rules,1,"provision",Json::array());
        tx.commit();
    }
    {
        DB verify(state.slot_path(m),false);
        const auto initial=load_snapshot(verify,m,rules);
        require(initial.values==rules.defaults && initial.revision=="1" &&
                initial.overrides.empty(),"INITIAL_CHECK_FAILED");
    }
    state.publish(m);
}

// 只有显式初装才创建数据。普通启动遇到不完整的状态必须停下，不得重建。
inline Json select_pair(const State& state, const ConfigOptions& options, const Rules& rules) {
    if (options.provision) provision(state, options, rules);
    auto m = state.read_manifest();
    verify_identity(m, options, rules);
    return m;
}

// 运行期只持有一个已验证连接和一个不可变快照指针。目录锁在外层持续持有。
// 清单只在构造期间使用一次，不为每个读者保留副本。
class ActivePair {
public:
    DB db;
    ActivePair(const State& state, const ConfigOptions& options, const Rules& rules)
        : ActivePair(state, options, rules, select_pair(state, options, rules)) {}

    std::shared_ptr<const ConfigSnapshot> snapshot() const {
        return std::atomic_load(&current_);
    }

    // 只有单写线程在事务确认后可以调用，业务模块不能在此处执行外设操作。
    bool publish(const std::shared_ptr<const ConfigSnapshot>& next) {
        std::atomic_store(&current_, next);
        return snapshot() == next;
    }

private:
    std::shared_ptr<const ConfigSnapshot> current_;
    ActivePair(const State& state, const ConfigOptions& options,
               const Rules& rules, const Json& selected)
        : db(state.slot_path(selected), options.writable),
          current_(std::make_shared<ConfigSnapshot>(load_snapshot(db, selected, rules))) {}
};

} // namespace embfw::cfg
