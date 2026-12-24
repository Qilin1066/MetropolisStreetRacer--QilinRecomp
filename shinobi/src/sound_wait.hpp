// The sound CPU's waits (sound_cpu.cpp): a timed sleep that another thread's store can end, and
// how early to wake for an interrupt. Kept apart, and header-only, so each OS's wait can be tested
// alone (shinobi/tests/aica_test.cpp).
//
// The sleep, by OS:
//   Windows  an auto-reset event and a high-resolution waitable timer (Windows 10 1803 on). The
//            timer wakes on a grid of about 0.5 ms, so a wake is up to that late, 0.25 ms on average.
//   macOS, iOS  a pthread condition variable with a relative timeout. That timeout runs on the
//            monotonic clock. libc++'s std::condition_variable::wait_for waits for a wall-clock
//            deadline, so a clock set back (a time server's correction) would stall the thread.
//   elsewhere  std::condition_variable. libstdc++ waits on the monotonic clock.
//
// Runtime code: no std::format.
#pragma once

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#include <time.h>
#else
#include <condition_variable>
#include <mutex>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>

namespace shinobi::sound_wait {

constexpr int64_t kMaxSleep = 1'000'000;  // ns: the longest one sleep is
constexpr int64_t kMinSleep = 50'000;     // ns: a sleep shorter than this isn't taken

// The host's lateness waking from a timed sleep, as a running estimate of its 90th percentile. A
// wait for an interrupt ends that much early, and the rest is waited out awake. The early wake is
// at most kMaxEarly, so a sleep is still taken whatever the estimate says. Before this cap, a
// lateness above about 0.65 ms left every idle wait too short to take. No sleep was then measured,
// and the estimate never came down again.
class Lateness {
public:
    static constexpr int64_t kMaxEarly = 400'000;  // ns
    // A timed sleep of `requested` ns that took `slept`.
    void taken(int64_t requested, int64_t slept) {
        const int64_t late = std::clamp<int64_t>(slept - requested, 0, kCeiling);
        // Up nine steps for a wake later than the estimate, down one otherwise. The estimate
        // settles where one wake in ten is later.
        estimate_ = std::clamp<int64_t>(estimate_ + (late > estimate_ ? 9 * kStep : -kStep), 0, kCeiling);
    }
    int64_t estimate() const { return estimate_; }
    int64_t early() const { return std::min(estimate_, kMaxEarly); }

private:
    static constexpr int64_t kStep = 2'000, kCeiling = 4'000'000;
    int64_t estimate_ = 200'000;
};

// How long to sleep toward a deadline `until` ns away, ending `early` ns before it (0: on time).
// Never longer than kMaxSleep. 0 when what's left is too short to sleep, which is then waited
// out awake.
inline int64_t sleep_before(int64_t until, int64_t early) {
    const int64_t ns = std::min(until - early, kMaxSleep);
    return ns >= kMinSleep ? ns : 0;
}

// A sleep that a signal from another thread ends: register stores (and resets), and sound RAM
// stores, counted apart. One thread sleeps; any thread signals.
class Waits {
public:
    enum Kind { kRegisters = 1, kRam = 2 };  // kRam's sleeper also wakes for kRegisters

    Waits() {
#if defined(_WIN32)
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002u /* HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
#endif
    }
    ~Waits() {
#if defined(_WIN32)
        if (timer_) CloseHandle(timer_);
        if (event_) CloseHandle(event_);
#endif
    }
    Waits(const Waits&) = delete;
    Waits& operator=(const Waits&) = delete;

    uint64_t count(Kind kind) const { return (kind == kRam ? ram_ : registers_).load(); }

    // A store of this kind: counted, and the sleeper woken if it waits for it. Only the first
    // signal of a burst does the waking.
    void signal(Kind kind) {
        (kind == kRam ? ram_ : registers_).fetch_add(1);
        int sleeping = sleeping_.load();
        if (sleeping < kind || !sleeping_.compare_exchange_strong(sleeping, 0)) return;
#if defined(_WIN32)
        SetEvent(event_);
#elif defined(__APPLE__)
        pthread_mutex_lock(&mutex_);
        pthread_mutex_unlock(&mutex_);
        pthread_cond_signal(&cond_);
#else
        { const std::lock_guard held(mutex_); }
        cond_.notify_one();
#endif
    }

    // Whether a register signal came after `seen_registers` was read (or, given `seen_ram`, a
    // sound RAM one after it).
    bool signalled(uint64_t seen_registers, std::optional<uint64_t> seen_ram) const {
        return registers_.load() != seen_registers || (seen_ram && ram_.load() != *seen_ram);
    }

    // Sleeps `ns` unless signalled (as above). True if the whole time passed.
    bool sleep_for(int64_t ns, uint64_t seen_registers, std::optional<uint64_t> seen_ram) {
        const int kind = seen_ram ? kRam : kRegisters;
        bool timed_out = false;
#if defined(_WIN32)
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(ns / 100);
        const bool timer = timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
        for (;;) {
            sleeping_.store(kind);
            if (signalled(seen_registers, seen_ram)) break;
            if (!timer) {
                timed_out = WaitForSingleObject(event_, 1) == WAIT_TIMEOUT;
                break;
            }
            HANDLE handles[2] = {event_, timer_};
            const DWORD woken = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (woken == WAIT_OBJECT_0 + 1) {
                timed_out = true;
                break;
            }
            if (woken != WAIT_OBJECT_0) break;
            // The event, but no signal since the counts were read: one left set by a signal of a
            // wait that was just ending. The sleep goes on, with the same timer.
        }
        if (timer && !timed_out) CancelWaitableTimer(timer_);
#elif defined(__APPLE__)
        const auto end = std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns);
        pthread_mutex_lock(&mutex_);
        sleeping_.store(kind);
        while (!signalled(seen_registers, seen_ram)) {
            const int64_t left = std::chrono::duration_cast<std::chrono::nanoseconds>(end - std::chrono::steady_clock::now()).count();
            if (left <= 0) {
                timed_out = true;
                break;
            }
            timespec relative;
            relative.tv_sec = static_cast<time_t>(left / 1'000'000'000);
            relative.tv_nsec = static_cast<long>(left % 1'000'000'000);
            pthread_cond_timedwait_relative_np(&cond_, &mutex_, &relative);
        }
        pthread_mutex_unlock(&mutex_);
#else
        std::unique_lock held(mutex_);
        sleeping_.store(kind);
        timed_out = !cond_.wait_for(held, std::chrono::nanoseconds(ns), [&] { return signalled(seen_registers, seen_ram); });
#endif
        sleeping_.store(0);
        return timed_out;
    }

private:
    std::atomic<uint64_t> registers_{0}, ram_{0};
    // 0 awake; kRegisters asleep until a register signal; kRam until either.
    std::atomic<int> sleeping_{0};
#if defined(_WIN32)
    HANDLE event_ = nullptr, timer_ = nullptr;
#elif defined(__APPLE__)
    pthread_mutex_t mutex_ = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond_ = PTHREAD_COND_INITIALIZER;
#else
    std::mutex mutex_;
    std::condition_variable cond_;
#endif
};

}  // namespace shinobi::sound_wait
