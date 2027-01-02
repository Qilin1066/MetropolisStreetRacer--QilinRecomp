// What holds the frame rate back (held_back.hpp).
#include "battery_notice.hpp"
#include "freeze_watch.hpp"
#include "held_back.hpp"
#include "mixer_rounds.hpp"
#include "run_end.hpp"

#include <initializer_list>

#include <cstdio>
#include <string>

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
    if (battery.low(-1) || battery.low(4)) return std::puts("FAIL a battery that says nothing for a moment is said again"), 1;
    if (battery.low(50) || !battery.low(4)) return std::puts("FAIL a charged battery that runs low again isn't said"), 1;
    // The notices themselves: whose battery it is; a controller that went and came back low is said again.
    dreamcast::LowBatteries low;
    if (low.controller(1, "Pad", 9, false) != "The battery of Pad (B) is at 9%" || !low.controller(0, "Pad", 60, false).empty() ||
        !low.controller(-1, "Spare", 3, false).empty() || !low.controller(4, "Fifth", 3, false).empty())
        return std::puts("FAIL a controller's low battery isn't said, or another's is"), 1;
    low.round_done();
    if (!low.controller(1, "Pad", 9, false).empty()) return std::puts("FAIL a low battery is said twice"), 1;
    low.round_done(), low.round_done();
    if (low.controller(1, "Pad", 8, false).empty()) return std::puts("FAIL a controller that came back low isn't said"), 1;
    if (!low.controller(1, "Pad", 8, true).empty() || low.controller(1, "Pad", 9, false).empty()) return std::puts("FAIL a controller on its charger"), 1;
    if (!low.computer(-1, false).empty() || !low.computer(30, true).empty() || low.computer(10, true) != "The computer's battery is at 10%" || !low.computer(9, true).empty() ||
        low.computer(5, true).empty() || !low.computer(4, false).empty() || low.computer(4, true).empty())
        return std::puts("FAIL the computer's low battery"), 1;
    // A game that stands still: said once after ten seconds, by what it waits in; not while paused or after a sleep.
    dreamcast::FreezeWatch freeze;
    double second = 100;
    const auto looks = [&](int count, uint64_t pictures, uint64_t blanks_each, bool paused, const char* doing) {
        static uint64_t blanks = 0;
        std::string lines;
        for (; count; --count) lines += freeze.look({second += 1, pictures, blanks += blanks_each, paused, doing});
        return lines;
    };
    if (!looks(30, 0, 60, false, nullptr).empty()) return std::puts("FAIL the start, before the first picture, is called a freeze"), 1;
    if (!looks(30, 5, 0, true, nullptr).empty()) return std::puts("FAIL a pause is called a freeze"), 1;
    if (!looks(9, 5, 0, false, nullptr).empty()) return std::puts("FAIL a freeze said too soon"), 1;
    if (const std::string said_now = looks(30, 5, 0, false, "waiting for the disc");
        said_now != "the game has drawn no new picture for 10 seconds (after picture 5; 0 vertical blanks since: waiting for the disc)")
        return std::printf("FAIL a wait for the disc: \"%s\"\n", said_now.c_str()), 1;
    if (looks(1, 6, 1, false, nullptr) != "the game draws again" || !looks(1, 7, 1, false, nullptr).empty())
        return std::puts("FAIL that it draws again"), 1;
    if (looks(12, 7, 60, false, nullptr).find("it runs, and waits") == std::string::npos) return std::puts("FAIL a game that waits for something"), 1;
    (void)looks(1, 8, 1, false, nullptr), second += 3600;
    if (!looks(5, 8, 0, false, nullptr).empty()) return std::puts("FAIL the computer's sleep is called a freeze"), 1;
    if (looks(12, 8, 0, false, nullptr).find("stuck in its own code") == std::string::npos) return std::puts("FAIL a game stuck in its own code"), 1;
    // Why the sound came late.
    dreamcast::MixerRounds rounds;
    for (const double ms : {2.0, 9.9, 14.0, 31.5, 12.0}) rounds.late.note(ms);
    rounds.held.note(40);
    if (rounds.line(1.5) != "the mixer woke late 3 times (worst 31.5 ms), waited for the game 1 times (worst 40.0 ms), took long itself 0 times "
                            "(worst 0.0 ms); 1.5 ms were held below the ceiling")
        return std::printf("FAIL the mixer's line: \"%s\"\n", rounds.line(1.5).c_str()), 1;
    // A run that was ended from outside, by its log.
    if (!dreamcast::ended_unexplained("Game 1.0\nsound: on\n") || dreamcast::ended_unexplained("") ||
        dreamcast::ended_unexplained("Game 1.0\nthe program ends here\n") || dreamcast::ended_unexplained("Game 1.0\nmsr: crashed: signal 11\n"))
        return std::puts("FAIL a run ended from outside isn't told from the others"), 1;
    std::puts("ok");
    return 0;
}
