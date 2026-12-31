// How far a race's timeline moves on for a picture (msr/src/frame_rate.cpp's task runner;
// docs/runtime.md, "The game's timeline").
//
// Pictures come at an even pace: one each vertical blank, or every second one where a picture's
// work is too much for one. When the game's thread gets to a picture isn't even: a picture sent
// to the screen is waited for more or less long, another program takes the processor for a moment.
// Moved on by that uneven time, the cars and the camera, drawn between the physics' steps, went a
// little too far in one picture and not far enough in the next, though the screen showed the
// pictures evenly: a judder, seen best where the whole view turns (issue #14). So the timeline
// goes by the pictures' own pace, worked out from the time each took, and what that leaves
// between it and the clock is made up a sixteenth a picture. No time is lost or added.
#pragma once

#include <algorithm>
#include <cmath>

namespace msr {

class PictureTime {
public:
    void restart() { pace_ = behind_ = usual_ = 0, missed_ = false; }

    // The time a picture stands for, given the time since the last one began and the vertical
    // blank's period (0: none is kept, the pictures come as they will): no more than one picture
    // comes in each. Any unit, the same for all.
    double take(double elapsed, double period) {
        if (!(period > 0) || !(elapsed > 0)) {  // (no time at all: it is held)
            restart();
            return elapsed;
        }
        // Pictures that do come faster (unlimited, where the driver waits for no screen though it
        // was asked to) go by the clock, or the timeline would run ahead of it.
        if (!(usual_ > 0)) usual_ = period;
        usual_ += (std::min(elapsed, 4 * period) - usual_) * kUsual;
        if (usual_ < 0.9 * period) {
            pace_ = behind_ = 0, missed_ = false;
            return elapsed;
        }
        if (!(pace_ > 0)) pace_ = period;
        // A start late by most of a blank is still the next picture's: the picture after it comes
        // as much sooner. Later than that, blanks went by without a picture (sooner taken for that
        // after a picture they went by for: a PC that draws one every second blank does so again).
        // Unless the last one began that much too soon: starts a little early and very late in
        // turn (a blank is only 4 ms at 240 a second) are still a picture each.
        const double most = missed_ ? kMissedAgain : kMissed;
        const bool next = elapsed < most * pace_ || elapsed + behind_ < std::min(most, kMissedOverall) * pace_;
        const double pictures = next ? 1.0 : std::max(std::round(elapsed / pace_), 2.0);
        missed_ = pictures > 1.0;
        const double behind = behind_ + elapsed - pictures * pace_;
        if (std::fabs(behind) > pace_) {  // another pace altogether (a slower screen), or a long wait
            // (No picture comes sooner than a blank: a shorter pace, taken from a few that caught
            // up, was kept, each picture then counted as two or three of it.)
            pace_ = elapsed / std::max(std::min(pictures, std::floor(elapsed / period)), 1.0);
            pace_ = std::max(pace_, period);
            missed_ = false;
            const double all = std::max(elapsed + behind_, pace_ * 0.5);  // (never back, nor still)
            behind_ += elapsed - all;
            return all;
        }
        const double step = pictures * pace_ + behind * kMadeUp;
        behind_ = behind * (1.0 - kMadeUp);
        pace_ += (elapsed / pictures - pace_) * kLearnt;
        return step;
    }

private:
    static constexpr double kMissed = 1.75, kMissedAgain = 1.4, kMissedOverall = 1.5, kMadeUp = 1.0 / 16, kLearnt = 1.0 / 64, kUsual = 1.0 / 16;
    double pace_ = 0;    // the time from picture to picture, or from blank to blank where some are missed
    bool missed_ = false;
    double usual_ = 0;   // the time a picture takes of late
    double behind_ = 0;  // the clock, less the time given out
};

}  // namespace msr
