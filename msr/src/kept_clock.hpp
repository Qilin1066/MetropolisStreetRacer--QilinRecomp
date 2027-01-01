// The clock the player set in the game, kept from one start to the next, as the console's battery keeps it: the races'
// time of day follows it. In clock.txt in the data folder, the seconds the game's clock is ahead of the computer's.
//
// Runtime code: no std::format.
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace msr {

// Less than two minutes either way is the computer's own time: confirming the clock as it stands takes its seconds away,
// and start after start that would add up.
constexpr int64_t kept_offset(int64_t offset) { return offset > -120 && offset < 120 ? 0 : offset; }

inline std::string clock_text(int64_t offset) {
    return "# The game's clock, in seconds ahead of the computer's (set in the game's Clock Settings). Delete this file for the computer's time.\n"
           "offset = " + std::to_string(kept_offset(offset)) + "\n";
}

// What clock_text wrote; 0, the computer's time, for anything else. (The game's clock counts seconds in 32 bits.)
inline int64_t clock_offset(std::string_view text) {
    constexpr std::string_view kName = "offset = ";
    const size_t at = text.starts_with(kName) ? 0 : text.find("\noffset = ");
    if (at == std::string_view::npos) return 0;
    text.remove_prefix(text.find(kName, at) + kName.size());
    int64_t offset = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), offset);
    const bool whole = end == text.data() + text.size() || *end == '\n' || *end == '\r';
    if (error != std::errc{} || !whole || offset <= -(int64_t{1} << 32) || offset >= (int64_t{1} << 32)) return 0;
    return kept_offset(offset);
}

// The time zone kept beside it (time_zone.txt: hours from GMT, a line of its own); nothing for anything else.
inline std::optional<int> kept_zone(std::string_view text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
    int hours = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), hours);
    if (error != std::errc{} || end != text.data() + text.size() || hours < -11 || hours > 12) return std::nullopt;
    return hours;
}

}  // namespace msr
