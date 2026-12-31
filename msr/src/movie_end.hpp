// The end of the intro movie: the sound left after its last picture (movie.cpp).
//
// Runtime code: no std::format.
#pragma once

#include <algorithm>
#include <cstddef>

namespace msr {

// Gives the output the frames up to `last`, `target` seconds ahead of the movie's clock, which stands at `elapsed`
// seconds, and returns once they have been heard. `now()`: seconds on the host's clock; `give(until)` gives the frames
// up to that one, and returns how many the output has had in all (fewer: the stream ended early); `turn()`: the window
// answered and a moment waited, false to leave (skipped).
// The movie's clock never passes what was given: a turn that took long (the game paused for another window, a window
// dragged) used up the sound given ahead, and it goes on from there. (The clock ran on through a pause: the rest was
// given in one go and the output closed at once, the last notes cut off.)
template <class Now, class Give, class Turn>
void play_end(double elapsed, double rate, double target, size_t given, size_t last, Now now, Give give, Turn turn) {
    double before = now();
    for (;;) {
        const double at = now();
        elapsed = std::min(elapsed + (at - before), double(given) / rate);
        before = at;
        if (given >= last && elapsed >= double(given) / rate) return;
        if (const size_t until = std::min(last, static_cast<size_t>(std::max(0.0, (elapsed + target) * rate))); given < until)
            if (given = give(until); given < until) last = given;
        if (!turn()) return;
    }
}

}  // namespace msr
