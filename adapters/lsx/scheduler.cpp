// 功能：用 liblsx 的 TimerWheel 实现运行时调度端口。
// 职责：只把定时通知转交给运行时队列；不在定时器线程中执行采样或阻塞 I/O。
#include "runtime/ports.hpp"
#include "Timer/Timer.h"

namespace embfw { namespace detail {
namespace {

class Wheel final : public Scheduler {
    LSX_LIB::Timer::TimerWheel timers_;
public:
    void run() override { timers_.start(); }
    bool every(int ms, std::function<void()> tick) override {
        return timers_.schedulePeriodic(ms, std::move(tick)).isValid();
    }
    // 请求停机并等待定时回调退出，随后运行时才能释放队列引用的节点。
    void shutdown() override { timers_.shutdown(); }
};

} // namespace
std::unique_ptr<Scheduler> make_scheduler() { return std::make_unique<Wheel>(); }
}} // namespace embfw::detail
