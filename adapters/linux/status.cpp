// 功能：读取 Linux 本机 CPU、内存、数据卷、网络接口数和应用运行时长。
// 职责：输出带质量码的只读指标；缺字段不伪装成零，不执行外部命令。
#include "sdk/runtime.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <limits>
#include <sstream>
#include <string_view>
#include <sys/statvfs.h>
#include <unistd.h>

namespace embfw {
namespace {

using Number = std::uint64_t;
constexpr auto ceiling = std::numeric_limits<Number>::max();
const char* failure(int e) {
    if (e == ENOENT || e == ENOTDIR) return "missing";
    if (e == EACCES || e == EPERM) return "denied";
    if (e == ETIMEDOUT || e == EAGAIN) return "timeout";
    return "read_error";
}

Reading absent(std::string id, std::string why) {
    std::string q = "unavailable";
    if (why == "denied" || why == "invalid" || why == "timeout") q = why;
    if (why == "overflow") q = "invalid";
    if (why == "first_sample" || why == "no_delta") q = "waiting";
    if (why == "counter_reset") q = "reset";
    return {std::move(id), {}, std::move(q), std::move(why), {}};
}

Reading value(std::string id, MetricValue n) {
    return {std::move(id), n, "ok", {}, {}};
}

// 从组合根指定的本地 procfs 路径有限读取。/stat 只需首行汇总值，
// 避免在多核主机上重复读取所有单核统计。
std::string load(const std::string& path, std::string& dest, bool header = false) {
    struct Fd { int n; ~Fd() { if (n >= 0) ::close(n); } };
    Fd f{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW)};
    if (f.n < 0) return failure(errno);
    std::array<char, 1024> buf;
    dest.clear();
    for (int i = 0; i < 32; ++i) {
        const auto got = ::read(f.n, buf.data(), buf.size());
        if (got < 0) {
            if (errno == EINTR) continue;
            return failure(errno);
        }
        if (!got) return dest.empty() ? "no_data" : "";
        dest.append(buf.data(), static_cast<std::size_t>(got));
        if (header && dest.find('\n') != std::string::npos) {
            dest.resize(dest.find('\n'));
            return {};
        }
    }
    return "overflow";
}

bool decimal(std::string_view s, Number& n) {
    n = 0;
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9' || n > (ceiling - (c - '0')) / 10) return false;
        n = n * 10 + (c - '0');
    }
    return true;
}

struct Cpu {
    bool have_baseline = false;
    std::array<Number, 8> previous{};
    Reading sample(const std::string& root) {
        constexpr auto id = "system.main.cpu_pct";
        std::string line;
        const auto error = load(root + "/stat", line, true);
        if (!error.empty()) {
            have_baseline = false;
            return absent(id, error);
        }
        std::istringstream in(line);
        std::array<Number, 8> counts{};
        std::string word;
        if (!(in >> word) || word != "cpu") {
            have_baseline = false;
            return absent(id, "invalid");
        }
        // user, nice, system, idle, iowait, irq, softirq, steal.
        // guest 和 guest_nice 已计入 user 和 nice，不能重复累加。
        for (auto& v : counts) {
            if (!(in >> word) || !decimal(word, v)) {
                have_baseline = false;
                return absent(id, "invalid");
            }
        }
        const auto old = previous;
        previous = counts;
        // 首次只能建立基线，等待两次有效读数的差值后才能得到占用率。
        if (!have_baseline) {
            have_baseline = true;
            return absent(id, "first_sample");
        }
        Number total = 0, busy = 0;
        for (std::size_t i = 0; i < counts.size(); ++i) {
            if (counts[i] < old[i]) return absent(id, "counter_reset");
            const auto delta = counts[i] - old[i];
            if (delta > ceiling - total) return absent(id, "overflow");
            total += delta;
            if (i != 3 && i != 4) busy += delta;
        }
        if (!total) return absent(id, "no_delta");
        return value(id, 100.0 * (double(busy) / double(total)));
    }
};

