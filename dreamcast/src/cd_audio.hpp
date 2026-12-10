// The disc as the sound chip's CD audio reads it (sound.cpp): its tracks and
// their samples. The Dreamcast layer names no disc reader: each recompiler's
// own (recomp/src/gdrom.*) is adapted to this by the program that opens the
// disc (docs/shared-code.md), so this layer is the same file in every project.
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace dreamcast {

struct CdTrack {
    unsigned number = 0;
    bool audio = false;
    uint32_t start = 0;  // the disc sector a play of the track starts at (its index 1)
    uint32_t end = 0;    // the disc sector after its last
};

// Reads audio sectors for one thread at a time; the disc must outlive it.
class CdAudioReader {
public:
    virtual ~CdAudioReader() = default;
    // `count` sectors from disc sector `sector` into `out` as 16-bit stereo
    // samples (588 frames a sector), replacing what it held.
    virtual std::expected<void, std::string> read(uint32_t sector, uint32_t count, std::vector<int16_t>& out) = 0;
};

class CdAudio {
public:
    virtual ~CdAudio() = default;
    virtual std::vector<CdTrack> tracks() const = 0;
    virtual std::unique_ptr<CdAudioReader> reader() const = 0;
};

}  // namespace dreamcast
