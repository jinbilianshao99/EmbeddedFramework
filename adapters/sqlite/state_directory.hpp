// 功能：使用 Linux 文件系统管理受控目录、独占锁、暂存槽及活动清单。
// 边界：只处理文件和目录，不执行数据库事务，不根据修改时间猜测恢复路径。
#pragma once
#include "services/config_rules.hpp"
#include <cstdint>
#include <cerrno>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace embfw::cfg {
struct File {
    int fd = -1;
    File() = default;
    explicit File(int n):fd(n) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File(){ if (fd>=0) ::close(fd); }
};
// 库世代、槽位和操作编号都要彼此独立；随机源不可用时停止，不使用时间戳代替。
inline Text random_id() {
    File fd(::open("/dev/urandom",O_RDONLY|O_CLOEXEC));
    require(fd.fd>=0,"NO_ENTROPY");
    std::uint8_t data[16];
    std::size_t used=0;
    while (used<sizeof(data)) {
        const auto n=::read(fd.fd,data+used,sizeof(data)-used);
        if (n<0 && errno==EINTR) continue;
        require(n>0,"NO_ENTROPY");
        used+=static_cast<std::size_t>(n);
    }
    return LSX_LIB::Crypto::hexEncode(data,sizeof(data));
}
inline void sync_path(const Text& path) {
    File f(::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW));
    require(f.fd>=0 && fsync(f.fd)==0,"SYNC_FAILED");
}
// 目录和文件必须归当前账户私有；此检查不能防止同一账户绕过框架直接改写。
inline void secure_path(const Text& path, bool directory) {
    struct stat st {};
    require(lstat(path.c_str(),&st)==0 && st.st_uid==geteuid() &&
            !(st.st_mode & 0077) &&
            (directory ? S_ISDIR(st.st_mode) : (S_ISREG(st.st_mode) && st.st_nlink==1)),
            "STATE_PERMISSIONS");
}

// 清单最多 4 KiB。遇到短读写只推进已完成的部分；中断后重试原位置，
// 总重试数有上限。提前 EOF、零写入或其他 I/O 错误均不得继续发布。
template<class Transfer>
inline void transfer_manifest(std::size_t size, const Text& error, Transfer transfer) {
    require(size != 0 && size <= 4096, error);
    std::size_t offset = 0;
    unsigned interruptions = 0;
    while (offset < size) {
        const auto count = transfer(offset, size - offset);
        if (count < 0 && errno == EINTR && interruptions < 64) {
            ++interruptions;
            continue;
        }
        require(count > 0 && static_cast<std::size_t>(count) <= size - offset, error);
        offset += static_cast<std::size_t>(count);
    }
}

struct State {
    Text root;
    File owner;

    explicit State(const ConfigOptions& opts) {
        require(!opts.directory.empty() && opts.directory.find('\0')==Text::npos &&
                token(opts.device_id) && token(opts.bundle_id),"INVALID_ID_OR_DIRECTORY");
        Text requested = opts.directory;
        while (requested.size()>1 && requested.back()=='/') requested.pop_back();
        if (opts.provision) {
            require(opts.writable,"PROVISION_NOT_ALLOWED");
            require(::mkdir(requested.c_str(),0700)==0 || errno==EEXIST,"STATE_CREATE_FAILED");
        }
        secure_path(requested,true);
        std::unique_ptr<char,decltype(&std::free)> path(realpath(requested.c_str(),nullptr),std::free);
        require(bool(path),"STATE_MISSING");
        root=path.get();
        // 锁固定在根目录，不跟随数据库槽位切换。即便只读，也不得绕过进程排他锁。
        const auto lockpath=root+"/owner.lock";
        if (opts.provision) {
            auto close_dir=[](DIR* d){ closedir(d); };
            std::unique_ptr<DIR,decltype(close_dir)> dir(opendir(root.c_str()),close_dir);
            require(bool(dir),"STATE_UNREADABLE");
            errno=0;
            while (auto* entry=readdir(dir.get())) {
                const Text name(entry->d_name);
                require(name=="." || name=="..","STATE_NOT_EMPTY");
            }
            require(errno==0,"STATE_UNREADABLE");
        }
        owner.fd=::open(lockpath.c_str(),O_CLOEXEC|O_NOFOLLOW|
                        (opts.provision ? O_RDWR|O_CREAT|O_EXCL : O_RDONLY),0600);
        require(owner.fd>=0,"LOCK_UNAVAILABLE");
        secure_path(lockpath,false);
        require(flock(owner.fd,LOCK_EX|LOCK_NB)==0,"STATE_LOCKED");
        if (opts.provision) {
            require(fsync(owner.fd)==0,"SYNC_FAILED");
            sync_path(root);
            sync_path(root+"/..");
        }
    }

    Text slot_path(const Json& manifest) const {
        auto slot=manifest.at("slot").get<Text>();
        require(slot.rfind("slot-",0)==0 && hex(slot.substr(5),32),"BAD_SLOT");
        return root+"/"+slot;
    }
    Json read_manifest() const {
        auto path=root+"/current.json";
        secure_path(path,false);
        File f(::open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW));
        struct stat st {};
        require(f.fd>=0 && fstat(f.fd,&st)==0 && st.st_size>0 && st.st_size<=4096,"BAD_MANIFEST");
        Text data(static_cast<std::size_t>(st.st_size),'\0');
        transfer_manifest(data.size(), "BAD_MANIFEST", [&](std::size_t offset, std::size_t remaining) {
            return ::read(f.fd, data.data() + offset, remaining);
        });
        auto m=Json::parse(data,nullptr,false);
        require(m.is_object() && m.dump()==data,"BAD_MANIFEST");
        return m;
    }
    // 为备份和日志预留空间；这是预检，不能排除后续实际写入仍遇到空间不足。
    void stage(const Json& manifest,std::uint64_t expected_bytes=0) const {
        struct statvfs vfs {};
        require(statvfs(root.c_str(),&vfs)==0 &&
                std::uint64_t(vfs.f_bavail)*vfs.f_frsize >= expected_bytes*2+262144,
                "NO_STAGING_SPACE");
        const auto dir=slot_path(manifest);
        require(mkdir(dir.c_str(),0700)==0,"STAGING_CREATE_FAILED");
        File db(::open((dir+"/config.db").c_str(),O_CREAT|O_EXCL|O_CLOEXEC|O_RDWR,0600));
        require(db.fd>=0,"STAGING_CREATE_FAILED");
    }
    void publish(const Json& manifest) const {
        // 先同步候选库及目录，再同步临时清单；只有同目录 rename 成功才切换活动槽。
        // 最后的目录同步同样必要。介质真实断电行为仍需上板验证。
        auto dir=slot_path(manifest);
        sync_path(dir+"/config.db");
        sync_path(dir);
        const Text temp=root+"/pending-"+random_id();
        File f(::open(temp.c_str(),O_CREAT|O_EXCL|O_CLOEXEC|O_WRONLY,0600));
        auto data=manifest.dump();
        require(f.fd>=0,"MANIFEST_WRITE_FAILED");
        transfer_manifest(data.size(), "MANIFEST_WRITE_FAILED", [&](std::size_t offset, std::size_t remaining) {
            return ::write(f.fd, data.data() + offset, remaining);
        });
        require(fsync(f.fd)==0,"MANIFEST_WRITE_FAILED");
        sync_path(root);
        require(::rename(temp.c_str(),(root+"/current.json").c_str())==0,"SWITCH_FAILED");
        sync_path(root);
    }
};

} // namespace embfw::cfg
