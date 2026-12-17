#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <exception>
#include <expected>
#include <limits>
#include <optional>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "path.hpp"

namespace qilin {

// A sheet created on a case-insensitive filesystem may spell a track
// differently from the actual file. Prefer an exact path; only fall back
// to a unique ASCII case match when a component is missing.
inline std::expected<std::filesystem::path, std::string> resolve_disc_track(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto error = [&] { return std::unexpected("cannot open " + utf8_path(path) + ": " + ec.message()); };
    auto resolved = fs::canonical(path, ec);
    if (!ec) return resolved;
    if (ec != std::errc::no_such_file_or_directory) {
        // Some volumes (RAM disks, network and user-space mounts) can't give a file's final
        // path on Windows ("Incorrect function"): a file that is there is opened as named.
        std::error_code there;
        if (fs::is_regular_file(path, there)) {
            auto named = fs::absolute(path, there);
            if (!there) return named;
        }
        return error();
    }

    const auto fold = [](std::string name) {
        for (char& c : name)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return name;
    };
    const auto absolute = fs::absolute(path, ec);
    if (ec) return error();
    resolved = absolute.root_path();
    for (const auto& component : absolute.relative_path()) {
        const auto exact = resolved / component;
        if (fs::exists(exact, ec)) {
            resolved = exact;
            continue;
        }
        if (ec) return error();
        const auto wanted = fold(utf8_path(component));
        fs::path match;
        for (fs::directory_iterator it(resolved, ec), end; !ec && it != end; it.increment(ec)) {
            if (fold(utf8_path(it->path().filename())) != wanted) continue;
            if (!match.empty()) return std::unexpected("ambiguous track path " + utf8_path(path) + " in " + utf8_path(resolved));
            match = it->path();
        }
        if (ec) return error();
        if (match.empty()) return std::unexpected("cannot open " + utf8_path(path) + ": missing " + utf8_path(component));
        resolved = std::move(match);
    }
    auto canonical = fs::canonical(resolved, ec);
    if (ec) return fs::is_regular_file(resolved, ec) ? std::expected<fs::path, std::string>(resolved) : error();
    return canonical;
}


struct CueFileFields {
    std::string_view name, type;
};

inline std::expected<CueFileFields, std::string> parse_cue_file(std::string_view fields) {
    const auto trim = [](std::string_view text) {
        const auto first = text.find_first_not_of(" \t");
        if (first == std::string_view::npos) return std::string_view{};
        return text.substr(first, text.find_last_not_of(" \t") - first + 1);
    };
    fields = trim(fields);
    if (fields.empty()) return std::unexpected("a FILE line needs a track name and type");
    CueFileFields out;
    if (fields.front() == '"') {
        const auto close = fields.find('"', 1);
        if (close == std::string_view::npos) return std::unexpected("a FILE track name has no closing quote");
        if (close + 1 == fields.size() || (fields[close + 1] != ' ' && fields[close + 1] != '\t'))
            return std::unexpected("separate the quoted FILE track name and type with whitespace");
        out.name = fields.substr(1, close - 1);
        out.type = trim(fields.substr(close + 1));
    } else {
        const auto separator = fields.find_last_of(" \t");
        if (separator == std::string_view::npos) return std::unexpected("a FILE line needs a track name and type");
        out.name = trim(fields.substr(0, separator));
        out.type = fields.substr(separator + 1);
    }
    if (out.type.size() >= 2 && out.type.front() == '"' && out.type.back() == '"')
        out.type = out.type.substr(1, out.type.size() - 2);
    if (out.name.empty() || out.name.find('"') != std::string_view::npos ||
        out.type.empty() || out.type.find_first_of(" \t\"") != std::string_view::npos)
        return std::unexpected("a FILE line needs a track name and type");
    return out;
}

inline std::string portable_disc_track_name(std::string_view name) {
    std::string portable(name);
    std::replace(portable.begin(), portable.end(), '\\', '/');
    return portable;
}

inline std::expected<std::filesystem::path, std::string> resolve_disc_track_reference(
    const std::filesystem::path& folder, std::string_view name) {
    // A name that isn't UTF-8 (a sheet saved by an older tool in the system's code page) can't
    // become a Windows path: the conversion throws, which the recompiler reported as its own
    // failure, in the system's words.
    try {
        auto original = resolve_disc_track(folder / native_path(name));
        if (original || name.find('\\') == std::string_view::npos) return original;
        // On a filesystem where backslashes are literal, try the path spelling
        // used by disc sheets created on Windows after checking the original.
        return resolve_disc_track(folder / native_path(portable_disc_track_name(name)));
    } catch (const std::exception&) {
        return std::unexpected("the disc's sheet names a track file in a text that isn't UTF-8: open the .cue or .gdi in a "
                               "text editor and save it as UTF-8 (or rename the track files and the names in it to plain letters)");
    }
}


struct GdiTrackFields {
    std::string_view number, start, type, sector_size, name, offset;
};

inline std::expected<GdiTrackFields, std::string> parse_gdi_track(std::string_view line) {
    constexpr std::string_view whitespace = " \t\r\n\f\v";
    GdiTrackFields fields;
    for (auto* field : {&fields.number, &fields.start, &fields.type, &fields.sector_size}) {
        line.remove_prefix(std::min(line.find_first_not_of(whitespace), line.size()));
        const auto end = line.find_first_of(whitespace);
        if (line.empty() || end == std::string_view::npos)
            return std::unexpected("a track line needs a number, sector, type, sector size, file and offset");
        *field = line.substr(0, end);
        line.remove_prefix(end);
    }
    line.remove_prefix(std::min(line.find_first_not_of(whitespace), line.size()));
    if (line.empty()) return std::unexpected("a track line needs a file name and offset");
    line = line.substr(0, line.find_last_not_of(whitespace) + 1);
    const auto separator = line.find_last_of(" \t");
    if (separator == std::string_view::npos) return std::unexpected("a track line needs a file name and offset");
    fields.offset = line.substr(separator + 1);
    fields.name = line.substr(0, separator);
    const auto first = fields.name.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return std::unexpected("malformed track file name");
    fields.name = fields.name.substr(first, fields.name.find_last_not_of(whitespace) - first + 1);
    if (fields.name.size() >= 2 && fields.name.front() == '"' && fields.name.back() == '"') {
        fields.name.remove_prefix(1);
        fields.name.remove_suffix(1);
    }
    if (fields.name.empty() || fields.name.find('"') != std::string_view::npos ||
        fields.name.find('\0') != std::string_view::npos)
        return std::unexpected("malformed track file name");
    return fields;
}

struct CueIndex {
    uint32_t number, sector;
};

inline bool parse_disc_number(std::string_view field, uint32_t& out) {
    if (field.empty()) return false;
    const auto [end, ec] = std::from_chars(field.data(), field.data() + field.size(), out);
    return ec == std::errc{} && end == field.data() + field.size();
}

struct ChdGdTrackFields {
    uint32_t number = 0, frames = 0, pad = 0, pregap = 0, postgap = 0;
    std::string_view type, pregap_type;
};

inline std::optional<ChdGdTrackFields> parse_chd_gd_track(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n\f\v";
    // The metadata length may include the string terminator.
    if (text.ends_with('\0')) text.remove_suffix(1);
    if (text.find('\0') != std::string_view::npos) return std::nullopt;

    const auto field = [&](std::string_view key) -> std::string_view {
        if (!text.starts_with(key)) return {};
        text.remove_prefix(key.size());
        const auto value = text.substr(0, text.find_first_of(whitespace));
        text.remove_prefix(value.size());
        text.remove_prefix(std::min(text.find_first_not_of(whitespace), text.size()));
        return value;
    };
    const auto type_field = [&](std::string_view key, std::string_view& value) {
        value = field(key);
        return !value.empty() && value.size() <= 31;
    };
    ChdGdTrackFields fields;
    std::string_view subtype;
    if (!parse_disc_number(field("TRACK:"), fields.number) ||
        !type_field("TYPE:", fields.type) ||
        !type_field("SUBTYPE:", subtype) ||
        !parse_disc_number(field("FRAMES:"), fields.frames) ||
        !parse_disc_number(field("PAD:"), fields.pad) ||
        !parse_disc_number(field("PREGAP:"), fields.pregap) ||
        !type_field("PGTYPE:", fields.pregap_type) ||
        !type_field("PGSUB:", subtype) ||
        !parse_disc_number(field("POSTGAP:"), fields.postgap) || !text.empty())
        return std::nullopt;
    return fields;
}

inline std::optional<uint32_t> parse_cue_time(std::string_view fields) {
    fields.remove_prefix(std::min(fields.find_first_not_of(" \t"), fields.size()));
    const auto end_time = fields.find_first_of(" \t");
    if (end_time != std::string_view::npos && fields.find_first_not_of(" \t", end_time) != std::string_view::npos)
        return std::nullopt;
    fields = fields.substr(0, end_time);
    uint32_t parts[3]{};
    for (size_t i = 0; i < 3; ++i) {
        const size_t separator = i == 2 ? fields.size() : fields.find(':');
        if (separator == std::string_view::npos || !parse_disc_number(fields.substr(0, separator), parts[i]))
            return std::nullopt;
        fields.remove_prefix(std::min(separator + 1, fields.size()));
    }
    const uint64_t sector = (uint64_t{parts[0]} * 60 + parts[1]) * 75 + parts[2];
    if (parts[1] >= 60 || parts[2] >= 75 || sector > std::numeric_limits<uint32_t>::max()) return std::nullopt;
    return static_cast<uint32_t>(sector);
}

inline std::expected<CueIndex, std::string> parse_cue_index(std::string_view fields) {
    fields.remove_prefix(std::min(fields.find_first_not_of(" \t"), fields.size()));
    const auto split = fields.find_first_of(" \t");
    uint32_t number = 0;
    if (split == std::string_view::npos || !parse_disc_number(fields.substr(0, split), number) || number > 99)
        return std::unexpected("invalid CUE INDEX number");
    const auto sector = parse_cue_time(fields.substr(split));
    if (!sector) return std::unexpected("invalid CUE INDEX time (expected MM:SS:FF)");
    return CueIndex{number, *sector};
}

} // namespace qilin
