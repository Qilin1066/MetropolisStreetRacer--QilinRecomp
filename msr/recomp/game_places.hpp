// Where a known build of Metropolis Street Racer keeps what the port's own parts work on: the
// natives it registers (console.cpp, frame_rate.cpp, launcher.cpp) and the places its widescreen
// and interrupts read (game.cpp). One row a build, beside its KnownBuild (known_builds.cpp), so
// another region's disc is one row more; a build with no row (an unchecked one: `qilin lift
// --unchecked`) has none of these parts.
//
// The frame-rate setters can also be found by their shape (find_frame_rate, find_frame_steps):
// the known build's row is checked against that (msr/tests), and the shape is what a new build's
// row starts from.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace msr {

// The game's two frame-rate setters and what they write (msr/src/frame_rate.cpp): each stores
// the vertical blanks a picture, and the pictures a second, the display's refresh (a float the
// game keeps: 60.0 on the North American disc; a PAL disc's 50 Hz mode would keep 50.0) divided
// by those blanks.
struct FrameRatePlaces {
    uint32_t every_blank = 0;          // a picture every vertical blank
    uint32_t every_second_blank = 0;   // every second one
    uint32_t blanks_per_picture = 0;   // word
    uint32_t pictures_per_second = 0;  // float
    uint32_t refresh = 0;              // float: the display's refresh, as the game has it
    friend bool operator==(const FrameRatePlaces&, const FrameRatePlaces&) = default;
};

struct GamePlaces {
    std::string_view sha256;  // the game's program (MSR.BIN), as its KnownBuild
    // Shinobi's settings library (console.cpp): the work area it keeps, and its three queries.
    uint32_t settings_work_area = 0;
    uint32_t get_language = 0, get_sound_mode = 0, set_sound_mode = 0;
    // The launcher's start-a-program (launcher.cpp).
    uint32_t start_program = 0;
    // Start-up's unhandled-exception reporter, every interrupt table entry's default (game.cpp).
    uint32_t unhandled_exception = 0;
    // Frame rate (frame_rate.cpp): the setters, and the task counting the game's pictures.
    FrameRatePlaces frame_rate;
    uint32_t count_pictures = 0;
    // Widescreen (game.cpp): the view, the camera's drawing that sets it up, and the game's
    // projection copy and multiply that widen_view calls.
    uint32_t view = 0;
    uint32_t camera_draw = 0;
    uint32_t copy_projection = 0, multiply = 0;
};

// The row for a build by its program's SHA-256; null for one the port doesn't know.
const GamePlaces* game_places(std::string_view sha256);

// By shape, in a program loaded at `base`: the two setters (their instructions, any registers'
// literals) and the places their literals name. Nothing if not exactly one of each is found.
std::optional<FrameRatePlaces> find_frame_rate(std::span<const uint8_t> program, uint32_t base);
// By shape: the race clock's per-picture steps (KnownBuild::frame_steps), the ftrc of
// trunc(1000 / (pictures a second / n)): an fmov of the float at `pictures_per_second` (its
// address a literal), divided by a number, that quotient dividing another, and the ftrc of that.
std::vector<uint32_t> find_frame_steps(std::span<const uint8_t> program, uint32_t base, uint32_t pictures_per_second);

}  // namespace msr
