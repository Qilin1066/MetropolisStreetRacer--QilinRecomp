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

// The race's scenery (scene.cpp): the routines, and what they read.
struct ScenePlaces {
    uint32_t points = 0, points_clipped = 0, vertices = 0;
    uint32_t strips = 0, indexed = 0, indexed_reversed = 0;
    uint32_t number_records = 0;  // makes a list's numbers of records their addresses
    uint32_t field = 0;           // bits out of a halfword
    uint32_t view = 0;            // the view's edges, as GamePlaces::view
    uint32_t lists = 0;           // the materials, 24 bytes each, and kListTable on, where the picture's lists are
    uint32_t facing_only = 0;     // a word: 0 sends every triangle
    static constexpr uint32_t kListTable = 0xDCA0u;
};

// The game's file reader (loading.cpp): its routines and its state.
struct LoadingPlaces {
    uint32_t unpack_byte = 0, read_byte = 0;                 // a packed file's next byte; a sector's
    uint32_t wait_done = 0, read_ahead = 0, next_sector = 0;  // the three that wait
    uint32_t done = 0, status = 0, request = 0;              // what they ask, and the read they start
    uint32_t reader = 0;                                     // its state
    uint32_t reads = 0;                                      // a word: reads started
};

struct GamePlaces {
    std::string_view sha256;  // the game's program (MSR.BIN), as its KnownBuild
    // Shinobi's settings library (console.cpp): the work area it keeps, and its three queries.
    uint32_t settings_work_area = 0;
    uint32_t get_language = 0, get_sound_mode = 0, set_sound_mode = 0;
    // The launcher's start-a-program (launcher.cpp), and the argument block the game is started
    // again with (512 bytes in the program's own data, holding only its name in the file).
    uint32_t start_program = 0;
    uint32_t argument_block = 0;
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
    // Time Zone Select (console.cpp): its set-up, which opens the list at the zone the game keeps
    // (a word: hours from GMT, -11 to +12), wrapped to start it at the computer's own zone.
    uint32_t time_zone_select = 0;
    uint32_t time_zone = 0;
    ScenePlaces scene;
    LoadingPlaces loading;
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

// A build with no row (another region's disc, lifted unchecked) still gets the launcher's
// replacement and the settings queries' when their shape is found, so that it doesn't stop as the
// attract loop hands back to the launcher. `functions`: the starts of the program's functions,
// sorted (the analysis's, or the lifted table's: the same ones). Each part is found only when
// exactly one place fits it; what isn't found stays 0.
// - start_program: the one function that masks interrupts (stc sr; or #0xF0; ldc sr) in its
//   first instructions and names both transfer buffers, 0x8CFE0000 and 0x8CFF0000;
// - argument_block: the one 512-byte block holding only "\manifest.bin" that a literal names;
// - the settings library: set_sound_mode stores a byte to the boot ROM's sound-mode copy
//   (0x8C00007E), get_sound_mode reads it, get_language reads the language's (0x8C00007D), and
//   each reads the work area's pointer (settings_work_area) from the same literal.
GamePlaces find_unchecked_places(std::span<const uint8_t> program, uint32_t base, std::span<const uint32_t> functions);
// What qilin lift --unchecked replaces with the port's natives in such a build: the parts found,
// a launcher only with its argument block and the settings queries only all together (sorted).
std::vector<uint32_t> unchecked_replaced(const GamePlaces& found);

}  // namespace msr