Reading mem_field(const std::string& content, const std::string& error,
                  std::string field, const std::string& id) {
    if (!error.empty()) return absent(id, error);
    std::istringstream lines(content);
    std::string line;
    field += ':';
    while (std::getline(lines, line)) {
        if (line.find(field) != 0) continue;
        std::istringstream data(line.substr(field.size()));
        std::string n, unit, tail;
        Number kib;
        if (!(data >> n >> unit) || (data >> tail) || unit != "kB" || !decimal(n, kib))
            return absent(id, "invalid");
        if (kib > ceiling / 1024) return absent(id, "overflow");
        return value(id, kib * 1024);
    }
    return absent(id, "missing");
}

Reading disk_free(const std::string& volume) {
    constexpr auto id = "system.main.disk_available_bytes";
    struct statvfs data{};
    if (::statvfs(volume.c_str(), &data)) return absent(id, failure(errno));
    if (!data.f_frsize) return absent(id, "invalid");
    // 使用普通用户可用块数，不把仅特权账户可用的保留块计入容量。
    if (data.f_bavail > ceiling / data.f_frsize) return absent(id, "overflow");
    return value(id, Number(data.f_bavail) * data.f_frsize);
}

Reading interface_count(const std::string& root) {
    constexpr auto id = "system.main.interfaces";
    std::string content;
    auto error = load(root + "/net/dev", content);
    if (!error.empty()) return absent(id, error);
    std::istringstream lines(content);
    std::string line;
    if (!std::getline(lines, line) || line.find("Inter-") == std::string::npos ||
        !std::getline(lines, line) || line.find("face") == std::string::npos)
        return absent(id, "invalid");
    Number count = 0;
    while (std::getline(lines, line)) {
        if (line.empty()) continue;
        auto colon = line.find(':');
        if (colon == std::string::npos || line.find_first_not_of(" \t") >= colon)
            return absent(id, "invalid");
        ++count;
    }
    return value(id, count);
}
} // namespace

ModuleSpec linux_status(std::string volume, std::string proc_root, int interval_ms) {
    ModuleSpec s;
    s.module = "system.main";
    s.label = "系统状态";
    s.description = "CPU 总忙时比例（空闲含 I/O 等待）；内存与数据卷按字节；接口数包括回环。";
    s.interval_ms = interval_ms;
    s.required = false;
    s.budget_bytes = 128 * 1024;
    auto metric = [&](std::string name, std::string label, std::string unit) {
        MetricDef m;
        m.id = "system.main." + name;
        m.label = std::move(label);
        m.unit = std::move(unit);
        m.type = "uint64";
        m.minimum = 0;
        m.interval_ms = interval_ms;
        m.stale_ms = interval_ms > 0 && interval_ms <= 3600000 ? interval_ms * 3 : 0;
        if (name == "cpu_pct") {
            m.type = "number";
            m.precision = 1;
            m.maximum = 100;
            m.trend = true;
        }
        s.metrics.push_back(std::move(m));
    };
    metric("cpu_pct", "CPU 使用率", "%");
    metric("mem_total_bytes", "总内存", "B");
    metric("mem_available_bytes", "可用内存", "B");
    metric("mem_free_bytes", "空闲内存", "B");
    metric("disk_available_bytes", "数据卷可用空间", "B");
    metric("interfaces", "可见网络接口", "个");
    metric("uptime_s", "应用运行时间", "s");
    using Clock = std::chrono::steady_clock;
    s.sample = [volume = std::move(volume), root = std::move(proc_root),
                cpu = Cpu{}, since = Clock::now()]() mutable {
        std::string mem;
        const auto error = load(root + "/meminfo", mem);
        const auto up = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - since);
        return std::vector<Reading>{
            cpu.sample(root),
            mem_field(mem, error, "MemTotal", "system.main.mem_total_bytes"),
            mem_field(mem, error, "MemAvailable", "system.main.mem_available_bytes"),
            mem_field(mem, error, "MemFree", "system.main.mem_free_bytes"),
            disk_free(volume),
            interface_count(root),
            value("system.main.uptime_s", Number(up.count()))
        };
    };
    return s;
}
} // namespace embfw
