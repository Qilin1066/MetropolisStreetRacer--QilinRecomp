#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "path.hpp"

// The sheet's reading and the track files' finding are the launcher's (tools/player-kit/launcher/
// disc_sheet.hpp): one copy, so the launcher, the recompiler and the game read a sheet alike.
#include "../../tools/player-kit/launcher/disc_sheet.hpp"

namespace qilin {

using disc_sheet::CueFileFields;
using disc_sheet::CueIndex;
using disc_sheet::GdiTrackFields;
using disc_sheet::keep_long_form;
using disc_sheet::parse_cue_file;
using disc_sheet::parse_cue_index;
using disc_sheet::parse_cue_time;
using disc_sheet::parse_disc_number;
using disc_sheet::parse_gdi_track;
using disc_sheet::portable_disc_track_name;
using disc_sheet::resolve_disc_track_reference;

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

} // namespace qilin
