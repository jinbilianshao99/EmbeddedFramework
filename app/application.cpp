// 功能：应用组合根。把产品声明、Linux 探针、配置服务和运行时装配成一个进程。
// 职责：在触碰状态目录前检查模块定义，明确只读/维护模式及对象寿命，不处理具体业务。
#include "app/flow.hpp"
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

namespace embfw::app {
namespace {

// 这是开发骨架的配置配对标识，不是 --help 显示的软件版本。
// 0.3.0 只重构职责，保留 0.2.0 既有目录；改变定义或部署配对需显式迁移。
constexpr char compatible_bundle[] = "skeleton-0.2.0";

void check_bindings(const Product& product) {
    // 页面只能绑定已注册、已启用的数值型阈值/目标，不能拿同名字符串充数。
    const auto& fields = product.config.fields;
    for (const auto& module : product.modules) {
        for (const auto& key : module.config_keys) {
            const auto matches = [&](const Field& f) {
                return f.key == key && f.enabled && (f.type == "number" || f.type == "integer");
            };
            if (std::none_of(fields.begin(), fields.end(), matches))
                throw std::runtime_error("未注册数值型配置引用：" + key);
        }
    }
}

void register_module(Runtime& runtime, ModuleSpec spec) {
    if (const auto e = runtime.add(std::move(spec)))
        throw std::runtime_error(e.code + ": " + e.subject + " " + e.hint);
}

ConfigOptions storage_options(const Arguments& a) {
    ConfigOptions opt;
    opt.directory = a.state;
    opt.device_id = a.device;
    opt.provision = a.verb == "init";
    opt.offline = opt.provision || a.verb == "set" || a.verb == "reset";
    opt.writable = opt.offline || a.allow_writes;
    opt.bundle_id = compatible_bundle;
    return opt;
}

} // namespace

int run(const Arguments& a, const volatile std::sig_atomic_t& stopping) {
    // 局部对象按声明的逆序析构：异常退出时，Runtime 先排空回调，再销毁配置服务。
    // 捕获的是 store 变量本身的引用，不是此时仍为空的指针副本。
    std::unique_ptr<ConfigStore> store;
    Runtime runtime;
    const auto snapshot = [&store] {
        if (!store) throw std::logic_error("配置快照在组合阶段尚不可用，请在运行回调中读取");
        return store->snapshot();
    };
    auto product = compose({[snapshot] { return snapshot()->revision; },
                            [&runtime](const std::string& mod, RuntimeEvent event) {
                                runtime.log(mod, event);
                            },
                            snapshot});
    check_bindings(product);
    register_module(runtime, linux_status(a.state));
    for (auto& module : product.modules) register_module(runtime, std::move(module));

    const auto id = product.config.product_id;
    const auto options = storage_options(a);
    store = std::make_unique<ConfigStore>(std::move(product.config), options);
    if (options.offline) return maintenance(a, id, *store);
    return run_session(a, id, runtime, *store, stopping);
}
} // namespace embfw::app
