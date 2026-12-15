// 功能：命令行进程入口，负责帮助、文件权限掩码、退出信号与统一异常处理。
// 职责：把解析后的参数交给 application.cpp；信号处理器只置位，不在其中释放资源。
#include "app/flow.hpp"
#include <csignal>
#include <iostream>
#include <sys/stat.h>

namespace embfw::app {
namespace {
volatile std::sig_atomic_t stopping = 0;
void on_signal(int) { stopping = 1; }

void help(const std::string& program) {
    std::cout << "Embedded Linux C++ Framework " EMBFW_VERSION " | 通信开发骨架，非生产部署\n"
              << "用法: " << program << " 命令 --state 设备目录 --device 设备ID [选项]\n"
              << "  init     首次置备，拒绝重复初始化\n"
              << "  status   输出一次状态及当前配置\n"
              << "  run      持续输出状态，--samples N 限制输出次数，Ctrl+C 停止\n"
              << "  set      停服后修改一个参数：--key 完整键 --value 新值\n"
              << "  reset    停服后恢复跟随出厂值：--key 完整键\n"
#ifdef EMBFW_WEB
              << "  run 可选：--web-demo 8443 --tls-dir 证书目录 --ui-dir 网页目录\n"
              << "            --trust-demo-clock [--allow-demo-write] 仅回环演示\n"
#else
              << "此构建不含 Web。\n"
#endif
              << "首次运行：\n  " << program << " init --state ./demo-state --device demo001\n"
              << "  " << program << " status --state ./demo-state --device demo001\n";
}

} // namespace
} // namespace embfw::app

int main(int argc, char** argv) {
    using namespace embfw::app;
    if (argc < 2 || (argc == 2 && std::string(argv[1]) == "--help")) {
        help(argv[0]);
        return argc < 2 ? 1 : 0;
    }
    ::umask(0077);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);
    try {
        return run(parse(argc, argv), stopping);
    } catch (const std::exception& e) {
        std::cerr << "操作未完成：" << e.what() << '\n';
        return 1;
    }
}
