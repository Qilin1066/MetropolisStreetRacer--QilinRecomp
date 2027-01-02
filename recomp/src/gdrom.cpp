#include "gdrom.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <new>
#include <iterator>
#include <optional>
#include <sstream>
#include <set>
#include <system_error>

#include <libchdr/chd.h>

#include "bootfile.hpp"
#include "disc_track_path.hpp"
#include "iso9660.hpp"
#include "path.hpp"

namespace qilin {

namespace {

constexpr uint32_t kRawSector = 2352, kChdFrameBytes = kRawSector + 96;
constexpr uint32_t kRawHeader = 16;  // sync (12), address (3), mode (1)
constexpr uint32_t kIsoFirstDescriptor = 16;
constexpr size_t kMaxFiles = 100000;
constexpr unsigned kMaxDepth = 8;  // ISO 9660 level 1 and 2 allow 8 directory levels
constexpr uint32_t kMaxDiscSectors = 600000;
constexpr size_t kMaxTracks = 99;

std::unexpected<std::string> fail(std::string message) { return std::unexpected(std::move(message)); }

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::string ascii_upper(std::string text) {
    for (char& c : text)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return text;
}

// Descriptive CUE fields carry no sector layout information.
bool cue_metadata(std::string_view keyword) {
    return keyword == "TITLE" || keyword == "PERFORMER" || keyword == "SONGWRITER" ||
           keyword == "CDTEXTFILE";
}

template <typename UInt = uint32_t>
std::expected<UInt, std::string> number(std::string_view s, const std::string& what) {
    UInt v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size()) return fail(what + ": \"" + std::string(s) + "\" isn't a number in range");
    return v;
}

std::expected<std::vector<std::string>, std::string> read_lines(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return fail("cannot open " + utf8_path(path));
    const auto length = f.tellg();
    if (length < 0 || length > 1024 * 1024) return fail(utf8_path(path) + ": track sheet is too large or unreadable");
    std::string text(static_cast<size_t>(length), '\0');
    if (!f.seekg(0) || !f.read(text.data(), static_cast<std::streamsize>(text.size())))
        return fail("cannot read " + utf8_path(path));
    // A sheet saved as UTF-16 (Notepad's "Unicode", with its byte-order mark) was refused as "NUL
    // in track sheet": made UTF-8, as a sheet saved as UTF-8 is read.
    if (text.size() >= 2 && (text.starts_with("\xFF\xFE") || text.starts_with("\xFE\xFF"))) {
        if (text.size() % 2) return fail(utf8_path(path) + ": a UTF-16 track sheet with an odd number of bytes");
        const bool little = text[0] == '\xFF';
        std::string utf8;
        for (size_t i = 2; i < text.size(); i += 2) {
            uint32_t u = little ? uint8_t(text[i]) | uint8_t(text[i + 1]) << 8 : uint8_t(text[i]) << 8 | uint8_t(text[i + 1]);
            if (u >= 0xD800 && u < 0xDC00 && i + 3 < text.size()) {  // a surrogate pair
                const uint32_t low = little ? uint8_t(text[i + 2]) | uint8_t(text[i + 3]) << 8 : uint8_t(text[i + 2]) << 8 | uint8_t(text[i + 3]);
                if (low >= 0xDC00 && low < 0xE000) u = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00), i += 2;
            }
            if (u >= 0xD800 && u < 0xE000) return fail(utf8_path(path) + ": a UTF-16 track sheet with a broken character");
            if (u < 0x80) utf8 += static_cast<char>(u);
            else if (u < 0x800) utf8 += static_cast<char>(0xC0 | u >> 6), utf8 += static_cast<char>(0x80 | (u & 0x3F));
            else if (u < 0x10000)
                utf8 += static_cast<char>(0xE0 | u >> 12), utf8 += static_cast<char>(0x80 | (u >> 6 & 0x3F)),
                    utf8 += static_cast<char>(0x80 | (u & 0x3F));
            else
                utf8 += static_cast<char>(0xF0 | u >> 18), utf8 += static_cast<char>(0x80 | (u >> 12 & 0x3F)),
                    utf8 += static_cast<char>(0x80 | (u >> 6 & 0x3F)), utf8 += static_cast<char>(0x80 | (u & 0x3F));
        }
        text = std::move(utf8);
    }
    if (text.find('\0') != std::string::npos) return fail(utf8_path(path) + ": NUL in track sheet");
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
    // Lines end with LF, CR LF, or CR alone (a sheet from a classic Mac tool was one long line).
    std::vector<std::string> lines;
    for (size_t at = 0; at < text.size();) {
        const size_t end = text.find_first_of("\r\n", at);
        lines.push_back(trim(text.substr(at, end == std::string::npos ? std::string::npos : end - at)));
        if (end == std::string::npos) break;
        at = end + (text[end] == '\r' && end + 1 < text.size() && text[end + 1] == '\n' ? 2 : 1);
    }
    return lines;
}

// A track's size in sectors, from its file.
std::expected<void, std::string> measure(GdTrack& t, std::optional<uint64_t> end = std::nullopt) {
    std::error_code ec;
    const std::string name = utf8_path(t.file);
    const uint64_t bytes = std::filesystem::file_size(t.file, ec);
    if (ec) return fail("cannot open " + name);
    const uint64_t limit = end.value_or(bytes);
    if (limit > bytes || limit < t.file_offset) return fail(name + ": shorter than the track's extent in it");
    const uint64_t size = limit - t.file_offset;
    // (An empty file is a failed copy or download, not a size to correct.)
    if (bytes == 0) return fail(name + ": empty (0 bytes): copy or download it again");
    if (size == 0 || size % t.sector_size)
        return fail(name + ": its size isn't a whole number of " + std::to_string(t.sector_size) +
                    "-byte sectors");
    if (size / t.sector_size > kMaxDiscSectors) return fail(name + ": larger than a GD-ROM");
    t.sectors = static_cast<uint32_t>(size / t.sector_size);
    return {};
}

