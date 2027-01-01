// The console's own settings (language, stereo or mono) as Shinobi's settings
// library gives them to the game: its three queries the game makes, native,
// answered from msr.ini's [console] (dreamcast::game::set_console), the way
// Toy Commander's port answers its own copy. docs/runtime.md, "The
// console's settings".
//
// Runtime code: no std::format.
#pragma once

#include <ctime>
#include <optional>

namespace msr {

struct GamePlaces;

// Registers the natives for the build's three queries (MSR.BIN's 0x8C1304BC, 0x8C13043E and
// 0x8C130408: GamePlaces, msr/recomp/known_builds.cpp, which lists them as replaced too).
void install_console_settings(const GamePlaces& places);
// The program is another region's (an unchecked build), which has that region's languages.
void set_other_region(bool other);

// Time Zone Select (GamePlaces::time_zone_select, wrapped): the first time it opens after each
// start of the game, at the computer's own zone (its offset from UTC now, daylight saving
// included, to the nearest hour, -11 to +12) rather than the game's default (Pacific time on the
// North American disc), as Clock Settings starts at the computer's time. Not with QILIN_CLOCK
// (scripted runs keep the game's default, so their times of day don't follow the machine).
void install_time_zone(const GamePlaces& places);
// The zone the player chose there at an earlier start: offered in place of the computer's. `changed` is told of each
// new choice, to be kept (nothing: the computer's own).
void keep_time_zone(std::optional<int> kept, void (*changed)(std::optional<int> zone));
// The game started again (the launcher's hand-back): the next Time Zone Select starts at the
// computer's zone again.
void restart_time_zone();
// The zone Time Zone Select offers for a local and a UTC calendar time of the same moment.
int time_zone_hours(const std::tm& local, const std::tm& utc);

}  // namespace msr
