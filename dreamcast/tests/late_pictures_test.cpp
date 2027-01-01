// Late pictures by their cause, for the log (late_pictures.hpp).
#include "late_pictures.hpp"

#include <cstdio>
#include <string>

using dreamcast::LatePictures;
using dreamcast::PictureWaits;

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL %s\n", what);
    ++g_failures;
}
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
}  // namespace

int main() {
    LatePictures p;
    for (int i = 0; i < 100; ++i) p.picture(i % 2 ? 15 : 18, {.screen = 14});
    check(p.line().empty(), "an even pace says nothing");
    for (int i = 0; i < 3; ++i) {
        p.picture(60, {.shaders = 41, .textures = 2});
        for (int k = 0; k < 10; ++k) p.picture(16.7, {});
    }
    p.picture(90, {.disc = 80});
    p.picture(16.7, {});
    p.picture(50, {.card = 3});
    std::string said = p.line();
    check(has(said, "5 of 36 pictures"), "the late ones are counted");
    check(has(said, "3 for shaders being made (worst 60 ms)"), "shaders");
    check(has(said, "1 for the disc (worst 90 ms)"), "the disc");
    check(has(said, "1 for the game's own work"), "what nothing accounts for is the game's or the computer's");
    check(!has(said, "textures"), "a small part isn't the cause");
    check(p.line().empty(), "said once");
    for (int i = 0; i < 60; ++i) p.picture(33.3, {.screen = 20});
    said = p.line();
    check(has(said, "usually 33.3 ms"), "a slower pace that stays is the usual one");
    for (int i = 0; i < 60; ++i) p.picture(33.3, {});
    check(p.line().empty(), "and isn't late any more");
    p.picture(400, {});
    check(has(p.line(), "worst 400 ms"), "one long stop is enough");
    if (!g_failures) std::puts("ok");
    return g_failures ? 1 : 0;
}