// GD-ROM CUE: one BINARY file may contain several tracks. INDEX times are file-relative.
std::expected<GdRom, std::string> open_cue(const std::filesystem::path& image) {
    auto lines = read_lines(image);
    if (!lines) return std::unexpected(lines.error());
    const std::string where = utf8_path(image);
    GdRom disc;
    bool have_area = false, high_density = false, file_used = true;
    bool have_index1 = false, have_pregap = false, have_postgap = false;
    std::optional<CueIndex> last_index;
    struct CueTrack {
        bool shares_file;
        uint32_t first_sector = 0;
        uint32_t pregap = 0;
    };
    std::vector<CueTrack> cue_tracks;
    std::filesystem::path file;
    const auto missing_index = [&] {
        return !disc.tracks.empty() && !have_index1;
    };
    const auto missing_index_message = [&] {
        return where + ": track " + std::to_string(disc.tracks.back().number) + " has no INDEX 01";
    };
    for (const std::string& line : *lines) {
        if (line.empty()) continue;
        const auto word = ascii_upper(line.substr(0, line.find_first_of(" \t")));
        if (cue_metadata(word)) continue;
        if (word == "REM") {
            const std::string remark = ascii_upper(trim(line.substr(3)));
            if (remark == "SINGLE-DENSITY AREA") have_area = true, high_density = false;
            else if (remark == "HIGH-DENSITY AREA") have_area = true, high_density = true;
            continue;
        }
        if (word == "FILE") {
            const auto fields = parse_cue_file(std::string_view(line).substr(4));
            if (!fields) return fail(where + ": " + fields.error());
            if (ascii_upper(std::string(fields->type)) != "BINARY") return fail(where + ": only BINARY files are supported");
            if (!file_used) return fail(where + ": a FILE without a TRACK");
            auto track_file = resolve_disc_track_reference(image.parent_path(), fields->name);
            if (!track_file) return fail(where + ": " + track_file.error());
            file = std::move(*track_file);
            file_used = false;
            continue;
        }
        if (word == "TRACK") {
            if (missing_index()) return fail(missing_index_message());
            if (!have_area)
                return fail(where + ": no \"REM SINGLE-DENSITY AREA\" / \"REM HIGH-DENSITY AREA\" remarks: "
                                    "not a Redump GD-ROM cue sheet");
            if (file.empty()) return fail(where + ": TRACK before FILE");
            std::istringstream words(line);
            std::string keyword, num, mode, extra;
            if (!(words >> keyword >> num >> mode) || (words >> extra)) return fail(where + ": malformed TRACK line");
            mode = ascii_upper(std::move(mode));
            GdTrack t;
            auto n = number(num, where + ": track number");
            if (!n) return std::unexpected(n.error());
            t.number = *n;
            if (t.number != disc.tracks.size() + 1 || t.number > kMaxTracks) return fail(where + ": invalid track number");
            t.high_density = high_density;
            t.file = file;
            if (mode == "AUDIO") t.data = false, t.sector_size = kRawSector;
            else if (mode == "MODE1/2352") t.data = true, t.sector_size = kRawSector;
            else if (mode == "MODE1/2048") t.data = true, t.sector_size = kSectorData;
            else return fail(where + ": track " + num + " has unsupported mode " + mode);
            disc.tracks.push_back(std::move(t));
            cue_tracks.push_back({file_used});
            file_used = true;
            have_index1 = have_pregap = have_postgap = false;
            last_index.reset();
            continue;
        }
        if (word == "PREGAP") {
            if (disc.tracks.empty() || !file_used || last_index || have_pregap)
                return fail(where + ": PREGAP must appear once per track before INDEX");
            const auto gap = parse_cue_time(std::string_view(line).substr(6));
            if (!gap || *gap > kMaxDiscSectors) return fail(where + ": invalid CUE PREGAP time (expected MM:SS:FF)");
            have_pregap = true;
            cue_tracks.back().pregap = *gap;
            continue;
        }
        if (word == "INDEX") {
            if (disc.tracks.empty() || !file_used) return fail(where + ": INDEX before its TRACK");
            if (have_postgap) return fail(where + ": INDEX after POSTGAP");
            const auto entry = parse_cue_index(std::string_view(line).substr(5));
            if (!entry) return fail(where + ": " + entry.error());
            auto& track = disc.tracks.back();
            if ((!last_index && entry->number > 1) ||
                (last_index && entry->number != last_index->number + 1))
                return fail(where + ": INDEX numbers are out of order in track " + std::to_string(track.number));
            if (last_index && entry->sector < last_index->sector)
                return fail(where + ": INDEX positions go backwards in track " + std::to_string(track.number));
            if (!last_index && cue_tracks.back().shares_file) cue_tracks.back().first_sector = entry->sector;
            last_index = *entry;
            if (entry->number == 1) {
                track.pregap = entry->sector;
                have_index1 = true;
            } else if (entry->number > 1) {
                track.sub_indexes.push_back(entry->sector);
            }
            continue;
        }
        if (word == "POSTGAP") {
            if (disc.tracks.empty() || !file_used || !have_index1 || have_postgap)
                return fail(where + ": POSTGAP must appear once per track after INDEX");
            const auto gap = parse_cue_time(std::string_view(line).substr(7));
            if (!gap) return fail(where + ": invalid CUE POSTGAP time (expected MM:SS:FF)");
            auto& track = disc.tracks.back();
            track.postgap = *gap;
            have_postgap = true;
            continue;
        }
        if (word == "FLAGS" || word == "CATALOG" || word == "ISRC")
            continue;
        return fail(where + ": unexpected line \"" + line + "\"");
    }
    if (!file_used) return fail(where + ": a FILE without a TRACK");
    if (missing_index()) return fail(missing_index_message());

    // The next track's first stored sector ends the previous track in that file.
    for (size_t i = 1; i < disc.tracks.size(); ++i) {
        if (!cue_tracks[i].shares_file) continue;
        const auto first = cue_tracks[i].first_sector;
        const auto previous_first = cue_tracks[i - 1].first_sector;
        if (first <= previous_first)
            return fail(where + ": shared FILE track positions must increase");
        const auto& previous = disc.tracks[i - 1];
        disc.tracks[i].file_offset = previous.file_offset + uint64_t(first - previous_first) * previous.sector_size;
    }
    for (size_t i = 0; i < disc.tracks.size(); ++i) {
        auto& track = disc.tracks[i];
        const auto& layout = cue_tracks[i];
        std::optional<uint64_t> end;
        if (i + 1 < disc.tracks.size() && cue_tracks[i + 1].shares_file)
            end = disc.tracks[i + 1].file_offset;
        if (auto ok = measure(track, end); !ok) return std::unexpected(ok.error());

        track.pregap -= layout.first_sector;
        for (auto& index : track.sub_indexes) index -= layout.first_sector;
        if (track.pregap >= track.sectors || (!track.sub_indexes.empty() && track.sub_indexes.back() >= track.sectors))
            return fail(where + ": INDEX lies outside track " + std::to_string(track.number));

        uint64_t start = track.high_density ? kHighDensityStart : 0;
        if (i != 0) {
            const auto& previous = disc.tracks[i - 1];
            const uint64_t next = uint64_t(previous.end_with_postgap()) + layout.pregap;
            if (previous.high_density == track.high_density) {
                start = next;
                if (!track.data) track.silent_pregap = layout.pregap;
            } else if (!track.high_density) {
                return fail(where + ": single-density track after the high-density area");
            } else if (next > kHighDensityStart) {
                return fail(where + ": high-density pregap overlaps the single-density area");
            }
        }
        if (start + track.sectors + track.postgap > kMaxDiscSectors)
            return fail(where + ": track runs past the disc's end");
        track.start = static_cast<uint32_t>(start);
    }
    return disc;
}

