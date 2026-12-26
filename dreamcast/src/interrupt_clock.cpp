#include "interrupt_clock.hpp"

#include <algorithm>
#include <chrono>

#include "clock.hpp"
#include "qilin/host/crash_stack.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace dreamcast {

InterruptClock::InterruptClock(void (*interrupt)())
    : interrupt_(interrupt), worker_([this] { run(); }) {}

InterruptClock::~InterruptClock() {
    {
        const std::lock_guard held(mutex_);
        stopping_ = true;
    }
    changed_.notify_one();
    worker_.join();
}

void InterruptClock::schedule(Source source, uint64_t guest_deadline) {
    {
        const std::lock_guard held(mutex_);
        uint64_t& deadline = source == Source::blank ? blank_ : timer_;
        if (deadline == guest_deadline) return;
        deadline = guest_deadline;
    }
    changed_.notify_one();
}

void InterruptClock::clock_changed() {
    // Pair with the worker's state check so pause/resume can't be lost
    // between reading the guest clock and entering the wait.
    { const std::lock_guard held(mutex_); }
    changed_.notify_one();
}

void InterruptClock::run() {
    using namespace std::chrono;
    qilin::host::keep_crash_stack();  // (a crash on this thread is reported, a used-up stack too)
#if defined(_WIN32)
    // Asleep but for a moment at each deadline, which it must not be late for: at the other threads' priority
    // it waited for its turn on a busy computer, some 5-20 ms, and the vertical blank with it.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
    std::unique_lock held(mutex_);
    while (!stopping_) {
        const uint64_t deadline = std::min(blank_, timer_);
        if (deadline == no_deadline) {
            changed_.wait(held);
            continue;
        }
        const auto running = running_guest_ns();
        if (!running) {
            changed_.wait(held);
            continue;
        }
        const uint64_t now = *running;
        if (deadline > now) {
            // Limit the duration before converting to the host clock's signed type.
            const uint64_t interval = std::min<uint64_t>(deadline - now, nanoseconds(hours(24)).count());
            changed_.wait_until(held, steady_clock::now() + nanoseconds(interval));
            continue;
        }
        // Each notification consumes its deadlines. The next guest service
        // supplies fresh ones, so a busy guest cannot cause a wakeup storm.
        if (blank_ <= now) blank_ = no_deadline;
        if (timer_ <= now) timer_ = no_deadline;
        held.unlock();
        interrupt_();
        held.lock();
    }
}

}  // namespace dreamcast
