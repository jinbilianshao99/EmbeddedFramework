// 功能：实现按条数、字节双重限额的内存日志环，以及带访问范围的分页游标。
// 职责：只保留本次运行的结构化事件；不读取任意日志文件，也不代替持久化审计。
#include "runtime/ports.hpp"

#include <algorithm>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <utility>

namespace embfw { namespace detail {
namespace {

using Serial = std::uint64_t;

struct Template {
    const char* level;
    const char* text;
};

// 仅允许经过审核的消息模板，避免把请求体、凭据或底层路径误投到日志页面。
Template describe(RuntimeEvent e) {
    switch (e) {
    case RuntimeEvent::Started:         return {"info", "模块已启动"};
    case RuntimeEvent::Stopped:         return {"info", "模块已停止"};
    case RuntimeEvent::Unavailable:     return {"warn", "模块暂不可用，请检查板级配置和输入源"};
    case RuntimeEvent::Sampling:        return {"info", "正在采样"};
    case RuntimeEvent::Failed:          return {"error", "采样异常，请检查指标质量和输入源"};
    case RuntimeEvent::Recovered:       return {"info", "采样已恢复"};
    case RuntimeEvent::DataReady:       return {"info", "首批有效样本已就绪"};
    case RuntimeEvent::CounterReset:    return {"warn", "累计值已复位，正在等待新的速率基线"};
    case RuntimeEvent::ConfigChanged:    return {"info", "配置快照已更新"};
    case RuntimeEvent::StorageReadOnly: return {"warn", "配置存储只读，未保存更改"};
    }
    return {nullptr, nullptr};
}

std::string token() {
    // 在 Linux 从 random_device 取得 128 位随机标识，不向客户端暴露全局扫描序号。
    std::random_device rng;
    static_assert(std::numeric_limits<std::random_device::result_type>::digits >= 32);
    std::string out;
    for (int i = 0; i < 4; ++i) {
        auto word = rng();
        for (int j = 0; j < 8; ++j) {
            out.push_back("0123456789abcdef"[word & 15U]);
            word >>= 4U;
        }
    }
    return out;
}

struct Mark {
    std::string token;
    RuntimeScope scope;
    std::string module, level;
    Serial scanned;
    bool matches(const RuntimeScope& s, const LogQuery& q) const {
        return scope.principal == s.principal && scope.auth_version == s.auth_version &&
               scope.session == s.session && scope.allowed == s.allowed &&
               module == q.module && level == q.level;
    }
};

struct Entry {
    Serial serial; // 日志环私有序号，不能放入 LogEntry
    LogEntry row;
    std::size_t weight;
};

class Ring final : public EventLog {
    std::mutex mutex_;
    const RuntimeLimits limits_;
    Serial serial_ = 0;
    std::size_t bytes_ = 0;
    std::deque<Entry> ring_;
    std::deque<Mark> cursors_;
    std::map<std::string, Serial> module_seq_;
    std::map<std::pair<std::string, std::string>, Serial> last_evicted_;

public:
    explicit Ring(RuntimeLimits limits) : limits_(limits) {}

    bool append(const std::string& module, RuntimeEvent event, Serial uptime_ms) override {
        const auto t = describe(event);
        if (!t.text) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        if (serial_ == std::numeric_limits<Serial>::max()) return false;
        // 对外只使用模块局部序号，通过（启动 ID、模块、序号）定位。
        // 估算大小时额外计入 JSON 外层、十进制数字和字符串转义空间。
        auto& seq = module_seq_[module];
        LogEntry row{std::to_string(seq + 1), t.level, module, t.text, uptime_ms, false};
        const auto weight = 256 + row.module.size() + 2 * row.message.size();
        if (weight > 1024 || weight > limits_.log_bytes) return false;
        while (!ring_.empty() && (ring_.size() >= limits_.log_entries ||
                                   weight > limits_.log_bytes - bytes_)) {
            const Entry& first = ring_.front();
            last_evicted_[{first.row.module, first.row.level}] = first.serial;
            bytes_ -= first.weight;
            ring_.pop_front();
        }
        ring_.push_back({serial_ + 1, std::move(row), weight});
        ++seq;
        ++serial_;
        bytes_ += weight;
        return true;
    }

    LogPage page(const RuntimeScope& s, const LogQuery& q) override {
        LogPage result;
        if (!valid_scope(s) || !q.limit || q.limit > 50 ||
            (!q.level.empty() && q.level != "info" && q.level != "warn" &&
             q.level != "error") ||
            (!q.module.empty() && (q.module.size() > 65 || !permitted(s, q.module)))) {
            result.error = "invalid_filter";
            return result;
        }
        const auto fresh = token(); // 生成游标时不占用日志环锁
        std::lock_guard<std::mutex> lock(mutex_);
        const auto find = [&](const std::string& key) {
            return std::find_if(cursors_.begin(), cursors_.end(),
                                [&](const Mark& m) { return m.token == key; });
        };
        Serial position = 0;
        if (!q.cursor.empty()) {
            const auto it = find(q.cursor);
            if (it == cursors_.end() || !it->matches(s, q)) {
                result.error = "cursor_reset";
                return result;
            }
            position = it->scanned;
        }
        auto include = [&](const std::string& module, const std::string& level) {
            return permitted(s, module) && (q.module.empty() || q.module == module) &&
                   (q.level.empty() || q.level == level);
        };
        for (const auto& evicted : last_evicted_) {
            if (evicted.second > position && include(evicted.first.first, evicted.first.second)) {
                result.gap = true;
                break;
            }
        }
        // 没有匹配时也推进扫描位置，防止下次反复遍历相同的隐藏记录。
        // 只通知授权范围内的已知缺口，不暴露跨模块的扫描条数。
        for (const auto& entry : ring_) {
            if (entry.serial <= position) continue;
            position = entry.serial;
            if (include(entry.row.module, entry.row.level)) {
                result.items.push_back(entry.row);
                if (result.items.size() == q.limit) break;
            }
        }
        if (find(fresh) != cursors_.end()) {
            result = {};
            result.error = "unavailable";
            return result;
        }
        if (cursors_.size() == limits_.cursors) cursors_.pop_front();
        cursors_.push_back({fresh, s, q.module, q.level, position});
        result.next_cursor = fresh;
        return result;
    }
};
} // namespace

std::unique_ptr<EventLog> make_event_log(RuntimeLimits limits) {
    return std::make_unique<Ring>(limits);
}
}} // namespace embfw::detail