// GDI: the track count, then "number start type sector_size file offset" a track.
std::expected<GdRom, std::string> open_gdi(const std::filesystem::path& image) {
    auto lines = read_lines(image);
    if (!lines) return std::unexpected(lines.error());
    const std::string where = utf8_path(image);
    std::erase_if(*lines, [](const std::string& l) { return l.empty(); });
    if (lines->empty()) return fail(where + ": empty");
    auto count = number((*lines)[0], where + ": track count");
    if (!count) return std::unexpected(count.error());
    if (*count < 3 || *count > kMaxTracks) return fail(where + ": a GD-ROM needs 3 to 99 tracks");
    if (*count != lines->size() - 1) return fail(where + ": the track count doesn't match the lines that follow");
    GdRom disc;
    for (size_t i = 1; i < lines->size(); ++i) {
        const std::string& line = (*lines)[i];
        const auto fields = parse_gdi_track(line);
        if (!fields) return fail(where + ": " + fields.error());

        GdTrack t;
        const auto n = number(fields->number, where + ": track number");
        const auto s = number(fields->start, where + ": track start");
        const auto ty = number(fields->type, where + ": track type");
        const auto ss = number(fields->sector_size, where + ": sector size");
        const auto off = number<uint64_t>(fields->offset, where + ": file offset");
        for (const auto* v : {&n, &s, &ty, &ss})
            if (!*v) return std::unexpected(v->error());
        if (!off) return std::unexpected(off.error());
        t.number = *n;
        if (t.number != disc.tracks.size() + 1) return fail(where + ": tracks out of order");
        t.start = *s;
        if (*ty != 0 && *ty != 4) return fail(where + ": track " + std::string(fields->number) + " has unknown type " + std::string(fields->type));
        t.data = *ty == 4;
        if (*ss != kRawSector && *ss != kSectorData)
            return fail(where + ": track " + std::string(fields->number) + " has unsupported sector size " + std::string(fields->sector_size));
        if (!t.data && *ss != kRawSector) return fail(where + ": audio track " + std::string(fields->number) + " isn't 2352 bytes a sector");
        t.sector_size = *ss;
        t.file_offset = *off;
        auto track_file = resolve_disc_track_reference(image.parent_path(), fields->name);
        if (!track_file) return fail(where + ": " + track_file.error());
        t.file = std::move(*track_file);
        t.high_density = t.start >= kHighDensityStart;
        disc.tracks.push_back(std::move(t));
    }
    for (size_t i = 0; i < disc.tracks.size(); ++i) {
        GdTrack& track = disc.tracks[i];
        std::optional<uint64_t> end;
        for (const GdTrack& other : disc.tracks) {
            if (&other == &track || other.file != track.file) continue;
            if (other.file_offset == track.file_offset)
                return fail(where + ": tracks " + std::to_string(track.number) + " and " + std::to_string(other.number) +
                            " start at the same file offset");
            if (other.file_offset > track.file_offset && (!end || other.file_offset < *end))
                end = other.file_offset;
        }
        if (auto ok = measure(track, end); !ok) return std::unexpected(ok.error());
        if (uint64_t(track.start) + track.sectors > kMaxDiscSectors)
            return fail(where + ": track " + std::to_string(track.number) + " runs past the disc's end");
        if (i && track.start < disc.tracks[i - 1].end())
            return fail(where + ": track " + std::to_string(track.number) + " overlaps the previous track");
    }
    return disc;
}

}  // namespace

// ---- .chd (libchdr), ported from Toy Commander--QilinRecomp's reader ----

// A .chd open for reading, with the hunk last read.
struct GdChd {
    std::FILE* stdio = nullptr;
    chd_file* chd = nullptr;
    uint32_t hunk_bytes = 0, unit_bytes = 0, hunks = 0, frames_per_hunk = 0;
    uint64_t frame_count = 0;  // the frames the image holds (its logical size)
    struct CachedHunk {
        std::vector<uint8_t> bytes;
        uint32_t number = UINT32_MAX;
        uint64_t last_use = 0;
    };
    static constexpr uint32_t kMaxCachedHunks = 4, kCacheBytes = 4u << 20;
    std::array<CachedHunk, kMaxCachedHunks> cache;
    uint32_t cache_slots = 1;
    uint64_t access = 0;

    GdChd() = default;
    GdChd(const GdChd&) = delete;
    GdChd& operator=(const GdChd&) = delete;
    ~GdChd() {
        if (chd) chd_close(chd);
        if (stdio) std::fclose(stdio);  // chd_open_file never closes it
    }

