// What holds the frame rate back (held_back.hpp).
#include "held_back.hpp"

#include <cstdio>

using namespace dreamcast;

static_assert(held_back({}, 60) == HeldBack::nothing);
static_assert(held_back({58, 1000, 900, 0}, 60) == HeldBack::nothing);   // as fast as asked, near enough
static_assert(held_back({40, 1000, 300, 0}, 60) == HeldBack::card);
static_assert(held_back({40, 1000, 20, 10}, 60) == HeldBack::processor);
static_assert(held_back({30, 1000, 20, 500}, 60) == HeldBack::nothing);  // a game that draws 30 by itself
static_assert(held_back({400, 1000, 10, 0}, 0) == HeldBack::processor);  // unlimited: something always is

int main() {
    HeldBackWatch watch;
    bool changed = false;
    for (int i = 0; i < 99; ++i) changed |= watch.frame(25, 15, 0, 60);
    if (!changed || watch.answer() != HeldBack::card) return std::puts("FAIL the card isn't told"), 1;
    watch.restart();
    if (watch.answer() != HeldBack::nothing) return std::puts("FAIL a pause isn't forgotten"), 1;
    if (*held_back_text(watch.answer()) || !*held_back_text(HeldBack::card)) return std::puts("FAIL the words"), 1;
    std::puts("ok");
    return 0;
}
