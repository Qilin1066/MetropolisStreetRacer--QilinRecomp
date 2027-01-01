// The game's frame rate: the pictures it draws a second, its own (60 in its menus, 30 in a race)
// or 60 throughout, from msr.ini's frame_rate (dreamcast::game::set_frame_rate), with the race's
// physics kept at the game's own rate and the pictures between interpolated.
// docs/runtime.md, "Frame rate".
//
// Runtime code: no std::format.
#pragma once

namespace qilin::rt {
struct Context;
}

namespace msr {

struct GamePlaces;

// Registers the natives for the game's two frame-rate setters (MSR.BIN's 0x8C02D0D0 and
// 0x8C02D0E6; msr/recomp/known_builds.cpp lists them as replaced) and its picture count, at the
// build's places (game_places.hpp), and the wrappers of its physics: the race's world step, a
// car's step and a car's update (0x8C03BAD4, 0x8C03C14E, 0x8C0AB7B8, wrapped). own_refresh: the
// display refresh the program starts with (the float at GamePlaces' frame_rate.refresh in its
// file: 60.0, or a PAL build's 50.0), the vertical blanks' own rate before the game asks for one
// and after a restart.
void install_frame_rate(const GamePlaces& places, double own_refresh = 60.0);
// Discard interpolation and timeline state before loading a fresh game image.
void restart_frame_rate();
// Called after each run of the camera's drawing (0x8C01CC20, wrapped here), once it has set up the
// view for a picture: the port's widescreen widens that view there (widen_view). nullptr: nothing.
void set_after_camera(void (*hook)(qilin::rt::Context& c));
// For what samples the game's RAM once a console vertical blank (RetroAchievements): while a race
// is drawn faster than the game's own rate, the port's vertical blanks are the chosen rate's and
// RAM between the game's steps holds what is shown (cars between their states, velocities in the
// port's units). Then `hook` is called after each of the game's world steps, on its own values,
// once for each console blank that step stands for (2 at 30 a second), and drawn_faster() is
// true; otherwise drawn_faster() is false and the caller paces itself by console_refresh().
void on_console_blank(void (*hook)());
bool drawn_faster();
double console_refresh();
// The widescreen's side (msr/src/game.cpp, in msr_game): widens the view the camera's drawing just
// set up by the screen's widening, and forgets what it widened before a fresh game image.
void widen_view(qilin::rt::Context& c);
void extend_draw_distance(unsigned multiplier);
void restart_widescreen();
// The build's places for the interrupts' default handler and the widescreen (game.cpp), 0
// where an unchecked build's weren't found (no widescreen; every handler the table has is called).
void use_game_places(const GamePlaces* places);

}  // namespace msr
