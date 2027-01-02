// The settings file (dreamcast/src/settings.cpp): what it writes reads
// back the same, edits are read, and mistakes are reported with their line.
// (From Punch-Out's.)
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <stdexcept>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "qilin/host/pad.hpp"
#include "qilin/host/settings_storage.hpp"
#include "settings.hpp"
#include "last_run.hpp"
#include "steering.hpp"
#include "system.hpp"

// The runtime's messages, for the settings file's loader (no runtime here).
namespace qilin::rt {
void fatal(const char* format, ...) {
    va_list args;
    va_start(args, format);
    char message[1024];
    std::vsnprintf(message, sizeof message, format, args);
    va_end(args);
    throw std::runtime_error(message);
}
void log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}
}  // namespace qilin::rt

namespace {

namespace tc = dreamcast;

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

bool same(const tc::Settings& a, const tc::Settings& b) {
    if (a.scale != b.scale || a.fullscreen != b.fullscreen || a.monitor != b.monitor || a.scaling != b.scaling ||
        a.smooth != b.smooth || a.look != b.look || a.scanlines != b.scanlines || a.mask != b.mask || a.vsync != b.vsync || a.gpu != b.gpu ||
        a.performance_overlay != b.performance_overlay || a.match_refresh != b.match_refresh || a.variable_refresh != b.variable_refresh ||
        a.rumble != b.rumble || a.language != b.language || a.stereo != b.stereo || a.draw_distance != b.draw_distance || a.anisotropy != b.anisotropy || a.msaa != b.msaa ||
        a.texture_packs != b.texture_packs || a.dump_textures != b.dump_textures ||
        a.rumble_strength != b.rumble_strength || a.volume != b.volume || a.mute_unfocused != b.mute_unfocused ||
        a.sound_device != b.sound_device || a.stick_deadzone != b.stick_deadzone || a.low_latency != b.low_latency || a.smaa != b.smaa || a.fsr != b.fsr ||
        a.sharpness != b.sharpness || a.aspect_w != b.aspect_w || a.aspect_h != b.aspect_h || a.frame_rate != b.frame_rate ||
        a.window_width != b.window_width || a.window_height != b.window_height || a.window_x != b.window_x || a.window_y != b.window_y ||
        a.window_maximized != b.window_maximized || a.pause_unfocused != b.pause_unfocused || a.pause_asleep != b.pause_asleep || a.menu_size != b.menu_size ||
        a.pause_on_disconnect != b.pause_on_disconnect || a.touch != b.touch || a.touch_size != b.touch_size ||
        a.touch_opacity != b.touch_opacity || a.touch_left_handed != b.touch_left_handed ||
        a.menu_language != b.menu_language || a.brightness != b.brightness || a.contrast != b.contrast || a.gamma != b.gamma ||
        a.saturation != b.saturation || a.colour_aid != b.colour_aid || a.colour_aid_strength != b.colour_aid_strength || a.ease_off != b.ease_off ||
        a.touch_places != b.touch_places || a.touch_feel != b.touch_feel || a.phone_rumble != b.phone_rumble || a.muted != b.muted ||
        a.sound_mono != b.sound_mono || a.sound_balance != b.sound_balance || a.night_mode != b.night_mode ||
        a.steering_reach != b.steering_reach || a.steering_gentle != b.steering_gentle || a.key_steering != b.key_steering || a.tilt_steering != b.tilt_steering || a.tilt_full != b.tilt_full ||
        a.trigger_deadzone != b.trigger_deadzone || a.keyboard_player != b.keyboard_player || a.vmu_screen != b.vmu_screen ||
        a.music_volume != b.music_volume || a.effects_volume != b.effects_volume)
        return false;
    for (unsigned c = 0; c < tc::kControlCount; ++c)
        if (a.controls[c] != b.controls[c]) return false;
    return true;
}

// The error a text gives, or "" if it reads.
std::string error_of(const std::string& text) {
    tc::Settings s;
    std::string e;
    return tc::parse_settings(text, s, e) ? "" : e;
}

}  // namespace

