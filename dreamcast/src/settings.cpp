// The settings file (settings.hpp), from Punch-Out's, kept in step.
#include "settings.hpp"
#include "qilin/host/settings_storage.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <system_error>

#include "qilin/host/pad.hpp"
#include "system.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/file_writer.hpp"
#include "path.hpp"

namespace dreamcast {
namespace host = qilin::host;

namespace {

constexpr const char* kControlNames[kControlCount] = {"a", "b", "x", "y", "start", "up", "down", "left", "right",
                                                      "stick_up", "stick_down", "stick_left", "stick_right", "l", "r", "mute", "screenshot", "hold_r"};
constexpr const char* kControlLabels[kControlCount] = {
    "A", "B", "X", "Y", "Start", "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    "Stick up", "Stick down", "Stick left", "Stick right", "L trigger", "R trigger", "Mute the sound", "Take a screenshot", "Keep R held"};
struct PadName {
    const char* name;   // in the file
    const char* label;  // in the menu
    uint32_t bit;
};
constexpr PadName kPadNames[] = {
    {"Up", "Pad Up", host::kPadUp},       {"Down", "Pad Down", host::kPadDown},  {"Left", "Pad Left", host::kPadLeft},
    {"Right", "Pad Right", host::kPadRight}, {"A", "Pad A", host::kPadA},           {"B", "Pad B", host::kPadB},
    {"X", "Pad X", host::kPadX},          {"Y", "Pad Y", host::kPadY},           {"Start", "Pad Start", host::kPadStart},
    {"Back", "Pad Back", host::kPadBack}, {"Guide", "Pad Guide", host::kPadGuide},
    {"LB", "Pad LB", host::kPadLB},       {"RB", "Pad RB", host::kPadRB},        {"LT", "Pad LT", host::kPadLT},
    {"RT", "Pad RT", host::kPadRT},       {"L3", "Pad L3", host::kPadL3},        {"R3", "Pad R3", host::kPadR3},
    {"Misc", "Pad Share", host::kPadMisc}, {"P1", "Pad paddle P1", host::kPadP1}, {"P2", "Pad paddle P2", host::kPadP2},
    {"P3", "Pad paddle P3", host::kPadP3}, {"P4", "Pad paddle P4", host::kPadP4}, {"Touchpad", "Pad touchpad", host::kPadTouchpad},
    {"RStickUp", "Right stick up", host::kPadRStickUp}, {"RStickDown", "Right stick down", host::kPadRStickDown},
    {"RStickLeft", "Right stick left", host::kPadRStickLeft}, {"RStickRight", "Right stick right", host::kPadRStickRight},
};

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
std::string lower(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
// The first `c` outside double quotes (in a value, "" is a quote inside one).
size_t find_unquoted(const std::string& s, char c, size_t from = 0) {
    bool quoted = false;
    for (size_t i = from; i < s.size(); ++i) {
        if (s[i] == '"') quoted = !quoted;
        else if (s[i] == c && !quoted) return i;
    }
    return std::string::npos;
}
// A key's name as written: SDL's names include ",", "#", "Keypad ," and
// "Keypad #", which the file's comments and lists would cut, so such a name
// goes in double quotes (a quote inside doubled).
std::string quoted_if_needed(const std::string& name) {
    if (name.find_first_of(",#\"") == std::string::npos && name == trim(name)) return name;
    std::string q = "\"";
    for (char ch : name) q += ch == '"' ? std::string("\"\"") : std::string(1, ch);
    return q + '"';
}
// The reverse: a name in double quotes loses them; false for an unclosed one.
bool unquote(std::string& name) {
    if (name.empty() || name.front() != '"') return true;
    std::string out;
    for (size_t at = 1; at < name.size(); ++at) {
        if (name[at] != '"') out += name[at];
        else if (at + 1 < name.size() && name[at + 1] == '"') out += '"', ++at;
        else if (at + 1 == name.size()) {
            name = out;
            return true;
        } else return false;
    }
    return false;
}

bool parse_binding(const std::string& text, Binding& b, std::string& why) {
    const std::string t = trim(text);
    const std::string l = lower(t);
    if (l == "mouse") {
        b = {Binding::kMouse, 0, {}};
        return true;
    }
    const size_t colon = t.find(':');
    if (colon == std::string::npos) {
        why = "'" + t + "' isn't an input: write pad:<button>, key:<key> or mouse";
        return false;
    }
    const std::string kind = lower(trim(t.substr(0, colon)));
    std::string name = trim(t.substr(colon + 1));
    if (!unquote(name)) {
        why = "'" + t + "': a name that opens with a quote needs its closing quote";
        return false;
    }
    if (kind == "pad") {
        for (const PadName& p : kPadNames)
            if (lower(name) == lower(p.name)) {
                b = {Binding::kPad, p.bit, {}};
                return true;
            }
        why = "'" + name + "' isn't a pad button (Up Down Left Right A B X Y Start Back Guide LB RB LT RT L3 R3 Misc P1 P2 P3 P4 Touchpad RStickUp RStickDown RStickLeft RStickRight)";
        return false;
    }
    if (kind == "key") {
        if (name.empty()) {
            why = "key: needs a key's name";
            return false;
        }
        if (key_reserved(name)) {
            why = "key:" + name + " is kept for the program (Escape and F1 open the settings menu, F3 the frame times, F9 a capture for a report, F11 is full screen)";
            return false;
        }
        b = {Binding::kKey, 0, name};
        return true;
    }
    why = "'" + kind + "' isn't a kind of input (pad, key, mouse)";
    return false;
}

Binding pad(uint32_t bit) { return {Binding::kPad, bit, {}}; }
Binding key(const char* name) { return {Binding::kKey, 0, name}; }

constexpr const char* kColourAids[] = {"off", "red", "green", "blue"};  // (ColourAid's order: protan, deutan, tritan)

const char* scaling_name(host::Scaling s) {
    switch (s) {
        case host::Scaling::integer: return "integer";
        case host::Scaling::stretch: return "stretch";
        case host::Scaling::fit: break;
    }
    return "fit";
}

}  // namespace

const char* control_name(Control c) { return kControlNames[c]; }
const char* control_label(Control c) { return kControlLabels[c]; }

const char* pad_button_name(uint32_t bit) {
    for (const PadName& p : kPadNames)
        if (p.bit == bit) return p.name;
    return nullptr;
}

bool key_reserved(const std::string& name) {
    const std::string l = lower(trim(name));
    return l == "escape" || l == "f1" || l == "f3" || l == "f9" || l == "f11";
}

std::string binding_text(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return "mouse";
        case Binding::kKey: return "key:" + quoted_if_needed(b.key);
        case Binding::kPad:
            if (const char* n = pad_button_name(b.pad)) return std::string("pad:") + n;
    }
    return "?";
}

std::string binding_label(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return "Mouse";
        case Binding::kKey: return b.key;
        case Binding::kPad:
            for (const PadName& p : kPadNames)
                if (p.bit == b.pad) return p.label;
    }
    return "?";
}

void apply_stick_deadzone(float& x, float& y, unsigned percent) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        x = y = 0.0f;
        return;
    }
    if (percent == 0) return;
    const float zone = float(std::min(percent, 50u)) / 100.0f;
    const float length = std::sqrt(x * x + y * y);
    if (length <= zone) {
        x = y = 0.0f;
        return;
    }
    const float scale = std::min(1.0f, (length - zone) / (1.0f - zone)) / length;
    x *= scale, y *= scale;
}

