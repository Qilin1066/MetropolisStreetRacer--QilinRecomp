// Where the sound mixer's rounds lost their time, for the log: woken late (the computer's doing), waiting for the
// game, which holds the chip, or long over their own work.
#pragma once

#include <algorithm>
#include <cstdio>
#include <string>

namespace dreamcast {

struct MixerRounds {
    struct Cause {
        unsigned count = 0;
        double worst_ms = 0;
        void note(double ms) {
            if (ms < 10) return;  // (less, the queue covers)
            ++count, worst_ms = std::max(worst_ms, ms);
        }
    } late, held, slow;
    // `limited_ms`: sound held below the ceiling meanwhile.
    std::string line(double limited_ms) const {
        char text[320];
        std::snprintf(text, sizeof text, "the mixer woke late %u times (worst %.1f ms), waited for the game %u times (worst %.1f ms), took long "
                      "itself %u times (worst %.1f ms); %.1f ms were held below the ceiling",
                      late.count, late.worst_ms, held.count, held.worst_ms, slow.count, slow.worst_ms, limited_ms);
        return text;
    }
};

}  // namespace dreamcast
