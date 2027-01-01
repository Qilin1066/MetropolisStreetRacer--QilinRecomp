// The sound chip's real-time clock (0x00710000), which keeps the date and
// time: seconds since 1950-01-01 00:00, as two 16-bit halves in 32-bit
// words (high at +0, low at +4), with a write enable at +8. Here it is the
// host's local clock; each half can be written independently, and a time
// the game sets is kept as an offset from it.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>

namespace shinobi {

void map_rtc();

// The console's clock goes on between two starts of a game (it has a battery): `offset`, the game's time less the
// host's in seconds, as an earlier start left it, and `changed`, called with a new one each time the game sets the
// clock (twice for one setting: each half is a write). Before map_rtc. Not used while the time is a scripted run's.
void keep_rtc(int64_t offset, void (*changed)(int64_t offset));
// Whether the clock is a scripted run's (QILIN_CLOCK, QILIN_EXACT), which keeps nothing.
bool rtc_scripted();

}  // namespace shinobi
