// What holds the frame rate back, for the frame times (F3), in words: so a player knows whether a lower
// resolution would help. Judged a second at a time. (From Road Rage's.)
#pragma once

#include <cstdint>

namespace dreamcast {

enum class HeldBack : uint8_t { nothing, card, processor };

struct FramesSeen {
    uint32_t frames = 0;
    double ms = 0;       // how long they took together
    double card_ms = 0;  // of it: waiting for the graphics card to finish the picture before
    double idle_ms = 0;  // of it: the game waiting for its time, or the display's
};

// `target`: the frames a second asked for, 0 for as many as there can be. One frame in twenty missed is
// nothing yet; and a rate the game itself keeps lower (it waits for its time) isn't put on the computer.
constexpr HeldBack held_back(const FramesSeen& s, double target) {
    if (s.frames < 2 || s.ms <= 0) return HeldBack::nothing;
    if (target > 0 && double(s.frames) * 1000.0 >= 0.95 * target * s.ms) return HeldBack::nothing;
    if (s.card_ms >= 0.15 * s.ms) return HeldBack::card;
    return s.idle_ms <= 0.15 * s.ms ? HeldBack::processor : HeldBack::nothing;
}

constexpr const char* held_back_text(HeldBack h) {
    return h == HeldBack::card        ? "The graphics card is at its limit: a lower internal resolution helps"
           : h == HeldBack::processor ? "The processor is at its limit: a lower resolution won't help"
                                      : "";
}

// Frame by frame, the answer of the last whole second.
class HeldBackWatch {
public:
    // Whether the answer is a new one.
    bool frame(double ms, double card_ms, double idle_ms, double target) {
        ++now_.frames, now_.ms += ms, now_.card_ms += card_ms, now_.idle_ms += idle_ms;
        if (now_.ms < 1000) return false;
        const HeldBack before = answer_;
        answer_ = held_back(now_, target);
        now_ = {};
        return answer_ != before;
    }
    // (The game was paused: what came before says nothing about now.)
    void restart() { now_ = {}, answer_ = HeldBack::nothing; }
    HeldBack answer() const { return answer_; }

private:
    FramesSeen now_;
    HeldBack answer_ = HeldBack::nothing;
};

}  // namespace dreamcast
