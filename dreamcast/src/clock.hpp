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

}  // namespace dreamcast
