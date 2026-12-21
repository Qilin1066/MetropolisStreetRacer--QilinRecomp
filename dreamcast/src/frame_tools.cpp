// The run's scripting and capture switches (frame_tools.hpp).
#include "frame_tools.hpp"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <utility>

namespace dreamcast::frame_tools {
namespace {

std::string_view split(std::string_view& text, char separator) {
    const size_t at = text.find(separator);
    const auto value = text.substr(0, at);
    text = at == text.npos ? std::string_view{} : text.substr(at + 1);
    return value;
}

bool range(std::string_view text, uint64_t& first, uint64_t& last) {
    if (text.find('-') == text.npos) return false;
    const auto begin = split(text, '-');
    return number(begin, first) && number(text, last) && first <= last;
}

bool picture_list(std::string_view text, std::vector<uint64_t>& out) {
    for (;;) {
        const bool more = text.find(',') != text.npos;
        uint64_t picture = 0;
        if (!number(split(text, ','), picture) || picture == 0) return false;
        out.push_back(picture);
        if (!more) break;
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return true;
}

}  // namespace

bool number(std::string_view text, uint64_t& value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    uint64_t parsed = 0;
    const auto result = std::from_chars(text.data(), end, parsed);
    if (result.ec != std::errc{} || result.ptr != end) return false;
    value = parsed;
    return true;
}

std::optional<unsigned> render_scale(std::string_view text) {
    uint64_t scale = 0;
    if (!number(text, scale) || scale < 1 || scale > 8) return std::nullopt;
    return static_cast<unsigned>(scale);
}

std::optional<ScreenSize> screen_size(std::string_view text) {
    const size_t at = text.find('x');
    uint64_t width = 0, height = 0;
    if (at == text.npos || !number(text.substr(0, at), width) || !number(text.substr(at + 1), height) ||
        width < 64 || width > 8192 || height < 64 || height > 8192)
        return std::nullopt;
    return ScreenSize{static_cast<unsigned>(width), static_cast<unsigned>(height)};
}

std::string InputScript::load_ports(const std::array<std::string_view, 4>& texts) {
    using namespace maple;
    static constexpr struct {
        std::string_view name;
        uint16_t button;
    } buttons[] = {{"a", kA}, {"b", kB}, {"x", kX}, {"y", kY}, {"start", kStart},
                   {"up", kUp}, {"down", kDown}, {"left", kLeft}, {"right", kRight}};
    decltype(ports_) parsed;
    for (size_t text_port = 0; text_port < texts.size(); ++text_port) {
        std::string_view text = texts[text_port];
        if (text.empty()) continue;
        for (;;) {
            const bool more = text.find(',') != text.npos;
            auto item = split(text, ',');
            const auto invalid = [item] { return "invalid input event \"" + std::string(item) + "\""; };
            uint64_t port = text_port + 1;
            if (item.find(':') != item.npos) {
                const auto prefix = split(item, ':');
                if (!number(prefix, port) || port == 0 || port > parsed.size()) return invalid();
            }
            auto name = split(item, '@');
            const bool explicit_value = name.find('=') != name.npos;
            const auto control = split(name, '=');
            uint64_t value = 255;
            if (explicit_value && (!number(name, value) || value > 255)) return invalid();
            Press press{0, 0, 0, 10, 0, Analog::none, static_cast<uint8_t>(value)};
            const auto* button = std::find_if(std::begin(buttons), std::end(buttons),
                                              [control](const auto& entry) { return entry.name == control; });
            if (button != std::end(buttons) && !explicit_value) press.button = button->button;
            else if (control == "lt") press.analog = Analog::lt;
            else if (control == "rt") press.analog = Analog::rt;
            else if (control == "stick-x" && explicit_value) press.analog = Analog::x;
            else if (control == "stick-y" && explicit_value) press.analog = Analog::y;
            else return invalid();

            if (item.find('/') != item.npos) {
                const auto limits = split(item, '/');
                const bool held = item.find('+') != item.npos;
                const auto every = split(item, '+');
                if (!range(limits, press.first, press.last) || !number(every, press.interval) || press.interval < 20 ||
                    (held && (!number(item, press.length) || press.length == 0)))
                    return invalid();
            } else if (item.find('+') != item.npos) {
                const auto start = split(item, '+');
                if (!number(start, press.first) || !number(item, press.length) || press.length == 0) return invalid();
                press.last = press.first;
            } else {
                if (!number(item, press.first)) return invalid();
                press.last = press.first;
            }

            parsed[port - 1].push_back(press);
            if (!more) break;
        }
    }
    ports_ = std::move(parsed);
    return {};
}

void InputScript::apply(unsigned port, uint64_t picture, maple::Controls& controls, bool accepts_input) const {
    if (port >= ports_.size() || ports_[port].empty()) return;
    controls.connected = true;
    if (!accepts_input) return;
    for (const Press& press : ports_[port]) {
        if (picture < press.first) continue;
        const uint64_t elapsed = picture - press.first;
        const uint64_t interval = press.interval;
        const uint64_t start = interval ? std::min(elapsed / interval, (press.last - press.first) / interval) * interval : 0;
        if (elapsed - start >= press.length) continue;
        controls.buttons |= press.button;
        switch (press.analog) {
        case Analog::none: break;
        case Analog::lt: controls.lt = press.value; break;
        case Analog::rt: controls.rt = press.value; break;
        case Analog::x: controls.x = press.value; break;
        case Analog::y: controls.y = press.value; break;
        }
    }
}

bool Captures::includes(uint64_t picture) const {
    if (folder.empty()) return false;
    if (!exact.empty()) return std::binary_search(exact.begin(), exact.end(), picture);
    return every != 0 && picture >= first && picture <= last && picture % every == 0;
}

bool parse_captures(std::string_view text, Captures& out) {
    Captures parsed;
    const bool has_options = text.find(',') != text.npos;
    parsed.folder = split(text, ',');
    if (parsed.folder.empty()) return false;
    if (has_options) {
        if (text.starts_with('@')) {
            if (!picture_list(text.substr(1), parsed.exact)) return false;
        } else {
            const bool has_range = text.find(',') != text.npos;
            if (!number(split(text, ','), parsed.every) || parsed.every == 0) return false;
            if (has_range && !range(text, parsed.first, parsed.last)) return false;
        }
    }
    out = std::move(parsed);
    return true;
}

bool parse_dumps(std::string_view text, Captures& out) {
    if (text.find(',') == text.npos) return false;
    Captures parsed;
    parsed.folder = split(text, ',');
    if (parsed.folder.empty() || !picture_list(text, parsed.exact)) return false;
    out = std::move(parsed);
    return true;
}

bool ppm_pixels(std::span<const uint8_t> rgba, uint32_t width, uint32_t height, std::vector<uint8_t>& rgb) {
    const uint64_t pixels = uint64_t{width} * height;
    if (pixels == 0 || rgba.size() % 4 != 0 || rgba.size() / 4 != pixels) return false;
    const size_t rgb_size = rgba.size() / 4 * 3;
    if (rgb_size > rgb.size()) rgb.resize(rgb_size);
    for (size_t i = 0, o = 0; i < rgba.size(); i += 4, o += 3) {
        rgb[o] = rgba[i];
        rgb[o + 1] = rgba[i + 1];
        rgb[o + 2] = rgba[i + 2];
    }
    // Keep aliased source pixels alive until the forward compaction is done.
    rgb.resize(rgb_size);
    return true;
}

}  // namespace dreamcast::frame_tools
