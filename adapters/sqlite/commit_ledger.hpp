// 功能：核对历史写入回执；把版本、现场覆盖和新回执作为一个事务提交。
// 边界：只在 ConfigWriter 所在线程调用。这里确认持久化，不能自行发布运行快照。
#pragma once
#include "adapters/sqlite/pairs.hpp"
#include "services/config_changes.hpp"

namespace embfw::cfg {

struct Recorded {
    Text operation, request_sha, revision, result;
};

// 绑定服务已验证的连接与字段清单，不另开连接，避免两个事务所有者。
class CommitLedger {
    const DB& db_;
    const Rules& rules_;

public:
    CommitLedger(const DB& db, const Rules& rules) : db_(db), rules_(rules) {}

    // 同一请求编号可以由不同操作者使用。查不到只代表没有保留回执，并不等于从未提交。
    Recorded lookup(const ConfigSnapshot& s, const Text& id, const Text& request_id) const {
        auto q = db_.query("SELECT operation_id,checksum,revision,mode,touched,base_digest FROM receipts "
                           "WHERE generation=? AND operator_id=? AND request_id=?");
        q.bind(1, s.generation).bind(2, id).bind(3, request_id);
        if (!q.row()) return {};

        // 即使持久回执仍在，也按当前字段可用性重新判断，不能凭旧结果越过新限制。
        const auto touched = Json::parse(q.text(4));
        bool missing = false;
        for (const auto& key : touched) {
            auto it = rules_.fields.find(key.get<Text>());
            if (it == rules_.fields.end()) missing = true;
            else grant(it->second.hot && it->second.enabled);
        }
        // 在全部现存字段重新判权后再处理旧定义。改名或删除不是权限错误，
        // 但不能假定曾经的键等价于某个新键，也不能把已用的请求号当作新写入。
        require(!missing || q.text(5) != s.digest, "INVALID_RECEIPT");
        conflict(!missing);
        // 在线生效还要有运行快照作证。只看数据库，不足以证明对应版本已发布。
        require(q.integer(2) <= std::stoll(s.revision), "OUTCOME_UNKNOWN");
        return {q.text(0), q.text(1), std::to_string(q.integer(2)),
                q.text(3) == "online" ? "applied" : "saved"};
    }

    void persist(const ConfigSnapshot& old, const Request& req, const Proposal& next,
                 const Recorded& record, const ConfigActor& actor) const {
        // 预先生成字段清单，不在回执里保存请求正文或实际配置值。
        Json keys = Json::array();
        for (auto it = req.changes.begin(); it != req.changes.end(); ++it)
            keys.push_back(it.key());
        const auto touched = keys.dump();
        Transaction tx(db_);
        // 除内存基线外，还要在同一事务中核对磁盘上的世代、定义摘要和旧修订号。
        const auto revision = std::stoll(record.revision);
        auto update = db_.query("UPDATE metadata SET revision=? "
                                "WHERE singleton=1 AND generation=? AND digest=? AND revision=?");
        update.bind(1, revision).bind(2, old.generation).bind(3, old.digest).bind(4, revision-1).done();
        require(sqlite3_changes(db_.handle()) == 1, "STORAGE_VERSION_CHANGED");
        for (const auto& diff : next.diffs) {
            const auto key = diff.at("key").get<Text>();
            if (next.next.overrides.contains(key))
                write_override(db_, key, next.next.overrides.at(key), revision, actor.operator_id);
            else
                db_.query("DELETE FROM overrides WHERE key=?").bind(1, key).done();
        }
        db_.query("INSERT INTO receipts VALUES(?,?,?,?,?,?,?,?,'committed',?,?)")
            .bind(1, old.generation).bind(2, actor.operator_id).bind(3, req.id)
            .bind(4, record.operation).bind(5, record.request_sha).bind(6, old.digest)
            .bind(7, revision-1).bind(8, revision)
            .bind(9, Text(record.result == "saved" ? "offline" : "online")).bind(10, touched).done();
        // 全库保留最新 256 条，不是为每个用户单独保存 256 条。
        db_.exec("DELETE FROM receipts WHERE revision IN "
                 "(SELECT revision FROM receipts ORDER BY revision DESC LIMIT -1 OFFSET 256)");

        // 最后一次判权必须在内存内完成；由授权端在整个提交期间串行化权限变更。
        // 如果授权已经撤销，异常触发 Transaction 回滚上述所有修改。
        authorize(actor, true);
        tx.commit();
    }
};

} // namespace embfw::cfg