    std::expected<void, std::string> open(const std::filesystem::path& path) {
        const std::string name = utf8_path(path.filename());
#if defined(_WIN32)
        stdio = _wfopen(path.c_str(), L"rb");
#else
        stdio = std::fopen(path.c_str(), "rb");
#endif
        if (!stdio) return fail("cannot open " + utf8_path(path));
        if (const chd_error e = chd_open_file(stdio, CHD_OPEN_READ, nullptr, &chd); e != CHDERR_NONE)
            return fail(name + ": not a CHD libchdr can read (" + chd_error_string(e) + ")");
        const chd_header* h = chd_get_header(chd);
        hunk_bytes = h->hunkbytes, unit_bytes = h->unitbytes, hunks = h->totalhunks;
        // A CD's units are frames: a sector's 2352 bytes and 96 of subcode.
        if (unit_bytes != kChdFrameBytes || hunk_bytes == 0 || hunk_bytes % unit_bytes)
            return fail(name + ": not a CD or GD-ROM image (its units are " + std::to_string(unit_bytes) + " bytes, not 2448)");
        if (!h->logicalbytes || h->logicalbytes % unit_bytes || (h->logicalbytes - 1) / hunk_bytes >= hunks)
            return fail(name + ": invalid CHD logical size for its frame and hunk counts");
        frames_per_hunk = hunk_bytes / unit_bytes;
        frame_count = h->logicalbytes / unit_bytes;
        // Allow one oversized hunk if the image requires it. Normal CD
        // hunks fit several entries in the reader's cache budget.
        cache_slots = std::clamp(kCacheBytes / hunk_bytes, 1u, kMaxCachedHunks);
        return {};
    }

    // The contiguous frames from this hunk. The view is valid until the
    // next read, so callers can consume it without an intermediate copy.
    std::expected<std::span<const uint8_t>, std::string> frames(uint64_t frame, uint32_t limit) {
        const uint64_t number = frame / frames_per_hunk;
        if (frame >= frame_count || number >= hunks) return fail("frame " + std::to_string(frame) + " lies beyond the CHD's end");
        CachedHunk* entry = &cache[0];
        for (uint32_t i = 0; i < cache_slots; ++i) {
            CachedHunk& candidate = cache[i];
            if (candidate.number == number) {
                entry = &candidate;
                break;
            }
            if (candidate.last_use < entry->last_use) entry = &candidate;
        }
        if (entry->number != number) {
            entry->number = UINT32_MAX;
            entry->bytes.resize(hunk_bytes);
            if (const chd_error e = chd_read(chd, static_cast<uint32_t>(number), entry->bytes.data()); e != CHDERR_NONE)
                return fail("cannot read hunk " + std::to_string(number) + " of the CHD: " + chd_error_string(e));
            entry->number = static_cast<uint32_t>(number);
        }
        entry->last_use = ++access;
        const auto first = static_cast<uint32_t>(frame % frames_per_hunk);
        // The last hunk may include physical padding after the logical end.
        const auto count = static_cast<uint32_t>(std::min<uint64_t>({limit, frames_per_hunk - first, frame_count - frame}));
        return std::span<const uint8_t>(entry->bytes.data() + first * unit_bytes, count * unit_bytes);
    }

    std::expected<void, std::string> read_frame(uint64_t frame, uint8_t* out, uint32_t bytes) {
        const auto source = frames(frame, 1);
        if (!source) return std::unexpected(source.error());
        std::memcpy(out, source->data(), bytes);
        return {};
    }
};

