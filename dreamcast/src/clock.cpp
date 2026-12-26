#include "clock.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <thread>

#if defined(__linux__)
#include <time.h>
#endif

namespace dreamcast {

namespace {
using Clock = std::chrono::steady_clock;
const Clock::time_point g_start = Clock::now();
std::atomic<int64_t> g_paused_total{0};  // ns spent paused, before the current pause
std::atomic<int64_t> g_paused_at{-1};    // when the current pause began, or -1
std::atomic<uint64_t> g_sequence{0};  // even: a coherent clock state
std::atomic<void (*)()> g_wake{nullptr};
std::mutex g_writer;                // serialise concurrent pause/resume requests
std::atomic<int64_t (*)()> g_host_clock{nullptr};
// The newest host reading, to within kNote; -1: none yet (a start-up of seconds is no gap).
std::atomic<int64_t> g_seen{-1};
std::atomic<unsigned> g_gaps{0};
constexpr int64_t kNote = 50'000'000, kGap = 2'000'000'000;
// An exact run's time a poll (0: no exact run), and its clock.
const uint64_t g_exact_poll_ns = [] {
    const char* text = std::getenv("QILIN_EXACT");
    const unsigned long value = text ? std::strtoul(text, nullptr, 10) : 0;
    return uint64_t{value == 1 ? 25 : std::min(value, 100'000ul)};
}();
// The guest's thread's; the sound CPU's reads them while the guest waits for it (sound_cpu.cpp's turns).
uint64_t g_exact_ns = 0, g_exact_next = kExactStep;
uint32_t g_exact_none = 0, g_exact_granted = 0, *g_exact_left = &g_exact_none;
uint64_t exact_now() { return g_exact_ns + uint64_t{g_exact_granted - *g_exact_left} * g_exact_poll_ns; }
void (*g_exact_steps[4])() = {};

// ARM reads its counter out of order with the memory around it: without this a pause could begin a tick
// or two before a time another thread had been given, and the clock went back by that.
void in_order() {
#if defined(__aarch64__)
    asm volatile("isb" ::: "memory");
#endif
}
int64_t since_start() {
    if (int64_t (*const clock)() = g_host_clock.load(std::memory_order_acquire)) return clock();
    if (g_exact_poll_ns) return static_cast<int64_t>(exact_now());
    in_order();
    const Clock::time_point now = Clock::now();
    in_order();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now - g_start).count();
}
struct ClockReading {
    uint64_t ns;
    bool paused;
};

// The gap between the newest reading and now goes to the time spent paused, but for a little: a
// reading up to kNote newer than the one noted may have been handed out, and time never goes back.
// (Nobody is woken for it: a deadline's waiter reads the clock again when its wait ends.)
void leave_out_gap() {
    const std::lock_guard lock(g_writer);
    const int64_t seen = g_seen.load(), now = since_start();
    if (g_paused_at.load() >= 0 || seen < 0 || now - seen < kGap) return;  // (another reader has done it)
    g_sequence.fetch_add(1);
    g_paused_total.fetch_add(now - seen - 2 * kNote);
    g_seen.store(now);
    g_sequence.fetch_add(1);
    g_gaps.fetch_add(1);
}

ClockReading read_guest_clock() {
    // The sound CPU reads this concurrently with the window pausing/resuming.
    // Sequentially consistent atomics keep both state loads between the
    // sequence loads; readers retry rather than mixing two clock states.
    for (;;) {
        const uint64_t sequence = g_sequence.load();
        if (sequence & 1u) {
            // The audio reader can outrank the window thread. Park briefly
            // rather than starving a pre-empted writer while its state is odd.
            std::this_thread::sleep_for(std::chrono::microseconds(1));
            continue;
        }
        const int64_t at = g_paused_at.load();
        const int64_t total = g_paused_total.load();
        // (Read before the clock: a reading taken before a gap and used after it isn't one.)
        int64_t seen = g_seen.load();
        const int64_t now = at >= 0 ? at : since_start();
        if (at < 0 && g_sequence.load() == sequence) {
            if (seen >= 0 && now - seen >= kGap) {
                leave_out_gap();
                continue;
            }
            if (now - seen >= kNote || seen < 0) g_seen.compare_exchange_strong(seen, now);
        }
        if (g_sequence.load() == sequence) return {static_cast<uint64_t>(now - total), at >= 0};
    }
}

}  // namespace

uint64_t guest_ns() { return read_guest_clock().ns; }

std::optional<uint64_t> running_guest_ns() {
    const auto reading = read_guest_clock();
    if (reading.paused) return std::nullopt;
    return reading.ns;
}

bool guest_clock_paused() { return g_paused_at.load() >= 0; }

bool computer_slept() {
    static std::atomic<unsigned> told{0};
    const unsigned gaps = g_gaps.load();
    bool slept = told.exchange(gaps) != gaps;
#if defined(__linux__)
    // Its steady clock stands still while it sleeps: no gap to see there; another one counts on.
    timespec steady{}, boot{};
    if (clock_gettime(CLOCK_MONOTONIC, &steady) == 0 && clock_gettime(CLOCK_BOOTTIME, &boot) == 0) {
        static std::atomic<int64_t> ahead{-1};
        const int64_t now = (int64_t(boot.tv_sec) - steady.tv_sec) * 1000 + (int64_t(boot.tv_nsec) - steady.tv_nsec) / 1'000'000;
        const int64_t before = ahead.exchange(now);
        slept |= before >= 0 && now - before >= 2000;
    }
#endif
    return slept;
}

void set_host_clock(int64_t (*clock)()) {
    const std::lock_guard lock(g_writer);
    g_sequence.fetch_add(1);
    g_host_clock.store(clock);
    g_seen.store(-1);
    g_sequence.fetch_add(1);
}

void set_guest_clock_waker(void (*wake)()) { g_wake.store(wake); }

bool exact_time() { return g_exact_poll_ns != 0; }
void exact_start(uint32_t* left) { g_exact_left = left; }
void exact_expire() {
    g_exact_ns = exact_now();
    g_exact_granted = *g_exact_left = 0;
}
void exact_poll() {
    if (*g_exact_left) --*g_exact_left;
    else g_exact_ns += g_exact_poll_ns;
    exact_expire();
    if (g_exact_ns < g_exact_next) return;
    g_exact_next += kExactStep;
    for (void (*const step)() : g_exact_steps)
        if (step) step();
}
void exact_grant(uint64_t deadline) {
    exact_expire();
    const uint64_t until = std::min(deadline, g_exact_next);
    const uint64_t polls = until > g_exact_ns ? (until - g_exact_ns + g_exact_poll_ns - 1) / g_exact_poll_ns : 1;
    g_exact_granted = *g_exact_left = static_cast<uint32_t>(polls);
}
void add_exact_step(void (*step)()) {
    for (auto& place : g_exact_steps)
        if (!place) {
            place = step;
            return;
        }
    std::abort();  // (more kinds of step than there are)
}

void pause_guest_time(bool paused) {
    {
        const std::lock_guard lock(g_writer);
        const int64_t at = g_paused_at.load();
        if (paused == (at >= 0)) return;
        g_sequence.fetch_add(1);
        if (paused) {
            g_paused_at.store(since_start());
        } else {
            const int64_t now = since_start();
            g_paused_total.fetch_add(now - at);
            g_seen.store(now);  // (however long the pause was, it was no gap)
            g_paused_at.store(-1);
        }
        g_sequence.fetch_add(1);
    }
    if (const auto wake = g_wake.load()) wake();
}

}  // namespace dreamcast
