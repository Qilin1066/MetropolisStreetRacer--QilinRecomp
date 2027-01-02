// Which picture a blank shows. The console's graphics chip takes most of a picture's time to draw it, so a game has the
// display read the buffer before meanwhile, and the one just begun only from the next picture on. Here it is done at
// once, and can be shown then: two blanks sooner where the game draws 30 a second.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace dreamcast {

class ShownPicture {
public:
    // A render: into which buffer, and whether it is a whole picture (not one player's half, or a texture).
    void drawn(uint32_t buffer, bool whole) { drawn_ = buffer, whole_ = whole, since_drawn_ = 0; }

    // Each blank: the buffer to show, where the display reads `read`. The one just drawn, if it is one the display has
    // read before. (Not for more than a second: then the game never turned to it.)
    uint32_t buffer(uint32_t read, bool sooner) {
        if (std::ranges::find(read_, read) == read_.end()) read_[next_++ % read_.size()] = read;
        const bool soon = sooner && whole_ && since_drawn_ < 60 && std::ranges::find(read_, drawn_) != read_.end();
        ++since_drawn_;
        return soon ? drawn_ : read;
    }

    // Then, with the picture in that buffer (renderer::Picture::revision): whether it is yet to be put on the screen.
    bool is_new(uint64_t revision) const { return revision != presented_; }
    void presented(uint64_t revision) { presented_ = revision; }
    void forget() { *this = ShownPicture{}; }

private:
    static constexpr uint32_t kNone = 0xFFFFFFFFu;
    uint32_t drawn_ = kNone;
    std::array<uint32_t, 3> read_{kNone - 1, kNone - 1, kNone - 1};
    size_t next_ = 0;
    bool whole_ = false;
    unsigned since_drawn_ = 0;
    uint64_t presented_ = 0;
};

}  // namespace dreamcast
