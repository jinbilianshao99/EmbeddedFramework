// 功能：让提交和回执查询共用一个有界队列，依次访问同一个配置库。
// 边界：只排队和等待结果，不执行 SQL、不判权、不缓存配置。
#pragma once
#include "services/config_rules.hpp"
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

namespace embfw::cfg {

class ConfigWriter {
    using Task = std::packaged_task<ConfigResult()>;
    static constexpr std::size_t max_pending = 8; // 不含正在执行的 1 个任务

    std::mutex mu_;
    std::condition_variable ready_;
    std::deque<Task> waiting_;
    bool stopping_ = false;
    std::thread worker_; // 最后构造，启动时队列、锁与停止标志都已有效

    void run() {
        for (;;) {
            std::unique_lock<std::mutex> lock(mu_);
            ready_.wait(lock, [this] { return stopping_ || !waiting_.empty(); });
            if (waiting_.empty()) return; // 只有停止且已经排空才退出
            auto task = std::move(waiting_.front());
            waiting_.pop_front();
            lock.unlock(); // 慢存储不能占着队列锁，其他调用仍能入队或收到限流提示
            task();        // packaged_task 将业务异常传给等待结果的调用方
        }
    }

public:
    ConfigWriter() : worker_([this] { run(); }) {}
    ConfigWriter(const ConfigWriter&) = delete;
    ConfigWriter& operator=(const ConfigWriter&) = delete;

    ~ConfigWriter() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
        }
        ready_.notify_all();
        worker_.join(); // 先排空已接收任务，再允许宿主关闭数据库
    }

    // 同步调用：回调不可重入此接口。超时或断开连接本身不说明事务是否成功。
    template<class FN> ConfigResult serial(FN&& fn) {
        Task task(std::forward<FN>(fn));
        auto result = task.get_future();
        {
            std::lock_guard<std::mutex> lock(mu_);
            require(!stopping_, "STOPPING");
            check(waiting_.size() < max_pending, 429, "WRITE_QUEUE_FULL",
                  "等待写入的请求已满，请稍后再试。");
            waiting_.push_back(std::move(task));
        }
        ready_.notify_one();
        return result.get(); // 请求关联的资源至少存活到已得出结果为止
    }
};

} // namespace embfw::cfg