Settings default_settings() {
    Settings s;
    s.controls[kCtlA] = {pad(host::kPadA), key("Z")};
    s.controls[kCtlB] = {pad(host::kPadB), key("X")};
    s.controls[kCtlX] = {pad(host::kPadX), key("A")};
    s.controls[kCtlY] = {pad(host::kPadY), key("S")};
    s.controls[kCtlStart] = {pad(host::kPadStart), key("Return")};
    s.controls[kCtlUp] = {pad(host::kPadUp), key("I")};
    s.controls[kCtlDown] = {pad(host::kPadDown), key("K")};
    s.controls[kCtlLeft] = {pad(host::kPadLeft), key("J")};
    s.controls[kCtlRight] = {pad(host::kPadRight), key("L")};
    s.controls[kCtlStickUp] = {key("Up")};
    s.controls[kCtlStickDown] = {key("Down")};
    s.controls[kCtlStickLeft] = {key("Left")};
    s.controls[kCtlStickRight] = {key("Right")};
    s.controls[kCtlL] = {pad(host::kPadLB), key("Q")};
    s.controls[kCtlR] = {pad(host::kPadRB), key("W")};
    return s;
}

std::string frame_rate_text(unsigned frame_rate) {
    switch (frame_rate) {
    case kFrameRateOriginal: return "original";
    case kFrameRateDisplay: return "display";
    case kFrameRateUnlimited: return "unlimited";
    default: return std::to_string(frame_rate);
    }
}

void default_picture(Settings& s) {
    const Settings d = default_settings();
    s.aspect_w = d.aspect_w, s.aspect_h = d.aspect_h;
    s.scaling = d.scaling;
    s.smooth = d.smooth;
    s.look = d.look;
    s.scanlines = d.scanlines;
    s.mask = d.mask;
    s.scale = d.scale;
    s.draw_distance = d.draw_distance;
    s.anisotropy = d.anisotropy;
    s.msaa = d.msaa;
    s.texture_packs = d.texture_packs;
    s.dump_textures = d.dump_textures;
    s.smaa = d.smaa;
    s.fsr = d.fsr;
    s.sharpness = d.sharpness;
    s.vsync = d.vsync;
    s.low_latency = d.low_latency;
    s.frame_rate = d.frame_rate;
    s.match_refresh = d.match_refresh;
    s.variable_refresh = d.variable_refresh;
    s.brightness = d.brightness, s.contrast = d.contrast, s.gamma = d.gamma, s.saturation = d.saturation;
    s.colour_aid = d.colour_aid, s.colour_aid_strength = d.colour_aid_strength;
    s.ease_off = d.ease_off;
}

void set_picture_preset(Settings& s, PicturePreset preset) {
    const bool light = preset == PicturePreset::light, best = preset == PicturePreset::best;
    s.scale = light ? 1 : best ? 0 : 2;
    s.anisotropy = light ? 1 : best ? 16 : 4;
    s.msaa = light ? 1 : best ? 4 : 2;
    s.smaa = best;
    s.fsr = !best;  // (best is drawn at the screen's own height: nothing to scale up)
    s.frame_rate = light ? kFrameRateOriginal : kFrameRateDisplay;
}

void least_delay(Settings& s) {
    s.vsync = false;
    s.low_latency = true;  // (for when vsync is put back)
}

Settings eased(const Settings& s) {
    Settings e = s;
    e.msaa = 1;
    e.smaa = e.fsr = false;
    // (A game that draws more pictures than the console's: those first, before the system slows the game itself.)
    e.frame_rate = kFrameRateOriginal;
    return e;
}

std::string touch_places_text(const TouchPlaces& places) {
    std::string out;
    for (size_t i = 0; i < places.size(); ++i)
        if (places[i] != TouchOffset{})
            out += (out.empty() ? "" : ", ") + std::string(kTouchPartNames[i]) + " " + std::to_string(places[i].in) + " " + std::to_string(places[i].up);
    return out.empty() ? "default" : out;
}

bool parse_touch_places(const std::string& text, TouchPlaces& places) {
    TouchPlaces read{};
    if (const std::string v = lower(trim(text)); !v.empty() && v != "default") {
        std::istringstream items(v);
        for (std::string item; std::getline(items, item, ',');) {
            std::istringstream words(item);
            std::string name, more;
            TouchOffset at;
            if (!(words >> name >> at.in >> at.up) || (words >> more) || std::abs(at.in) > 1000 || std::abs(at.up) > 1000) return false;
            size_t i = 0;
            while (i < read.size() && name != kTouchPartNames[i]) ++i;
            if (i == read.size()) return false;
            read[i] = at;
        }
    }
    places = read;
    return true;
}

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        s.anisotropy = 1;
        s.smaa = false;
        s.fsr = false;
        s.smooth = false;
        s.look = qilin::host::Look::plain;
        s.scale = 1;
        s.draw_distance = 1;  // the game's own camera clipping, as on the console
        s.msaa = 1;
        s.frame_rate = kFrameRateOriginal;
        s.texture_packs = false;
        s.brightness = s.contrast = s.gamma = s.saturation = 100;  // (the aid for colour blindness stays: it is for the eye, not the picture)
        if (s.scaling == host::Scaling::stretch) s.scaling = host::Scaling::fit;
        s.aspect_w = 4;
        s.aspect_h = 3;
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.anisotropy = enhanced->anisotropy;
    s.smaa = enhanced->smaa;
    s.fsr = enhanced->fsr;
    s.smooth = enhanced->smooth;
    s.look = enhanced->look;
    s.scale = enhanced->scale;
    s.draw_distance = enhanced->draw_distance;
    s.msaa = enhanced->msaa;
    s.frame_rate = enhanced->frame_rate;
    s.texture_packs = enhanced->texture_packs;
    s.brightness = enhanced->brightness, s.contrast = enhanced->contrast;
    s.gamma = enhanced->gamma, s.saturation = enhanced->saturation;
    s.scaling = enhanced->scaling;
    s.aspect_w = enhanced->aspect_w;
    s.aspect_h = enhanced->aspect_h;
}

// Expand preset keys from older settings files.
static bool read_legacy_preset(Settings& s, const std::string& name) {
    if (name == "original" || name == "low-end") {  // the console's picture: 1x, its filtering, its frame rate (a Pi 4 does exactly this)
        s.scale = 1, s.anisotropy = 1, s.msaa = 1, s.vsync = true, s.frame_rate = kFrameRateOriginal;
    } else if (name == "desktop") {  // a desktop GPU: the screen's height (auto), 16x anisotropic, 4x MSAA, the display's rate
        s.scale = 0, s.anisotropy = 16, s.msaa = 4, s.vsync = true, s.frame_rate = kFrameRateDisplay;
    } else {
        return false;
    }
    return true;
}

