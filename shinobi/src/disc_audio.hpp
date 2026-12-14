// The disc image as the sound chip's CD audio reads it (dreamcast/src/cd_audio.hpp):
// the disc reader's tracks (recomp/src/gdrom.hpp), and their samples through
// GdRom::read_audio, which keeps the track's file open between reads. The
// program passes it to dreamcast::map_aica when it runs from an image (a folder
// of extracted files has no audio tracks: null there).
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "cd_audio.hpp"
#include "gdrom.hpp"

namespace shinobi {

// The disc must outlive it and its readers. The tracks are read at each call,
// not copied.
class DiscAudio final : public dreamcast::CdAudio {
public:
    explicit DiscAudio(const qilin::GdRom& disc) : disc_(disc) {}

    std::vector<dreamcast::CdTrack> tracks() const override {
        std::vector<dreamcast::CdTrack> out;
        out.reserve(disc_.tracks.size());
        for (const qilin::GdTrack& t : disc_.tracks) out.push_back({t.number, !t.data, t.index1(), t.end_with_postgap()});
        return out;
    }

    std::unique_ptr<dreamcast::CdAudioReader> reader() const override { return std::make_unique<Reader>(disc_); }

private:
    struct Reader final : dreamcast::CdAudioReader {
        explicit Reader(const qilin::GdRom& d) : disc(d) {}
        std::expected<void, std::string> read(uint32_t sector, uint32_t count, std::vector<int16_t>& out) override {
            if (auto read = disc.read_audio(sector, count, staging); !read) return read;
            out.swap(staging);
            return {};
        }
        const qilin::GdRom& disc;
        std::vector<int16_t> staging;
    };

    const qilin::GdRom& disc_;
};

}  // namespace shinobi
