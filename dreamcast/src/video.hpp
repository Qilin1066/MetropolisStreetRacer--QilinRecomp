// The port's screen: the window (or, headless, an image), the renderer, and
// what joins them to the PowerVR2's registers. STARTRENDER draws the scene
// the tile accelerator has taken into its frame buffer; the vertical blank
// shows the frame buffer the display reads.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace qilin::host { class AudioOut; }

#include "maple.hpp"

namespace dreamcast::video {

// Reads the settings (<game>.ini in the data folder), opens the window
// and creates the renderer and the settings menu. QILIN_HEADLESS=1: no window
// and no menu (for machines without a display, and tests). QILIN_SCALE=<n>:
// host pixels per game pixel (the settings' internal_scale otherwise).
// QILIN_SHOT writes selected pictures as frame_<number>.ppm in its folder
// (with QILIN_SHOT_SCREEN=1, headless, also as the screen shows them,
// screen_<number>.ppm); QILIN_RESIZE resizes the headless screen on the way.
// QILIN_PICTURES ends the run after presenting the requested picture.
void start();
// A game that can extend its own rendering distance enables the menu option before start.
void offer_draw_distance();
unsigned draw_distance();

// STARTRENDER: draws the scene into its frame buffer.
void render();

// The vertical blank: shows the frame buffer the display reads, if anything
// was drawn since the last one shown; polls the window; runs the settings
// menu (F1 or Esc), where the game parks while it's open.
void vblank();

// The controls on a Maple port (0-3): port A is the host's first pad and the
// keyboard, as the settings bind them (settings.hpp: by default the pad's
// buttons by name, the arrows the stick, I J K L the d-pad, Z A, X B, A X,
// S Y, Enter Start, Q and W the triggers); ports B to D are the host's other
// pads, as they are connected (their buttons as the settings bind port A's
// pad buttons). As of the last poll; nothing while the settings menu is open.
maple::Controls controls(unsigned port);

// Called at each vertical blank, before anything else (the port's progress
// report), with QILIN_PROGRESS set (and not starting with 0): off, nothing is
// called; and the pictures shown so far.
void on_blank(void (*hook)());
// Gameplay work that must run on the guest thread at vertical blank.
void on_gameplay_blank(void (*hook)());
void notify(const std::string& message);
// A steering wheel's paddles shift: the Dreamcast buttons (maple::k...) the left one and the right one press, while
// the settings leave them as they were (L and R).
void set_paddles(uint16_t left, uint16_t right);
// A read of the disc image failed: `read` (one try, the image opened anew: qilin/host/disc_help.hpp) is tried again for
// two seconds, on a thread of its own with the game paused, then whenever the player says so. True once it worked; the
// player quitting ends the program. On the window's thread, from the game's own code. Without a window or a menu nobody
// can be asked: false after the two seconds.
bool help_disc(const std::function<bool()>& read);
// One read of the disc image, and whether it worked. The system can leave a read unanswered (a drive waking up, a network
// folder out of reach) instead of failing it, and the window with it: after a second the game stands still and says why,
// the window answering, until the read is over. `on_window` runs what it is given on the window's thread, which waits for
// the caller meanwhile (or is the caller). Without a window the read is just done.
bool read_disc(const std::function<bool()>& read, const std::function<void(const std::function<void()>&)>& on_window);
uint64_t pictures_shown();

// Shows a picture the port made itself, `rgba` width x height,
// after polling the window.
void show(uint32_t width, uint32_t height, const uint8_t* rgba);
// While that picture stands (a film waiting for its next one, or playing its last notes): the window answered, and the
// settings menu and the controls on the screen looked after as with a new picture.
void hold();

// The window's events, from the thread that opened it (a call from any other
// does nothing). Ends the program when the player closes the window.
void poll();
// Extra audio streams (the intro) use the same device, volume and focus mute.
std::string audio_device();
void apply_audio_settings(qilin::host::AudioOut& output);
// How much wider than 4:3 the screen is (its width over height, times 3/4),
// positive for every screen shape (below 1 for portrait): what the game's camera is widened by
// (game.hpp). Safe from any thread.
float screen_widening();

}  // namespace dreamcast::video
