// GD-ROM disc images: tracks, sectors and the ISO 9660 file system.
//
// A GD-ROM has two areas. The single-density area (tracks 1 and 2) is an
// ordinary CD session with a warning track. The high-density area starts at
// sector 45000 and holds the game: a data track, optionally audio tracks,
// and optionally a final data track. Its first 16 sectors are IP.BIN; an
// ISO 9660 file system follows, whose sector numbers count from the start of
// the disc, not of the area.
//
// Three image formats are read:
//  - Redump's CUE sheet with one BIN file per track. The sheet marks the
//    areas with "REM SINGLE-DENSITY AREA" and "REM HIGH-DENSITY AREA"; a
//    sheet without them is refused. Each BIN holds its track's pregap, so the
//    files of an area follow one another on the disc without gaps.
//  - GDI: a text file with one line per track, giving its start sector.
//  - CHD: MAME's compressed format (chdman createcd from a .gdi or .cue),
//    read with libchdr. Its GD-ROM track list gives each track's frames; a
//    raw data track is placed by its sectors' own addresses, as Toy
//    Commander--QilinRecomp's reader does (pregaps are kept or dropped
//    differently by different tools).
//
// Data tracks may be raw (2352 bytes a sector, Mode 1: checked on every
// read) or cooked (2048 bytes a sector).
//
// Paths are UTF-8 in messages and in the sheets (recomp/runtime/path.hpp).
// Runtime code: no std::format (see CMakeLists.txt).
#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "iso9660.hpp"

namespace qilin {

inline constexpr uint32_t kHighDensityStart = 45000;  // first sector of the high-density area
inline constexpr uint32_t kSectorData = 2048;         // user data in a Mode 1 sector
inline constexpr uint32_t kSystemAreaSectors = 16;    // IP.BIN

struct GdTrack {
    unsigned number = 0;
    bool data = false;          // a data track (as opposed to audio)
    bool high_density = false;
    uint32_t start = 0;         // first stored sector of the track
    uint32_t sectors = 0;
    uint32_t sector_size = 0;   // bytes a sector in the file: 2352 or 2048
    uint64_t file_offset = 0;   // where the track starts in the file
    std::filesystem::path file; // empty in a .chd
    uint32_t chd_frame = 0;     // .chd: the frame holding sector `start`
    bool swapped = false;       // .chd: audio samples stored big-endian
    uint32_t pregap = 0;        // stored sectors before INDEX 01 (CUE or CHD)

    uint32_t silent_pregap = 0;  // unstored sectors before the audio file begins
    uint32_t postgap = 0;        // unstored sectors after the track's file
    uint32_t postgap_padding = 0; // CHD padding before the declared postgap
    uint32_t index1() const { return start + pregap; }
    uint32_t end() const { return start + sectors; }
    uint32_t postgap_start() const { return end() + postgap_padding; }
    uint32_t end_with_postgap() const { return postgap_start() + postgap; }

    // CUE indexes 02 and later, as offsets from the track's first stored sector.
    std::vector<uint32_t> sub_indexes{};
    unsigned index_at(uint32_t sector) const {
        if (sector < index1()) return 0;
        const auto next = std::upper_bound(sub_indexes.begin(), sub_indexes.end(), sector - start);
        return 1u + static_cast<unsigned>(next - sub_indexes.begin());
    }
};

struct GdChd;  // a .chd open for reading (gdrom.cpp)

struct GdFile {
    std::string path;     // "1ST_READ.BIN", "SOUND/TOKYO.AFS": '/' separated, version suffix removed
    uint32_t sector = 0;  // first sector
    uint32_t size = 0;    // bytes
};

inline const GdFile* disc_file(std::span<const GdFile> files, std::string_view path) {
    if (path.empty()) return nullptr;
    const auto file = std::ranges::find_if(files, [&](const GdFile& entry) { return iso9660::same_path(entry.path, path); });
    return file == files.end() ? nullptr : &*file;
}

// Some releases put the game behind a separate launcher. Prefer the catalog's game
// filename when present, and look only in the disc root for a bootstrap fallback.
inline const GdFile* game_program(std::span<const GdFile> files, std::string_view preferred, std::string_view boot) {
    if (const auto* program = disc_file(files, preferred)) return program;
    boot = iso9660::boot_name(boot);
    return iso9660::same_path(boot, "IP.BIN") ? nullptr : disc_file(files, boot);
}

// A track's file kept open between reads, positioned at the sector after the last read, so a
// run of reads one sector at a time (the drive's) is one open and no seeks. A copy of a disc
// starts with none open.
struct GdReader {
    std::ifstream file;
    std::shared_ptr<GdChd> chd;  // a .chd's: opened at the first read, with a small hunk cache
    size_t track = SIZE_MAX;  // the open file's track (an index into GdRom::tracks); SIZE_MAX: none
    uint32_t next = 0;        // the sector the file is positioned at
    GdReader() = default;
    GdReader(const GdReader&) {}
    GdReader& operator=(const GdReader&) {
        close();
        return *this;
    }
    void close() {
        file = std::ifstream();
        chd.reset();
        track = SIZE_MAX;
    }
};

class GdRom {
public:
    // Opens a .cue, .gdi or .chd (by its extension). Errors come back as a message.
    static std::expected<GdRom, std::string> open(const std::filesystem::path& image);
    // Whether `path` names a kind of image open reads (.cue, .gdi, .chd), by its extension.
    static bool is_image(const std::filesystem::path& path);

    std::vector<GdTrack> tracks;  // in disc order
    std::filesystem::path chd;    // the .chd the tracks are in, for a disc read from one (else empty)

    // The user data of `count` sectors starting at `sector`: 2048 bytes each
    // into `out`. Fails if a sector isn't in a data track, or isn't a Mode 1
    // sector (raw tracks).
    std::expected<void, std::string> read(uint32_t sector, uint32_t count, std::span<uint8_t> out) const;

    // `count` sectors of an audio track from `sector`: 588 frames each of
    // 16-bit left and right samples (interleaved, CD audio's 44.1 kHz). An
    // error for a sector outside an audio track.
    std::expected<std::vector<int16_t>, std::string> read_audio(uint32_t sector, uint32_t count) const;
    // Reuses out's capacity. Its contents may be incomplete if I/O fails.
    std::expected<void, std::string> read_audio(uint32_t sector, uint32_t count, std::vector<int16_t>& out) const;

    // IP.BIN: the 16 sectors at the start of the high-density area.
    std::expected<std::vector<uint8_t>, std::string> system_area() const;

    // Every file of the high-density area's ISO 9660 file system, sorted by path.
    std::expected<std::vector<GdFile>, std::string> files() const;
    std::expected<std::vector<uint8_t>, std::string> read_file(const GdFile& file) const;
    // Lets go of the file `read` keeps open: the next read opens it anew, whichever is there then.
    void close() const { data_.close(); }

private:
    // One for data and one for audio: read is the game's thread's, read_audio the sound
    // mixer's (or its read-ahead task's, one at a time). Neither is shared between threads.
    mutable GdReader data_, audio_;
};

}  // namespace qilin
