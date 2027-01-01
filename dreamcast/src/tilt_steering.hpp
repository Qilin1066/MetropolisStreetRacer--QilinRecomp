// A phone or tablet held like a wheel: how far it is turned steers.
//
// The sensor gives which way is up in the device's own directions (its right edge x, its top edge y, as it is held
// upright). Turned clockwise, that direction goes round the other way, by as much; the way the device is held is
// whichever quarter turn that direction is nearest to, and stays so until it is clearly another, so the screen
// turned upside down or a tablet made for lying on its side needs nothing of its own.
//
// Runtime code: no std::format.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dreamcast {

class TiltSteering {
public:
    // -1 (left) to 1, for what the sensor measures (metres a second squared; nothing else moves it than gravity,
    // nearly) and the turn in degrees that is full lock. Called about 60 times a second.
    float steer(float x, float y, float z, float full) {
        constexpr float kDegrees = 57.29578f;
        const float flat = std::hypot(x, y), all = std::hypot(flat, z);
        if (!std::isfinite(all) || all < 1.0f) return at_;
        // Lying nearly flat there is no up to go by: to the middle.
        float to = 0;
        if (flat > all * 0.3f) {
            const float up = std::atan2(y, x) * kDegrees;
            if (!held_ || std::abs(turn(up - base_)) > 65) base_ = std::round(up / 90) * 90, held_ = true;
            const float off = turn(up - base_), beyond = std::max(std::abs(off) - kRest, 0.0f);
            to = std::copysign(std::min(beyond / std::max(full - kRest, 1.0f), 1.0f), off);
        }
        // (A hand's tremble and the knocks of a finger: followed in about a twentieth of a second.)
        at_ += (to - at_) * 0.3f;
        return at_;
    }
    // Only while the player drives: the accelerator or the brake pressed in the last seconds. In a menu the turn
    // of the device would move the choice.
    bool driving(uint64_t ns, bool pedal, bool start) {
        if (pedal) until_ = ns + 5'000'000'000u;
        if (start || ns + 5'000'000'000u < until_) until_ = 0;  // (or the time began again)
        return ns < until_;
    }

private:
    static constexpr float kRest = 2;  // degrees about the middle that are still straight on
    static float turn(float degrees) { return std::remainder(degrees, 360.0f); }
    float base_ = 0, at_ = 0;
    bool held_ = false;
    uint64_t until_ = 0;
};

}  // namespace dreamcast