host::Picture picture_of(const Settings& s) {
    host::Picture p;
    p.scaling = s.scaling;
    p.smooth = s.smooth;
    p.look = s.look;
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.vsync = s.vsync;
    p.low_latency = s.low_latency;
    p.smaa = s.smaa;
    p.fsr = s.fsr;
    p.sharpness = float(s.sharpness) / 100.0f;
    p.match_refresh = s.match_refresh;
    p.variable_refresh = s.variable_refresh;
    p.brightness = uint8_t(s.brightness), p.contrast = uint8_t(s.contrast);
    p.gamma = uint8_t(s.gamma), p.saturation = uint8_t(s.saturation);
    p.colour_aid = s.colour_aid;
    p.colour_aid_strength = uint8_t(s.colour_aid_strength);
    return p;
}

float aspect_ratio(const Settings& s, float screen) {
    if (s.aspect_w == 0 || s.aspect_h == 0) return screen;
    return float(s.aspect_w) / float(s.aspect_h);
}

namespace {

// Every line; a bad one stops it, or with keep_going is said and skipped (the rest still read).
bool parse_lines(const std::string& text, Settings& out, std::vector<std::string>& errors, bool keep_going) {
    Settings s = default_settings();
    // (UTF-16 from Notepad's "Unicode", a BOM, \r\n or a lone \r: as UTF-8 lines.)
    std::istringstream in(qilin::settings_io::text_as_utf8(text));
    std::string line, section;
    bool seen[kControlCount] = {};
    const auto known_section = [](const std::string& name) { return name == "display" || name == "controls" || name == "console"; };
    for (int n = 1; std::getline(in, line); ++n) {
        const std::string raw = line;  // (as written: an unknown line is kept so)
        const auto fail = [&](const std::string& why) {
            errors.push_back("line " + std::to_string(n) + ": " + why);
            return false;
        };
      const auto one = [&]() -> bool {
        if (line.find('\0') != std::string::npos) return fail("a settings line contains a NUL byte");
        // A # starts a comment, except inside a value written in double quotes (a display, a sound
        // or a graphics device can be called "Speakers #2"); there, "" is a quote.
        std::string value;
        if (const size_t hash = line.find('#'), eq = line.find('='); eq != std::string::npos && (hash == std::string::npos || eq < hash)) {
            const std::string rest = trim(line.substr(eq + 1));
            if (!rest.empty() && rest.front() == '"') {
                size_t at = 1;
                for (;; ++at) {
                    if (at >= rest.size()) return fail("a value that opens with a quote needs its closing quote");
                    if (rest[at] != '"') value += rest[at];
                    else if (at + 1 < rest.size() && rest[at + 1] == '"') value += '"', ++at;
                    else break;
                }
                const std::string after = trim(rest.substr(at + 1));
                if (!after.empty() && after.front() != '#') return fail("unexpected text after the closing quote");
            } else {
                value = trim(rest.substr(0, find_unquoted(rest, '#')));  // (a list item may be quoted: key:"#")
            }
            line.erase(eq + 1);
        } else if (hash != std::string::npos) {
            line.erase(hash);
        }
        line = trim(line);
        if (line.empty()) return true;
        if (line.front() == '[') {
            if (line.back() != ']') return fail("a section is written [name]");
            section = lower(trim(line.substr(1, line.size() - 2)));
            if (section.empty() || section == "?") return fail("a section is written [name]");
            // A section this version doesn't know (a later one's): kept as written, with its lines.
            if (!known_section(section)) s.other_lines.emplace_back(section, trim(raw));
            return true;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return fail("expected name = value");
        const std::string name = lower(trim(line.substr(0, eq)));
        if (section == "?") return true;  // under a section that isn't one (said once, at its line)
        if (section.empty()) return fail("'" + name + "' comes before any [section]");
        if (!known_section(section)) {
            s.other_lines.emplace_back(section, raw);
            return true;
        }
        // A name the section doesn't know (a later version's setting): kept as written, said in the log.
        const auto keep_unknown = [&] {
            s.other_lines.emplace_back(section, raw);
            return true;
        };
        const std::string v = lower(value);
        bool ok = true;
        const auto boolean = [&](bool& to) {
            if (v == "true") to = true;
            else if (v == "false") to = false;
            else ok = false;
            return ok ? true : fail(name + " is true or false");
        };
        // A whole number in a range: stored only if it is one. (quiet: the caller says what's wrong.)
        const auto quiet_number = [&](unsigned& to, unsigned lo, unsigned hi) {
            unsigned x = 0;
            ok = !v.empty() && v.size() <= 4;
            for (char ch : v) ok = ok && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
            if (!ok || x < lo || x > hi) return false;
            to = x;
            return true;
        };
        const auto number = [&](unsigned& to, unsigned lo, unsigned hi) {
            return quiet_number(to, lo, hi) ? true : fail(name + " is a whole number from " + std::to_string(lo) + " to " + std::to_string(hi));
        };
        if (section == "display") {
            if (name == "preset") {
                if (!read_legacy_preset(s, v)) return fail("the presets are original, low-end and desktop");
            } else if (name == "fullscreen") {
                if (!boolean(s.fullscreen)) return false;
            } else if (name == "monitor") {
                s.monitor = value;
            } else if (name == "window_width" || name == "window_height") {
                unsigned& to = name == "window_width" ? s.window_width : s.window_height;
                unsigned x = 0;
                if (v != "0" && !number(x, 200, 9999)) return false;
                to = x;
            } else if (name == "window_x" || name == "window_y") {
                int& to = name == "window_x" ? s.window_x : s.window_y;
                if (v == "center") {
                    to = kWindowCentered;
                } else {
                    // A whole number, maybe negative (a display left of or above the main one).
                    const bool negative = !v.empty() && v.front() == '-';
                    const std::string digits = negative ? v.substr(1) : v;
                    bool good = !digits.empty() && digits.size() <= 5;
                    int x = 0;
                    for (char ch : digits) good = good && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + (ch - '0');
                    if (!good || x > 32767) return fail(name + " is center or a whole number from -32767 to 32767");
                    to = negative ? -x : x;
                }
            } else if (name == "window_maximized") {
                if (!boolean(s.window_maximized)) return false;
            } else if (name == "menu_language") {
                bool known = v == "system";
                if (known) s.menu_language = 0;
                for (unsigned i = 0; i < std::size(kMenuLanguages); ++i)
                    if (v == kMenuLanguages[i]) s.menu_language = i + 1, known = true;
                if (!known) return fail("menu_language is system, english, german, french, spanish or italian");
            } else if (name == "menu_size") {
                if (!number(s.menu_size, Settings::kMenuSizeLeast, Settings::kMenuSizeMost)) return false;
            } else if (name == "pause_unfocused") {
                if (!boolean(s.pause_unfocused)) return false;
            } else if (name == "pause_asleep") {
                if (!boolean(s.pause_asleep)) return false;
            } else if (name == "aspect") {
                if (v == "auto") {
                    s.aspect_w = s.aspect_h = 0;
                } else {
                    // W:H, whole numbers of up to four digits; from 4:3 (the game's own) to 4:1.
                    const size_t colon = v.find(':');
                    unsigned w = 0, h = 0;
                    bool good = colon != std::string::npos && colon >= 1 && colon <= 4 && v.size() >= colon + 2 && v.size() <= colon + 5;
                    for (size_t i = 0; good && i < v.size(); ++i) {
                        if (i == colon) continue;
                        good = std::isdigit(static_cast<unsigned char>(v[i])) != 0;
                        unsigned& part = i < colon ? w : h;
                        if (good) part = part * 10 + unsigned(v[i] - '0');
                    }
                    if (!good || w == 0 || h == 0 || w * 3 < h * 4 || w > h * 4)
                        return fail("aspect is auto or width:height, from 4:3 to 4:1 (16:10, 16:9, 21:9, 32:9)");
                    if (w == 64 && h == 27) w = 21, h = 9;  // (what the menu's 21:9 was before, in old files)
                    s.aspect_w = w, s.aspect_h = h;
                }
            } else if (name == "scaling") {
                if (v == "integer") s.scaling = host::Scaling::integer;
                else if (v == "fit") s.scaling = host::Scaling::fit;
                else if (v == "stretch") s.scaling = host::Scaling::stretch;
                else return fail("scaling is integer, fit or stretch");
            } else if (name == "smooth") {
                if (!boolean(s.smooth)) return false;
            } else if (name == "look") {
                if (v == "plain") s.look = host::Look::plain;
                else if (v == "crt") s.look = host::Look::crt;
                else return fail("look is plain or crt");
            } else if (name == "scanlines") {
                if (!number(s.scanlines, 0, 100)) return false;
            } else if (name == "mask") {
                if (!number(s.mask, 0, 100)) return false;
            } else if (name == "internal_scale") {
                if (v == "auto" || v == "0") s.scale = 0;  // auto
                else if (!number(s.scale, 1, 8)) return false;
            } else if (name == "draw_distance") {
                unsigned x = 0;
                if (!quiet_number(x, 1, 16) || (x & (x - 1))) return fail("draw_distance is 1, 2, 4, 8 or 16");
                s.draw_distance = x;
            } else if (name == "anisotropy") {
                unsigned x = 0;  // (stored only once it is a power of two; one message for every wrong value, as msaa's)
                if (!quiet_number(x, 1, 16) || (x & (x - 1))) return fail("anisotropy is 1, 2, 4, 8 or 16");
                s.anisotropy = x;
            } else if (name == "msaa") {
                unsigned x = 0;  // (as anisotropy)
                if (!quiet_number(x, 1, 8) || (x & (x - 1))) return fail("msaa is 1, 2, 4 or 8");
                s.msaa = x;
            } else if (name == "texture_packs") {
                if (!boolean(s.texture_packs)) return false;
            } else if (name == "dump_textures") {
                if (!boolean(s.dump_textures)) return false;
            } else if (name == "antialiasing") {
                if (v == "smaa") s.smaa = true;
                else if (v == "off") s.smaa = false;
                else return fail("antialiasing is off or smaa");
            } else if (name == "fsr") {
                if (!boolean(s.fsr)) return false;
            } else if (name == "sharpness") {
                if (!number(s.sharpness, 0, 100)) return false;
            } else if (name == "brightness" || name == "contrast") {
                if (!number(name == "contrast" ? s.contrast : s.brightness, 50, 150)) return false;
            } else if (name == "gamma") {
                if (!number(s.gamma, 50, 200)) return false;
            } else if (name == "saturation") {
                if (!number(s.saturation, 0, 200)) return false;
            } else if (name == "colour_aid") {
                size_t i = 0;
                while (i < std::size(kColourAids) && v != kColourAids[i]) ++i;
                if (i == std::size(kColourAids)) return fail("colour_aid is off, red, green or blue");
                s.colour_aid = host::ColourAid(i);
            } else if (name == "colour_aid_strength") {
                if (!number(s.colour_aid_strength, 0, 100)) return false;
            } else if (name == "ease_off") {
                if (!boolean(s.ease_off)) return false;
            } else if (name == "hud_placement" || name == "hud_inset_x" || name == "hud_inset_y") {
                // Toy Commander 0.18.0 to 0.18.2's F1 HUD insets, replaced by the game's own Screen
                // Borders (its issue #6): read without complaint, and not written again.
            } else if (name == "vsync") {
                if (!boolean(s.vsync)) return false;
            } else if (name == "low_latency") {
                if (!boolean(s.low_latency)) return false;
            } else if (name == "frame_rate") {
                unsigned hz = 0;
                bool digits = !v.empty() && v.size() <= 4;
                for (char ch : v) digits = digits && std::isdigit(static_cast<unsigned char>(ch)), hz = hz * 10 + unsigned(ch - '0');
                if (v == "original" || (digits && hz == 30)) s.frame_rate = kFrameRateOriginal;
                else if (v == "display") s.frame_rate = kFrameRateDisplay;
                else if (v == "unlimited") s.frame_rate = kFrameRateUnlimited;
                else if (digits && hz > 30 && hz <= kFrameRateMax) s.frame_rate = hz;
                else return fail("frame_rate is original, display, unlimited or a number of pictures a second from 30 to 1000");
            } else if (name == "gpu") {
                s.gpu = value;
            } else if (name == "performance_overlay") {
                if (!boolean(s.performance_overlay)) return false;
            } else if (name == "match_refresh") {
                if (!boolean(s.match_refresh)) return false;
            } else if (name == "variable_refresh") {
                if (!boolean(s.variable_refresh)) return false;
            } else {
                return keep_unknown();
            }
            return true;
        }
        if (section == "console") {
            if (name == "language") {
                if (!quiet_number(s.language, 1, 4)) return fail("language is 1 (English), 2 (German), 3 (French) or 4 (Spanish)");
            } else if (name == "sound") {
                if (v == "mono") s.stereo = false;
                else if (v == "stereo") s.stereo = true;
                else return fail("sound is mono or stereo");
            } else {
                return keep_unknown();
            }
            return true;
        }
        // [controls]
        if (name == "rumble") {
            if (!boolean(s.rumble)) return false;
            return true;
        }
        if (name == "rumble_strength") {
            if (!number(s.rumble_strength, 0, 100)) return false;
            return true;
        }
        if (name == "pause_on_disconnect") {
            if (!boolean(s.pause_on_disconnect)) return false;
            return true;
        }
        if (name == "stick_deadzone") {
            if (!number(s.stick_deadzone, 0, 50)) return false;
            return true;
        }
        if (name == "steering_reach") return number(s.steering_reach, 20, 100);
        if (name == "steering_gentle") return number(s.steering_gentle, 0, 100);
        if (name == "key_steering") return number(s.key_steering, 0, 1000);
        if (name == "tilt_full") return number(s.tilt_full, 10, 60);
        if (name == "music_volume") return number(s.music_volume, 0, 100);
        if (name == "effects_volume") return number(s.effects_volume, 0, 100);
        if (name == "trigger_deadzone") return number(s.trigger_deadzone, 0, 50);
        if (name == "keyboard_player") return number(s.keyboard_player, 1, 4);
        if (name == "tilt_steering") return boolean(s.tilt_steering);
        if (name == "vmu_screen") return boolean(s.vmu_screen);
        if (name == "touch_controls") {
            if (v == "auto") s.touch = TouchMode::automatic;
            else if (v == "always") s.touch = TouchMode::always;
            else if (v == "off") s.touch = TouchMode::off;
            else return fail("touch_controls is auto, always or off");
            return true;
        }
        if (name == "touch_size") {
            if (!number(s.touch_size, Settings::kTouchSizeLeast, Settings::kTouchSizeMost)) return false;
            return true;
        }
        if (name == "touch_opacity") {
            if (!number(s.touch_opacity, Settings::kTouchOpacityLeast, 100)) return false;
            return true;
        }
        if (name == "touch_left_handed") {
            if (!boolean(s.touch_left_handed)) return false;
            return true;
        }
        if (name == "touch_places") {
            if (!parse_touch_places(value, s.touch_places)) return fail("touch_places is default, or a control, how far in and how far up (r -20 35, pad 0 10)");
            return true;
        }
        if (name == "sound_balance") {
            const bool left = v.starts_with("-");
            unsigned x = 0;
            const std::string digits = left ? v.substr(1) : v;
            bool good = !digits.empty() && digits.size() <= 3;
            for (char ch : digits) good = good && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
            if (!good || x > 100) return fail("sound_balance is a whole number from -100 to 100");
            s.sound_balance = left ? -int(x) : int(x);
            return true;
        }
        for (const auto& [key_name, to] : {std::pair{"touch_feel", &s.touch_feel}, std::pair{"phone_rumble", &s.phone_rumble}, std::pair{"muted", &s.muted},
                                           std::pair{"sound_mono", &s.sound_mono}, std::pair{"night_mode", &s.night_mode}})
            if (name == key_name) return boolean(*to);
        if (name == "volume") {
            if (!number(s.volume, 0, 100)) return false;
            return true;
        }
        if (name == "mute_unfocused") {
            if (!boolean(s.mute_unfocused)) return false;
            return true;
        }
        if (name == "sound_device") {
            s.sound_device = value;
            return true;
        }
        unsigned c = 0;
        while (c < kControlCount && name != kControlNames[c]) ++c;
        if (c == kControlCount) return keep_unknown();
        if (seen[c]) return fail("'" + name + "' is set twice");
        std::vector<Binding> list;  // (built aside and moved in whole: a bad item leaves the control as it was)
        for (size_t from = 0; from <= value.size();) {
            const size_t comma = find_unquoted(value, ',', from);
            const std::string item = value.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
            from = comma == std::string::npos ? value.size() + 1 : comma + 1;
            if (trim(item).empty()) continue;
            Binding b;
            std::string why;
            if (!parse_binding(item, b, why)) return fail(why);
            list.push_back(b);
        }
        s.controls[c] = std::move(list);
        seen[c] = true;
        return true;
      };
        if (!one()) {
            if (!keep_going) return false;
            // (A section that isn't one: what follows it belongs to none, until the next.)
            if (!line.empty() && line.front() == '[') section = "?";
        }
    }
    out = std::move(s);
    return errors.empty();
}

}  // namespace

bool parse_settings(const std::string& text, Settings& out, std::string& error) {
    std::vector<std::string> errors;
    Settings s;
    if (!parse_lines(text, s, errors, false)) {
        error = errors.empty() ? std::string("unreadable") : errors.front();
        return false;
    }
    error.clear();
    out = std::move(s);
    return true;
}

Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors) {
    errors.clear();
    Settings s;
    parse_lines(text, s, errors, true);
    return s;
}

