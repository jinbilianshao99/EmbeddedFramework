// 功能：提供配置字段、快照、身份、迁移与读写接口，供产品和授权入口复用。
// 接入提示：新增参数请在产品的 ConfigSpec 中登记，不要直接改 SQLite 或在此处加入业务分支。
#pragma once

#include <Http/json.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace embfw {

// 通用键为 模块.实例.字段；项目级键用 project.字段。project.display_name 自动登记。
struct Field {
    std::string key, label, unit, type; // number（整步或半步）、integer、boolean、string
    nlohmann::json default_value;
    double min = 0, max = 0, step = 1;
    bool hot = false; // 只为不触发外设操作、能随快照一起替换的参数开启
    std::string description;
    bool enabled = true;
    std::string group; // 非空时同组全部字段必须出现在同一批请求里
    std::size_t max_bytes = 96; // UTF-8 字节数，不是汉字个数
    bool maintainer_read = true;
    bool maintainer_preview = true; // 还需可读、已启用并支持热更新
};

struct ConfigSpec {
    std::string product_id, default_name; // 固定身份与可覆盖出厂名称是两件事
    std::vector<Field> fields;
    unsigned version = 1;
    // 跨字段校验应为纯内存函数：通过时返回空串，否则返回出错字段的完整键。
    std::function<std::string(const nlohmann::json&)> constraint;
    std::string constraint_id; // 规则变化时同步更新，参与定义摘要
};

struct ConfigOptions {
    std::string directory, device_id;
    bool provision = false; // 仅用于显式初装；普通开库绝不隐式创建
    bool writable = false;  // 仅用于获准写入的介质或隔离的主机测试
    bool offline = false;   // 停服维护：成功只代表已存储，不表示运行中的服务已经切换
    std::string bundle_id = "dev-v1"; // 构建或部署提供的程序与资源配对标识
};

struct ConfigActor {
    std::string operator_id, role; // 可信入口赋予的稳定操作者 ID，角色为 admin 或 maintainer
    // 工作线程会再次调用。不得阻塞、访问数据库或网络、重入提交或回执查询。
    std::function<bool()> authorized;
};

struct ConfigSnapshot {
    std::string generation, digest, revision, display_name;
    nlohmann::json values;      // 全量有效值，按完整键读取
    nlohmann::json overrides;   // 只有明确固定的现场值；不存在表示跟随默认
    // 世代、摘要和修订必须一起回传。不要自行递增，也不要将大整数转成浮点数。
    nlohmann::json base() const {
        return {{"generation",generation},{"digest",digest},{"revision",revision}};
    }
};

struct ConfigResult {
    int status; // 类 HTTP 状态码；200 表示请求成功，具体结果由 body 描述
    nlohmann::json body;
};

// 只供离线可信迁移：删除字段需显式指定空目标；键、类型与单位都不变则无需规则。
// 转换函数应拒绝精度丢失，不能静默截断或清除现场值。
struct Migration {
    std::string from, to;
    std::function<nlohmann::json(const nlohmann::json&)> convert;
};

class ConfigStore {
public:
    // 构造时取得状态目录独占锁；开库失败抛出 std::runtime_error。
    ConfigStore(ConfigSpec spec, ConfigOptions options);
    ~ConfigStore();
    ConfigStore(const ConfigStore&) = delete;
    ConfigStore& operator=(const ConfigStore&) = delete;

    // 业务在每轮采样开始时只取一次，整轮使用同一份不可变配置。
    std::shared_ptr<const ConfigSnapshot> snapshot() const;
    bool writable() const;
    std::string reason() const; // 可写时返回空字符串
    ConfigActor local_actor() const; // 仅停服维护可用，按置备时的系统 UID 核对

    // 不得向不可信客户端返回原始快照；对外只使用已判权的字段列表。
    // {base, persisted_revision, running_revision, items:[{key,type,label,description,
    // unit,min,max,step,max_bytes,value,default,overridden,enabled,writable,previewable,hot}]}
    ConfigResult list(const ConfigActor&) const;
    // 预览与提交采用同一格式。预览不落库，也不为以后提交保留版本。
    // {request_id,base:{generation,digest,revision},changes:[{key,op:"set",value}|{key,op:"reset"}]}
    ConfigResult validate(const ConfigActor&, const nlohmann::json& request) const;
    ConfigResult commit(const ConfigActor&, const nlohmann::json& request);
    // 结果不明时按原身份和请求编号查询；回执可能已淘汰，查无记录不能证明写入失败。
    ConfigResult receipt(const ConfigActor&, const std::string& generation,
                         const std::string& request_id) const;
    // 调用前先销毁占用同一路径的 ConfigStore。使用当前配对清单和已确认的基线，
    // 不能指定任意数据库路径。恢复会换世代，因此旧客户端必须重新读取配置。
    static ConfigResult upgrade(ConfigOptions current, ConfigSpec from, ConfigSpec to,
                                std::string target_bundle, const nlohmann::json& expected_base,
                                const std::vector<Migration>& plan);
    static ConfigResult restore_previous(ConfigOptions current, ConfigSpec from, ConfigSpec previous,
                                         std::string previous_bundle, const nlohmann::json& expected_base);
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace embfw
