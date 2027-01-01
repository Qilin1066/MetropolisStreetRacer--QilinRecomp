// Stutter, said in the log with its cause: pictures that came late, by what most of their time went to. Players report
// "it stutters" from computers nobody here has; the log said nothing of it unless a switch was set before.
//
// Runtime code: no std::format.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace dreamcast {

// What one picture waited for, in milliseconds.
struct PictureWaits {
    double card = 0, screen = 0, shaders = 0, textures = 0, disc = 0;
};

class LatePictures {
public:
    // A picture shown `ms` after the one before.
    void picture(double ms, const PictureWaits& w) {
        ++pictures_;
        if (usual_ <= 0) {
            usual_ = ms;
            return;
        }
        if (ms <= usual_ * 1.7 || ms < usual_ + 12) {
            usual_ += (ms - usual_) * 0.1, slower_ = 0;
            return;
        }
        // (A race drawn at half the menus' rate, or a slow computer: after half a second of it, it is the usual pace.)
        if ((slower_ += ms) > 500 && ms < 120) {
            usual_ = ms, slower_ = 0;
            return;
        }
        // (Time over the usual counts: every picture waits for the screen.)
        const double over = ms - usual_;
        const std::array<double, kCauses - 1> waits{w.card, w.screen, w.shaders, w.textures, w.disc};
        const auto most = std::max_element(waits.begin(), waits.end());
        const size_t cause = *most >= over / 2 ? size_t(most - waits.begin()) : kCauses - 1;
        ++late_[cause], worst_[cause] = std::max(worst_[cause], ms);
    }
    // The game stood still for the player (the menu, another window): the next picture's time says nothing.
    void paused() { slower_ = 0; }
    // The log's line since the last call; empty where there is nothing worth one.
    std::string line() {
        unsigned count = 0;
        double worst = 0;
        for (size_t i = 0; i < kCauses; ++i) count += late_[i], worst = std::max(worst, worst_[i]);
        std::string out;
        if (count >= 3 || worst >= 250) {
            char text[128];
            std::snprintf(text, sizeof text, "%u of %u pictures came late (usually %.1f ms apart):", count, pictures_, usual_);
            out = text;
            for (size_t i = 0; i < kCauses; ++i) {
                if (!late_[i]) continue;
                std::snprintf(text, sizeof text, "%s %u %s (worst %.0f ms)", out.back() == ':' ? "" : ",", late_[i], kNames[i], worst_[i]);
                out += text;
            }
        }
        late_ = {}, worst_ = {}, pictures_ = 0;
        return out;
    }

private:
    static constexpr size_t kCauses = 6;
    static constexpr const char* kNames[kCauses] = {"for the graphics card", "for the screen", "for shaders being made", "for new textures",
                                                    "for the disc", "for the game's own work, or the computer's other programs"};
    std::array<unsigned, kCauses> late_{};
    std::array<double, kCauses> worst_{};
    unsigned pictures_ = 0;
    double usual_ = 0, slower_ = 0;
};

}  // namespace dreamcast