std::string settings_text(const Settings& s) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return settings_text(saved);
    }
    const auto b = [](bool v) { return v ? "true" : "false"; };
    // A value as the file holds it: in quotes where it has a # (else a comment), opens with a
    // quote, or begins or ends with white space (a tab too), which reading would trim. A line
    // break can't be kept in a line: a name with one (from a driver) is written with spaces.
    const auto q = [](std::string v) {
        std::replace_if(v.begin(), v.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
        const auto space = [](char ch) { return std::isspace(static_cast<unsigned char>(ch)) != 0; };
        if (v.find('#') == std::string::npos && (v.empty() || (v.front() != '"' && !space(v.front()) && !space(v.back())))) return v;
        std::string out = "\"";
        for (char ch : v) out += ch == '"' ? std::string("\"\"") : std::string(1, ch);
        return out + "\"";
    };
    std::string t =
        "# " QILIN_APP_TITLE " QilinRecomp settings. The settings menu (F1 or Esc in the game) changes these and saves\n"
        "# them here; any text editor works too. Delete the file to get the defaults back.\n"
        "# Each line is name = value; # starts a comment. A value with a # in it is written in double\n"
        "# quotes (monitor = \"Monitor #2\"), and a quote inside those twice.\n"
        "\n"
        "[display]\n"
        "# Borderless full screen (F11 or Alt+Enter switch it), and on which display (its name; empty: the main one).\n"
        "fullscreen = " + std::string(b(s.fullscreen)) + "\n"
        "monitor = " + q(s.monitor) + "\n"
        "# In games that widen their world, the picture's shape, width:height: auto is the window's own (the\n"
        "# world as wide as the screen, never stretched); 4:3 is the original; 16:10, 16:9, 21:9 (exactly that), 32:9\n"
        "# or any up to 4:1 widen it to that, with black bars where the window is another shape. Movies stay 4:3.\n"
        "aspect = " + (s.aspect_w && s.aspect_h ? std::to_string(s.aspect_w) + ":" + std::to_string(s.aspect_h) : std::string("auto")) + "\n"
        "# The picture's size: integer (whole multiples of the console's, the sharpest), fit (the largest that\n"
        "# keeps its shape) or stretch (the whole window). smooth: filtered; false: nearest pixel.\n"
        "scaling = " + scaling_name(s.scaling) + "\n"
        "smooth = " + b(s.smooth) + "\n"
        "# Its look: plain, or crt (a CRT television: raster lines and phosphor stripes). For crt, how dark the\n"
        "# gaps between lines are and how strong the stripes, 0 to 100.\n"
        "look = " + (s.look == host::Look::crt ? "crt" : "plain") + "\n"
        "scanlines = " + std::to_string(s.scanlines) + "\n"
        "mask = " + std::to_string(s.mask) + "\n"
        "# The game's resolution, as a multiple of the Dreamcast's 640x480: 1 to 8, or auto (the smallest that\n"
        "# fills the screen line for line). Higher is sharper and needs a faster GPU: the GPU's work grows with\n"
        "# the square (8x is 64 times 1x's pixels). QILIN_SCALE in the environment overrides it.\n"
        "internal_scale = " + (s.scale ? std::to_string(s.scale) : std::string("auto")) + "\n"
        "# Anisotropic filtering of the textures the game filters: 1 (the console's), 2, 4, 8 or 16. Sharper\n"
        "# textures at a grazing angle (a floor far off); the game's unfiltered textures stay as they are.\n"
        "anisotropy = " + std::to_string(s.anisotropy) + "\n"
        "# Draw-distance multiplier where the game supports it: 1 (original), 2, 4, 8 or 16.\n"
        "draw_distance = " + std::to_string(s.draw_distance) + "\n"
        "# Multisample anti-aliasing: 1 (none, the console's), 2, 4 or 8 samples a pixel (at most what the\n"
        "# GPU has). Smooths polygons' edges; with internal_scale above 1 they're smoother still.\n"
        "msaa = " + std::to_string(s.msaa) + "\n"
        "# Texture packs: PNG files in the data folder's textures/load (or folders in it), each drawn in place\n"
        "# of the texture its name gives (<width>x<height>_<hash>.png), at any size. dump_textures saves every\n"
        "# texture the game draws to textures/dump, so named, to make one from.\n"
        "texture_packs = " + b(s.texture_packs) + "\n"
        "dump_textures = " + b(s.dump_textures) + "\n"
        "# Anti-aliasing on the picture: off, or smaa (SMAA 1x: jagged edges smoothed at the game's\n"
        "# resolution, before the picture is scaled to the window; with msaa or internal_scale, smoother still).\n"
        "antialiasing = " + (s.smaa ? "smaa" : "off") + "\n"
        "# AMD FidelityFX Super Resolution 1 where the picture is shown larger than it's drawn (not with\n"
        "# scaling = integer): scaled up edge-adaptively and sharpened, sharpness 0 (least) to 100.\n"
        "fsr = " + b(s.fsr) + "\n"
        "sharpness = " + std::to_string(s.sharpness) + "\n"
        "# The picture's colours, in percent: brightness and contrast 50 to 150, gamma 50 to 200 (higher: lighter\n"
        "# shadows), saturation 0 (grey) to 200. All at 100 they are the game's own.\n"
        "brightness = " + std::to_string(s.brightness) + "\n"
        "contrast = " + std::to_string(s.contrast) + "\n"
        "gamma = " + std::to_string(s.gamma) + "\n"
        "saturation = " + std::to_string(s.saturation) + "\n"
        "# An aid for colour blindness: off, or the colour the eye sees weakly: red, green or blue. What it misses\n"
        "# goes into colours it tells apart, 0 to 100 percent of it.\n"
        "colour_aid = " + kColourAids[size_t(s.colour_aid)] + "\n"
        "colour_aid_strength = " + std::to_string(s.colour_aid_strength) + "\n"
        "# vsync: true, no tearing; false, the lowest latency. low_latency, with vsync: at most one finished\n"
        "# picture waits for the display (false: one more, smoother where the GPU's time varies), and a picture shows\n"
        "# as soon as it is drawn (false: when the console would have been done with it, about 1/30 s later).\n"
        "vsync = " + b(s.vsync) + "\n"
        "low_latency = " + b(s.low_latency) + "\n"
        "# Pictures a second, where the game offers the choice: original, the game's own (a racing game's\n"
        "# races at 30); a number (60, 120, 144 ... to 1000); display, the display's refresh; or unlimited, as\n"
        "# fast as it can draw (with vsync, the display's refresh). The game plays the same at any of them.\n"
        "frame_rate = " + frame_rate_text(s.frame_rate) + "\n"
        "# The graphics device, by name (empty: the best one).\n"
        "gpu = " + q(s.gpu) + "\n"
        "# Frame rate, 1% and 0.1% lows and recent frame times in a corner (F3 switches it).\n"
        "performance_overlay = " + b(s.performance_overlay) + "\n"
        "# Fullscreen on a display whose refresh isn't a multiple of 60 Hz (75, 144, 165 Hz): switch to the\n"
        "# highest refresh at the same resolution that is (120 Hz on a 144 Hz monitor), so frames are even.\n"
        "match_refresh = " + b(s.match_refresh) + "\n"
        "# A G-Sync, FreeSync or VRR display with it on in its driver: no switch and no locking to the\n"
        "# refresh; the display follows the game's 60 frames a second.\n"
        "variable_refresh = " + b(s.variable_refresh) + "\n"
        "# On a phone or tablet that is hot, or told to save its battery, and on a computer that runs on its battery: the game's own frame rate and no\n"
        "# anti-aliasing or upscaling until that is over.\n"
        "ease_off = " + b(s.ease_off) + "\n"
        "# The window, as last left (not in full screen): its size (0: 1280x960), where it is (center, or the\n"
        "# top left corner's place on the desktop) and whether it's maximized.\n"
        "window_width = " + std::to_string(s.window_width) + "\n"
        "window_height = " + std::to_string(s.window_height) + "\n"
        "window_x = " + (s.window_x == kWindowCentered ? std::string("center") : std::to_string(s.window_x)) + "\n"
        "window_y = " + (s.window_y == kWindowCentered ? std::string("center") : std::to_string(s.window_y)) + "\n"
        "window_maximized = " + b(s.window_maximized) + "\n"
        "# The settings menu's language: system (as the computer's), english, german, french, spanish or italian.\n"
        "menu_language = " + std::string(s.menu_language >= 1 && s.menu_language <= std::size(kMenuLanguages) ? kMenuLanguages[s.menu_language - 1] : "system") + "\n"
        "# The settings menu's and the overlays' size, 60 to 200 percent.\n"
        "menu_size = " + std::to_string(s.menu_size) + "\n"
        "# Pause the game while another window has the focus (it goes on when this one has it again); and when\n"
        "# the computer slept (the settings menu is open when it wakes).\n"
        "pause_unfocused = " + b(s.pause_unfocused) + "\n"
        "pause_asleep = " + b(s.pause_asleep) + "\n"
        "\n"
        "[controls]\n"
        "# Open the settings menu, the game paused, when a controller that was playing is disconnected.\n"
        "pause_on_disconnect = " + b(s.pause_on_disconnect) + "\n"
        "# The Jump Pack's rumble, on the controller.\n"
        "rumble = " + b(s.rumble) + "\n"
        "# How strong it is, 0 to 100.\n"
        "rumble_strength = " + std::to_string(s.rumble_strength) + "\n"
        "# A pad's left stick: how much of its travel from the centre reads as the centre, 0 (none: the\n"
        "# game's own handling, as on the console) to 50 percent. For a worn stick that drifts.\n"
        "stick_deadzone = " + std::to_string(s.stick_deadzone) + "\n"
        "# How far the left stick or a steering wheel is turned for the whole way, 20 to 100 percent of its travel\n"
        "# (a wheel of 900 degrees: about 30), and how much gentler it is near its middle, 0 to 100.\n"
        "steering_reach = " + std::to_string(s.steering_reach) + "\n"
        "steering_gentle = " + std::to_string(s.steering_gentle) + "\n"
        "# Keys and buttons bound to the stick turn it all the way over this many milliseconds, 0 (at once) to 1000.\n"
        "key_steering = " + std::to_string(s.key_steering) + "\n"
        "# tilt_steering: a controller with motion sensors, or a phone or tablet, steers by being tilted like a wheel,\n"
        "# in a driving game while the gas or the brake is in use;\n"
        "# tilt_full: the degrees that turn the stick the whole way, 10 to 60.\n"
        "tilt_steering = " + b(s.tilt_steering) + "\n"
        "tilt_full = " + std::to_string(s.tilt_full) + "\n"
        "# A trigger's or pedal's first 0 to 50 percent that read as let go, for one that doesn't come back all the way.\n"
        "trigger_deadzone = " + std::to_string(s.trigger_deadzone) + "\n"
        "# Whose controller the keyboard and the mouse are: 1 (port A) to 4. With 2, the first controller and the\n"
        "# keyboard play against each other.\n"
        "keyboard_player = " + std::to_string(s.keyboard_player) + "\n"
        "# The memory card's own little screen, shown in a corner of the picture.\n"
        "vmu_screen = " + b(s.vmu_screen) + "\n"
        "# The controller drawn on the screen for fingers: auto (on a phone or tablet, once it is touched with\n"
        "# no controller connected), always, or off. Its size, 50 to 150 percent, how solid it is, 10 to 100\n"
        "# percent, and whether it is steered on the right.\n"
        "touch_controls = " + (s.touch == TouchMode::always ? "always" : s.touch == TouchMode::off ? "off" : "auto") + "\n"
        "touch_size = " + std::to_string(s.touch_size) + "\n"
        "touch_opacity = " + std::to_string(s.touch_opacity) + "\n"
        "touch_left_handed = " + b(s.touch_left_handed) + "\n"
        "# Where they are: default, or each moved one (r, l, buttons, pad, start, settings) with how far, in\n"
        "# thousandths of the screen: away from its edge, then up. The settings menu moves them with a finger.\n"
        "touch_places = " + touch_places_text(s.touch_places) + "\n"
        "# A short tick of the phone's motor at each press; and, with no controller connected, the rumble on it.\n"
        "touch_feel = " + b(s.touch_feel) + "\n"
        "phone_rumble = " + b(s.phone_rumble) + "\n"
        "# The sound's volume, 0 to 100, and whether it's silent while another window has the keyboard.\n"
        "volume = " + std::to_string(s.volume) + "\n"
        "mute_unfocused = " + b(s.mute_unfocused) + "\n"
        "# The music's own volume and everything else's, 0 to 100 each.\n"
        "music_volume = " + std::to_string(s.music_volume) + "\n"
        "effects_volume = " + std::to_string(s.effects_volume) + "\n"
        "# Silent, the volume kept (the control mute below switches it); both sides mixed into one; the balance, -100\n"
        "# (left alone) to 100 (right alone); and night mode: quiet things louder, loud ones held down.\n"
        "muted = " + b(s.muted) + "\n"
        "sound_mono = " + b(s.sound_mono) + "\n"
        "sound_balance = " + std::to_string(s.sound_balance) + "\n"
        "night_mode = " + b(s.night_mode) + "\n"
        "# The playback device, by name (empty: the system's default, followed when it changes).\n"
        "sound_device = " + q(s.sound_device) + "\n"
        "# The Dreamcast controllers: pad: bindings work on every port's gamepad; key: and mouse on keyboard_player's.\n"
        "# A gamepad's left stick and triggers are analogue.\n"
        "# Binding Pad LT or Pad RT to a Dreamcast trigger routes its full range there. Digital bindings press all the way.\n"
        "# Each control takes a list of inputs, separated by commas; an empty list leaves it unused. The\n"
        "# settings menu's Controls page sets them by pressing them. The program's own: mute, the sound off and on; screenshot,\n"
        "# as F12; hold_r, the R trigger kept held until it is pressed again, or L is.\n"
        "#   pad:<button>  a gamepad's button by an Xbox pad's names: Up Down Left Right A B X Y Start Back Guide\n"
        "#                 LB RB LT RT L3 R3; RStickUp RStickDown RStickLeft RStickRight (the right stick: on a trigger or the\n"
        "#                 stick as far as it is pushed); Misc (Share), P1 P2 P3 P4 (the paddles) and Touchpad where it has them\n"
        "#   key:<name>    a key, as SDL names it: A-Z, 0-9, Up, Down, Left, Right, Space, Return, Backspace,\n"
        "#                 Tab, Left Shift, Right Ctrl, F2 ... (not Escape, F1, F3, F9 or F11: they're the program's)\n"
        "#   mouse         the mouse's left button\n";
    // The lines of a section this version doesn't know, as they were written.
    const auto others = [&s](const char* section) {
        std::string lines;
        for (const auto& [in, line] : s.other_lines)
            if (in == section) lines += line + "\n";
        return lines.empty() ? lines : "# Not settings this version knows: kept as they were written.\n" + lines;
    };
    t.insert(t.find("\n[controls]\n"), others("display"));
    for (unsigned c = 0; c < kControlCount; ++c) {
        t += kControlNames[c];
        t += " =";
        for (size_t i = 0; i < s.controls[c].size(); ++i) t += (i ? ", " : " ") + binding_text(s.controls[c][i]);
        t += "\n";
    }
    t += others("controls");
    t += "\n"
         "[console]\n"
         "# What the game reads as the Dreamcast's own settings, from the next start.\n"
         "# language: 1 English, 2 German, 3 French, 4 Spanish.\n"
         "language = " + std::to_string(s.language) + "\n"
         "# sound: mono or stereo.\n"
         "sound = " + (s.stereo ? "stereo" : "mono") + "\n";
    t += others("console");
    // Sections this version doesn't know, each with its lines, as written.
    bool first = true;
    for (const auto& [in, line] : s.other_lines) {
        if (in == "display" || in == "controls" || in == "console") continue;
        if (first) t += "\n# Sections this version doesn't know: kept as they were written.\n";
        first = false;
        t += (line.starts_with("[") ? "\n" : "") + line + "\n";
    }
    return t;
}

