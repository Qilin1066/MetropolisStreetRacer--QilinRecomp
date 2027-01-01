// What holds the frame rate back (held_back.hpp).
#include "battery_notice.hpp"
#include "held_back.hpp"
#include "run_end.hpp"

#include <initializer_list>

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
    // A low battery is said at 10% and at 5%, each once, and again only after it was charged.
    dreamcast::BatteryNotice battery;
    int said = 0;
    for (const int percent : {40, 11, 10, 10, 9, 11, 10, 6, 5, 4, 1}) said += battery.low(percent);
    if (said != 2) return std::puts("FAIL a low battery isn't said twice"), 1;
    if (battery.low(-1) || battery.low(50) || !battery.low(4)) return std::puts("FAIL a charged battery that runs low again isn't said"), 1;
    // A run that was ended from outside, by its log.
    if (!dreamcast::ended_unexplained("Game 1.0\nsound: on\n") || dreamcast::ended_unexplained("") ||
        dreamcast::ended_unexplained("Game 1.0\nthe program ends here\n") || dreamcast::ended_unexplained("Game 1.0\nmsr: crashed: signal 11\n"))
        return std::puts("FAIL a run ended from outside isn't told from the others"), 1;
    std::puts("ok");
    return 0;
}
