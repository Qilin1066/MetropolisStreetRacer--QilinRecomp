// "It froze" is all a player can say: ten seconds without a new picture, the game not paused, are said in the log,
// with what still goes on; and when it draws again.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace dreamcast {

class FreezeWatch {
public:
    struct Now {
        double seconds = 0;          // any clock that only goes on
        uint64_t pictures = 0;       // drawn so far
        uint64_t blanks = 0;         // vertical blanks so far
        bool paused = false;
        const char* doing = nullptr;  // what the game's thread waits in outside its own code, if it does
    };
    // Asked about once a second: a line for the log, or none.
    std::string look(const Now& now) {
        const bool slept = now.seconds - last_ > 5;  // (the computer did, or this thread)
        last_ = now.seconds;
        if (now.pictures != pictures_ || now.pictures == 0 || now.paused || slept) {
            const bool again = said_ && now.pictures != pictures_;
            if (now.pictures != pictures_) said_ = false;
            pictures_ = now.pictures, blanks_ = now.blanks, since_ = now.seconds;
            return again ? "the game draws again" : "";
        }
        if (said_ || now.seconds - since_ < 10) return {};
        said_ = true;
        const uint64_t blanks = now.blanks - blanks_;
        char line[320];
        std::snprintf(line, sizeof line, "the game has drawn no new picture for 10 seconds (after picture %llu; %llu vertical blanks since: %s)",
                      static_cast<unsigned long long>(now.pictures), static_cast<unsigned long long>(blanks),
                      blanks ? "it runs, and waits for something" : now.doing ? now.doing : "it is stuck in its own code, or the window is held");
        return line;
    }

private:
    uint64_t pictures_ = 0, blanks_ = 0;
    double since_ = 0, last_ = 0;
    bool said_ = false;
};

}  // namespace dreamcast