std::filesystem::path settings_file(const std::filesystem::path& folder) { return folder / (QILIN_APP ".ini"); }

namespace {
// Each settings file's bytes as last read or written here (any thread: the file writer's saves too).
std::mutex g_seen_lock;
std::map<std::filesystem::path, std::string>& last_seen() {
    static auto* const files = new std::map<std::filesystem::path, std::string>;
    return *files;
}
void seen(const std::filesystem::path& file, const std::string& bytes) {
    const std::lock_guard lock(g_seen_lock);
    last_seen()[file] = bytes;
}
}  // namespace

bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    if (!s.save_allowed) return false;
    const auto text = settings_text(s);
    if (text.size() > qilin::settings_io::max_settings_bytes) return false;
    const std::filesystem::path file = settings_file(folder);
    std::string there;
    if (bool missing = false; qilin::settings_io::read_text(file, there, missing)) {
        if (there == text) {
            seen(file, text);
            return true;
        }
        bool edited = false;
        {
            const std::lock_guard lock(g_seen_lock);
            const auto at = last_seen().find(file);
            edited = at != last_seen().end() && at->second != there;
        }
        if (edited) {
            std::filesystem::path aside = file;
            aside += ".edited";
            if (host::atomic_write(aside, there))
                qilin::rt::log("settings: %s was changed while the game ran: that copy is kept as %s", qilin::utf8_path(file).c_str(),
                               qilin::utf8_path(aside.filename()).c_str());
        }
    }
    std::filesystem::path path = file;
    std::error_code ec;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec)) && !ec)
        if (const std::filesystem::path target = std::filesystem::canonical(path, ec); !ec) path = target;
    if (!host::atomic_write(path, text)) return false;
    seen(file, text);
    return true;
}