namespace {

// A raw data sector's header address (BCD minutes, seconds, frames from the
// disc's start, 150 sectors before sector 0), if it holds a decodable one.
std::optional<uint32_t> header_address(const uint8_t* raw) {
    static constexpr uint8_t kSync[12] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    if (std::memcmp(raw, kSync, sizeof kSync) != 0 || (raw[15] != 1 && raw[15] != 2)) return std::nullopt;
    const auto bcd = [](uint8_t b, uint32_t tens) -> std::optional<uint32_t> {
        if (uint32_t{b} >> 4 > tens || (b & 15) > 9) return std::nullopt;
        return (b >> 4) * 10u + (b & 15u);
    };
    // A GD-ROM's high-density area runs to about 122 minutes: past 99 the
    // minute's tens digit goes on as a hex nibble (0xA0 is 100, 0xC1 is 121),
    // as a full disc's last sectors show (18 Wheeler's, from sector 445,350).
    // Seconds and frames are plain BCD.
    const auto m = bcd(raw[12], 15), s = bcd(raw[13], 9), f = bcd(raw[14], 9);
    if (!m || !s || !f || *s >= 60 || *f >= 75) return std::nullopt;
    const uint32_t msf = (*m * 60 + *s) * 75 + *f;
    if (msf < 150) return std::nullopt;
    return msf - 150;
}

// A GD-ROM's .chd: its track list (GDROM_TRACK_METADATA_TAG, one entry a
// track: its type, frames, padding and pregap), each track's frames padded
// to a multiple of 4 in the file. Each raw data track is then placed where
// its sectors' headers say it is (the first readable header in its first
// 1,000 sectors, after any blank pregap).
std::expected<GdRom, std::string> open_chd(const std::filesystem::path& path) {
    const std::string name = utf8_path(path.filename());
    GdChd chd;
    if (auto r = chd.open(path); !r) return std::unexpected(r.error());
    GdRom disc;
    disc.chd = path;
    // A GD-ROM CHD's (CHGD) FRAMES includes PAD, the unused sectors between
    // tracks; the file rounds each track up to a multiple of four frames on
    // its own (18 Wheeler--QilinRecomp's fix, checked there on chdman's
    // images of a real disc; MAME's util/cdrom.cpp lays them out so).
    uint64_t frame = 0;  // in the CHD
    uint64_t next = 0;   // on the disc
    for (uint32_t i = 0;; ++i) {
        char meta[512] = {};
        uint32_t length = 0;
        const auto status = chd_get_metadata(chd.chd, GDROM_TRACK_METADATA_TAG, i, meta, sizeof meta - 1, &length, nullptr, nullptr);
        if (status == CHDERR_METADATA_NOT_FOUND) {
            if (i == 0) {
                const bool cd = chd_get_metadata(chd.chd, CDROM_TRACK_METADATA2_TAG, 0, meta, sizeof meta - 1, &length, nullptr, nullptr) == CHDERR_NONE ||
                                chd_get_metadata(chd.chd, CDROM_TRACK_METADATA_TAG, 0, meta, sizeof meta - 1, &length, nullptr, nullptr) == CHDERR_NONE;
                return fail(name + (cd ? ": this .chd was made as an ordinary CD's, without a GD-ROM's two areas, as an old chdman makes it. "
                                         "Make it again from the disc's .gdi, or from a Redump .cue, with a current chdman (chdman createcd)"
                                       : ": no GD-ROM track list (not a disc image?)"));
            }
            break;
        }
        if (status != CHDERR_NONE)
            return fail(name + ": cannot read GD-ROM track metadata for track " + std::to_string(i + 1) + ": " + chd_error_string(status));
        if (i >= kMaxTracks || length >= sizeof meta) return fail(name + ": too many tracks or oversized track metadata");
        const auto fields = parse_chd_gd_track(std::string_view(meta, length));
        if (!fields) return fail(name + ": track " + std::to_string(i + 1) + "'s description is malformed");
        const uint32_t n = fields->number, frames = fields->frames, pad = fields->pad;
        const uint32_t pregap = fields->pregap, postgap = fields->postgap;
        if (n != i + 1) return fail(name + ": tracks are not numbered in order");
        GdTrack t;
        t.number = n;
        const auto kind = fields->type;
        if (kind == "AUDIO") t.data = false, t.swapped = true, t.sector_size = kRawSector;  // CD audio is kept big-endian in a CHD
        else if (kind == "MODE1") t.data = true, t.sector_size = kSectorData;
        else if (kind == "MODE1_RAW") t.data = true, t.sector_size = kRawSector;
        else return fail(name + ": track " + std::to_string(n) + " is " + std::string(kind) + ", which is not supported");
        if (frames == 0 || frames > kMaxDiscSectors) return fail(name + ": track " + std::to_string(n) + " has " + std::to_string(frames) + " frames");
        if (pad >= frames) return fail(name + ": track " + std::to_string(n) + "'s padding leaves no sectors");
        t.high_density = n >= 3;
        if (n == 3) next = kHighDensityStart;
        // A pregap is either in the track's frames ('V' types) or not stored.
        const bool stored = fields->pregap_type.starts_with('V');
        if (stored && pregap >= frames - pad) return fail(name + ": track " + std::to_string(n) + "'s pregap is longer than it");
        const uint64_t start = next + (stored ? 0 : pregap);
        if (start + frames + postgap > kMaxDiscSectors || frame > UINT32_MAX)
            return fail(name + ": track " + std::to_string(n) + " runs past the disc's end");
        t.start = static_cast<uint32_t>(start);
        t.pregap = stored ? pregap : 0;
        if (!stored && !t.data) t.silent_pregap = pregap;
        t.sectors = frames - pad;
        t.postgap = postgap;
        t.postgap_padding = postgap ? pad : 0;
        t.chd_frame = static_cast<uint32_t>(frame);
        frame += (uint64_t{frames} + 3) & ~uint64_t{3};
        if (frame > chd.frame_count) return fail(name + ": its tracks run beyond its data");
        next = start + frames + postgap;
        disc.tracks.push_back(t);
    }
    for (GdTrack& t : disc.tracks) {
        if (!t.data || t.sector_size != kRawSector) continue;
        uint8_t raw[kRawSector];
        const uint32_t scan = std::min<uint32_t>(t.sectors, 1000);
        for (uint32_t k = 0; k < scan; ++k) {
            if (auto r = chd.read_frame(uint64_t{t.chd_frame} + k, raw, kRawSector); !r) return std::unexpected(r.error());
            const auto address = header_address(raw);
            if (!address) continue;
            if (*address < k) return fail(name + ": track " + std::to_string(t.number) + "'s sector headers are malformed");
            t.start = *address - k;
            break;
        }
    }
    for (size_t i = 1; i < disc.tracks.size(); ++i) {
        const GdTrack& a = disc.tracks[i - 1];
        const GdTrack& b = disc.tracks[i];
        if (b.start < a.end_with_postgap())
            return fail(name + ": tracks " + std::to_string(a.number) + " and " + std::to_string(b.number) + " overlap");
        if (b.end_with_postgap() > kMaxDiscSectors) return fail(name + ": track " + std::to_string(b.number) + " runs past a GD-ROM's end");
    }
    return disc;
}

// One directory record of an ISO 9660 directory.
struct Record {
    std::string name;
    uint32_t sector = 0, size = 0;
    bool directory = false;
};

// Extended attributes occupy the first blocks of an extent. File data
// starts after them, and the record's data length excludes those blocks.
struct FileExtent {
    uint32_t sector, size;
};

std::expected<FileExtent, std::string> file_extent(const uint8_t* record) {
    const uint32_t start = read_le32(record + 2), size = read_le32(record + 10);
    if (start != std::byteswap(read_le32(record + 6)) || size != std::byteswap(read_le32(record + 14)))
        return fail("ISO 9660: directory record has inconsistent endian copies of its extent");
    const uint64_t sector = uint64_t{start} + record[1];
    if (sector > UINT32_MAX) return fail("ISO 9660: extended attributes run past the sector address space");
    return FileExtent{static_cast<uint32_t>(sector), size};
}

uint32_t file_sector_count(const GdFile& file) {
    return static_cast<uint32_t>((uint64_t{file.size} + kSectorData - 1) / kSectorData);
}

// Names are ISO 9660 d-characters plus what Dreamcast discs use in practice.
// Anything else (a path separator above all) is refused: names become paths
// on the host when the disc is extracted.
// Windows changes some names on its own: it drops trailing spaces and dots ("A " and
// "A." are "A") and opens a device for CON, PRN, AUX, NUL, COM1-9 and LPT1-9, with or
// without an extension. Two disc names would then write one host file, or a file would
// vanish into a device, so such names are refused too.
bool windows_reserved(const std::string& name) {
    std::string base = name.substr(0, name.find('.'));
    for (char& c : base)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    while (!base.empty() && base.back() == ' ') base.pop_back();
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL") return true;
    return base.size() == 4 && (base.starts_with("COM") || base.starts_with("LPT")) && base[3] >= '1' && base[3] <= '9';
}
bool safe_name(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.front() == ' ' || name.back() == ' ' || name.back() == '.' || windows_reserved(name)) return false;
    return std::ranges::all_of(name, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
               c == '.' || c == '!' || c == '#' || c == '$' || c == '%' || c == '&' || c == '\'' || c == '(' ||
               c == ')' || c == '@' || c == '^' || c == '`' || c == '{' || c == '}' || c == '~' || c == '+' ||
               c == ',' || c == '=' || c == '[' || c == ']' || c == ' ';
    });
}

