#include "disc_hand.hpp"

#include <atomic>
#include <cstdio>
#include <stdexcept>

int main() {
    using namespace std::chrono_literals;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) std::printf("FAIL %s\n", what), ++failures;
    };
    dreamcast::DiscHand hand;
    std::atomic<bool> answered{false};
    std::thread::id by;
    const std::function<bool()> hangs = [&] {
        by = std::this_thread::get_id();
        while (!answered) std::this_thread::sleep_for(1ms);
        return true;
    };
    hand.begin(hangs);
    check(!hand.over(30ms) && !hand.over(0ms), "a read that hangs is told from one that is over");
    answered = true;
    check(hand.over(10s) && hand.ok() && by != std::this_thread::get_id(), "it ends once the system answers");
    const std::function<bool()> fails = [] { return false; };
    hand.begin(fails);
    check(hand.over(10s) && !hand.ok(), "a read that fails says so");
    const std::function<bool()> throws = []() -> bool { throw std::runtime_error("no memory"); };
    hand.begin(throws);
    check(hand.over(10s) && !hand.ok(), "one that throws has failed");
    int done = 0;
    const std::function<bool()> quick = [&] { return ++done > 0; };
    const auto start = std::chrono::steady_clock::now();
    bool all = true;
    for (int k = 0; k < 2000; ++k) hand.begin(quick), all = hand.over(10s) && hand.ok() && all;
    const double each = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 2000;
    check(all && done == 2000, "one after another, each once");
    std::printf("disc_hand_test: %.1f microseconds to hand a read over; %s\n", each, failures ? "failed" : "ok");
    return failures ? 1 : 0;
}
