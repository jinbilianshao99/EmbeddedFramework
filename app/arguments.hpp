// 功能：把 init、status、run、set、reset 参数转成应用内部的 Arguments。
// 职责：仅校验命令格式和选项组合，不开库、不启动服务，不判断业务字段权限。
#pragma once

#include <charconv>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace embfw::app {
struct Arguments {
    std::string verb, state, device, key, value;
    int samples = 0;
    int port = 0;
    std::string tls, ui;
    bool trust_clock = false, allow_writes = false;
};

// 必须完整解析，不能把 20ms 或 20abc 当作 20。
inline int positive(const std::string& input, int limit) {
    int n = 0;
    const auto end = input.data() + input.size();
    const auto result = std::from_chars(input.data(), end, n);
    if (result.ec != std::errc() || result.ptr != end || n <= 0 || n > limit)
        throw std::invalid_argument("需要范围内的正整数");
    return n;
}

inline Arguments parse(int argc, char** argv) {
    Arguments out;
    out.verb = argv[1];
    // 按命令构造白名单。解析时逐项删除，未知选项和重复选项都不接受。
    std::set<std::string> allowed{"--state", "--device"};
    if (out.verb == "run") {
        allowed.insert("--samples");
#ifdef EMBFW_WEB
        allowed.insert({"--web-demo", "--tls-dir", "--ui-dir", "--trust-demo-clock", "--allow-demo-write"});
#endif
    } else if (out.verb == "set" || out.verb == "reset") {
        allowed.insert("--key");
        if (out.verb == "set") allowed.insert("--value");
    } else if (out.verb != "status" && out.verb != "init") {
        throw std::invalid_argument("未知命令，请查看 --help");
    }
    std::map<std::string, std::string> opts;
    for (int i = 2; i < argc; ++i) {
        const std::string k = argv[i];
        if (!allowed.erase(k)) throw std::invalid_argument("不支持或重复的选项，请查看 --help");
        if (k == "--trust-demo-clock" || k == "--allow-demo-write") opts[k] = "1";
        else {
            if (++i >= argc || !*argv[i]) throw std::invalid_argument("选项缺少值");
            opts[k] = argv[i];
        }
    }
    auto required = [&](const std::string& k) {
        if (!opts.count(k)) throw std::invalid_argument("缺少 " + k);
        return opts.at(k);
    };
    out.state = required("--state");
    out.device = required("--device");
    if (out.verb == "set" || out.verb == "reset") out.key = required("--key");
    if (out.verb == "set") out.value = required("--value");
    if (opts.count("--samples")) out.samples = positive(opts.at("--samples"), 100000000);
    // 一旦使用任何 Web 选项，必须同时提交完整的本机演示参数和时钟确认。
    if (opts.count("--web-demo") || opts.count("--tls-dir") || opts.count("--ui-dir") ||
        opts.count("--trust-demo-clock") || opts.count("--allow-demo-write")) {
        out.port = positive(required("--web-demo"), 65535);
        if (out.port < 1024) throw std::invalid_argument("演示仅允许非特权端口 1024 至 65535");
        out.tls = required("--tls-dir");
        out.ui = required("--ui-dir");
        out.trust_clock = opts.count("--trust-demo-clock");
        out.allow_writes = opts.count("--allow-demo-write");
        if (!out.trust_clock) throw std::invalid_argument("未确认演示时钟，拒绝开启网络入口");
    }
    return out;
}
} // namespace embfw::app
