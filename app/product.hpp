// 功能：定义产品组合清单和框架提供给产品的受限回调。
// 职责：产品声明配置和模块；应用统一处理配置持久化、模块装配及运行期资源。
#pragma once

#include "sdk/config.hpp"
#include "sdk/runtime.hpp"

namespace embfw {

// 每个产品只需返回定义，不持有数据库连接；实际存储由 application.cpp 创建。
struct Product {
    ConfigSpec config;
    std::vector<ModuleSpec> modules;
};
struct ProductPorts {
    std::function<std::string()> revision;
    std::function<void(const std::string&, RuntimeEvent)> log;
    // 在 compose() 中捕获此回调，进入运行阶段才调用。一次业务操作只取一份快照，
    // 既读 values 也读其 revision，避免并发更新让不同版本的数据混在一起。
    std::function<std::shared_ptr<const ConfigSnapshot>()> snapshot;
};

// 每个可执行文件只链接一个产品的 compose()，不扫描插件，也不依赖全局注册顺序。
Product compose(ProductPorts ports);

} // namespace embfw
