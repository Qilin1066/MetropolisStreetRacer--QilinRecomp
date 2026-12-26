// The clock used by video, timers and the two audio threads, without a game.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <thread>
#include <vector>
#include "bus.hpp"
#include "clock.hpp"
#include "game.hpp"
#include "guest.hpp"
#include "interrupt_clock.hpp"
#include "sh4.hpp"
#include "wake_margin.hpp"

namespace {
std::atomic<int64_t> host_time{0};  // the host clock of the sleep's check
dreamcast::InterruptClock* deadline_clock = nullptr;
std::atomic<unsigned> notifications{0};
constexpr uint32_t kTmu = 0xFFD80000u, kIpra = 0xFFD00004u;
qilin::rt::Device timer_device{}, dmac_device{}, timer_area7{}, dmac_area7{};
uint32_t ipra = 0;
bool disable_timer0 = false;
std::atomic<bool> asked{false};  // the sleeping guest's interrupt
std::vector<uint32_t> timer_events;
}

namespace qilin::rt {
void map(const Device& device) {
    if (device.lo == kTmu) timer_device = device;
    if (device.lo == 0xFFA00000u) dmac_device = device;
    if (device.lo == 0x1FD80000u) timer_area7 = device;
    if (device.lo == 0x1FA00000u) dmac_area7 = device;
}
uint32_t bus_read(uint32_t address, unsigned size) {
    if (address != kIpra || size != 2) std::abort();
    return ipra;
}
void request_irq_poll() {}
}  // namespace qilin::rt

namespace dreamcast::game {
void timer_interrupt(qilin::rt::Context&, uint32_t event) {
    timer_events.push_back(event);
    timer_device.write(kTmu + 0x10u + ((event - 0x400u) / 0x20u) * 12u, 0x24u, 2);
    if (disable_timer0 && event == 0x420u) ipra &= ~0xF000u;
}
}  // namespace dreamcast::game

