#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace dreamcast {

// The worker sees published times only. Guest threads own the timers and
// interrupt registers and deliver events at their normal poll points.
class InterruptClock {
public:
    enum class Source { blank, timer };
    static constexpr uint64_t no_deadline = UINT64_MAX;

    explicit InterruptClock(void (*interrupt)());
    ~InterruptClock();

    void schedule(Source source, uint64_t guest_deadline);
    void clock_changed();

private:
    void run();

    void (*interrupt_)();
    std::mutex mutex_;
    std::condition_variable changed_;
    uint64_t blank_ = no_deadline;
    uint64_t timer_ = no_deadline;
    bool stopping_ = false;
    std::thread worker_;
};

}  // namespace dreamcast