std::expected<void, std::string> walk(const GdRom& disc, uint32_t sector, uint32_t size, const std::string& prefix,
                                      unsigned depth, std::vector<GdFile>& out, std::set<uint32_t>& visited) {
    if (depth > kMaxDepth) return fail("ISO 9660: directories nested deeper than the format allows: " + prefix);
    if (size == 0 || size % kSectorData || size > (4u << 20))
        return fail("ISO 9660: directory \"" + prefix + "\" has an implausible size");
    // A directory reached twice (a record pointing back up the tree, or two at one extent)
    // would be walked again and again: depth alone bounds that only at about 55^7 reads.
    if (!visited.insert(sector).second) return fail("ISO 9660: directory \"" + prefix + "\" is reached twice (a loop)");
    std::vector<uint8_t> dir(size);
    if (auto ok = disc.read(sector, size / kSectorData, dir); !ok) return std::unexpected(ok.error());
    std::vector<Record> subdirectories;
    std::set<std::string, std::less<>> names;
    for (size_t pos = 0; pos < dir.size();) {
        const size_t length = dir[pos];
        if (length == 0) {  // records don't cross sectors: the rest of this one is padding
            pos = (pos / kSectorData + 1) * kSectorData;
            continue;
        }
        const size_t in_sector = kSectorData - pos % kSectorData;
        const uint8_t* r = dir.data() + pos;
        if (!iso9660::valid_directory_record(r, in_sector))
            return fail("ISO 9660: malformed record in directory \"" + prefix + "\"");
        const size_t name_length = r[32];
        pos += length;
        if (name_length == 1 && (r[33] == 0 || r[33] == 1)) continue;  // "." and ".."
        Record rec;
        const auto extent = file_extent(r);
        if (!extent) return std::unexpected(extent.error());
        rec.sector = extent->sector;
        rec.size = extent->size;
        rec.directory = r[25] & 2;
        if (r[25] & 0x80) return fail("ISO 9660: a file in \"" + prefix + "\" has more than one extent");
        if (r[26] || r[27]) return fail("ISO 9660: an interleaved file in \"" + prefix + "\"");
        rec.name.assign(reinterpret_cast<const char*>(r) + 33, name_length);
        if (const size_t semi = rec.name.find(';'); semi != std::string::npos) rec.name.resize(semi);
        if (!rec.directory && rec.name.ends_with('.')) rec.name.pop_back();
        if (!safe_name(rec.name)) return fail("ISO 9660: a name in \"" + prefix + "\" isn't usable as a file name");
        std::string folded = rec.name;
        for (char& c : folded)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (!names.insert(std::move(folded)).second) return fail("ISO 9660: duplicate name " + prefix + rec.name);
        if (rec.directory) {
            subdirectories.push_back(std::move(rec));
        } else {
            if (out.size() >= kMaxFiles) return fail("ISO 9660: more files than a disc can hold");
            out.push_back({prefix + rec.name, rec.sector, rec.size});
        }
    }
    for (const Record& d : subdirectories)
        if (auto ok = walk(disc, d.sector, d.size, prefix + d.name + "/", depth + 1, out, visited); !ok)
            return std::unexpected(ok.error());
    return {};
}

}  // namespace

namespace {
std::string lower_extension(const std::filesystem::path& p) {
    std::string ext = utf8_path(p.extension());
    std::ranges::transform(ext, ext.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; });
    return ext;
}
}  // namespace

bool GdRom::is_image(const std::filesystem::path& path) {
    const std::string ext = lower_extension(path);
    return ext == ".cue" || ext == ".gdi" || ext == ".chd";
}

std::expected<GdRom, std::string> GdRom::open(const std::filesystem::path& image) try {
    const std::string ext = lower_extension(image);
    if (!is_image(image)) return fail(utf8_path(image) + ": not a .cue, .gdi or .chd disc image");
    std::expected<GdRom, std::string> disc = ext == ".cue" ? open_cue(image) : ext == ".gdi" ? open_gdi(image) : open_chd(image);
    if (!disc) return disc;
    const std::string where = utf8_path(image);
    if (disc->tracks.size() < 3) return fail(where + ": fewer than three tracks: not a GD-ROM");
    const GdTrack& first = disc->tracks[2];
    if (!first.high_density || first.start != kHighDensityStart || !first.data)
        return fail(where + ": track 3 isn't a data track at sector 45000: not a GD-ROM");
    if (disc->tracks[0].high_density || disc->tracks[1].high_density)
        return fail(where + ": tracks 1 and 2 aren't the single-density area: not a GD-ROM");
    if (disc->tracks[1].end_with_postgap() > first.start) return fail(where + ": density areas overlap");
    return disc;
} catch (const std::bad_alloc&) {
    return fail("out of memory");
}

