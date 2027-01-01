#include "frame_tools.hpp"

#include <array>
#include <cstdio>
#include <string_view>

namespace {
int failures = 0;
void check(bool value, const char* message) {
    if (value) return;
    std::fprintf(stderr, "%s\n", message);
    ++failures;
}
}  // namespace

int main() {
    using namespace dreamcast;
    using namespace dreamcast::frame_tools;
    InputScript script;
    check(script.load("a@10,b@15+2,rt@14,lt=85@16+2,stick-x=220@15-76/20,stick-y=4@15,2:x@20,4:y@25").empty(),
          "accept button, trigger, stick and port events");
    const auto sample = [&](unsigned port, uint64_t picture) {
        maple::Controls controls;
        script.apply(port, picture, controls);
        return controls;
    };
    check(sample(0, 9).buttons == 0 && sample(0, 10).buttons == maple::kA, "single press starts at the requested picture");
    check(sample(0, 19).buttons == maple::kA && sample(0, 20).buttons == 0, "single press lasts ten pictures");
    check(sample(0, 14).buttons == maple::kA && sample(0, 15).buttons == (maple::kA | maple::kB) &&
          sample(0, 16).buttons == (maple::kA | maple::kB) && sample(0, 17).buttons == maple::kA, "held buttons combine and expire");
    check(sample(0, 14).rt == 255 && sample(0, 24).rt == 0, "bare triggers retain full-strength pulses");
    check(sample(0, 15).lt == 0 && sample(0, 16).lt == 85 && sample(0, 18).lt == 0, "fractional trigger value expires");
    check(sample(0, 15).x == 220 && sample(0, 15).y == 4 && sample(0, 25).x == 128 && sample(0, 25).y == 128,
          "stick axes are independent and return to centre");
    check(sample(0, 34).x == 128 && sample(0, 35).x == 220 && sample(0, 84).x == 220 && sample(0, 85).x == 128,
          "repeats stop starting after the range and the last pulse completes");
    check(sample(1, 0).connected && sample(1, 20).buttons == maple::kX && sample(3, 25).buttons == maple::kY &&
          !sample(2, 20).connected && !sample(4, 20).connected, "virtual devices stay connected and isolated by port");
    auto live = maple::Controls{true, maple::kY, 123, 56, 160, 110};
    script.apply(0, 16, live);
    check(live.buttons == (maple::kA | maple::kB | maple::kY) && live.rt == 255 &&
          live.lt == 85 && live.x == 220 && live.y == 4, "scripted controls mix with live buttons and override active axes");
    script.apply(0, 100, live);
    check(live.lt == 85 && live.x == 220, "inactive script does not alter live analog values");
    check(script.load("lt=1@0,lt=0@0").empty() && sample(0, 0).lt == 0, "later analog events take precedence, including zero");
    constexpr std::string_view invalid[] = {"q@1", "a", "a@", "a@-1", "a@+1", "a@1oops", "a@1+0", "a@1+",
                                            "a@40-20/20", "a@1-20/19", "a@1-20/", "a@18446744073709551616",
                                            "a@1,", ",a@1", "0:a@1", "5:a@1", "1.5:a@1", "x=128@1",
                                            "lt=256@1", "rt=@1", "stick-y@1"};
    for (const auto value : invalid)
        check(!script.load(value).empty(), "reject invalid input without discarding the previous script");
    check(sample(0, 0).connected, "parse error keeps the previous script");
    check(script.load("a@0-18446744073709551615/20,b@18446744073709551614+10").empty() &&
          sample(0, UINT64_MAX).buttons == maple::kB, "very long repeats and end-of-counter holds avoid expansion and overflow");
    check(script.load("").empty() && !sample(0, 0).connected, "empty input clears an active script");

    // Toy Commander's held repeats: <first>-<last>/<every>+<length>.
    check(script.load("a@100-200/40+5").empty(), "accept a repeat with a hold");
    check(sample(0, 99).buttons == 0 && sample(0, 104).buttons == maple::kA && sample(0, 105).buttons == 0 &&
          sample(0, 140).buttons == maple::kA && sample(0, 184).buttons == maple::kA && sample(0, 185).buttons == 0 &&
          sample(0, 220).buttons == 0, "each repeat is held for its length, the last starting by the range's end");
    check(script.load("b@0-100/20").empty() && sample(0, 9).buttons == maple::kB && sample(0, 10).buttons == 0,
          "a repeat without a hold presses for ten pictures");
    for (const auto value : {"a@100-200/40+0", "a@100-200/40+", "a@100-200/19+5", "a@100-200/+5", "a@100-200/40+5+1"})
        check(!script.load(value).empty(), "reject a bad hold on a repeat");

    // QILIN_PRESS_2 to _4: each text's events default to its own port.
    check(script.load_ports({"a@0", "b@0", "", "1:x@0,y@0"}).empty(), "accept per-port texts");
    check(sample(0, 0).buttons == (maple::kA | maple::kX) && sample(1, 0).buttons == maple::kB &&
          !sample(2, 0).connected && sample(3, 0).buttons == maple::kY, "per-port texts default to their port");
    check(!script.load_ports({"a@0", "b@"}).empty() && sample(1, 0).buttons == maple::kB,
          "one bad per-port text keeps the whole previous script");

    // QILIN_SCREEN and QILIN_SCALE (Metropolis Street Racer's checks).
    uint64_t parsed_number = 77;
    check(!number("123oops", parsed_number) && parsed_number == 77 &&
          !number("18446744073709551616", parsed_number) && parsed_number == 77 &&
          number("0", parsed_number) && parsed_number == 0,
          "unsigned number parsing only writes a complete value");
    const auto screen = screen_size("1280x960");
    check(screen && screen->width == 1280 && screen->height == 960, "a screen size is read");
    check(!screen_size("1280x960extra") && !screen_size("4294967424x960") && !screen_size("1280x+960") &&
          !screen_size("63x960") && !screen_size("1280x8193") && !screen_size("1280") && !screen_size("x960"),
          "a bad screen size is rejected");
    check(render_scale("8") == 8u && render_scale("1") == 1u && !render_scale("0") && !render_scale("9") &&
          !render_scale("2x") && !render_scale("-1") && !render_scale("4294967298"), "the scale is 1 to 8");

    Captures captures;
    check(parse_captures("frames", captures) && captures.includes(60) && !captures.includes(61),
          "capture default cadence stays at 60");
    captures.every = 0;
    check(!captures.includes(0) && !captures.includes(60), "zero cadence disables periodic captures");
    captures.exact = {60};
    check(captures.includes(60) && !captures.includes(61), "an exact list works with periodic captures disabled");
    check(parse_captures("frames,2,4-8", captures) && !captures.includes(2) && captures.includes(4) &&
          captures.includes(8) && !captures.includes(10), "capture window boundaries are inclusive");
    check(parse_captures("frames,@10,1,10,7", captures) && captures.exact.size() == 3 &&
          captures.includes(1) && captures.includes(7) && captures.includes(10) && !captures.includes(8),
          "exact captures accept unsorted, repeated picture numbers");
    for (auto value : {"", ",1", "frames,", "frames,0", "frames,-1", "frames,1,", "frames,1,2-", "frames,1,8-4",
                       "frames,1,1-2junk", "frames,@", "frames,@0", "frames,@1,0", "frames,@1,", "frames,@18446744073709551616"})
        check(!parse_captures(value, captures) && captures.includes(7), "reject invalid capture without changing the schedule");
    check(parse_dumps("memory,1,20,1", captures) && captures.includes(1) && captures.includes(20) &&
          !captures.includes(0) && captures.exact.size() == 2, "dump frames are unique exact matches");
    for (auto value : {"memory", "memory,", ",1", "memory,1,foo", "memory,1,,2", "memory,1foo", "memory,-1", "memory,0", "memory,1,0"})
        check(!parse_dumps(value, captures) && captures.includes(20), "reject malformed memory dump schedule");
    const std::array<uint8_t, 8> rgba{4, 5, 6, 7, 8, 9, 10, 11};
    std::vector<uint8_t> rgb;
    check(ppm_pixels(rgba, 1, 2, rgb) && rgb == std::vector<uint8_t>{4, 5, 6, 8, 9, 10}, "PPM strips alpha and retains RGB order");
    std::vector<uint8_t> in_place{1, 2, 4, 5, 6, 7, 8, 9, 10, 11};
    check(ppm_pixels(std::span(in_place).subspan(2), 1, 2, in_place) &&
          in_place == rgb, "RGB can be compacted from an interior span of the destination");
    check(!ppm_pixels(rgba, 0, 0, rgb) && !ppm_pixels(rgba, 2, 2, rgb) &&
          !ppm_pixels(std::span(rgba).first(7), 1, 2, rgb), "reject invalid screenshot dimensions and partial pixels");
    check(screen_scale(1920, 1080) == 3 && screen_scale(1280, 960) == 2 && screen_scale(3840, 2160) == 5 && screen_scale(0, 0) == 2,
          "the automatic resolution fills the screen's height");
    check(screen_scale(1080, 1920) == 2 && screen_scale(1080, 2400) == 2 && screen_scale(7680, 4320) == 8, "and a screen on its side's width");
    return failures ? 1 : 0;
}
