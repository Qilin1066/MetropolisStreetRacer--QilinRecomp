// The clock used by video, timers and the two audio threads, without a game.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <limits>
#include <thread>
#include <vector>
#include "clock.hpp"
#include "interrupt_clock.hpp"

namespace {
dreamcast::InterruptClock* deadline_clock = nullptr;
std::atomic<unsigned> notifications{0};
}

int main() {
    using namespace std::chrono_literals;
    std::atomic<unsigned> failures{0};
    const auto check = [&](bool ok, const char* what) {
        if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
    };
    dreamcast::pause_guest_time(true);
    const uint64_t frozen = dreamcast::guest_ns();
    dreamcast::pause_guest_time(true);  // idempotent
    std::this_thread::sleep_for(2ms);
    check(dreamcast::guest_ns() == frozen, "clock stays frozen");
    dreamcast::pause_guest_time(false);
    dreamcast::pause_guest_time(false);
    check(dreamcast::guest_ns() >= frozen, "resume stays monotonic");

    std::atomic<bool> start{false};
    std::vector<std::thread> threads;
    for (unsigned r = 0; r < 4; ++r) threads.emplace_back([&] {
        while (!start.load()) std::this_thread::yield();
        uint64_t previous = dreamcast::guest_ns();
        for (unsigned i = 0; i < 100000; ++i) {
            const uint64_t now = dreamcast::guest_ns();
            if (now < previous || now > 60'000'000'000ull) { ++failures; break; }
            previous = now;
        }
    });
    for (unsigned w = 0; w < 2; ++w) threads.emplace_back([&] {
        while (!start.load()) std::this_thread::yield();
        for (unsigned i = 0; i < 20000; ++i) {
            dreamcast::pause_guest_time(true);
            dreamcast::pause_guest_time(false);
        }
    });
    start = true;
    for (auto& thread : threads) thread.join();
    dreamcast::pause_guest_time(false);
    check(dreamcast::guest_ns() >= frozen, "concurrent pauses do not underflow");

    constexpr uint64_t day = 86400ull * 1'000'000'000ull;
    check(dreamcast::samples_at(6 * day, 44100) == 6ull * 86400 * 44100, "six-day audio clock");
    check(dreamcast::samples_at(1'000'000'001ull, 44100) == 44100, "sample conversion truncates fractions");
    constexpr uint64_t maximum = std::numeric_limits<uint64_t>::max();
    check(dreamcast::samples_at(maximum, 44100) ==
          813501413650591ull,
          "full timestamp range at the audio sample rate");
    {
        using Clock = dreamcast::InterruptClock;
        const auto wait_for_notification = [](unsigned count) {
            const auto end = std::chrono::steady_clock::now() + 2s;
            while (notifications.load() < count && std::chrono::steady_clock::now() < end)
                std::this_thread::sleep_for(1ms);
            return notifications.load() == count;
        };
        Clock scheduler([] { ++notifications; });
        deadline_clock = &scheduler;
        dreamcast::set_guest_clock_waker([] { deadline_clock->clock_changed(); });
        dreamcast::pause_guest_time(true);
        const auto now = dreamcast::guest_ns();
        scheduler.schedule(Clock::Source::blank, now + 10'000'000);
        scheduler.schedule(Clock::Source::timer, now);
        scheduler.schedule(Clock::Source::timer, Clock::no_deadline);
        std::this_thread::sleep_for(20ms);
        check(notifications.load() == 0, "paused guest deadlines do not expire");
        dreamcast::pause_guest_time(false);
        check(wait_for_notification(1), "resuming rearms the video deadline");
        scheduler.schedule(Clock::Source::timer, dreamcast::guest_ns() + 1'000'000'000);
        scheduler.schedule(Clock::Source::timer, dreamcast::guest_ns());
        check(wait_for_notification(2), "earlier timer deadline wakes the scheduler");
        std::this_thread::sleep_for(5ms);
        check(notifications.load() == 2, "consumed deadlines do not wake the guest again");
        dreamcast::set_guest_clock_waker(nullptr);
    }
    std::printf("clock_test: %u failures\n", failures.load());
    return failures.load() ? 1 : 0;
}