namespace {
// Positions `r` at sector `s` of the track holding it, opening the track's file only when it is
// another file and seeking only when the read isn't of the next sector.
enum class Seek { ok, nowhere, wrong_kind, cannot_open };
const GdTrack* track_at(const std::vector<GdTrack>& tracks, uint64_t sector, bool audio_gaps = false) {
    const auto after = std::upper_bound(tracks.begin(), tracks.end(), sector,
        [](uint64_t s, const GdTrack& track) { return s < track.start; });
    if (after != tracks.begin()) {
        const auto& track = *std::prev(after);
        const uint64_t end = uint64_t{track.start} + track.sectors;
        const uint64_t postgap_start = end + track.postgap_padding;
        if (sector < end || (audio_gaps && !track.data && sector >= postgap_start &&
                            sector < postgap_start + track.postgap)) return &track;
    }
    // An unstored pregap is silence belonging to the next audio track.
    if (audio_gaps && after != tracks.end() &&
        after->high_density == (sector >= kHighDensityStart) && after->start - sector <= after->silent_pregap)
        return &*after;
    return nullptr;
}

std::expected<void, std::string> check_range(const GdRom& disc, uint32_t sector, uint32_t count, bool data) {
    const uint64_t end = uint64_t(sector) + count;
    if (end > (uint64_t{1} << 32)) return fail("read crosses the sector address space");
    for (uint64_t at = sector; at < end;) {
        const GdTrack* track = track_at(disc.tracks, at, !data);
        if (!track) return fail("sector " + std::to_string(at) + " is not on the disc");
        if (track->data != data)
            return fail("sector " + std::to_string(at) + " is in " + (track->data ? "data" : "audio") +
                        " track " + std::to_string(track->number));
        const uint64_t stored_end = uint64_t{track->start} + track->sectors;
        const uint64_t postgap_start = stored_end + track->postgap_padding;
        const bool contiguous = track->postgap_padding == 0 || at >= postgap_start;
        at = std::min(end, !data && contiguous ? postgap_start + track->postgap : stored_end);
    }
    return {};
}
// The index of the track holding sector `s` (SIZE_MAX: none): tracks are in disc order.
size_t track_index(const std::vector<GdTrack>& tracks, uint32_t s) {
    const GdTrack* track = track_at(tracks, s);
    return track ? static_cast<size_t>(track - tracks.data()) : SIZE_MAX;
}

// A .chd's reader opens the image once and reads it by frame (read_stored). Seek::cannot_open
// leaves the reason in `why`.
Seek seek(const GdRom& disc, GdReader& r, uint32_t s, bool data, std::string& why) {
    const std::vector<GdTrack>& tracks = disc.tracks;
    if (!disc.chd.empty()) {
        if (r.track >= tracks.size() || s < tracks[r.track].start || s >= tracks[r.track].end()) {
            const size_t found = track_index(tracks, s);
            if (found == SIZE_MAX) return Seek::nowhere;
            if (tracks[found].data != data) return Seek::wrong_kind;
            r.track = found;
        }
        if (!r.chd) {
            auto chd = std::make_shared<GdChd>();
            if (auto opened = chd->open(disc.chd); !opened) {
                why = std::move(opened.error());  // libchdr's reason, not only the name
                return Seek::cannot_open;
            }
            r.chd = std::move(chd);
        }
        return Seek::ok;
    }
    if (r.track >= tracks.size() || s < tracks[r.track].start || s >= tracks[r.track].end()) {
        const size_t found = track_index(tracks, s);
        if (found == SIZE_MAX) return Seek::nowhere;
        if (tracks[found].data != data) return Seek::wrong_kind;
        if (r.track >= tracks.size() || tracks[r.track].file != tracks[found].file) {
            r.close();
            r.file = std::ifstream(tracks[found].file, std::ios::binary);
            if (!r.file) {
                r.close();
                why = "cannot open " + utf8_path(tracks[found].file);
                return Seek::cannot_open;
            }
        }
        r.track = found;
        r.next = UINT32_MAX;
    }
    if (r.next != s) {
        const GdTrack& t = tracks[r.track];
        r.file.clear();
        r.file.seekg(static_cast<std::streamoff>(t.file_offset + uint64_t(s - t.start) * t.sector_size));
        r.next = s;
    }
    return Seek::ok;
}

unsigned track_number(const std::vector<GdTrack>& tracks, uint32_t s) {
    const GdTrack* track = track_at(tracks, s);
    return track ? track->number : 0;
}

// What a reader reads from: the .chd, or its track's file (UTF-8, for messages).
std::string source(const GdRom& disc, const GdReader& r) {
    if (!disc.chd.empty()) return utf8_path(disc.chd.filename());
    return r.track < disc.tracks.size() ? utf8_path(disc.tracks[r.track].file.filename()) : std::string("the image");
}

// The reader already points at s and the run stays within this file track.
std::expected<void, std::string> read_file_sectors(const GdRom& disc, GdReader& reader, uint32_t s, uint32_t count, uint8_t* out) {
    const auto bytes = static_cast<std::streamsize>(uint64_t{count} * disc.tracks[reader.track].sector_size);
    reader.file.read(reinterpret_cast<char*>(out), bytes);
    if (!reader.file) {
        const std::string file = source(disc, reader);
        reader.close();
        return fail("cannot read sectors starting at " + std::to_string(s) + " from " + file);
    }
    reader.next = s + count;
    return {};
}

}  // namespace

std::expected<std::vector<int16_t>, std::string> GdRom::read_audio(uint32_t sector, uint32_t count) const {
    std::vector<int16_t> out;
    if (auto read = read_audio(sector, count, out); !read) return std::unexpected(read.error());
    return out;
}

std::expected<void, std::string> GdRom::read_audio(uint32_t sector, uint32_t count, std::vector<int16_t>& out) const try {
    // Validate the whole request before reserving samples: guest counts can be malformed.
    if (auto range = check_range(*this, sector, count, false); !range) return range;
    constexpr uint32_t kSamples = kRawSector / sizeof(int16_t);
    out.resize(size_t{count} * kSamples);
    for (uint32_t i = 0; i < count;) {
        const uint32_t sector_at = sector + i;
        const auto* gap = track_at(tracks, sector_at, true);
        if (gap && (sector_at < gap->start || sector_at >= gap->end())) {
            const uint32_t boundary = sector_at < gap->start ? gap->start : gap->end_with_postgap();
            const uint32_t run = std::min(count - i, boundary - sector_at);
            std::fill_n(out.data() + size_t{i} * kSamples, size_t{run} * kSamples, int16_t{0});
            i += run;
            continue;
        }
        std::string why;
        switch (seek(*this, audio_, sector_at, false, why)) {
        case Seek::ok: break;
        case Seek::nowhere: return fail("sector " + std::to_string(sector_at) + " is not on the disc");
        case Seek::wrong_kind: return fail("sector " + std::to_string(sector_at) + " is in data track " + std::to_string(track_number(tracks, sector_at)));
        case Seek::cannot_open:
            audio_.close();
            return fail(why);
        }
        const GdTrack& track = tracks[audio_.track];
        if (track.sector_size != kRawSector) return fail("invalid CD audio sector size");
        uint32_t run = std::min(count - i, track.end() - sector_at);
        int16_t* dest = out.data() + size_t{i} * kSamples;
        if (audio_.chd) {
            const auto cached = audio_.chd->frames(uint64_t{track.chd_frame} + (sector_at - track.start), run);
            if (!cached) {
                audio_.close();
                return fail("sector " + std::to_string(sector_at) + ": " + cached.error());
            }
            run = static_cast<uint32_t>(cached->size() / kChdFrameBytes);
            for (uint32_t k = 0; k < run; ++k)
                std::memcpy(dest + size_t{k} * kSamples, cached->data() + size_t{k} * kChdFrameBytes, kRawSector);
        } else {
            auto ok = read_file_sectors(*this, audio_, sector_at, run, reinterpret_cast<uint8_t*>(dest));
            if (!ok) return std::unexpected(ok.error());
        }
        if (track.swapped != (std::endian::native == std::endian::big)) {
            const size_t samples = size_t{run} * kSamples;
            for (size_t k = 0; k < samples; ++k) dest[k] = std::byteswap(dest[k]);
        }
        i += run;
    }
    return {};
} catch (const std::bad_alloc&) {
    audio_.close();
    return fail("out of memory");
}

