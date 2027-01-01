// The development switches that script and record a run, by picture shown
// (about 60 a second): QILIN_PRESS and QILIN_PRESS_2 to _4, QILIN_SHOT,
// QILIN_DUMP, QILIN_SCREEN and QILIN_SCALE. Shared by the Dreamcast ports
// (18 Wheeler's, with Toy Commander's held repeats and per-port variables and
// Metropolis Street Racer's screen and scale checks); keep the copies equal.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "maple.hpp"

namespace dreamcast::frame_tools {

// A whole decimal number, nothing before or after it.
bool number(std::string_view text, uint64_t& value);

// QILIN_SCALE: host pixels per game pixel, 1 to 8.
std::optional<unsigned> render_scale(std::string_view text);

// QILIN_SCREEN=<width>x<height>, 64 to 8192 each.
struct ScreenSize {
    unsigned width = 0, height = 0;
};
std::optional<ScreenSize> screen_size(std::string_view text);

// QILIN_PRESS: comma-separated events [<port>:]<control>[=<value>]@<when>.
// <control> is a, b, x, y, start, up, down, left, right, lt, rt (a bare
// trigger is fully pressed), or stick-x / stick-y with a value (0 to 255,
// 128 the centre). <port> is 1 to 4. <when> is <first> (ten pictures),
// <first>+<length>, or <first>-<last>/<every>[+<length>]: a press every
// <every> pictures (at least 20), each <length> long (10 if not given).
class InputScript {
public:
    // Replaces the script, only when the entire string is valid. Returns an
    // error message on failure (and keeps the previous script).
    std::string load(std::string_view text) { return load_ports({text}); }
    // QILIN_PRESS and QILIN_PRESS_2 to _4 together: texts[n]'s events are for
    // port n + 1 unless they name another. All valid, or nothing changes.
    std::string load_ports(const std::array<std::string_view, 4>& texts);
    // A port with events is connected, pad or not; its events are added to
    // the live controls (buttons combined, analog values replaced) when
    // gameplay accepts input. A virtual device stays connected during pauses.
    void apply(unsigned port, uint64_t picture, maple::Controls& controls, bool accepts_input = true) const;

private:
    enum class Analog { none, lt, rt, x, y };
    struct Press {
        uint64_t first, last, interval, length;
        uint16_t button;
        Analog analog;
        uint8_t value;
    };
    std::array<std::vector<Press>, 4> ports_;
};

// QILIN_SHOT=<folder>[,<every>[,<first>-<last>]] or <folder>,@<picture>[,...];
// QILIN_DUMP=<folder>,<picture>[,...]. The first captured picture is 1.
struct Captures {
    std::string folder;
    uint64_t every = 60, first = 0, last = UINT64_MAX;
    std::vector<uint64_t> exact;
    bool includes(uint64_t picture) const;
};

bool parse_captures(std::string_view text, Captures& out);
bool parse_dumps(std::string_view text, Captures& out);
// RGBA8 to a PPM's RGB rows; false for a size that doesn't match.
bool ppm_pixels(std::span<const uint8_t> rgba, uint32_t width, uint32_t height, std::vector<uint8_t>& rgb);

// The internal resolution for a screen of this size, the smallest whole multiple of 640x480 that fills it. A screen on
// its side (a turned monitor, a phone held upright) shows a picture as wide as it is, not as high.
inline uint32_t screen_scale(double width, double height) {
    if (!(width > 0) || !(height > 0)) return 2;
    const double lines = std::min(height, width * 0.75);
    return static_cast<uint32_t>(std::clamp(std::ceil(lines / 480 - 0.01), 1.0, 8.0));
}

}  // namespace dreamcast::frame_tools
