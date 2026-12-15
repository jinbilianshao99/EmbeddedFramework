// 功能：执行初次置备后的结果呈现，以及停服后单项 set / reset 修改。
// 职责：只转换命令行输入；值域、权限、版本和原子写入统一由 ConfigStore 核验。
#include "app/flow.hpp"
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace embfw::app {
namespace {
using Json = nlohmann::json;

// 每次人工修改使用独立的回执编号；没有可靠随机源则不发起修改。
std::string request_id() {
    std::array<unsigned char,16> bytes{};
    std::ifstream random("/dev/urandom", std::ios::binary);
    if (!random.read(reinterpret_cast<char*>(bytes.data()), bytes.size()))
        throw std::runtime_error("无法生成本次请求标识，未提交修改");
    constexpr char hex[] = "0123456789abcdef";
    std::string id = "cli-";
    for (const auto b : bytes) { id += hex[b >> 4]; id += hex[b & 15]; }
    return id;
}

Json parse_value(const Json& old, const std::string& text) {
    if (old.is_string()) return text;
    if (old.is_boolean()) {
        if (text == "true" || text == "false") return text == "true";
        throw std::invalid_argument("开关须为 true 或 false");
    }
    // 当前数值定义支持整步或半步。先限制十进制文本，再解析 JSON，
    // 防止浮点舍入把带尾数的非法输入悄悄变成合法值；不在此推断业务量程。
    const auto dot = text.find('.');
    if (!old.is_number() || text.size() > 24 ||
        text.find_first_not_of("-0123456789.") != std::string::npos ||
        (dot != std::string::npos && (old.is_number_integer() ||
            text.find('.', dot + 1) != std::string::npos ||
            text.substr(dot + 1).find_first_not_of("0", 1) != std::string::npos ||
            dot + 1 >= text.size() || (text[dot + 1] != '0' && text[dot + 1] != '5'))))
        throw std::invalid_argument("数值格式或步长不正确，整数不带小数点");
    Json v = Json::parse(text, nullptr, false);
    if (!v.is_number()) throw std::invalid_argument("无效数值");
    return v;
}

int change(ConfigStore& config, const Arguments& a) {
    const auto actor = config.local_actor();
    const auto snap = config.snapshot();
    if (!snap->values.contains(a.key)) throw std::invalid_argument("未知配置键");
    Json operation = {{"key", a.key}, {"op", a.verb}};
    if (a.verb == "set") operation["value"] = parse_value(snap->values.at(a.key), a.value);
    const Json request = {{"request_id", request_id()}, {"base", snap->base()},
                          {"changes", Json::array({operation})}};
    // 预览不占锁，commit 会重新核对基线和操作者；不能把预览当成生效凭证。
    auto result = config.validate(actor, request);
    if (result.status == 200) result = config.commit(actor, request);
    result.body["request_id"] = request.at("request_id");
    if (result.status != 200) {
        std::cerr << result.body.dump() << '\n';
        return 2;
    }
    std::cout << result.body.dump() << '\n';
    return 0;
}

} // namespace

int maintenance(const Arguments& a, const std::string& product_id, ConfigStore& store) {
    if (a.verb != "init") return change(store, a);
    // 到这里，构造 ConfigStore 已成功完成显式初装；不能重复创建库。
    const auto snap = store.snapshot();
    std::cout << Json{{"result", "provisioned"}, {"product_id", product_id},
                      {"device_id", a.device}, {"display_name", snap->display_name},
                      {"revision", snap->revision}}.dump() << '\n';
    return 0;
}
} // namespace embfw::app