std::string changed_settings(const Settings& s) {
    const auto lines = [](const Settings& of) {
        std::vector<std::string> out;
        std::istringstream in(settings_text(of));
        for (std::string line; std::getline(in, line);)
            if (!line.empty() && line.front() != '#' && line.front() != '[') out.push_back(line);
        return out;
    };
    Settings plain = s;
    plain.other_lines.clear();
    const std::vector<std::string> now = lines(plain), defaults = lines(default_settings());
    std::string out;
    for (size_t i = 0; i < now.size() && i < defaults.size(); ++i) {  // (the same names in the same order)
        if (now[i] == defaults[i] || now[i].starts_with("window_")) continue;
        const std::string name = now[i].substr(0, now[i].find(' '));
        out += (out.empty() ? "" : ", ") + (name == "monitor" || name == "sound_device" ? name + " = (set)" : now[i]);
    }
    return out.empty() ? "none" : out;
}

void save_settings_soon(const std::filesystem::path& folder, const Settings& s, std::function<void()> failed) {
    const std::filesystem::path file = settings_file(folder);
    host::file_writer().post([folder, settings = s, on_failure = std::move(failed)] {
        if (!save_settings(folder, settings) && on_failure) on_failure();
    }, "settings " + qilin::utf8_path(file));
}