// An exact run's clock (QILIN_EXACT=1, which dreamcast_exact_clock_test sets): counted by the polls,
// the same however long the host takes, and its steps every half millisecond, in the order added.
int exact_clock() {
    static std::vector<int> steps;
    static uint64_t late = 0;
    static uint32_t left = 0;
    dreamcast::exact_start(&left);
    dreamcast::add_exact_step([] { steps.push_back(1), late = std::max(late, dreamcast::guest_ns() % dreamcast::kExactStep); });
    dreamcast::add_exact_step([] { steps.push_back(2); });
    bool ok = dreamcast::exact_time() && dreamcast::guest_ns() == 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ok = ok && dreamcast::guest_ns() == 0;
    // As the runtime polls: counted down where nothing is due, with the time right in between, and
    // now and then a grant given up half way.
    unsigned served = 0;
    for (uint64_t k = 1; k <= 100'000; ++k) {
        if (left > 1) --left;
        else ++served, dreamcast::exact_poll(), dreamcast::exact_grant(1'000'010);
        ok = ok && dreamcast::guest_ns() == k * 25;
        if (k % 7'777 == 0) dreamcast::exact_expire();
    }
    ok = ok && late < 25 && served < 60'100 && steps == std::vector<int>{1, 2, 1, 2, 1, 2, 1, 2, 1, 2};
    if (!ok) std::fprintf(stderr, "clock_test: an exact run's clock\n");
    return ok ? 0 : 1;
}

int main(int argc, char**) {
    if (argc > 1) return exact_clock();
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
    check(!dreamcast::running_guest_ns(), "paused time cannot be used for a running deadline");
    dreamcast::pause_guest_time(false);
    dreamcast::pause_guest_time(false);
    check(dreamcast::running_guest_ns().value_or(0) >= frozen, "resume publishes a running timestamp");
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

    dreamcast::map_sh4_peripherals();
    constexpr uint32_t sar2 = 0xFFA00020u, count2 = 0xFFA00028u, control2 = 0xFFA0002Cu, operation = 0xFFA00040u;
    dmac_device.write(operation, 0x8207u, 4);
    check(dmac_device.read(operation, 4) == 0x8201u, "DMAC: the guest cannot set DMAOR error status flags");
    dmac_device.write(sar2, 0x0C010000u, 4);
    dmac_device.write(count2, 0xAB000002u, 4);
    dmac_device.write(control2, 0x12C3u, 4);
    check(dreamcast::dma_channel2().dmatcr == 2u, "DMAC: upper bits of the transfer count are discarded");
    check(dreamcast::dma_channel2().chcr == 0x12C1u, "DMAC: the guest cannot set TE");
    dreamcast::end_dma_channel2(64);
    dmac_device.write(control2, 0x12C0u, 4);
    check(dmac_device.read(sar2, 4) == 0x0C010040u && dmac_device.read(count2, 4) == 0,
          "DMAC: channel 2 advances its source and drains its count");
    check(dmac_device.read(control2, 4) == 0x12C2u, "DMAC: TE stays set if written to before being read");
    dmac_device.write(control2, 0x12C2u, 4);
    check(dmac_device.read(control2, 4) == 0x12C2u, "DMAC: writing one retains TE after reading it");
    dmac_device.write(control2, 0x12C0u, 4);
    check(dmac_device.read(control2, 4) == 0x12C0u, "DMAC: reading TE and writing zero acknowledges completion");
    dmac_device.write(control2, 0x22C1u, 4);
    dreamcast::end_dma_channel2(64);
    check(dmac_device.read(sar2, 4) == 0x0C010000u, "DMAC: decrement mode moves SAR2 backwards");
    dmac_device.write(control2, 0x02C1u, 4);
    dreamcast::end_dma_channel2(64);
    check(dmac_device.read(sar2, 4) == 0x0C010000u, "DMAC: fixed mode preserves SAR2");
    check(dmac_area7.read != nullptr && timer_area7.write != nullptr, "Area 7 maps both control blocks");
    if (dmac_area7.read && timer_area7.write) {
        check(dmac_area7.read(0x1FA00020u, 4) == dmac_device.read(sar2, 4), "Area 7 reads the same DMA register as P4");
        timer_area7.write(0x1FD80008u, 17, 4);
        check(timer_device.read(kTmu + 8, 4) == 17, "Area 7 writes the same timer register as P4");
        timer_device.write(kTmu + 8, UINT32_MAX, 4);
    }
    timer_device.write(kTmu, 0xFFu, 1);
    check(timer_device.read(kTmu, 1) == 1u, "TOCR reads only its TCOE bit");
    timer_device.write(kTmu, 0xFEu, 1);
    check(timer_device.read(kTmu, 1) == 0u, "TOCR clears TCOE without retaining reserved bits");
    timer_device.write(kTmu + 0x10u, 0xFEDCu, 2);
    check(timer_device.read(kTmu + 0x10u, 2) == 0x1Cu, "TCR0 ignores channel 2 capture bits and other reserved bits");
    bool rejected = false;
    try { timer_device.write(kTmu + 0x10u, 0, 4); }
    catch (const qilin::rt::Stop&) { rejected = true; }
    check(rejected && timer_device.read(kTmu + 0x10u, 2) == 0x1Cu, "Incorrect timer access width leaves the register unchanged");
    timer_device.write(kTmu + 0x28u, 0x0244u, 2);
    timer_device.write(kTmu + 0x2Cu, 0xFFFFFFFFu, 4);
    check(timer_device.read(kTmu + 0x28u, 2) == 0x44u && timer_device.read(kTmu + 0x2Cu, 4) == 0,
          "TMU2 accepts capture control while the unwired, read-only capture register remains unchanged");
    for (uint32_t selector : {6u, 7u}) {
        timer_device.write(kTmu + 4, 0, 1);
        timer_device.write(kTmu + 0x24u, 5, 4);
        timer_device.write(kTmu + 0x28u, 0x20u | selector, 2);
        timer_device.write(kTmu + 4, 4, 1);
        std::this_thread::sleep_for(2ms);
        ipra = 0x00F0u;
        qilin::rt::Context context{};
        uint64_t due = dreamcast::InterruptClock::no_deadline;
        dreamcast::timer_interrupts(context, due);
        check(due == dreamcast::InterruptClock::no_deadline && timer_device.read(kTmu + 0x24u, 4) == 5,
              "An unwired clock leaves its counter stopped and schedules no interrupt");
    }
    timer_device.write(kTmu + 4u, 0, 1);
    const auto dispatch_timers = [] {
        timer_events.clear();
        ipra = 0x2700u;  // Timer 1 at priority 7, Timer 0 at priority 2.
        timer_device.write(kTmu + 4, 0, 1);
        for (const uint32_t offset : {0u, 12u}) {
            timer_device.write(kTmu + 0x0Cu + offset, 0, 4);
            timer_device.write(kTmu + 0x10u + offset, 0x24u, 2);
        }
        timer_device.write(kTmu + 4, 3, 1);
        std::this_thread::sleep_for(2ms);
        qilin::rt::Context context{};
        context.sr = 0;
        uint64_t next_deadline = dreamcast::InterruptClock::no_deadline;
        dreamcast::timer_interrupts(context, next_deadline);
    };
    dispatch_timers();
    check(timer_events == std::vector<uint32_t>{0x420u, 0x400u}, "TMU dispatches the higher-priority timer first");
    disable_timer0 = true;
    dispatch_timers();
    check(timer_events == std::vector<uint32_t>{0x420u}, "TMU honors a priority change made by the first handler");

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
        dreamcast::set_guest_clock_waker([] {
            dreamcast::pause_guest_time(dreamcast::guest_clock_paused());
            deadline_clock->clock_changed();
        });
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
    {
        // How long before a blank the guest's thread wakes.
        dreamcast::WakeMargin m;
        for (int i = 0; i < 400; ++i) m.woke(5'000);
        check(m.ns() == dreamcast::WakeMargin::kLeast, "a computer that wakes it in time: hardly before");
        m.woke(1'500'000);
        check(m.ns() > 900'000 && m.ns() < 1'200'000, "one late wake counts half");
        for (int i = 0; i < 8; ++i) m.woke(1'200'000);
        check(m.ns() > 1'200'000 && m.ns() < dreamcast::WakeMargin::kMost, "always as late: ahead of that");
        for (int i = 0; i < 20; ++i) m.woke(12'000'000);
        check(m.ns() == dreamcast::WakeMargin::kMost, "never more than the most");
    }
    {
        // The guest's thread asleep in the clock.
        using Clock = dreamcast::InterruptClock;
        constexpr uint64_t period = 16'666'667;
        Clock clock([] {
            asked = true;
            deadline_clock->wake();
        });
        deadline_clock = &clock;
        dreamcast::set_guest_clock_waker([] { deadline_clock->clock_changed(); });
        bool early = false;
        for (int i = 0; i < 20; ++i) {
            asked = false;
            const uint64_t due = dreamcast::guest_ns() + 500'000 * uint64_t(i % 8);
            clock.schedule(i % 2 ? Clock::Source::blank : Clock::Source::timer, due);
            clock.sleep(asked, period);
            early |= !asked || dreamcast::guest_ns() < due;
        }
        check(!early, "the guest sleeps until its deadline, and not less");
        asked = true;
        clock.sleep(asked, period);  // (would wait for ever)
        asked = false;
        std::thread other([&] {
            std::this_thread::sleep_for(5ms);
            asked = true;
            clock.wake();
        });
        clock.sleep(asked, period);
        other.join();
        check(asked, "an interrupt with no deadline wakes the guest");
        asked = false;
        const uint64_t due = dreamcast::guest_ns() + 20'000'000;
        clock.schedule(Clock::Source::blank, due);
        std::thread menu([] {
            dreamcast::pause_guest_time(true);
            std::this_thread::sleep_for(40ms);
            dreamcast::pause_guest_time(false);
        });
        clock.sleep(asked, period);
        check(asked && dreamcast::guest_ns() >= due, "a pause while the guest sleeps puts its deadline off");
        menu.join();
        dreamcast::set_guest_clock_waker(nullptr);
    }
    {
        // The computer asleep for an hour with the game running: read from two threads, the game's
        // clock goes on where it was, never back; a pause of an hour is no gap.
        constexpr int64_t second = 1'000'000'000, hour = 3600 * second;
        host_time = int64_t(dreamcast::guest_ns()) + 10 * hour;
        dreamcast::set_host_clock([] { return host_time.load(); });
        const uint64_t base = dreamcast::guest_ns();
        for (int i = 0; i < 100; ++i) host_time += second / 100, (void)dreamcast::guest_ns();
        check(dreamcast::guest_ns() - base == uint64_t(second) && !dreamcast::computer_slept(), "a running second is a second");
        host_time += 3 * second / 2;
        check(dreamcast::guest_ns() - base == uint64_t(5 * second / 2) && !dreamcast::computer_slept(), "a stall of a second and a half counts");
        std::atomic<bool> stop{false};
        std::vector<std::thread> readers;
        for (unsigned r = 0; r < 2; ++r) readers.emplace_back([&] {
            uint64_t before = dreamcast::guest_ns();
            while (!stop.load()) {
                const uint64_t now = dreamcast::guest_ns();
                if (now < before || now - base > uint64_t(4 * second)) ++failures;
                before = now;
            }
        });
        std::this_thread::sleep_for(2ms);
        host_time += hour;
        std::this_thread::sleep_for(5ms);
        stop = true;
        for (auto& reader : readers) reader.join();
        const uint64_t awake = dreamcast::guest_ns() - base;
        check(awake >= uint64_t(5 * second / 2) && awake < uint64_t(3 * second), "an hour's sleep is left out of the game's clock");
        check(dreamcast::computer_slept() && !dreamcast::computer_slept(), "and told once");
        dreamcast::pause_guest_time(true);
        host_time += hour;
        dreamcast::pause_guest_time(false);
        check(dreamcast::guest_ns() - base == awake && !dreamcast::computer_slept(), "an hour's pause is a pause");
        dreamcast::set_host_clock(nullptr);
    }
    std::printf("clock_test: %u failures\n", failures.load());
    return failures.load() ? 1 : 0;
}
