// 功能：声明命令分派、离线维护、运行会话和本机状态输出之间的内部接口。
// 职责：只借用已有对象；这里不是产品 SDK。新产品通过 product.hpp 接入，不依赖本文件。
#pragma once

#include "app/arguments.hpp"
#include "app/product.hpp"
#include <csignal>

namespace embfw::app {

// 信号处理器只设置标志。对象的停机和释放留给正常执行流。
int run(const Arguments& args, const volatile std::sig_atomic_t& stopping);

// 调用者已按命令独占打开正确的配置目录，下面的函数不会启动驱动。
int maintenance(const Arguments& args, const std::string& product_id, ConfigStore& store);

// 会话期间，应用组合根必须比所有采样回调和 Web 处理线程活得更久。
int run_session(const Arguments& args, const std::string& product_id,
                Runtime& runtime, ConfigStore& store, const volatile std::sig_atomic_t& stopping);

// 每个命令行会话一个报告对象。日志游标只在同一次运行中推进，不能跨重启复用。
class ConsoleReport {
public:
    nlohmann::json next(const std::string& product_id, const Arguments& args,
                        Runtime& runtime, const ConfigStore& store);
private:
    std::string log_cursor_;
};

} // namespace embfw::app
