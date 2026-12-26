// The guest's time: what the timers, the video timing, the sound and the
// frame pacing read. The host's steady clock since start, less the time the
// game spent paused (the settings menu) and the time the computer slept: a gap between two
// readings longer than a running game ever leaves (the sound's mixer reads it 200 times a second)
// is left out, as a pause is. A lid closed over a running race woke hours later in the game too:
// its countdown over, every timer's missed periods at once.
#pragma once

#include <cstdint>
#include <optional>

namespace dreamcast {

uint64_t guest_ns();
// Deadline consumers need an active timestamp and pause flag from the same clock read.
std::optional<uint64_t> running_guest_ns();
// Convert without overflowing the intermediate product after days of uptime.
// Rates are samples/second; audio-rate results fit across the timestamp range.
constexpr uint64_t samples_at(uint64_t nanoseconds, uint32_t rate) {
    return (nanoseconds / 1'000'000'000u) * rate +
           (nanoseconds % 1'000'000'000u) * rate / 1'000'000'000u;
}
// Stops the guest's time (true) and starts it again (false).
void pause_guest_time(bool paused);
bool guest_clock_paused();
// Whether the computer has slept (or the whole program stood still for seconds) since the last call.
bool computer_slept();
// A clock in place of the host's, in nanoseconds (tests); null: the host's again.
void set_host_clock(int64_t (*clock)());
// Called after a pause/resume change is published, to recheck pending deadlines.
void set_guest_clock_waker(void (*wake)());

// ---- exact runs (QILIN_EXACT, for tests) ----
// Two runs of one build differ: the host's clock, and which thread it runs when, decide at which
// instruction a blank, a timer or the sound CPU comes in, and the traffic is another one. With
// QILIN_EXACT=1 (or the nanoseconds a poll counts for, 2 to 100000) the guest's time is counted, not
// measured: each poll of the lifted code (a loop's head) is 25 ns. Everything else follows on the
// guest's thread at fixed guest times: the blanks and timers at their poll, and every half
// millisecond the steps below (the sound CPU, the mixer), each finished before the game goes on. The
// console's clock starts at a fixed date (rtc.cpp), and there is no sound device. Two runs with the
// same input and saves are then the same, instruction for instruction, however busy the computer
// is; every 60th picture's memory is in the log (program.cpp), so two builds can be compared.
bool exact_time();
// The polls until something is due are counted down where they are made (the runtime's
// g_exact_left, `left` here), so that only the last of them comes to the interrupts' service.
void exact_start(uint32_t* left);
// The poll that came to the service: its time, and the steps that came due.
void exact_poll();
// The polls until `deadline`, or the next step if that is sooner, needn't come.
void exact_grant(uint64_t deadline);
// The next poll comes to the service, whatever was granted (something was raised).
void exact_expire();
// Called every kExactStep of guest time in an exact run, on the guest's thread, in the order added.
constexpr uint64_t kExactStep = 500'000;
void add_exact_step(void (*step)());

}  // namespace dreamcast
