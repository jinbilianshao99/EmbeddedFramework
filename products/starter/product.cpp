// 功能：空项目的唯一组合入口，生成新项目后从这里声明名称、配置和模块。
// 职责：只描述装配关系，不在这里执行采集；适配器构造也应避免打开设备或发包。
#include "app/product.hpp"
#include "link_port.hpp"

namespace embfw {
Product compose(ProductPorts ports) {
    Product p;
    // TODO 1: 新产品先定稳定 ID 和出厂名。现场改名只改 project.display_name。
    p.config.product_id = "starter";
    p.config.default_name = "通信项目";

    // TODO 2: 在这里声明项目自己的 Field。业务启动后才能读取配置快照；
    //         不在 compose() 打开设备、网络或数据库（init/set 也会经过这里）。

    // TODO 3: 按板级装配替换 NoLink。默认不打开接口、不收发、不伪造链路。
    p.modules.push_back(project_link::module(std::make_unique<comm::NoLink>(),
                                             ports.revision, "main"));

    // TODO 4: 在自己的目录中添加协议编解码与应用策略，按需注册模块。
    return p;
}
} // namespace embfw
