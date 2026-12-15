// 功能：验证模块准入、依赖、批次校验、权限、日志、调度停机和 Linux 指标。
// 职责：用内存模块和临时文件覆盖异常分支，区分主机验证与实际板卡验收。
#include "sdk/runtime.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace {
using namespace embfw;
using namespace std::chrono_literals;
const RuntimeScope all{"owner", "session", "1", {"*"}};
const RuntimeScope left{"reader", "session", "2", {"probe.left"}};

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error( \
    std::to_string(__LINE__) + ": " #expr); } while (false)

ModuleSpec sensor(std::string id = "probe.left", double n = 42) {
    ModuleSpec s;
    s.module = id;
    s.label = "测点";
    MetricDef m;
    m.id = id + ".voltage";
    m.type = "number";
    m.label = "信号";
    m.unit = "mV";
    m.threshold_key = id + ".line";
    s.config_keys.insert(m.threshold_key);
    s.metrics.push_back(m);
    s.sample = [m, n] { return std::vector<Reading>{{m.id, n, "ok", {}, "2"}}; };
    return s;
}

void validation() {
    Runtime r;
    auto bad = [&](const std::string& name, auto tweak) {
        auto s = sensor();
        tweak(s);
        CHECK(r.add(std::move(s)).code == name);
    };
    bad("invalid_module", [](auto& s){ s.module = "probe"; });
    bad("invalid_module", [](auto& s){ s.module = "probe.B"; });
    bad("invalid_module", [](auto& s){ s.module = "project.main"; });
    bad("invalid_module", [](auto& s){ s.description = "\xed\xa0\x80"; });
    bad("invalid_module", [](auto& s){ s.description = "\xf4\x90\x80\x80"; });
    bad("invalid_module", [](auto& s){ s.description = "<script>"; });
    bad("incompatible_contract", [](auto& s){ s.major = 4; });
    bad("invalid_metric", [](auto& s){ s.metrics[0].id = "probe.right.voltage"; });
    bad("invalid_metric", [](auto& s){ s.metrics.push_back(s.metrics[0]); });
    bad("invalid_metric_type", [](auto& s){ s.metrics[0].type = "text"; });
    bad("invalid_metric_type", [](auto& s){ s.metrics[0].maximum = -std::numeric_limits<double>::infinity(); });
    bad("invalid_widget", [](auto& s){ s.metrics[0].widget = "unknown"; });
    bad("invalid_widget", [](auto& s){ s.config_keys.clear(); });
    bad("invalid_binding", [](auto& s){ s.config_keys.insert("probe.right.line"); });
    bad("invalid_contract", [](auto& s){ s.sample = {}; });
    bad("invalid_contract", [](auto& s){ s.interval_ms = 0; });
    bad("invalid_contract", [](auto& s){ s.metrics.resize(17); });
    bad("invalid_dependency", [](auto& s){ s.requires_modules = {"missing"}; });
    bad("budget_exceeded", [](auto& s){ s.budget_bytes = std::size_t(-1); });
    CHECK(!r.add(sensor()));
    CHECK(r.add(sensor()).code == "duplicate_module");

    RuntimeLimits limits;
    limits.budget_bytes = 8191;
    Runtime b(limits);
    CHECK(!b.add(sensor()));
    CHECK(b.add(sensor("probe.right")).code == "budget_exceeded");
    limits.log_entries = 0;
    Runtime broken(limits);
    CHECK(broken.add(sensor()).code == "invalid_limits");
    CHECK(broken.start().code == "invalid_limits");
    CHECK(broken.logs(all).error == "unavailable");
}

void graph() {
    int hits = 0;
    auto a = sensor();
    auto b = sensor("probe.right");
    a.probe = [&]{ ++hits; return ""; };
    a.requires_modules = {"probe.right"};
    Runtime missing;
    CHECK(!missing.add(a));
    CHECK(missing.start().code == "missing_dependency");
    b.optional_modules = {a.module};
    Runtime loop;
    CHECK(!loop.add(b) && !loop.add(a));
    CHECK(loop.start().code == "dependency_cycle");
    CHECK(!hits);

    // 多个节点指向同一块被板级配置禁用的可选设备：不探测、不入栈、不误报依赖环。
    auto denied = sensor("probe.disabled");
    denied.required = false;
    denied.board_allowed = false;
    denied.probe = [&]{ ++hits; return ""; };
    denied.optional_modules = {"probe.left"};
    auto first = sensor();
    auto second = sensor("probe.right");
    first.optional_modules = second.optional_modules = {denied.module};
    Runtime skip;
    CHECK(!skip.add(denied) && !skip.add(first) && !skip.add(second));
    CHECK(!skip.start() && !hits && skip.capabilities(all).size() == 2);
    skip.stop();
    first.optional_modules.clear();
    first.requires_modules = {denied.module};
    Runtime required;
    CHECK(!required.add(denied) && !required.add(first));
    CHECK(required.start().code == "missing_dependency" && !hits);

    Runtime failed;
    std::vector<std::string> order;
    auto phase = [&](std::string name, bool fail = false) {
        return [&, name, fail]{
            order.push_back(name);
            if (fail) throw std::runtime_error("not for logging");
            return "";
        };
    };
    b.optional_modules.clear();
    for (auto* s : {&a, &b}) {
        std::string id = s->module;
        s->probe = phase(id + ".probe");
        s->prepare = phase(id + ".prepare");
        s->start = phase(id + ".start", s == &a);
        s->stop = phase(id + ".stop", true);
        s->release = phase(id + ".release");
    }
    CHECK(!failed.add(a) && !failed.add(b));
    const auto e = failed.start();
    CHECK(e.code == "driver_error" && e.subject == a.module);
    CHECK((order == std::vector<std::string>{
        "probe.right.probe","probe.right.prepare","probe.right.start",
        "probe.left.probe","probe.left.prepare","probe.left.start",
        "probe.left.release","probe.right.stop","probe.right.release"}));
    auto size = order.size();
    failed.stop();
    CHECK(order.size() == size);
    CHECK(failed.status(all).empty());
    CHECK(failed.start().code == "sealed");
}

void scopes() {
    Runtime r;
    auto one = sensor();
    one.requires_modules = {"probe.right"};
    one.optional_modules = {"probe.absent"};
    CHECK(!r.add(one));
    CHECK(!r.add(sensor("probe.right", 5.25)));
    CHECK(!r.start());
    CHECK(r.add(sensor("probe.also")).code == "sealed");
    auto values = r.status(all);
    CHECK(values.size() == 2);
    CHECK(values[0].id == "probe.right.voltage" && std::get<double>(values[0].value) == 5.25);
    CHECK(values[1].id == "probe.left.voltage" && std::get<double>(values[1].value) == 42);
    CHECK(values[1].config_revision == "2" && values[1].sample_revision == "1");
    auto caps = r.capabilities(left);
    CHECK(caps.size() == 1 && caps[0].module == "probe.left");
    CHECK(caps[0].id == "probe.left.status");
    CHECK(caps[0].dependencies.empty() && r.capabilities(all)[1].dependencies.size() == 1);
    CHECK(r.status(left).size() == 1 && r.status(left)[0].id == "probe.left.voltage");
    RuntimeScope denied = all;
    denied.session.clear();
    CHECK(r.capabilities(denied).empty() && r.status(denied).empty());
    CHECK(r.logs(denied).error == "invalid_filter");
    CHECK(r.drain_hints().items.size() == 2);
    CHECK(r.drain_hints().items.empty());
    r.stop();
    CHECK(r.status(all).empty());
}

void degradation() {
    Runtime r;
    auto hard = sensor();
    hard.probe = []{ return "timeout"; };
    CHECK(!r.add(hard));
    CHECK(r.start().code == "timeout");
    auto blocked = sensor();
    blocked.board_allowed = false;
    Runtime denied;
    CHECK(!denied.add(blocked) && denied.start().code == "board_denied");

    Runtime ok;
    hard.required = false;
    CHECK(!ok.add(hard));
    auto missing = sensor("probe.absent");
    missing.required = false;
    missing.probe = []{ return "unsupported"; };
    CHECK(!ok.add(missing));
    auto dep = sensor("probe.right");
    dep.requires_modules = {hard.module};
    dep.required = false;
    int count = 0;
    dep.sample = [&]{ ++count; return std::vector<Reading>{}; };
    CHECK(!ok.add(dep));
    CHECK(!ok.add(sensor("probe.third")));
    CHECK(!ok.start());
    CHECK(ok.capabilities(all).size() == 3);
    CHECK(ok.capabilities(left).at(0).reason == "timeout");
    CHECK(!ok.log("probe.absent", RuntimeEvent::Started));
    CHECK(!count);
    for (const auto& v : ok.status(all))
        if (v.id != "probe.third.voltage") CHECK(std::holds_alternative<std::monostate>(v.value));

    Runtime invalid;
    auto root = sensor("bad.main", std::numeric_limits<double>::quiet_NaN());
    auto child = sensor("bad.child");
    child.requires_modules = {root.module};
    child.sample = dep.sample;
    CHECK(!invalid.add(root) && !invalid.add(child) && !invalid.start());
    CHECK(!count);
    CHECK(invalid.status(all)[0].quality == "invalid");
    CHECK(invalid.status(all)[1].reason == "dependency_failed");

    Runtime adapt;
    auto priv = sensor();
    priv.sample = [] {
        return std::vector<Reading>{{"probe.left.voltage", 234.0, "denied", "key=123", "secret"}};
    };
    CHECK(!adapt.add(priv) && !adapt.start());
    const auto row = adapt.status(all)[0];
    CHECK(row.reason == "driver_error" && row.config_revision.empty());
    CHECK(std::holds_alternative<std::monostate>(row.value));
    Runtime broken;
    auto throwing = sensor();
    throwing.sample = []() -> std::vector<Reading> { throw 2; };
    CHECK(!broken.add(throwing) && broken.start().code == "sample_error");
}

// 验证同序快速路径、乱序回退、重复 ID 与缺项拒绝。错误批次不能留下半份有效快照。
void sample_batches() {
    enum class Kind { ordered, shuffled, duplicate, missing, oversized };
    for (const auto kind : {Kind::ordered, Kind::shuffled, Kind::duplicate,
                            Kind::missing, Kind::oversized}) {
        Runtime r;
        auto s = sensor();
        const auto first = s.metrics.front();
        s.metrics.clear();
        std::vector<Reading> batch;
        for (int i = 0; i < 16; ++i) {
            auto field = first;
            field.id = "probe.left.channel_" + std::to_string(i);
            s.metrics.push_back(field);
            batch.push_back({field.id, double(i), "ok", {}, "8"});
        }
        if (kind == Kind::shuffled) std::reverse(batch.begin(), batch.end());
        if (kind == Kind::duplicate) batch.back().id = batch.front().id;
        if (kind == Kind::missing) batch.pop_back();
        if (kind == Kind::oversized) batch.back().reason.assign(65, 'x');
        s.sample = [batch] { return batch; };
        CHECK(!r.add(s) && !r.start());
        const auto rows = r.status(left);
        CHECK(rows.size() == s.metrics.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            CHECK(rows[i].id == s.metrics[i].id);
            if (kind == Kind::ordered || kind == Kind::shuffled) {
                CHECK(rows[i].quality == "ok" && std::get<double>(rows[i].value) == double(i));
                CHECK(rows[i].config_revision == "8");
            } else {
                CHECK(rows[i].quality == "unavailable" && rows[i].reason == "invalid_sample");
                CHECK(std::holds_alternative<std::monostate>(rows[i].value));
            }
        }
    }
}

void logs() {
    RuntimeLimits l;
    l.log_entries = 4;
    l.cursors = 8;
    Runtime r(l);
    CHECK(!r.add(sensor()) && !r.add(sensor("probe.right")) && !r.start());
    auto first = r.logs(left);
    CHECK(first.items.size() == 2 && first.items[1].seq == "2");
    CHECK(!first.gap && first.next_cursor.size() == 32);
    LogQuery q{first.next_cursor, {}, {}, 1};
    auto altered = left;
    for (int i = 0; i < 4; ++i) {
        altered = left;
        if (i == 0) altered.principal = "other";
        if (i == 1) altered.session = "other";
        if (i == 2) altered.auth_version = "9";
        if (i == 3) altered.allowed = {"*"};
        CHECK(r.logs(altered, q).error == "cursor_reset");
    }
    q.level = "warn";
    CHECK(r.logs(left, q).error == "cursor_reset");
    q.level.clear();
    CHECK(!r.log("probe.missing", RuntimeEvent::Failed));
    CHECK(!r.log("probe.left", static_cast<RuntimeEvent>(999)));
    for (int i = 0; i < 8; ++i) CHECK(r.log("probe.right", RuntimeEvent::Failed));
    const auto silent = r.logs(left, q);
    CHECK(silent.items.empty() && !silent.gap && silent.error.empty());
    CHECK(silent.next_cursor != q.cursor);
    CHECK(r.logs(left).gap); // 首次读取可见范围内已发生覆盖
    CHECK(!r.logs(left, {{}, "error", {}, 1}).gap); // 不泄露范围外的错误记录
    CHECK(r.logs(left, {{}, {}, "probe.right", 2}).error == "invalid_filter");
    CHECK(r.logs(left, {{}, {}, {}, 51}).error == "invalid_filter");
    q.cursor = silent.next_cursor;
    for (int i = 0; i < 8; ++i) CHECK(r.log("probe.left", RuntimeEvent::CounterReset));
    const auto next = r.logs(left, q);
    CHECK(next.items.size() == 1 && next.items[0].level == "warn" && next.gap);
    CHECK(next.items[0].seq == "7");
    q.cursor = next.next_cursor;
    CHECK(!r.logs(left, q).gap);
    for (int i = 0; i < 9; ++i) CHECK(!r.logs(left).next_cursor.empty());
    CHECK(r.logs(left, q).error == "cursor_reset");

    l.log_entries = 512;
    l.log_bytes = 1024;
    Runtime bytes(l);
    CHECK(!bytes.add(sensor()) && !bytes.start());
    for (int i = 0; i < 1024; ++i) CHECK(bytes.log("probe.left", RuntimeEvent::Failed));
    auto tail = bytes.logs(left);
    CHECK(tail.gap && !tail.items.empty() && tail.items.size() <= 3);
    CHECK(bytes.logs(left, q).error == "cursor_reset");
}

template<class F> void await(F predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 4s;
    while (!predicate()) {
        CHECK(std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(2ms);
    }
}

// 用可控的质量阶段驱动两条独立采集链，不靠固定休眠猜测第几次轮询。
// 第一条首轮预热，第二条首轮故障。两条都应在整批有效后各发一次 DataReady。
void first_valid_batch() {
    enum class Phase { initial, reset, valid, invalid };
    std::atomic<Phase> phase{Phase::initial};
    Runtime r;
    auto add = [&](std::string name, bool starts_bad) {
        auto s = sensor(name);
        s.interval_ms = 40;
        auto extra = s.metrics.front();
        extra.id = name + ".current";
        s.metrics.push_back(extra);
        s.sample = [&, name, starts_bad] {
            const auto p = phase.load();
            Reading row{name + ".current", 2.0, "ok", {}, "1"};
            if (p == Phase::invalid || (starts_bad && p == Phase::initial))
                row.quality = "invalid";
            else if (p == Phase::initial || p == Phase::reset)
                row.quality = p == Phase::initial ? "waiting" : "reset";
            return std::vector<Reading>{{name + ".voltage", 1.0, "ok", {}, "1"}, row};
        };
        CHECK(!r.add(std::move(s)));
    };
    add("probe.left", false);
    add("probe.right", true);
    CHECK(!r.start());
    const RuntimeScope right{"reader", "session", "2", {"probe.right"}};
    auto count = [&](const RuntimeScope& scope, const char* message) {
        const auto log = r.logs(scope);
        CHECK(log.error.empty() && !log.gap);
        return std::count_if(log.items.begin(), log.items.end(),
                             [&](const LogEntry& e) { return e.message == message; });
    };
    auto quality = [&](const RuntimeScope& scope) { return r.status(scope).at(1).quality; };
    const auto ready = "首批有效样本已就绪";
    const auto recovered = "采样已恢复";
    CHECK(quality(left) == "waiting" && quality(right) == "invalid");
    CHECK(count(all, ready) == 0);
    phase = Phase::valid;
    await([&] { return count(all, ready) >= 2; });
    CHECK(quality(left) == "ok" && quality(right) == "ok");
    CHECK(count(left, ready) == 1 && count(right, ready) == 1);
    CHECK(count(left, recovered) == 0 && count(right, recovered) == 1);
    const auto sequence = r.logs(right).items;
    CHECK(sequence.size() == 4 && sequence[2].message == recovered && sequence[3].message == ready);
    phase = Phase::reset;
    await([&] { return quality(left) == "reset" && quality(right) == "reset"; });
    phase = Phase::invalid;
    await([&] { return quality(left) == "invalid" && quality(right) == "invalid"; });
    phase = Phase::valid;
    await([&] { return count(all, recovered) >= 3; });
    // 下一批仍有效，证明上批的两个事件都已完成投递，再核对无重复。
    const auto mark = r.status(all);
    await([&] {
        const auto rows = r.status(all);
        return rows.at(0).sample_revision != mark.at(0).sample_revision &&
               rows.at(2).sample_revision != mark.at(2).sample_revision;
    });
    CHECK(count(left, recovered) == 1 && count(right, recovered) == 2);
    CHECK(count(left, ready) == 1 && count(right, ready) == 1);
    r.stop();
    CHECK(r.start().code == "sealed");
}

// 一个模块故意变慢，另一模块继续采样；停止调用必须等待慢回调返回。
void scheduler() {
    std::atomic<unsigned> calls{0};
    std::atomic<bool> unblock{false}, finished{false}, destroyed{false};
    Runtime r;
    auto a = sensor();
    a.interval_ms = 20;
    a.metrics[0].stale_ms = 60;
    a.sample = [&] {
        if (++calls == 2) {
            while (!unblock.load()) std::this_thread::sleep_for(1ms);
            finished.store(true);
        }
        return std::vector<Reading>{{"probe.left.voltage", 1.0, "ok", {}, {}}};
    };
    a.release = [&] { destroyed.store(finished.load()); };
    auto other = sensor("probe.right");
    other.interval_ms = 10;
    CHECK(!r.add(a) && !r.add(other) && !r.start());
    struct Unblock { std::atomic<bool>& b; ~Unblock(){ b.store(true); } } rescue{unblock};
    RuntimeScope right{"reader","session","2",{"probe.right"}};
    const auto before = r.capability_version(left);
    const auto hidden = r.capability_version(right);
    await([&] { return calls == 2 && r.status(left)[0].quality == "stale"; });
    CHECK(r.capabilities(left)[0].reason == "stale");
    CHECK(before != r.capability_version(left));
    CHECK(hidden == r.capability_version(right));
    CHECK(std::holds_alternative<std::monostate>(r.status(left)[0].value));
    await([&] { return std::stoul(r.status(all)[1].sample_revision) >= 68; });
    CHECK(calls == 2);
    auto h = r.drain_hints();
    CHECK(h.resync && h.items.size() == 64 && h.dropped > 0);
    std::atomic<bool> returned{false};
    std::thread stopping([&] { r.stop(); returned.store(true); });
    std::this_thread::sleep_for(20ms);
    const bool waited = !returned.load() && !destroyed.load();
    unblock.store(true);
    stopping.join();
    CHECK(waited && destroyed && returned && calls == 2 && r.status(all).empty());
}

void probes() {
    char root[] = "/tmp/embfw-proc-XXXXXX";
    CHECK(::mkdtemp(root));
    const std::string stat = std::string(root) + "/stat";
    const std::string mem = std::string(root) + "/meminfo";
    auto m = linux_status(root, root);
    const auto absent = m.sample();
    CHECK(absent[0].quality == "unavailable" && absent[0].reason == "missing");
    CHECK(absent[4].quality == "ok");
    std::ofstream(stat) << "cpu 1 2 3 4 5 6 7 8 900 0\n";
    std::ofstream(mem) << "MemTotal: 5000 kB\nMemFree: 17 kB\n";
    auto a = m.sample();
    CHECK(a[0].quality == "waiting" && a[0].reason == "first_sample");
    CHECK(a[2].reason == "missing" && std::get<std::uint64_t>(a[3].value) == 17408);
    std::ofstream(stat) << "cpu 2 2 3 6 6 6 7 8 1200 0\n";
    std::ofstream(mem) << "MemAvailable: 18446744073709551615 kB\nMemFree: -3 kB\n";
    auto b = m.sample();
    CHECK(std::get<double>(b[0].value) == 25.0 && b[2].reason == "overflow");
    CHECK(b[3].reason == "invalid");
    CHECK(m.sample()[0].reason == "no_delta");
    std::ofstream(stat) << "cpu 1 2 3 6 6 6 7 8\n";
    CHECK(m.sample()[0].reason == "counter_reset");
    std::ofstream(stat) << "cpu 1 2 x 4 5 6 7 8\n";
    CHECK(m.sample()[0].reason == "invalid");
    ::unlink(stat.c_str());
    ::unlink(mem.c_str());
    ::rmdir(root);
    Runtime real;
    CHECK(!real.add(linux_status(".")) && !real.start());
    CHECK(real.status(all).size() == 7);
}

} // namespace
int main() {
    try {
        validation(); graph(); scopes(); degradation(); sample_batches(); logs(); first_valid_batch();
        scheduler(); probes();
        std::cout << "runtime: 9 groups passed (contract, graph, scope, degradation, batches, logs, first ready, scheduler, Linux)\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "runtime test failed: " << e.what() << '\n';
        return 1;
    }
}