int main() {
    {
        tc::Settings display;
        display.scale = 3;
        display.anisotropy = 8;
        display.draw_distance = 4;
        display.scaling = qilin::host::Scaling::stretch;
        const std::string saved = tc::settings_text(display);
        tc::set_original_display(display, true);
        check(display.scale == 1 && display.anisotropy == 1, "Original uses native resolution and filtering");
        check(display.draw_distance == 1, "Original draws the console's own distance");
        check(display.scaling == qilin::host::Scaling::fit, "Original preserves the picture's aspect ratio");
        check(tc::settings_text(display) == saved, "Original does not change the saved picture settings");
        tc::set_original_display(display, false);
        check(display.scale == 3 && display.anisotropy == 8 && display.draw_distance == 4, "leaving Original restores the enhanced settings");
        check(display.scaling == qilin::host::Scaling::stretch, "leaving Original restores window fill");
    }
    {   // The run before, by its log: an error's report repeats the build line.
        constexpr std::string_view build = "A Game QilinRecomp 1.2.3 (Linux x86-64)";
        check(tc::ended_in_error(build, "game: crashing waves\nA Game QilinRecomp 1.2.3 (Linux x86-64)\ngame: crashed: SIGSEGV\n"), "a crash is known by its report");
        check(!tc::ended_in_error(build, "game: drawing\ngame: A Game QilinRecomp 1.2.3 (Linux x86-64)\ngame: closed\n"), "a run that closed ended well");
        check(tc::tilted(0.02f, 30) == 0 && tc::tilted(-0.02f, 30) == 0, "a hand held level steers straight");
        check(tc::tilted(0.53f, 30) == 1.0f && tc::tilted(-0.53f, 30) == -1.0f && std::abs(tc::tilted(0.2793f, 30) - 0.5f) < 0.01f, "a tilt steers as far as it goes");
        tc::KeptHeld gas;
        check(gas.follow(true, false) && gas.follow(true, false) && gas.follow(false, false), "one press keeps the trigger held");
        check(!gas.follow(true, false) && !gas.follow(false, false), "the next lets go");
        check(gas.follow(true, false) && !gas.follow(false, true) && !gas.follow(false, false), "and so does the other trigger");
        const tc::Paddles gears{1, 2, 0x10, 0x20};
        uint32_t held = 7;
        check(tc::shifted(held, gears, true, true) == 0x30 && held == 4, "a wheel's paddles shift, and no longer work the pedals");
        check((held = 7, tc::shifted(held, gears, false, true)) == 0x20 && held == 5, "a paddle the player bound keeps its control");
        check((held = 7, tc::shifted(held, tc::Paddles{1, 2, 0, 0}, true, true)) == 0 && held == 7, "a game without gears");
        tc::WhileDriving driving;
        constexpr uint64_t second = 1'000'000'000u;
        check(!driving.follow(false, false, second) && driving.follow(true, false, 2 * second) && driving.follow(false, false, 6 * second), "a tilt steers from the first use of a pedal on");
        check(!driving.follow(false, false, 8 * second) && driving.follow(true, false, 9 * second) && !driving.follow(false, true, 10 * second) && !driving.follow(false, false, 10 * second),
              "not five seconds after the last, nor in the pause menu");
        {
            using namespace qilin::host;
            check(tc::right_stick_push(kPadRStickUp, 0, -1) == 1 && tc::right_stick_push(kPadRStickDown, 0, -1) == 0 && std::abs(tc::right_stick_push(kPadRStickRight, 0.55f, 0) - 0.5f) < 0.001f &&
                      tc::right_stick_push(kPadRStickLeft, -0.09f, 0) == 0 && tc::right_stick_push(kPadRStickLeft, -1, 0) == 1 && tc::right_stick_push(kPadA, 1, 1) == 0,
                  "the right stick's four ways, as far as it is pushed");
        }
        check(!tc::ended_in_error(build, "") && !tc::ended_in_error("", "\n\n"), "nor does an empty log say an error");
    }
    using tc::Binding;
    namespace host = qilin::host;
    const tc::Settings d = tc::default_settings();
    {   // The colours, the sound's shape, mute and the touch controls' places: read back as written, and refused past their range.
        tc::Settings s = d, back;
        std::string e;
        s.brightness = 120, s.contrast = 80, s.gamma = 150, s.saturation = 0, s.colour_aid = host::ColourAid::deutan, s.colour_aid_strength = 60;
        s.muted = s.sound_mono = s.night_mode = s.touch_feel = s.phone_rumble = s.ease_off = true, s.sound_balance = -35, s.music_volume = 20, s.effects_volume = 70;
        s.touch_places[size_t(tc::TouchPart::R)] = {-20, 35}, s.touch_places[size_t(tc::TouchPart::Pad)] = {0, 10};
        s.controls[tc::kCtlMute] = {{Binding::kKey, 0, "M"}};
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "the new settings read back as written");
        check(tc::touch_places_text(s.touch_places) == "r -20 35, pad 0 10" && tc::touch_places_text(d.touch_places) == "default", "the places' text");
        for (const char* wrong : {"[display]\ngamma = 201\n", "[display]\nbrightness = 49\n", "[display]\ncolour_aid = protan\n", "[controls]\nsound_balance = 101\n", "[controls]\nmusic_volume = 101\n",
                                  "[controls]\nsound_balance = -\n", "[controls]\ntouch_places = r 1\n", "[controls]\ntouch_places = r 1 2 3\n",
                                  "[controls]\ntouch_places = stick 1 2\n", "[controls]\ntouch_places = r 1 1001\n", "[controls]\nmuted = 1\n"})
            check(error_of(wrong).starts_with("line 2: "), wrong);
        const host::Picture plain = tc::picture_of(d), coloured = tc::picture_of(s);
        check(plain.brightness == 100 && plain.contrast == 100 && plain.gamma == 100 && plain.saturation == 100 && plain.colour_aid == host::ColourAid::none,
              "the defaults leave the colours alone");
        check(coloured.brightness == 120 && coloured.saturation == 0 && coloured.colour_aid == host::ColourAid::deutan && coloured.colour_aid_strength == 60,
              "the display is given the colours");
        const std::string saved = tc::settings_text(s);
        tc::set_original_display(s, true);
        check(s.brightness == 100 && s.colour_aid == host::ColourAid::deutan && tc::settings_text(s) == saved, "Original: the game's colours, the aid kept, the file as it was");
        tc::set_original_display(s, false);
        check(s.brightness == 120 && s.gamma == 150, "and back");
        check(d.controls[tc::kCtlMute].empty() && !d.muted, "nothing mutes until the player chooses");
    }
    {   // The one-press pictures; what stays; and a hot phone's.
        tc::Settings s = d;
        s.aspect_w = 16, s.aspect_h = 9, s.look = host::Look::crt, s.volume = 30, s.gpu = "A card";
        tc::set_picture_preset(s, tc::PicturePreset::best);
        check(s.scale == 0 && s.msaa == 4 && s.anisotropy == 16 && s.smaa && !s.fsr && s.frame_rate == tc::kFrameRateDisplay, "Best");
        const tc::Settings cool = tc::eased(s);
        check(cool.msaa == 1 && !cool.smaa && !cool.fsr && cool.frame_rate == tc::kFrameRateOriginal && cool.scale == s.scale && cool.volume == 30, "eased off");
        tc::set_picture_preset(s, tc::PicturePreset::light);
        check(s.scale == 1 && s.msaa == 1 && s.anisotropy == 1 && !s.smaa && s.frame_rate == tc::kFrameRateOriginal, "Light");
        check(s.aspect_w == 16 && s.look == host::Look::crt && s.volume == 30 && s.gpu == "A card", "the rest stays the player's");
        tc::least_delay(s);
        check(!s.vsync && s.low_latency, "Least delay");
    }
    {
        tc::Settings s;
        std::string e;
        check(tc::parse_settings(tc::settings_text(d), s, e) && same(s, d), "the defaults read back as written");
        check(tc::parse_settings("", s, e) && same(s, d), "an empty file means the defaults");
    }
    {
        tc::Settings s;
        std::string e;
        const bool ok = tc::parse_settings(
            "[Display]\n"
            "internal_scale = 3   # sharper\n"
            "\n"
            "[controls]\n"
            "  STICK_LEFT = pad:Y , KEY:Right Shift,mouse\n"
            "start =\n",
            s, e);
        check(ok && s.scale == 3, "internal_scale is read, sections and names in any case");
        check(ok && s.controls[tc::kCtlStickLeft].size() == 3 && s.controls[tc::kCtlStickLeft][0].pad == host::kPadY &&
                  s.controls[tc::kCtlStickLeft][1].kind == Binding::kKey && s.controls[tc::kCtlStickLeft][1].key == "Right Shift" &&
                  s.controls[tc::kCtlStickLeft][2].kind == Binding::kMouse,
              "a control takes pads, keys with spaces in their names, and the mouse");
        check(ok && s.controls[tc::kCtlStart].empty(), "an empty list leaves a control unused");
        tc::Settings untouched = s;
        untouched.scale = d.scale;
        untouched.controls[tc::kCtlStickLeft] = d.controls[tc::kCtlStickLeft];
        untouched.controls[tc::kCtlStart] = d.controls[tc::kCtlStart];
        check(ok && same(untouched, d), "controls not mentioned keep their defaults");
    }
    {
        // A name or a section this version doesn't know (a later version's setting): not a mistake,
        // kept as written and written back in its place (it was reported, and the file rewritten without it).
        tc::Settings s, back;
        std::string e;
        check(tc::parse_settings("[controls]\njump = pad:A  # later\n[display]\nhdr = true\n[audio]\nreverb = 3\n[console]\nsound = mono\n", s, e) &&
                  s.other_lines.size() == 4 && s.other_lines[0].first == "controls" && s.other_lines[0].second == "jump = pad:A  # later" &&
                  s.other_lines[2].second == "[audio]" && !s.stereo,
              "unknown names and sections are kept, the known ones around them read");
        const std::string text = tc::settings_text(s);
        check(text.find("\njump = pad:A  # later\n") != std::string::npos && text.find("\nhdr = true\n") < text.find("[controls]") &&
                  text.find("\n[audio]\nreverb = 3\n") > text.find("[console]"),
              "and written back in their sections");
        check(tc::parse_settings(text, back, e) && same(back, s) && back.other_lines.size() == s.other_lines.size() && tc::settings_text(back) == text,
              "a second save keeps them once (no copies piling up)");
    }
    {
        // Notepad's "Unicode" (UTF-16 with its byte order mark, either order) and an old Mac editor's
        // lone \r line ends: read as the same lines (every line failed before, and the file was replaced).
        const std::string plain = "[display]\nmonitor = \xC3\xA9" "cran \xF0\x9F\x98\x80\n[controls]\nvolume = 40\n";
        std::string le = "\xFF\xFE", be = "\xFE\xFF";
        const std::u16string units = u"[display]\r\nmonitor = \u00E9cran \U0001F600\r\n[controls]\r\nvolume = 40\r\n";
        for (char16_t u : units) {
            le += char(u & 0xFF), le += char(u >> 8);
            be += char(u >> 8), be += char(u & 0xFF);
        }
        tc::Settings a, b, c, ref;
        std::string e;
        check(tc::parse_settings(plain, ref, e) && ref.monitor == "\xC3\xA9" "cran \xF0\x9F\x98\x80" && ref.volume == 40, "the UTF-8 reference reads");
        check(tc::parse_settings(le, a, e) && same(a, ref), "UTF-16 little-endian (Notepad's Unicode) reads");
        check(tc::parse_settings(be, b, e) && same(b, ref), "UTF-16 big-endian reads");
        std::string mac = plain;
        std::replace(mac.begin(), mac.end(), '\n', '\r');
        check(tc::parse_settings(mac, c, e) && same(c, ref), "CR-only line ends read as lines");
        check(qilin::settings_io::text_as_utf8(std::string("\xFF\xFE\x00\xD8\x41\x00", 6)) == "\xEF\xBF\xBD" "A",
              "a lone surrogate becomes U+FFFD");
    }
    check(error_of("[controls]\na = pad:Z\n").rfind("line 2: 'Z' isn't a pad button", 0) == 0, "an unknown pad button");
    check(error_of("[controls]\na = Z\n").rfind("line 2: 'Z' isn't an input", 0) == 0, "an input without its kind");
    {
        // SDL's key names include "#" (UK keyboards), "," and "Keypad #": quoted in the file, read back whole.
        tc::Settings s = tc::default_settings(), back;
        std::string e;
        s.controls[0] = {{tc::Binding::kKey, 0, "#"}, {tc::Binding::kKey, 0, ","}, {tc::Binding::kKey, 0, "Keypad #"},
                         {tc::Binding::kKey, 0, "Z"}};
        const std::string text = tc::settings_text(s);
        check(tc::parse_settings(text, back, e) && same(back, s), "keys named #, , and Keypad # read back as written");
        check(text.find("a = key:\"#\", key:\",\", key:\"Keypad #\", key:Z") != std::string::npos, "and are written in quotes");
        check(tc::parse_settings("[controls]\na = key:\"#\" # a comment\n", back, e) && back.controls[0].size() == 1 &&
                  back.controls[0][0].key == "#",
              "a comment after a quoted key is still a comment");
        check(error_of("[controls]\na = key:\"#\n").find("closing quote") != std::string::npos, "an unclosed quote is reported");
        check(tc::parse_settings("[display]\ninternal_scale = Auto\n", back, e) && back.scale == 0, "internal_scale's auto in any case");
    }
    {
        tc::Settings s;
        std::string e;
        check(tc::parse_settings("[display]\nhud_placement = custom\nhud_inset_x = 5\nhud_inset_y = 30\n", s, e) && same(s, tc::default_settings()) &&
                  tc::settings_text(s).find("hud_") == std::string::npos,
              "Toy Commander 0.18.0-0.18.2's retired HUD keys read without complaint and are not written again");
    }
    {
        tc::Settings s;
        std::string e;
        check(tc::parse_settings("[display]\naspect = 64:27\nantialiasing = smaa\nfsr = true\nsharpness = 35\n", s, e) &&
                  s.aspect_w == 21 && s.aspect_h == 9 && s.smaa && s.fsr && s.sharpness == 35,
              "aspect (64:27, an older file's 21:9, as 21:9), SMAA, FSR and its sharpness are read");
        tc::Settings back;
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "aspect, SMAA and FSR read back as written");
        const auto p = tc::picture_of(s);
        check(p.smaa && p.fsr && p.sharpness > 0.34f && p.sharpness < 0.36f, "the picture takes SMAA, FSR and its sharpness");
        check(tc::aspect_ratio(tc::default_settings(), 2.5f) == 2.5f && tc::aspect_ratio(s, 1.0f) > 2.333f && tc::aspect_ratio(s, 1.0f) < 2.334f,
              "aspect auto follows the screen; a set one doesn't");
        check(tc::parse_settings("[display]\naspect = 16:9\naspect = auto\n", s, e) && s.aspect_w == 0 && s.aspect_h == 0, "aspect = auto");
    }
    check(error_of("[display]\naspect = 5:4\n").rfind("line 2: aspect is auto or width:height", 0) == 0, "an aspect narrower than 4:3");
    check(error_of("[display]\naspect = 9:1\n").rfind("line 2: aspect is auto or width:height", 0) == 0, "an aspect wider than 4:1");
    check(error_of("[display]\naspect = 16:\n").rfind("line 2: aspect is auto or width:height", 0) == 0, "an aspect without its height");
    check(error_of("[display]\nantialiasing = fxaa\n").rfind("line 2: antialiasing is off or smaa", 0) == 0, "an unknown anti-aliasing");
    check(error_of("[display]\nsharpness = 101\n").rfind("line 2: sharpness is a whole number from 0 to 100", 0) == 0, "a sharpness out of range");
    {
        tc::Settings s;
        std::string e;
        check(tc::parse_settings("[controls]\nstick_deadzone = 20\n", s, e) && s.stick_deadzone == 20, "stick_deadzone is read");
        tc::Settings back;
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "stick_deadzone reads back as written");
        float x = 0.1f, y = -0.1f;
        tc::apply_stick_deadzone(x, y, 20);
        check(x == 0.0f && y == 0.0f, "a stick inside the dead zone reads as the centre");
        x = 0.6f, y = 0.0f;
        tc::apply_stick_deadzone(x, y, 20);
        check(x > 0.49f && x < 0.51f && y == 0.0f, "beyond it the rest of the travel spreads over the whole range");
        x = 1.0f, y = 0.0f;
        tc::apply_stick_deadzone(x, y, 20);
        check(x == 1.0f, "all the way is still all the way");
        x = 0.05f, y = 0.0f;
        tc::apply_stick_deadzone(x, y, 0);
        check(x == 0.05f, "no dead zone: the stick as the pad gives it");
        x = 0.2f;
        y = std::numeric_limits<float>::quiet_NaN();
        tc::apply_stick_deadzone(x, y, 0);
        check(x == 0.0f && y == 0.0f, "invalid stick coordinates are neutral even with no dead zone");
        x = std::numeric_limits<float>::infinity();
        y = 0.5f;
        tc::apply_stick_deadzone(x, y, 20);
        check(x == 0.0f && y == 0.0f, "an infinite stick position cannot propagate to the game");
    }
    {
        tc::Settings s, back;
        std::string e;
        check(tc::parse_settings("[controls]\nsteering_reach = 30\nscreenshot = pad:RStickUp, pad:RStickLeft\nhold_r = pad:RStickDown\nsteering_gentle = 40\nkey_steering = 250\ntilt_steering = true\ntilt_full = 45\ntrigger_deadzone = 8\nkeyboard_player = 2\nvmu_screen = true\n", s, e) &&
                  s.steering_reach == 30 && s.steering_gentle == 40 && s.key_steering == 250 && s.tilt_steering && s.tilt_full == 45 && s.trigger_deadzone == 8 && s.keyboard_player == 2 && s.vmu_screen && s.controls[tc::kCtlScreenshot].size() == 2 && s.controls[tc::kCtlHoldR].size() == 1,
              "the steering's settings are read");
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "and read back as written");
        check(tc::steered(0.3f, 100, 0) == 0.3f && tc::steered(0.3f, 30, 0) > 0.999f && tc::steered(-0.9f, 30, 0) == -1.0f, "a wheel turned a third of its way reaches the end");
        check(tc::steered(0.5f, 100, 100) == 0.125f && tc::steered(1.0f, 100, 100) == 1.0f && tc::steered(-1.0f, 100, 60) == -1.0f, "gentler near the middle, the ends where they were");
        check(tc::trigger_travel(0.08f, 8) == 0.0f && tc::trigger_travel(1.0f, 8) == 1.0f && tc::trigger_travel(0.4f, 0) == 0.4f, "a trigger's play at its rest");
        tc::KeySteering keys;
        constexpr uint64_t ms = 1'000'000;
        check(keys.turn(1, 0, 5 * ms) == 1.0f && keys.turn(0, 0, 6 * ms) == 0.0f, "without a time keys turn the stick at once");
        (void)keys.turn(0, 200, 100 * ms);
        check(std::abs(keys.turn(1, 200, 150 * ms) - 0.25f) < 0.001f && std::abs(keys.turn(1, 200, 200 * ms) - 0.5f) < 0.001f, "over 200 ms: a quarter after 50, half after 100");
        check(std::abs(keys.turn(0, 200, 225 * ms) - 0.25f) < 0.001f && keys.turn(0, 200, 300 * ms) == 0.0f, "let go, it comes back twice as fast");
        (void)keys.turn(1, 200, 350 * ms);
        check(keys.turn(-1, 200, 360 * ms) < 0.0f, "the other way goes through the middle at once");
        (void)keys.turn(1, 200, 460 * ms);
        check(keys.turn(1, 200, 5000 * ms) <= 0.5f, "after a film or a pause they begin at the middle");
    }
    for (const tc::TouchMode mode : {tc::TouchMode::always, tc::TouchMode::off, tc::TouchMode::automatic}) {
        tc::Settings s = d, back;
        std::string e;
        s.touch = mode, s.touch_size = 135, s.touch_opacity = 25, s.touch_left_handed = true;
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "the controls on the screen read back as written");
    }
    for (unsigned language = 0; language <= std::size(tc::kMenuLanguages); ++language) {
        tc::Settings s = d, back;
        std::string e;
        s.menu_language = language;
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "the menu's language reads back as written");
    }
    check(!error_of("[display]\nmenu_language = klingon\n").empty(), "a language the menu doesn't have");
    check(d.touch == tc::TouchMode::automatic, "the controls on the screen come by themselves");
    check(error_of("[controls]\ntouch_controls = maybe\n") == "line 2: touch_controls is auto, always or off", "an unknown choice of them");
    check(!error_of("[controls]\ntouch_size = 40\n").empty() && !error_of("[controls]\ntouch_opacity = 0\n").empty(), "a size and a strength out of range");
    check(error_of("[controls]\nstick_deadzone = 51\n").rfind("line 2: stick_deadzone is a whole number from 0 to 50", 0) == 0, "a dead zone out of range");
    check(error_of("[display]\ninternal_scale = 9\n").rfind("line 2: internal_scale is a whole number from 1 to 8", 0) == 0, "a scale out of range");
    {
        tc::Settings s;
        std::string e;
        check(tc::parse_settings("[display]\ninternal_scale = auto\nmatch_refresh = false\nvariable_refresh = true\n", s, e) && s.scale == 0 &&
                  !s.match_refresh && s.variable_refresh,
              "auto scale and the refresh switches");
        check(tc::parse_settings("[display]\npreset = desktop\ninternal_scale = 2\n", s, e) && s.scale == 2 &&
                  s.anisotropy == 16 && s.msaa == 4,
              "a preset, then a key that overrides it");
        check(tc::parse_settings("[display]\npreset = desktop\nmsaa = 1\n", s, e) && s.msaa == 1, "msaa overrides the preset's");
        check(tc::parse_settings("[display]\npreset = low-end\n", s, e) && s.msaa == 1, "low-end has no multisampling");
        check(!tc::parse_settings("[display]\npreset = huge\n", s, e) && e.find("presets are") != std::string::npos, "an unknown preset");
        check(tc::parse_settings("[display]\nframe_rate = 60\n", s, e) && s.frame_rate == 60, "frame_rate 60");
        check(tc::parse_settings("[display]\nframe_rate = 30\n", s, e) && s.frame_rate == 0, "frame_rate 30 is the game's own");
        check(tc::parse_settings("[display]\npreset = desktop\n", s, e) && s.frame_rate == tc::kFrameRateDisplay, "desktop draws at the display's rate");
        check(tc::parse_settings("[display]\nframe_rate = 144\n", s, e) && s.frame_rate == 144, "frame_rate 144");
        check(tc::parse_settings("[display]\nframe_rate = unlimited\n", s, e) && s.frame_rate == tc::kFrameRateUnlimited, "frame_rate unlimited");
        check(tc::parse_settings("[display]\nframe_rate = display\n", s, e) && s.frame_rate == tc::kFrameRateDisplay, "frame_rate display");
        check(tc::parse_settings("[display]\npreset = desktop\nframe_rate = original\n", s, e) && s.frame_rate == 0,
              "frame_rate overrides the preset's");
        check(tc::parse_settings("[display]\npreset = low-end\n", s, e) && s.frame_rate == 0, "low-end keeps the game's rate");
        check(!tc::parse_settings("[display]\nframe_rate = 2000\n", s, e) && e.find("frame_rate is original, display") != std::string::npos,
              "a frame rate too high");
        check(!tc::parse_settings("[display]\nframe_rate = 25\n", s, e), "a frame rate below the game's");
        check(tc::frame_rate_text(tc::kFrameRateUnlimited) == "unlimited" && tc::frame_rate_text(165) == "165", "frame rates as written");
    }
    check(error_of("[controls]\nstart = key:F1\n").find("kept for the program") != std::string::npos, "F1 can't be bound");
    check(error_of("[controls]\nstart = key:escape\n").find("kept for the program") != std::string::npos, "nor Escape");
    check(error_of("[controls]\nstart = key:F9\n").find("kept for the program") != std::string::npos, "nor F9 (a capture)");
    {
        tc::Settings s = d;
        s.fullscreen = true, s.monitor = "DELL U2720Q", s.scaling = host::Scaling::integer;
        s.smooth = false, s.look = host::Look::crt, s.scanlines = 80, s.mask = 0, s.scale = 5;
        s.vsync = false, s.gpu = "AMD Radeon RX 6600", s.rumble = false, s.language = 3, s.stereo = false, s.performance_overlay = true;
        s.draw_distance = 16;
        s.anisotropy = 8, s.msaa = 8, s.texture_packs = false, s.dump_textures = true, s.rumble_strength = 40, s.volume = 65, s.mute_unfocused = true;
        s.low_latency = false, s.sound_device = "Speakers (Realtek Audio)", s.aspect_w = 16, s.aspect_h = 10, s.frame_rate = 144;
        s.controls[tc::kCtlL] = {{Binding::kPad, host::kPadLT, {}}, {Binding::kKey, 0, "Left Shift"}, {Binding::kPad, host::kPadTouchpad, {}},
                                    {Binding::kPad, host::kPadP4, {}}};
        s.window_width = 1600, s.window_height = 900, s.window_x = -1200, s.window_y = 40, s.window_maximized = true, s.menu_size = 150;
        s.pause_unfocused = s.pause_on_disconnect = true, s.pause_asleep = false;
        tc::Settings back;
        std::string e;
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "every setting reads back as written");
    }
    check(error_of("[display]\nwindow_x = left\n").find("window_x is center") != std::string::npos &&
              error_of("[display]\nwindow_width = 20\n").find("from 200 to 9999") != std::string::npos, "a window's place and size that aren't");
    {
        tc::Settings s = d;
        check(tc::changed_settings(s) == "none", "the defaults: nothing changed");
        s.msaa = 4, s.sound_device = "Someone's headset", s.window_x = 5;
        check(tc::changed_settings(s) == "msaa = 4, sound_device = (set)", "what changed, without the device's name or the window's place");
    }
    check(error_of("[display]\nlook = vhs\n").find("look is plain or crt") != std::string::npos, "an unknown look");
    check(error_of("[display]\nscanlines = 101\n").find("from 0 to 100") != std::string::npos, "scanlines out of range");
    check(error_of("[console]\nlanguage = 5\n").find("language is 1 (English)") != std::string::npos, "a language not on the disc");
    check(error_of("[console]\nsound = surround\n").find("sound is mono or stereo") != std::string::npos, "a sound mode that isn't");
    check(error_of("[controls]\nrumble = maybe\n").find("rumble is true or false") != std::string::npos, "a boolean that isn't");
    check(error_of("[display]\nanisotropy = 3\n").find("anisotropy is 1, 2, 4, 8 or 16") != std::string::npos, "anisotropy that isn't a power of 2");
    check(error_of("[display]\nanisotropy = 32\n").find("anisotropy is 1, 2, 4, 8 or 16") != std::string::npos &&
              error_of("[display]\nanisotropy = high\n").find("anisotropy is 1, 2, 4, 8 or 16") != std::string::npos,
          "anisotropy out of range or not a number: the same sentence");
    check(error_of("[display]\nmsaa = 3\n").find("msaa is 1, 2, 4 or 8") != std::string::npos, "msaa that isn't a power of 2");
    check(error_of("[display]\nmsaa = 16\n").find("msaa is 1, 2, 4 or 8") != std::string::npos, "msaa beyond 8");
    check(error_of("[display]\nmsaa = 0\n").find("msaa is 1, 2, 4 or 8") != std::string::npos, "msaa of 0");
    check(error_of("[controls]\nvolume = 101\n").find("from 0 to 100") != std::string::npos, "a volume out of range");
    check(error_of("scale = 2\n").rfind("line 1: 'scale' comes before any [section]", 0) == 0, "a setting outside a section");
    check(error_of("[audio]\n").empty() && error_of("[]\n").rfind("line 1: a section is written [name]", 0) == 0,
          "an unknown section is kept; an empty name is a mistake");
    check(error_of("[controls]\na = pad:A\na = pad:B\n").rfind("line 3: 'a' is set twice", 0) == 0, "a control set twice");
    check(error_of("[controls]\r\na = pad:A\r\n").empty(), "Windows line endings");
    check(error_of("\xEF\xBB\xBF[controls]\na = pad:A\n").empty(), "UTF-8 BOM from Windows editors");
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / (std::filesystem::path(QILIN_APP) += std::filesystem::path(u8"_settings_保_é"));
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const tc::Settings s = tc::load_settings(dir);
        check(s.first_start && !tc::load_settings(dir).first_start, "the first start is told from the next");
        check(same(s, d) && std::filesystem::exists(dir / (QILIN_APP ".ini")), "a missing file is written with the defaults");
        tc::Settings changed = s;
        changed.look = host::Look::crt;
        check(tc::save_settings(dir, changed) && tc::load_settings(dir).look == host::Look::crt, "saving, then loading, keeps a change");
        for (unsigned i = 0; i < 12; ++i) {
            changed.volume = i;
            check(tc::save_settings(dir, changed) && tc::load_settings(dir).volume == i, "repeated settings replacement");
        }
        const auto file = tc::settings_file(dir);
        {
            // Unchanged: not written again. Changed by someone else meanwhile: that copy is kept.
            const auto stamp = std::filesystem::last_write_time(file) - std::chrono::hours(1);
            std::filesystem::last_write_time(file, stamp);
            check(tc::save_settings(dir, changed) && std::filesystem::last_write_time(file) == stamp, "nothing changed: the file isn't written");
            auto edited = file;
            edited += ".edited";
            check(!std::filesystem::exists(edited), "nor taken for an edit");
            const std::string by_hand = "[display]\nmsaa = 8\n";
            std::ofstream(file, std::ios::binary) << by_hand;
            changed.volume = 77;
            std::string kept;
            bool missing = false;
            check(tc::save_settings(dir, changed) && qilin::settings_io::read_text(edited, kept, missing) && kept == by_hand &&
                      tc::load_settings(dir).volume == 77,
                  "an edit made while the game runs is kept beside the file");
            std::error_code ec;
            const auto real = dir / "elsewhere.ini";
            std::filesystem::rename(file, real);
            std::filesystem::create_symlink(real, file, ec);  // (Windows: not without the right to)
            if (!ec) {
                changed.volume = 78;
                check(tc::save_settings(dir, changed) && std::filesystem::is_symlink(file) && tc::load_settings(dir).volume == 78,
                      "a settings file that is a link is written where it points");
            }
        }
        std::filesystem::remove(file);
        std::filesystem::create_directory(file);
        std::vector<std::string> problems;
        const auto recovered = tc::load_settings(dir, &problems);
        check(recovered.volume == tc::default_settings().volume && !recovered.save_allowed &&
              !tc::save_settings(dir, recovered) && std::filesystem::is_directory(file),
              "an unreadable settings path uses defaults and remains untouched");
        check(!problems.empty() && problems.front().find(QILIN_APP ".ini") != std::string::npos,
              "the warning names the unreadable file");

        std::filesystem::remove(file);
        const auto defaults = tc::default_settings();
        auto oversized = defaults;
        oversized.sound_device.assign(1024 * 1024, 'a');
        check(tc::save_settings(dir, defaults) && !tc::save_settings(dir, oversized) &&
              tc::load_settings(dir).sound_device == defaults.sound_device,
              "an oversized write leaves existing settings readable");
        // Damaged by a power cut (zeros, or nothing): the settings of the last good start, the damaged file kept aside.
        auto mine = defaults;
        mine.volume = 41, mine.menu_size = 130;
        check(tc::save_settings(dir, mine) && same(tc::load_settings(dir), mine), "a good start");
        const std::string all = tc::settings_text(mine);
        for (const std::string& left : {std::string(500, '\0'), std::string(), all.substr(0, all.find("menu_size") + 5)}) {
            { std::ofstream(file, std::ios::binary) << left; }
            problems.clear();
            check(same(tc::load_settings(dir, &problems), mine) && problems.size() == 1, "a damaged file: the last start's settings, said");
            std::error_code ec;
            check(std::filesystem::file_size(dir / (QILIN_APP ".ini.damaged"), ec) == left.size(), "the damaged file is kept aside");
            check(same(tc::load_settings(dir), mine), "and the file is whole again");
        }
        {   // A short file by hand, its last line without an end: the player's, not a damaged one.
            { std::ofstream(file, std::ios::binary) << "[display]\nmsaa = 4"; }
            check(tc::load_settings(dir).msaa == 4 && tc::load_settings(dir).volume == defaults.volume, "a short file written by hand is read as it is");
            check(tc::save_settings(dir, mine) && same(tc::load_settings(dir), mine), "a good start again");
        }
        {   // The picture's settings back to the defaults: nothing else of the player's.
            auto picked = mine;
            picked.gpu = "A card", picked.monitor = "A display", picked.fullscreen = true, picked.scale = 4, picked.fsr = true, picked.vsync = false;
            tc::default_picture(picked);
            check(picked.scale == 1 && !picked.fsr && picked.vsync && picked.gpu == "A card" && picked.monitor == "A display" && picked.fullscreen && picked.volume == 41 &&
                      picked.menu_size == 130 && picked.controls[0] == mine.controls[0],
                  "the picture's settings go back, the window, the card, the sound and the controls stay");
        }
        std::filesystem::remove_all(dir);
    }
    {
        // A name with a # in it is a comment's start unless the value is in quotes; "" is a quote there.
        tc::Settings s;
        std::string e;
        check(tc::parse_settings("[display]\ngpu = Radeon (#2)\n", s, e) && s.gpu == "Radeon (", "a # outside quotes starts a comment");
        check(tc::parse_settings("[display]\ngpu = \"Radeon (#2)\"   # the second one\nmonitor = \"  LG \"\"27\"\" #1 \"\n", s, e) &&
                  s.gpu == "Radeon (#2)" && s.monitor == "  LG \"27\" #1 ",
              "a quoted value keeps its #, its quotes and its outer spaces");
        check(error_of("[display]\ngpu = \"Radeon #2\n").rfind("line 2: a value that opens with a quote needs its closing quote", 0) == 0,
              "a quote left open");
        check(error_of("[display]\ngpu = \"Radeon\" 2\n").find("unexpected text after the closing quote") != std::string::npos,
              "text after a closing quote");
        // Names from drivers can hold a #, or end in a tab: quoted, so reading doesn't cut or trim them.
        tc::Settings named = d, back;
        named.gpu = "AMD Radeon #2", named.monitor = "Dell\v", named.sound_device = "Speakers #2 (say \"USB\")\t";
        check(tc::parse_settings(tc::settings_text(named), back, e) && same(back, named),
              "names with a #, quotes or white space at their ends read back as written");
    }
    {
        // A mistake leaves nothing behind: the lines before and after it read, and it keeps its default.
        std::vector<std::string> errors;
        const tc::Settings kept = tc::parse_settings_keeping_going(
            "[display]\nlook = crt\nvsync = maybe\nanisotropy = 3\nmsaa = 3\n[nonsense]\nvolume = 3\n[controls]\nvolume = 40\n"
            "a = key:Q, pad:Nope\nb = key:W\n", errors);
        check(kept.look == host::Look::crt && kept.vsync == d.vsync && kept.anisotropy == d.anisotropy && kept.msaa == d.msaa &&
                  kept.volume == 40 && kept.controls[tc::kCtlA] == d.controls[tc::kCtlA] && kept.controls[tc::kCtlB].size() == 1 &&
                  kept.controls[tc::kCtlB][0].key == "W",
              "past its mistakes, every line that reads is kept; the others are the defaults (an unknown section's lines are its own)");
        check(errors.size() == 4 && errors[0].rfind("line 3: vsync is true or false", 0) == 0, "and each mistake is told with its line: four of them");
        check(kept.other_lines.size() == 2 && kept.other_lines[1].second == "volume = 3", "the unknown section is kept, with its line");
        check(error_of("[console]\nlanguage = 9\n").rfind("line 2: language is 1 (English)", 0) == 0, "one sentence for one mistake");
        check(error_of("[display]\nmsaa = 16\n").rfind("line 2: msaa is 1, 2, 4 or 8", 0) == 0, "for msaa too");
        errors.clear();
        const tc::Settings corrected = tc::parse_settings_keeping_going("[controls]\na = bad\na = key:W\n", errors);
        check(errors.size() == 1 && corrected.controls[tc::kCtlA].size() == 1 && corrected.controls[tc::kCtlA][0].key == "W",
              "an invalid binding does not hide a later valid one");
        std::string binary = "[display]\ngpu = Radeon";
        binary.push_back('\0');
        binary += "ignored\n[controls]\nvolume = 67\n";
        check(error_of(binary).starts_with("line 2: a settings line contains a NUL byte"), "NUL in a settings value is rejected with its line");
        const tc::Settings recovered = tc::parse_settings_keeping_going(binary, errors);
        check(recovered.gpu == d.gpu && recovered.volume == 67 && errors.size() == 1, "recovery skips a binary setting and keeps later valid lines");
    }
    {
        // The file with mistakes: the game starts, the file as it was is kept beside it, and a clean one written.
        const std::filesystem::path dir = (std::filesystem::temp_directory_path() / std::filesystem::path(u8"dreamcast_settings_test_設定_bad")).concat("-" + std::to_string(std::random_device{}()));
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const std::string ini = QILIN_APP ".ini";
        const std::string broken = "[display]\nlook = crt\nvsync = maybe\n[controls]\nvolume = 40\nstart = key:F1\n";
        { std::ofstream(dir / ini, std::ios::binary) << broken; }
        const auto outside = dir / "independent.txt";
        { std::ofstream(outside, std::ios::binary) << "independent"; }
        std::error_code link_error;
        std::filesystem::create_hard_link(outside, dir / (ini + ".bad"), link_error);
        std::vector<std::string> problems;
        const tc::Settings kept = tc::load_settings(dir, &problems);
        check(kept.look == host::Look::crt && kept.vsync == d.vsync && kept.volume == 40 &&
                  kept.controls[tc::kCtlStart] == d.controls[tc::kCtlStart],
              "a file with mistakes doesn't stop the start: its good lines are kept");
        check(!problems.empty() && problems[0].find("2 lines") != std::string::npos && problems[0].find(ini + ".bad") != std::string::npos,
              "and the problems are told: two of them");
        const auto recovered = dir / (ini + (link_error ? ".bad" : ".bad.1"));
        check(std::filesystem::exists(recovered) && [&] {
                  std::ifstream in(recovered, std::ios::binary);
                  return std::string(std::istreambuf_iterator<char>(in), {}) == broken;
              }(),
              "the file as it was is kept without replacing an existing recovery copy");
        if (!link_error) {
            std::ifstream in(outside, std::ios::binary);
            check(std::string(std::istreambuf_iterator<char>(in), {}) == "independent", "a replacement recovery file preserves an existing hard link's original");
        }
        std::string e;
        tc::Settings reread;
        check([&] {
                  std::ifstream in(dir / ini, std::ios::binary);
                  return tc::parse_settings(std::string(std::istreambuf_iterator<char>(in), {}), reread, e) && same(reread, kept);
              }(),
              "and <game>.ini is written back clean");
#if defined(_WIN32)
        { std::ofstream(dir / ini, std::ios::binary) << broken; }
        const HANDLE locked = CreateFileW((dir / ini).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(locked != INVALID_HANDLE_VALUE, "fixture cannot replace the open settings file");
        if (locked != INVALID_HANDLE_VALUE) {
            problems.clear();
            tc::load_settings(dir, &problems);
            CloseHandle(locked);
            std::ifstream original(dir / ini, std::ios::binary);
            check(std::string(std::istreambuf_iterator<char>(original), {}) == broken &&
                  problems.size() >= 2 && problems[0].find(ini + ".bad") != std::string::npos &&
                  problems[1].find("could not be repaired on disk") != std::string::npos,
                  "failed repair preserves the original and accurately reports the backup");
        }
#endif
        // A folder nothing can be written in (here: one that isn't there): the defaults, and the game goes on.
        problems.clear();
        const tc::Settings unwritable = tc::load_settings(dir / "no-such-folder", &problems);
        check(same(unwritable, d) && !problems.empty(), "a folder that can't be written: the defaults, without stopping, and said");
        check(!tc::save_settings(dir / "no-such-folder", kept), "and saving there says it failed");
        std::filesystem::remove_all(dir);
    }
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
