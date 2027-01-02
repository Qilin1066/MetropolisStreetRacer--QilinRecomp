// What a player can set between their hands and the Dreamcast controller's stick and triggers: how far a
// wheel or a stick is turned for the whole way, how gentle it is near the middle, a trigger's or a pedal's
// play at its rest, and keys that turn the stick over a time instead of throwing it to its end.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "qilin/host/pad.hpp"

namespace dreamcast {

// `reach`: the percent of the travel that counts as the whole way (100: all of it). `gentle`: 0 as the
// stick has it, up to 100: small turns much smaller (the cube), the ends where they were.
inline float steered(float x, unsigned reach, unsigned gentle) {
    if (!std::isfinite(x)) return 0.0f;
    x = std::clamp(x * 100.0f / float(std::clamp(reach, 20u, 100u)), -1.0f, 1.0f);
    const float k = float(std::min(gentle, 100u)) / 100.0f;
    return x + (x * x * x - x) * k;
}

// A trigger's first `zone` percent read as let go, the rest spread over the whole of it.
inline float trigger_travel(float v, unsigned zone) {
    if (!std::isfinite(v)) return 0.0f;
    const float from = float(std::min(zone, 50u)) / 100.0f;
    return v <= from ? 0.0f : std::min(1.0f, (v - from) / (1.0f - from));
}

// How far the right stick is pushed one way (pad.hpp's kPadRStickUp and the others; SDL's y grows down), 0 to 1. The
// first tenth is its middle, where a stick never rests quite still.
inline constexpr uint32_t kRightStickWays[] = {qilin::host::kPadRStickUp, qilin::host::kPadRStickDown, qilin::host::kPadRStickLeft, qilin::host::kPadRStickRight};
inline float right_stick_push(uint32_t way, float x, float y) {
    using namespace qilin::host;
    const float push = way == kPadRStickUp ? -y : way == kPadRStickDown ? y : way == kPadRStickLeft ? -x : way == kPadRStickRight ? x : 0.0f;
    return trigger_travel(push, 10);
}

// The stick's place for a tilt of so many radians, `full` degrees the whole way; the first 2 degrees are a hand held level.
inline float tilted(float radians, unsigned full) {
    if (!std::isfinite(radians)) return 0.0f;
    const float degrees = radians * (180.0f / 3.14159265f), most = float(std::clamp(full, 10u, 60u)), level = 2.0f;
    if (std::abs(degrees) <= level) return 0.0f;
    return std::clamp((degrees - std::copysign(level, degrees)) / (most - level), -1.0f, 1.0f);
}

// Whether somebody drives: the gas or the brake was used in the last five seconds, and Start not since. Only then does
// a tilt steer in a driving game; in its menus it would move the choice.
class WhileDriving {
public:
    bool follow(bool pedal, bool start, uint64_t now_ns) {
        constexpr uint64_t kLasts = 5'000'000'000u;
        if (pedal) until_ = now_ns + kLasts;
        if (start || now_ns + kLasts < until_) until_ = 0;  // (or the time began again)
        return now_ns < until_;
    }

private:
    uint64_t until_ = 0;
};

// A wheel's two paddles in a game with gears: the Dreamcast buttons they press (0: none). Each is taken out of
// `held` (so that it doesn't also work the pedal a pad's shoulder button stands in for), but only while it does
// nothing else than that (`free`: the player gave it no other control).
struct Paddles {
    uint32_t left = 0, right = 0;             // as the controller has them
    uint16_t left_button = 0, right_button = 0;  // as the game wants them
};
inline uint16_t shifted(uint32_t& held, const Paddles& p, bool left_free, bool right_free) {
    uint16_t pressed = 0;
    if (p.left_button && left_free && (held & p.left)) pressed |= p.left_button, held &= ~p.left;
    if (p.right_button && right_free && (held & p.right)) pressed |= p.right_button, held &= ~p.right;
    return pressed;
}

// A trigger kept held by one press, until the next or until the other trigger is pulled.
class KeptHeld {
public:
    bool follow(bool pressed, bool other) {
        if (pressed && !pressed_) held_ = !held_;
        pressed_ = pressed;
        if (other) held_ = false;
        return held_;
    }

private:
    bool pressed_ = false, held_ = false;
};

// The stick's place while keys turn it: `full_ms` from the middle to an end, back twice as fast (and through
// the middle at once from the other side, as a hand would). 0: at once. `now_ns` is the game's time.
class KeySteering {
public:
    float turn(int way, unsigned full_ms, uint64_t now_ns) {
        // (Not asked for a while, a film, a pause or a load: from the middle again.)
        const uint64_t since = now_ns > last_ns_ ? now_ns - last_ns_ : 0;
        last_ns_ = now_ns;
        if (since > 250'000'000) at_ = 0;
        if (full_ms == 0) return at_ = float(way);
        const float by = float(std::min<uint64_t>(since, 100'000'000)) / 1e6f / float(full_ms);
        if (way == 0) return at_ = at_ > 0 ? std::max(0.0f, at_ - 2 * by) : std::min(0.0f, at_ + 2 * by);
        if (at_ * float(way) < 0) at_ = 0;
        return at_ = std::clamp(at_ + float(way) * by, -1.0f, 1.0f);
    }

private:
    float at_ = 0;
    uint64_t last_ns_ = 0;
};

}  // namespace dreamcast
