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
#elif defined(__APPLE__)
#include <pthread.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

namespace dreamcast {

namespace {

// The clock's thread sleeps but for a moment at each deadline, which it must not be late for: at the other threads'
// priority it waited for its turn on a busy computer, some 5-20 ms, and the vertical blank with it. Where the system
// refuses (Linux, most often) it stays as it is.
void raise_priority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#elif defined(__linux__)
    (void)setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), -8);  // (a thread's own; Android lets an app)
#endif
}

// A moment awake. (Not a yield: on a busy computer that can cost the thread a whole turn of another's.)
void pause_awake() {
    for (int k = 0; k < 32; ++k) {
#if defined(_MSC_VER) && !defined(__clang__)
#if defined(_M_ARM64)
        __yield();
#else
        _mm_pause();
#endif
#elif defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        asm volatile("yield");
#endif
    }
}

}  // namespace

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
    idle_.notify_one();
}

void InterruptClock::wake() {
    // The sleeper counts itself, then looks at `pending` with the lock held; it was set before this: one sees the other.
    if (idlers_.load(std::memory_order_seq_cst) == 0) return;
    { const std::lock_guard held(mutex_); }
    idle_.notify_one();
}

void InterruptClock::sleep(const std::atomic<bool>& pending, uint64_t blank_period) {
    using namespace std::chrono;
    bool due = false;
    {
        std::unique_lock held(mutex_);
        idlers_.fetch_add(1, std::memory_order_seq_cst);
        while (!pending.load(std::memory_order_seq_cst)) {
            const auto running = running_guest_ns();
            if (!running || std::min(blank_, timer_) == no_deadline) {
                idle_.wait(held);
                continue;
            }
            const uint64_t now = *running;
            if (std::min(blank_, timer_) <= now) {
                if (blank_ <= now) blank_ = no_deadline;
                if (timer_ <= now) timer_ = no_deadline;
                due = true;
                break;
            }
            // (Timers can come a thousand times a second: those are slept for to the end.)
            const uint64_t margin = std::min(static_cast<uint64_t>(margin_.ns()), blank_period / 8);
            const uint64_t until = std::min(timer_, blank_ == no_deadline ? no_deadline : blank_ - std::min(blank_, margin));
            if (until > now) {
                const uint64_t interval = std::min<uint64_t>(until - now, nanoseconds(hours(24)).count());
                const auto at = steady_clock::now() + nanoseconds(interval);
                if (idle_.wait_until(held, at) == std::cv_status::timeout)
                    margin_.woke(duration_cast<nanoseconds>(steady_clock::now() - at).count());
                continue;
            }
            held.unlock();
            pause_awake();
            held.lock();
        }
        idlers_.fetch_sub(1, std::memory_order_seq_cst);
    }
    if (due) interrupt_();
}

void InterruptClock::run() {
    using namespace std::chrono;
    qilin::host::keep_crash_stack();  // (a crash on this thread is reported, a used-up stack too)
    raise_priority();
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
