// What a game's port gives the shared Dreamcast code (dreamcast/src): the
// parts of the console's system software it replaces that the hardware's
// side needs. Each game's program defines these (toycommander/src for Toy
// Commander), because where they live in guest memory is the game's build's.
#pragma once

#include <cstdint>

#include "guest.hpp"
#include "hud.hpp"

namespace dreamcast::game {

// Deliver the graphics chip's level-6 interrupt (INTEVT 0x320).
void graphics_interrupt(qilin::rt::Context& c);
// Deliver the system bus's level-4 interrupt (INTEVT 0x360).
void system_bus_interrupt(qilin::rt::Context& c);
// A timer unit underflow interrupt (INTEVT 0x400, 0x420 or 0x440): the game's handler for it.
void timer_interrupt(qilin::rt::Context& c, uint32_t intevt);
// The console's own settings the game reads: its language (1 English,
// 2 German, 3 French, 4 Spanish) and stereo or mono sound.
void set_console(unsigned language, bool stereo);
// The disc is known to have its text in this language: the first start then takes the player's own.
bool has_language(unsigned language);
// Called when the game changes the console's sound mode itself (the system
// software writes it to flash memory): the settings file keeps it.
void on_sound_mode(void (*save)(bool stereo));
// How much the game's camera is widened now (1: its own 4:3). Both games
// have a 16:9 screen mode (Toy Commander's "Wide Screen (16/9)", Toy Racer's
// "Screen mode: 16/9") that widens the cameras' view by 4/3 and draws
// anamorphic, for a widescreen television to stretch. Each port replaces the
// function that switches it (natives) with one that widens the cameras by
// what the screen asks for (video::screen_widening) whatever the option, so
// the renderer draws that much wider and nothing is stretched.
float widening();
// Widens the game's cameras by this (from 1), as its screen mode switch does
// by 4/3: the cameras in use scaled now, new ones taking the factor. The
// switch's native calls it, and video.cpp at each render, so the picture
// follows the screen from the first frame and when the window is resized.
// Guest thread only.
void widen_to(float target);
// A movie is playing. The movies are 4:3 pictures in the game's 640x480
// whatever its screen mode, so they're shown at 4:3, never stretched.
bool movie_playing();
// The game can be drawn at other frame rates (the settings menu then offers frame_rate).
// set_frame_rate: the player's choice (Settings::frame_rate: kFrameRate* or pictures a second)
// and the display's refresh (Hz, 0 unknown; only looked up for kFrameRateDisplay, and for
// kFrameRateUnlimited with vsync, which holds the pictures to it); called at every
// vertical blank on the guest thread, so a change takes effect at once.
bool frame_rate_choice();
void set_frame_rate(unsigned rate, double display_hz);
// A main-menu scene or the native adjustment page: keep its 3D widgets and
// text in the same proportional UI space, independently of the world camera.
bool menu_scene();
// Native gameplay safe rectangles or the Screen Borders preview; empty for
// other menus, movies and unsupported games. Guest thread only.
hud::Viewports hud_viewports(const ta::Scene& scene);

}  // namespace dreamcast::game
