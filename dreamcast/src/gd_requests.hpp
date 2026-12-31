// The GD-ROM requests a game can still ask the boot ROM's system calls about. Only the last one was known: with two
// under way (music streaming while a stage loads) asking after the older one ended the game.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace dreamcast {

struct GdRequest {
    uint32_t id = 0;     // never 0 for one sent
    uint32_t bytes = 0;  // what it transferred
};

class GdRequests {
public:
    static constexpr size_t kKept = 16;
    void add(GdRequest request) { kept_[next_++ % kKept] = request; }
    // Null: never sent, or too long ago (the boot ROM's "no such request").
    const GdRequest* find(uint32_t id) const {
        if (id != 0)
            for (const GdRequest& r : kept_)
                if (r.id == id) return &r;
        return nullptr;
    }

private:
    std::array<GdRequest, kKept> kept_{};
    size_t next_ = 0;
};

}  // namespace dreamcast
