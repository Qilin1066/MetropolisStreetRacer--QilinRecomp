#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>

#include "fine_condition.hpp"
#include "wake_margin.hpp"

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

    // The guest's thread, with nothing to do until an interrupt: asleep until `pending`, or until a deadline of the
    // above has come, for which it asks the interrupt itself. A blank it is not late for: it wakes a little before
    // one (wake_margin.hpp; at most an eighth of `blank_period`) and waits for the rest awake. Woken by the clock's
    // thread at the blank it was late twice over, 2 to 4 ms on a busy computer, and a picture that takes most of a
    // period was not ready for the next one: half the speed.
    void sleep(const std::atomic<bool>& pending, uint64_t blank_period);
    // `pending` was set (any thread): the guest's thread looks.
    void wake();

private:
    void run();

    void (*interrupt_)();
    std::mutex mutex_;
    FineCondition changed_;
    uint64_t blank_ = no_deadline;
    uint64_t timer_ = no_deadline;
    bool stopping_ = false;
    FineCondition idle_;  // the guest's thread, asleep
    std::atomic<unsigned> idlers_{0};
    WakeMargin margin_;  // the guest's thread's
    std::thread worker_;
};

}  // namespace dreamcast
