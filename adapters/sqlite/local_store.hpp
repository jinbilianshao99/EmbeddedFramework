// 功能：封装 SQLite 连接、预编译语句、类型绑定、在线备份与事务回滚。
// 边界：不解释业务字段，不自动创建数据库，不管理进程锁或工作线程。
#pragma once
#include "adapters/sqlite/state_directory.hpp"
#include <sqlite3.h>

namespace embfw::cfg {
inline void sql_ok(int rc) {
    if (rc==SQLITE_OK) return;
    check(rc!=SQLITE_BUSY && rc!=SQLITE_LOCKED,503,"DATABASE_BUSY","数据库正在使用，请稍后再试。");
    require(rc!=SQLITE_FULL,"STORAGE_FULL");
    require(rc!=SQLITE_READONLY,"STORAGE_READ_ONLY");
    require(false,"STORAGE_ERROR");
}

// 语句退出作用域时自动释放；文本绑定要求 SQLite 复制内容，不借用临时字符串。
class Statement {
    sqlite3_stmt* q_ = nullptr;
public:
    Statement(sqlite3* conn, const char* sql) {
        sql_ok(sqlite3_prepare_v2(conn,sql,-1,&q_,nullptr));
    }
    Statement(const Statement&)=delete;
    Statement& operator=(const Statement&)=delete;
    ~Statement(){sqlite3_finalize(q_);}
    Statement& bind(int index,const Text& value) {
        sql_ok(sqlite3_bind_text(q_,index,value.c_str(),int(value.size()),SQLITE_TRANSIENT));
        return *this;
    }
    Statement& bind(int index,std::int64_t value) {
        sql_ok(sqlite3_bind_int64(q_,index,value));
        return *this;
    }
    bool row() {
        int rc=sqlite3_step(q_);
        if (rc==SQLITE_ROW) return true;
        if (rc!=SQLITE_DONE) sql_ok(rc);
        return false;
    }
    void done(){require(!row(),"UNEXPECTED_ROW");}
    Text text(int col=0) const {
        require(sqlite3_column_type(q_,col)==SQLITE_TEXT,"INVALID_COLUMN_TYPE");
        const auto* val=sqlite3_column_text(q_,col);
        require(val!=nullptr,"NULL_COLUMN");
        return Text(reinterpret_cast<const char*>(val),sqlite3_column_bytes(q_,col));
    }
    std::int64_t integer(int col=0) const {
        require(sqlite3_column_type(q_,col)==SQLITE_INTEGER,"INVALID_COLUMN_TYPE");
        return sqlite3_column_int64(q_,col);
    }
};

class DB {
    std::unique_ptr<sqlite3,decltype(&sqlite3_close_v2)> db_{nullptr,sqlite3_close_v2};
public:
    DB(const Text& dir, bool writable) {
        const auto file=dir+"/config.db";
        secure_path(dir,true);
        secure_path(file,false);
        if (!writable) {
            // 存在非空事务日志时可能需要恢复，不能把这样的库当作已确认的只读快照。
            for (const auto suffix : {"-wal","-journal"}) {
                struct stat st {};
                require(lstat((file+suffix).c_str(),&st)==0 ? st.st_size==0 : errno==ENOENT,
                        "READ_ONLY_RECOVERY_REQUIRED");
            }
        }
        sqlite3* raw=nullptr;
        int flags=(writable?SQLITE_OPEN_READWRITE:SQLITE_OPEN_READONLY)|SQLITE_OPEN_FULLMUTEX;
#ifdef SQLITE_OPEN_NOFOLLOW
        flags |= SQLITE_OPEN_NOFOLLOW;
#endif
        const auto rc=sqlite3_open_v2(file.c_str(),&raw,flags,nullptr); // 不使用 CREATE，已置备的库丢失时禁止隐式重建
        db_.reset(raw);
        sql_ok(rc);
        require(sqlite3_threadsafe()!=0,"UNSUPPORTED_DATABASE");
        require(!writable || sqlite3_db_readonly(raw,"main")==0,"STORAGE_READ_ONLY");
        // 只限制数据库锁竞争的等待，不保证闪存同步或完整事务在 250 ms 内结束。
        sql_ok(sqlite3_busy_timeout(raw,250));
        sqlite3_limit(raw,SQLITE_LIMIT_LENGTH,131072);
        exec("PRAGMA trusted_schema=OFF;PRAGMA foreign_keys=ON;PRAGMA synchronous=FULL;"
             "PRAGMA cache_size=-512;PRAGMA temp_store=MEMORY;");
        if (!writable) exec("PRAGMA query_only=ON;");
        require(value("PRAGMA foreign_keys")==1 && value("PRAGMA synchronous")==2 &&
                value("PRAGMA busy_timeout")==250 && value("PRAGMA query_only")==!writable,
                "UNSAFE_DATABASE_MODE");
        auto q=query("PRAGMA journal_mode");
        require(q.row() && q.text()=="delete","UNSUPPORTED_JOURNAL_MODE");
    }
    sqlite3* handle() const { return db_.get(); }
    Statement query(const char* sql) const { return Statement(handle(),sql); }
    std::int64_t value(const char* sql) const {
        auto q=query(sql);
        require(q.row(),"MISSING_ROW");
        return q.integer();
    }
    void exec(const char* sql) const { sql_ok(sqlite3_exec(handle(),sql,nullptr,nullptr,nullptr)); }
    // 对已打开的源库使用 SQLite 备份接口，不能只复制主文件而忽略事务状态。
    void copy_from(const DB& src) const {
        auto* job=sqlite3_backup_init(handle(),"main",src.handle(),"main");
        require(job!=nullptr,"BACKUP_INIT_FAILED");
        const int rc=sqlite3_backup_step(job,-1);
        sql_ok(sqlite3_backup_finish(job));
        require(rc==SQLITE_DONE,"BACKUP_FAILED");
    }
    void inspect() const {
        auto check=query("PRAGMA integrity_check(1)");
        require(check.row() && check.text()=="ok" && !query("PRAGMA foreign_key_check").row(),
                "DATABASE_DAMAGED");
        require(value("SELECT count(*) FROM sqlite_schema WHERE type IN ('trigger','view')")==0,
                "UNEXPECTED_SCHEMA");
    }
};

// 写事务获得保留锁后才核对基线。未提交则在析构时尽力回滚；
// COMMIT 失败不能证明数据没有持久化，调用方应暂停写入并核对。
struct Transaction {
    const DB& db;
    bool done=false;
    explicit Transaction(const DB& d) : db(d) { db.exec("BEGIN IMMEDIATE"); }
    Transaction(const Transaction&)=delete;
    ~Transaction(){if(!done) sqlite3_exec(db.handle(),"ROLLBACK",nullptr,nullptr,nullptr);}
    void commit(){
        const int rc=sqlite3_exec(db.handle(),"COMMIT",nullptr,nullptr,nullptr);
        require(rc==SQLITE_OK,"OUTCOME_UNKNOWN");
        done=true;
    }
};
} // namespace embfw::cfg