namespace {
// Said once a start, not as a mistake: a later version's settings, or a misspelt name, stay in the file.
void log_other_lines(const Settings& s, const std::string& shown) {
    for (const auto& [section, line] : s.other_lines)
        qilin::rt::log("settings: %s: [%s] %s isn't a setting this version knows: kept as written", shown.c_str(),
                       section.c_str(), trim(line).c_str());
}
}  // namespace

Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems) {
    const std::filesystem::path file = settings_file(folder);
    const std::string shown = qilin::utf8_path(file), name = qilin::utf8_path(file.filename());
    std::string text;
    bool missing = false;
    if (qilin::settings_io::read_text(file, text, missing)) {
        seen(file, text);
        // Damaged (a power cut as it was written: nothing in it, zeros, or only its beginning), every setting was at its default,
        // the controls too: the file as it was at the last good start instead, the damaged one kept aside.
        const auto beside = [&file](const char* ending) {
            std::filesystem::path p = file;
            p += ending;
            return p;
        };
        const auto damaged = [](const std::string& t) {
            return t.find('\0') != std::string::npos || t.find_first_not_of(" \t\r\n") == std::string::npos;
        };
        // Cut short: it stops in the middle of a line, before the last section, which the good copy has. (A file
        // somebody wrote by hand, however short, ends its last line, or isn't the beginning of that copy.)
        const auto cut_short = [](const std::string& t, const std::string& whole) {
            return t.back() != '\n' && t.find("[console]") == std::string::npos && whole.find("[console]") != std::string::npos &&
                   (t.size() >= 4096 || whole.starts_with(t));
        };
        const std::filesystem::path good = beside(".last");
        bool no_last = false;
        if (std::string last; (damaged(text) || text.back() != '\n') && qilin::settings_io::read_text(good, last, no_last) && !damaged(last) &&
                              (damaged(text) || cut_short(text, last))) {
            const bool aside = host::atomic_write(beside(".damaged"), text);
            qilin::rt::log("settings: %s was damaged%s: the settings of the last start are used", shown.c_str(),
                           aside ? " (kept beside it, .damaged)" : "");
            if (problems) problems->push_back(name + " was damaged: the settings of the last start are used.");
            text = std::move(last);
            if (host::atomic_write(file, text)) seen(file, text);
        }
        Settings s;
        std::string error;
        if (parse_settings(text, s, error)) {
            qilin::rt::log("settings: read %s", shown.c_str());
            log_other_lines(s, shown);
            // (Written only when it changed since: most starts write nothing.)
            if (std::string last; !damaged(text) && (!qilin::settings_io::read_text(good, last, no_last) || last != text))
                (void)host::atomic_write(good, text);
            return s;
        }
        // A mistake in the file (an edit, a setting from another version) needn't stop the game
        // (Mario Kart: Double Dash's): the lines that read are kept, the others go back to their
        // defaults, the file as it was is kept beside it as <game>.ini.bad, a clean one is
        // written, and the caller is told.
        std::vector<std::string> errors;
        s = parse_settings_keeping_going(text, errors);
        log_other_lines(s, shown);
        const auto bad = qilin::settings_io::keep_bad_copy(file, text);
        const bool backed_up = !bad.empty();
        if (!backed_up)
            qilin::rt::log("settings: cannot keep a backup of %s; the settings file is left unchanged", shown.c_str());
        s.save_allowed = backed_up;
        const bool kept = save_settings(folder, s);
        if (backed_up && !kept)
            qilin::rt::log("settings: cannot write repaired settings to %s; the original is kept in %s",
                           shown.c_str(), qilin::utf8_path(bad).c_str());
        for (const std::string& e : errors) qilin::rt::log("settings: %s, %s: left at its default", shown.c_str(), e.c_str());
        qilin::rt::log("settings: %zu line%s of %s didn't read%s", errors.size(), errors.size() == 1 ? "" : "s", shown.c_str(),
                       kept ? " (the file as it was is kept beside it; the rest is kept)" : "");
        if (problems) {
            problems->push_back(name + ": " + std::to_string(errors.size()) + (errors.size() == 1 ? " line" : " lines") +
                                " didn't read and went back to the default" + (backed_up ? " (the old file is " + qilin::utf8_path(bad.filename()) + ")" : "") + ":");
            if (!kept) problems->push_back("  The settings file could not be repaired on disk.");
            for (size_t i = 0; i < errors.size() && i < 3; ++i) problems->push_back("  " + errors[i]);
            if (errors.size() > 3) problems->push_back("  ... (the game's messages have the rest)");
            if (!s.save_allowed) problems->push_back("  Settings changes won't be saved this run.");
        }
        return s;
    }
    if (!missing) {
        Settings s = default_settings();
        s.save_allowed = false;
        qilin::rt::log("settings: cannot read %s; using defaults and preserving the file", qilin::utf8_path(file).c_str());
        if (problems)
            problems->push_back(qilin::utf8_path(file.filename()) + " can't be read: playing with defaults, and changes won't be saved");
        return s;
    }
    Settings s = default_settings();
    s.first_start = true;
    // A folder that can't be written (read-only, full) needn't stop the game: the defaults, said so.
    if (!save_settings(folder, s)) {
        qilin::rt::log("settings: %s can't be written (a read-only or full folder?): playing with the defaults, and changes made "
                       "in the menu won't be kept", shown.c_str());
        if (problems) problems->push_back(name + " can't be written: changes made in the menu won't be kept");
        return s;
    }
    qilin::rt::log("settings: wrote the defaults to %s", shown.c_str());
    return s;
}

}  // namespace dreamcast