std::expected<void, std::string> GdRom::read(uint32_t sector, uint32_t count, std::span<uint8_t> out) const try {
    if (out.size() != uint64_t(count) * kSectorData) return fail("GdRom::read: buffer size doesn't match the count");
    if (count > 1)
        if (auto range = check_range(*this, sector, count, true); !range) return std::unexpected(range.error());
    constexpr uint32_t kRawBatch = 16;
    uint8_t raw[kRawBatch * kRawSector];
    for (uint32_t i = 0; i < count;) {
        const uint32_t s = sector + i;
        std::string why;
        switch (seek(*this, data_, s, true, why)) {
        case Seek::ok: break;
        case Seek::nowhere: return fail("sector " + std::to_string(s) + " isn't in any track of the image");
        case Seek::wrong_kind:
            return fail("sector " + std::to_string(s) + " is in audio track " + std::to_string(track_number(tracks, s)));
        case Seek::cannot_open:
            data_.close();
            return fail(why);
        }
        const GdTrack& track = tracks[data_.track];
        uint8_t* dest = out.data() + size_t(i) * kSectorData;
        uint32_t run = std::min(count - i, track.end() - s);
        const bool has_header = track.sector_size != kSectorData;
        const uint8_t* stored = raw;
        uint32_t stride = track.sector_size;
        if (data_.chd) {
            const auto cached = data_.chd->frames(uint64_t{track.chd_frame} + (s - track.start), run);
            if (!cached) {
                data_.close();
                return fail("sector " + std::to_string(s) + ": " + cached.error());
            }
            stored = cached->data();
            stride = kChdFrameBytes;
            run = static_cast<uint32_t>(cached->size() / stride);
        } else {
            if (has_header) run = std::min(run, kRawBatch);
            const auto ok = read_file_sectors(*this, data_, s, run, has_header ? raw : dest);
            if (!ok) return std::unexpected(ok.error());
            if (!has_header) {
                i += run;
                continue;
            }
        }
        for (uint32_t k = 0; k < run; ++k) {
            const uint8_t* block = stored + size_t{k} * stride;
            if (has_header) {
                const auto address = header_address(block);
                const bool mode1 = block[15] == 1;
                if (!mode1 || address != s + k) {
                    const std::string name = "sector " + std::to_string(s + k) + " (track " + std::to_string(track.number) + ")";
                    data_.close();
                    if (!address || !mode1) return fail(name + " has an invalid Mode 1 sector header");
                    return fail(name + " carries the address of sector " + std::to_string(*address));
                }
                block += kRawHeader;
            }
            std::memcpy(dest + size_t{k} * kSectorData, block, kSectorData);
        }
        i += run;
    }
    return {};
} catch (const std::bad_alloc&) {
    data_.close();
    return fail("out of memory");
}

std::expected<std::vector<uint8_t>, std::string> GdRom::system_area() const try {
    std::vector<uint8_t> ip(size_t(kSystemAreaSectors) * kSectorData);
    if (auto ok = read(kHighDensityStart, kSystemAreaSectors, ip); !ok) return std::unexpected(ok.error());
    return ip;
} catch (const std::bad_alloc&) {
    return fail("out of memory");
}

std::expected<std::vector<GdFile>, std::string> GdRom::files() const try {
    std::array<uint8_t, kSectorData> pvd;
    // A boot record or another descriptor may precede the primary one.
    for (uint32_t sector = kHighDensityStart + kIsoFirstDescriptor;; ++sector) {
        if (auto ok = read(sector, 1, pvd); !ok) return std::unexpected(ok.error());
        if (std::memcmp(pvd.data() + 1, "CD001", 5) != 0)
            return fail("ISO 9660: invalid volume descriptor at sector " + std::to_string(sector));
        if (pvd[0] == 1) break;
        if (pvd[0] == 255) return fail("ISO 9660: the volume descriptor set has no primary descriptor");
    }
    if (pvd[6] != 1) return fail("ISO 9660: unsupported primary volume descriptor version");
    if (read_le16(pvd.data() + 128) != kSectorData || std::byteswap(read_le16(pvd.data() + 130)) != kSectorData)
        return fail("ISO 9660: logical block size must be 2048 in both endian copies");
    const uint8_t* root = pvd.data() + 156;
    if (!iso9660::valid_root_record(root)) return fail("ISO 9660: malformed root directory record");
    const auto extent = file_extent(root);
    if (!extent) return std::unexpected(extent.error());
    std::vector<GdFile> out;
    std::set<uint32_t> visited;
    if (auto ok = walk(*this, extent->sector, extent->size, "", 1, out, visited); !ok)
        return std::unexpected(ok.error());
    for (const auto& file : out) {
        if (auto range = check_range(*this, file.sector, file_sector_count(file), true); !range)
            return fail(range.error() + " (" + file.path + ")");
    }
    std::ranges::sort(out, {}, &GdFile::path);
    for (size_t i = 1; i < out.size(); ++i)
        if (out[i].path == out[i - 1].path) return fail("ISO 9660: two files are named " + out[i].path);
    return out;
} catch (const std::bad_alloc&) {
    return fail("out of memory");
}

std::expected<std::vector<uint8_t>, std::string> GdRom::read_file(const GdFile& file) const try {
    const auto sectors = file_sector_count(file);
    if (auto range = check_range(*this, file.sector, sectors, true); !range)
        return fail(range.error() + " (" + file.path + ")");
    std::vector<uint8_t> data(size_t(sectors) * kSectorData);
    if (sectors)
        if (auto ok = read(file.sector, sectors, data); !ok) return std::unexpected(ok.error() + " (" + file.path + ")");
    data.resize(file.size);
    return data;
} catch (const std::bad_alloc&) {
    return fail("out of memory");
}

}  // namespace qilin
