// The console's own settings (language, stereo or mono) as Shinobi's settings
// library gives them to the game: its three queries the game makes, native,
// answered from msr.ini's [console] (dreamcast::game::set_console), the way
// Toy Commander's port answers its own copy. docs/runtime.md, "The
// console's settings".
//
// Runtime code: no std::format.
#pragma once

namespace msr {

struct GamePlaces;

// Registers the natives for the build's three queries (MSR.BIN's 0x8C1304BC, 0x8C13043E and
// 0x8C130408: GamePlaces, msr/recomp/known_builds.cpp, which lists them as replaced too).
void install_console_settings(const GamePlaces& places);

}  // namespace msr
