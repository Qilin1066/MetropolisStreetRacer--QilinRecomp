// Numeric options for the Dreamcast video diagnostics.
#pragma once

#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace dreamcast::video {

template <typename UInt>
bool read_decimal(std::string_view text, UInt& value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto [after, error] = std::from_chars(text.data(), end, value);
    return error == std::errc{} && after == end;
}

inline std::optional<unsigned> render_scale(std::string_view text) {
    unsigned scale = 0;
    if (!read_decimal(text, scale) || scale < 1 || scale > 8) return std::nullopt;
    return scale;
}

struct ScreenSize {
    unsigned width = 0;
    unsigned height = 0;
};

inline std::optional<ScreenSize> screen_size(std::string_view text) {
    const auto split = text.find('x');
    ScreenSize size;
    if (split == std::string_view::npos || !read_decimal(text.substr(0, split), size.width) ||
        !read_decimal(text.substr(split + 1), size.height) ||
        size.width < 64 || size.width > 8192 || size.height < 64 || size.height > 8192) return std::nullopt;
    return size;
}

struct PressTiming {
    uint64_t first = 0;
    uint64_t last = 0;
    uint64_t every = 1;
    uint64_t length = 10;

    bool active(uint64_t picture) const {
        if (picture < first) return false;
        const uint64_t since_first = picture - first;
        const uint64_t phase = since_first % every;
        return since_first - phase <= last - first && phase < length;
    }
};

inline std::optional<PressTiming> press_timing(std::string_view text) {
    PressTiming timing;
    const auto split = text.find_first_of("+-");
    if (!read_decimal(text.substr(0, split), timing.first)) return std::nullopt;
    timing.last = timing.first;
    if (split == std::string_view::npos) {
        timing.every = timing.length;
    } else if (text[split] == '+') {
        if (!read_decimal(text.substr(split + 1), timing.length) || timing.length == 0) return std::nullopt;
        timing.every = timing.length;
    } else {
        text.remove_prefix(split + 1);
        const auto slash = text.find('/');
        if (slash == std::string_view::npos || !read_decimal(text.substr(0, slash), timing.last) ||
            !read_decimal(text.substr(slash + 1), timing.every) || timing.every < 20 || timing.last < timing.first)
            return std::nullopt;
    }
    return timing;
}

struct CaptureOptions {
    std::string_view folder;
    uint64_t every = 60;
    uint64_t first = 0;
    uint64_t last = std::numeric_limits<uint64_t>::max();
};

inline std::optional<CaptureOptions> capture_options(std::string_view text, bool allow_range) {
    const auto comma = text.find(',');
    CaptureOptions options{text.substr(0, comma)};
    if (options.folder.empty()) return std::nullopt;
    if (comma == std::string_view::npos) return options;
    text.remove_prefix(comma + 1);
    const auto range = text.find(',');
    if (!read_decimal(text.substr(0, range), options.every) || options.every == 0) return std::nullopt;
    if (range == std::string_view::npos) return options;
    if (!allow_range) return std::nullopt;
    text.remove_prefix(range + 1);
    const auto dash = text.find('-');
    if (dash == std::string_view::npos || !read_decimal(text.substr(0, dash), options.first) ||
        !read_decimal(text.substr(dash + 1), options.last) || options.first > options.last) return std::nullopt;
    return options;
}

}  // namespace dreamcast::video
