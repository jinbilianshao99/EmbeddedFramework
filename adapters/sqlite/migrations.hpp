// 功能：在独立槽位中升级字段定义，或从上一配对恢复配置。
// 边界：只处理停服后的配置副本，不替换程序镜像，不接受任意数据库路径。
#pragma once
#include "adapters/sqlite/pairs.hpp"
#include <set>

namespace embfw::cfg {
inline Json mapped_overrides(const Rules& from, const Rules& to,
                             const ConfigSnapshot& existing, const std::vector<Migration>& plan) {
    // 显式映射只作用于旧定义。重复目标、未知字段或缺失的转换规则都应阻断升级。
    std::map<Text,Migration> mapping;
    for (const auto& rule:plan) {
        valid(from.fields.count(rule.from) && mapping.emplace(rule.from,rule).second &&
              (rule.to.empty() || to.fields.count(rule.to)),rule.from,"UNKNOWN_MIGRATION");
        valid(rule.from!=name_key && rule.to!=name_key,rule.from,"RESERVED_FIELD");
    }
    Json overrides=Json::object(), values=to.defaults;
    std::set<Text> targets;
    for (const auto& [key,field]:from.fields) {
        const auto it=mapping.find(key);
        const auto& target=(it==mapping.end())?key:it->second.to;
        if (target.empty()) continue; // 仅在上一配对保留，不复制到新库
        valid(to.fields.count(target) && targets.insert(target).second,key,"MIGRATION_MAPPING_NEEDED");
        const auto& dest=to.fields.at(target);
        const bool conversion=it!=mapping.end() && static_cast<bool>(it->second.convert);
        valid((field.unit==dest.unit && field.type==dest.type) || conversion,key,"CONVERSION_NEEDED");
        // 跟随默认值的键使用新定义，只有明确的现场覆盖需要转换。
        if (!existing.overrides.contains(key)) continue;
        auto v=existing.overrides.at(key);
        if (conversion) {
            try { v=it->second.convert(v); }
            catch (...) { valid(false,key,"CONVERSION_FAILED"); }
        }
        overrides[target]=values[target]=normalized(dest,v);
    }
    to.cross_check(values);
    return overrides;
}

inline ConfigResult switch_pair(ConfigOptions active, ConfigSpec from, ConfigSpec to,
                                const Text& next_bundle, const Json& expected,
                                const std::vector<Migration>& plan,bool restore) {
    grant(active.offline && active.writable && !active.provision && getuid()==geteuid());
    Rules source(std::move(from)), target(std::move(to));
    require(source.spec.product_id==target.spec.product_id && token(next_bundle) &&
            active.bundle_id!=next_bundle,"INCOMPATIBLE_BUNDLE");
    if (!restore) require(target.spec.version>source.spec.version &&
                          target.spec.version-source.spec.version==1,"VERSION_STEP_REQUIRED");

    State state(active);
    auto manifest_a=state.read_manifest();
    verify_identity(manifest_a,active,source);
    DB db_a(state.slot_path(manifest_a),true);
    auto old=load_snapshot(db_a,manifest_a,source);
    conflict(old.base()==expected); // 确认的是这份旧状态；后续若有新修改，需重新批准
    ConfigOptions next=active;
    next.bundle_id=next_bundle;
    auto src_manifest=manifest_a;
    const DB* src=&db_a;
    std::unique_ptr<DB> backup;
    Json overrides;
    Text generation=old.generation;
    if (restore) {
        require(manifest_a.contains("previous"),"NO_PREVIOUS_BUNDLE");
        src_manifest=manifest_a.at("previous");
        verify_identity(src_manifest,next,target);
        require(src_manifest.at("slot")!=manifest_a.at("slot"),"INVALID_PREVIOUS_SLOT");
        backup=std::make_unique<DB>(state.slot_path(src_manifest),false);
        src=backup.get();
        const auto archived=load_snapshot(*src,src_manifest,target);
        require(src_manifest.at("archived_revision")==archived.revision,"BACKUP_CHANGED");
        overrides=archived.overrides;
        // 恢复切换到新世代，旧请求和旧回执不可在恢复后的库中重放。
        generation=random_id();
    } else {
        overrides=mapped_overrides(source,target,old,plan);
    }
    const auto prev=std::stoll(old.revision);
    require(prev<std::numeric_limits<std::int64_t>::max(),"REVISION_EXHAUSTED");
    const auto revision=prev+1;
    // 活动清单只引用当前和上一配对，旧槽位保留给独立维护流程处置。
    auto candidate=manifest(next,target,generation);
    manifest_a.erase("previous");
    manifest_a["archived_revision"]=old.revision;
    candidate["previous"]=manifest_a;

    const auto bytes=std::uint64_t(src->value("PRAGMA page_count"))*
                     std::uint64_t(src->value("PRAGMA page_size"));
    state.stage(candidate,bytes);
    {
        DB db(state.slot_path(candidate),true);
        db.copy_from(*src);
        Transaction tx(db);
        db.exec("DELETE FROM overrides;DELETE FROM definitions;DELETE FROM metadata;");
        if (restore) db.exec("DELETE FROM receipts;");
        Json affected=Json::array();
        for (const auto& [name,definition] : source.fields) {
            if (!target.fields.count(name) || describe(definition)!=target.definitions.at(name))
                affected.push_back(name);
        }
        for (const auto& entry:target.fields) if (!source.fields.count(entry.first)) affected.push_back(entry.first);
        write_definitions(db,candidate,target,revision,restore?"restore":"upgrade",affected);
        for (auto it=overrides.begin();it!=overrides.end();++it)
            write_override(db,it.key(),*it,revision,"uid:"+std::to_string(geteuid()));
        tx.commit();
    }
    ConfigSnapshot result;
    {
        // 重新以只读方式打开并核对候选库，验证成功之前原清单仍是唯一生效的状态。
        verify_identity(candidate,next,target);
        DB ro(state.slot_path(candidate),false);
        result=load_snapshot(ro,candidate,target);
        require(result.revision==std::to_string(revision) && result.overrides==overrides,"STAGING_VERIFY_FAILED");
    }
    Json response={{"result","saved"},{"operation",restore?"restore":"upgrade"},
                   {"previous_base",old.base()},{"base",result.base()},{"bundle_id",next_bundle}};
    state.publish(candidate);
    return {200,std::move(response)};
}
} // namespace embfw::cfg
