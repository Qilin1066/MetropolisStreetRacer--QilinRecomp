// shown_picture.hpp: a game of two buffers, 30 pictures a second, whose display reads each two blanks late.
#include "shown_picture.hpp"

#include <cstdint>
#include <cstdio>

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), ++failures;
}

}  // namespace

int main() {
    dreamcast::ShownPicture shown;
    const auto blank = [&](uint32_t read, uint32_t drawn, bool sooner) {
        if (drawn) shown.drawn(drawn, true);
        return shown.buffer(read, sooner);
    };
    check(blank(0xA, 0xB, true) == 0xA, "a buffer the display never read isn't shown");
    blank(0xB, 0, true);
    check(blank(0xB, 0xA, false) == 0xB, "as the console, where that is wanted");
    check(blank(0xB, 0xA, true) == 0xA && blank(0xB, 0, true) == 0xA, "what was just drawn is shown at once");
    check(blank(0xA, 0xB, true) == 0xB, "and the next");
    for (int k = 0; k < 60; ++k) blank(0xA, 0, true);
    check(blank(0xA, 0, true) == 0xA, "one the game never turns to isn't kept");
    shown.drawn(0xB, false);
    check(shown.buffer(0xA, true) == 0xA, "half a picture isn't shown before the game says so");
    check(shown.is_new(1), "the first picture");
    shown.presented(1);
    check(!shown.is_new(1), "one on the screen isn't sent again");
    check(shown.is_new(2) && shown.is_new(2), "the next is, until the window took it");
    shown.presented(2);
    check(!shown.is_new(2), "then no more");
    std::printf("which picture a blank shows: %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
