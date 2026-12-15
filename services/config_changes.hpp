// 功能：把变更请求转换为规范化操作，计算差异和候选配置。
// 边界：纯内存处理，预览和正式提交共用同一算法。这里不加锁、不访问 SQLite。
#pragma once
#include "services/config_rules.hpp"
#include <set>

namespace embfw::cfg {
// 字段名排序后生成摘要：同一请求仅调整操作次序不应导致重复写入。
struct Request {
    Text id, checksum;
    Json base, changes = Json::object();
    Request(const Rules& rules, const Json& body,const ConfigActor& actor) {
        valid(body.is_object() && body.size()==3 && body.at("request_id").is_string(),"request_id");
        id = body.at("request_id").get<Text>();
        valid(token(id),"request_id");
        base = body.at("base");
        valid(base.is_object() && base.size()==3 && hex(base.at("generation").get<Text>(),32) &&
              hex(base.at("digest").get<Text>(),64) && decimal(base.at("revision").get<Text>()),"base");
        const auto& ops = body.at("changes");
        valid(ops.is_array() && !ops.empty(),"changes");
        check(ops.size()<=32 && body.dump().size()<=16384,413,"REQUEST_TOO_LARGE","单次最多 32 项，16 KiB。");
        // 旧版请求可能在升级后仍指向已删除或改名的项。先逐项判权，不让失效的键
        // 掩盖同批其他字段的权限变化；此阶段不判断修订，保留同一请求的去重机会。
        bool missing = false;
        for (const auto& op:ops) {
            const auto key = op.at("key").get<Text>();
            const auto it=rules.fields.find(key);
            if (actor.role=="maintainer") {
                // 对受限身份，隐藏字段和不存在的字段返回相同的拒绝结果。
                grant(it!=rules.fields.end() && it->second.maintainer_read && it->second.maintainer_preview);
            }
            if (it==rules.fields.end()) {
                valid(key_ok(key), "", "UNKNOWN_KEY");
                missing=true;
            } else {
                grant(it->second.hot && it->second.enabled);
            }
        }
        conflict(!missing || base.at("digest")==rules.digest);
        valid(!missing, "", "UNKNOWN_KEY");
        for (const auto& op:ops) {
            const auto& key = op.at("key").get_ref<const Text&>();
            valid(!changes.contains(key),key,"DUPLICATE_KEY");
            const auto& f = rules.fields.at(key);
            if (op.at("op")=="reset") {
                valid(op.size()==2,key);
                changes[key] = nullptr; // 内部用 null 表示删除覆盖，而不是把值改为空
            } else {
                valid(op.at("op")=="set" && op.size()==3,key);
                changes[key] = normalized(f,op.at("value"));
            }
        }
        // 一个组中的所有项必须一起出现；遗漏任何一项都拒绝整批变更。
        std::set<Text> groups;
        for (auto it=changes.begin(); it!=changes.end(); ++it)
            groups.insert(rules.fields.at(it.key()).group);
        for (const auto& [key,f] : rules.fields)
            valid(f.group.empty() || !groups.count(f.group) || changes.contains(key),key,"INCOMPLETE_GROUP");
        checksum = sha(Json::array({base,changes}).dump());
    }
};

// 基线不一致时直接报冲突。只有生成整份新值后，才能判断跨字段约束是否成立。
struct Proposal {
    ConfigSnapshot next;
    Json diffs = Json::array();
    Proposal(const Rules& rules, const ConfigSnapshot& old, const Request& req) : next(old) {
        conflict(old.base()==req.base);
        for (auto it=req.changes.begin(); it!=req.changes.end(); ++it) {
            const auto& k=it.key();
            auto& value=next.values.at(k);
            if (it->is_null()) {
                next.overrides.erase(k);
                value=rules.defaults.at(k);
            } else {
                value=next.overrides[k]=*it;
            }
            // 同值设置和复位可能只改变“是否跟随出厂值”，仍然是有意义的修改。
            bool was=old.overrides.contains(k), now=next.overrides.contains(k);
            if (was!=now || value!=old.values.at(k)) {
                diffs.push_back({{"key",k},{"old",old.values.at(k)},{"new",value},
                                 {"old_overridden",was},{"new_overridden",now}});
            }
        }
        rules.cross_check(next.values);
        next.display_name=next.values.at(name_key).get<Text>();
    }
};
} // namespace embfw::cfg
