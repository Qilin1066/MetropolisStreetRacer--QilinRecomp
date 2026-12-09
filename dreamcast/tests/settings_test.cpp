// The settings file (dreamcast/src/settings.cpp): what it writes reads
// back the same, edits are read, and mistakes are reported with their line.
// (From Punch-Out's.)
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <stdexcept>
#include <vector>

#include "qilin/host/pad.hpp"
#include "settings.hpp"
#include "video_options.hpp"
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
    if (a.scale != b.scale || a.preset != b.preset || a.fullscreen != b.fullscreen || a.monitor != b.monitor || a.scaling != b.scaling ||
        a.smooth != b.smooth || a.look != b.look || a.scanlines != b.scanlines || a.mask != b.mask || a.vsync != b.vsync || a.gpu != b.gpu ||
        a.performance_overlay != b.performance_overlay || a.match_refresh != b.match_refresh || a.variable_refresh != b.variable_refresh ||
        a.rumble != b.rumble || a.language != b.language || a.stereo != b.stereo || a.anisotropy != b.anisotropy || a.msaa != b.msaa ||
        a.texture_packs != b.texture_packs || a.dump_textures != b.dump_textures ||
        a.rumble_strength != b.rumble_strength || a.volume != b.volume || a.mute_unfocused != b.mute_unfocused ||
        a.sound_device != b.sound_device || a.stick_deadzone != b.stick_deadzone)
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
    using namespace dreamcast::video;
    const auto repeat = press_timing("0-18446744073709551615/20");
    check(repeat && repeat->active(8) && !repeat->active(19) && repeat->active(UINT64_MAX - 15), "a full-width repeat stays bounded");
    const auto held = press_timing("18446744073709551614+4");
    check(held && held->active(UINT64_MAX) && !held->active(0), "a hold cannot wrap to frame zero");
    check(!press_timing("10-1/20") && !press_timing("18446744073709551616") && !press_timing("1+0"), "invalid scripted input is rejected");
    const auto screen = screen_size("1280x960");
    check(screen && screen->width == 1280 && screen->height == 960, "read the complete headless screen size");
    check(!screen_size("1280x960extra") && !screen_size("4294967424x960") && !screen_size("1280x+960"),
          "reject a malformed or overflowing headless screen size");
    check(render_scale("8") == 8u && !render_scale("2x") && !render_scale("-1") && !render_scale("4294967298"),
          "read the render scale without accepting trailing text or wrapping");
    check(!capture_options("shots,-1", true) && !capture_options("shots,12x", false) &&
              !capture_options("shots,18446744073709551616", true) && !capture_options(",10", false),
          "reject an invalid screenshot interval or folder");
    const auto capture = capture_options("shots,2,10-20", true);
    check(capture && capture->folder == "shots" && capture->every == 2 && capture->first == 10 && capture->last == 20,
          "read the complete screenshot range");
    check(!capture_options("shots,2,10-20", false) && !capture_options("shots,2,-20", true) &&
              !capture_options("shots,2,10-", true) && !capture_options("shots,2,20-10", true),
          "reject unavailable, incomplete or reversed screenshot ranges");
    using tc::Binding;
    namespace host = qilin::host;
    const tc::Settings d = tc::default_settings();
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
    check(error_of("[controls]\njump = pad:A\n").rfind("line 2: 'jump' isn't a control", 0) == 0, "an unknown control is reported with its line");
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
    }
    check(error_of("[controls]\nstick_deadzone = 51\n").rfind("line 2: stick_deadzone is a whole number from 0 to 50", 0) == 0, "a dead zone out of range");
    check(error_of("[display]\ninternal_scale = 9\n").rfind("line 2: internal_scale is a whole number from 1 to 8", 0) == 0, "a scale out of range");
    {
        tc::Settings s;
        std::string e;
        check(tc::parse_settings("[display]\ninternal_scale = auto\nmatch_refresh = false\nvariable_refresh = true\n", s, e) && s.scale == 0 &&
                  !s.match_refresh && s.variable_refresh,
              "auto scale and the refresh switches");
        check(tc::parse_settings("[display]\npreset = desktop\ninternal_scale = 2\n", s, e) && s.scale == 2 && s.preset == "desktop" &&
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
        s.preset = "desktop", s.fullscreen = true, s.monitor = "DELL U2720Q", s.scaling = host::Scaling::integer;
        s.smooth = false, s.look = host::Look::crt, s.scanlines = 80, s.mask = 0, s.scale = 5;
        s.vsync = false, s.gpu = "AMD Radeon RX 6600", s.rumble = false, s.language = 3, s.stereo = false, s.performance_overlay = true;
        s.anisotropy = 8, s.msaa = 8, s.texture_packs = false, s.dump_textures = true, s.rumble_strength = 40, s.volume = 65, s.mute_unfocused = true;
        s.controls[tc::kCtlL] = {{Binding::kPad, host::kPadLT, {}}, {Binding::kKey, 0, "Left Shift"}};
        tc::Settings back;
        std::string e;
        check(tc::parse_settings(tc::settings_text(s), back, e) && same(back, s), "every setting reads back as written");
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
    check(error_of("[audio]\n").rfind("line 1: there's no section [audio]", 0) == 0, "an unknown section");
    check(error_of("[controls]\na = pad:A\na = pad:B\n").rfind("line 3: 'a' is set twice", 0) == 0, "a control set twice");
    check(error_of("[controls]\r\na = pad:A\r\n").empty(), "Windows line endings");
    check(error_of("\xEF\xBB\xBF[controls]\na = pad:A\n").empty(), "UTF-8 BOM from Windows editors");
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::filesystem::path(u8"msr_settings_保_é");
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const tc::Settings s = tc::load_settings(dir);
        check(same(s, d) && std::filesystem::exists(dir / (QILIN_APP ".ini")), "a missing file is written with the defaults");
        tc::Settings changed = s;
        changed.look = host::Look::crt;
        check(tc::save_settings(dir, changed) && tc::load_settings(dir).look == host::Look::crt, "saving, then loading, keeps a change");
        for (unsigned i = 0; i < 12; ++i) {
            changed.volume = i;
            check(tc::save_settings(dir, changed) && tc::load_settings(dir).volume == i, "repeated settings replacement");
        }
        const auto file = tc::settings_file(dir);
        std::filesystem::remove(file);
        std::filesystem::create_directory(file);
        bool refused = false;
        std::string why;
        try { (void)tc::load_settings(dir); } catch (const std::runtime_error& error) { refused = true, why = error.what(); }
        check(refused && std::filesystem::is_directory(file), "unreadable existing settings are not replaced with defaults");
        check(why.find(QILIN_APP ".ini") != std::string::npos, "and the error names the file");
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
              "past its mistakes, every line that reads is kept; the others (and a whole unknown section) are the defaults");
        check(errors.size() == 5 && errors[0].rfind("line 3: vsync is true or false", 0) == 0, "and each mistake is told with its line: five of them");
        check(error_of("[console]\nlanguage = 9\n").rfind("line 2: language is 1 (English)", 0) == 0, "one sentence for one mistake");
        check(error_of("[display]\nmsaa = 16\n").rfind("line 2: msaa is 1, 2, 4 or 8", 0) == 0, "for msaa too");
        errors.clear();
        const tc::Settings corrected = tc::parse_settings_keeping_going("[controls]\na = bad\na = key:W\n", errors);
        check(errors.size() == 1 && corrected.controls[tc::kCtlA].size() == 1 && corrected.controls[tc::kCtlA][0].key == "W",
              "an invalid binding does not hide a later valid one");
    }
    {
        // The file with mistakes: the game starts, the file as it was is kept beside it, and a clean one written.
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::filesystem::path(u8"dreamcast_settings_test_設定_bad");
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const std::string ini = QILIN_APP ".ini";
        const std::string broken = "[display]\nlook = crt\nvsync = maybe\n[controls]\nvolume = 40\nstart = key:F1\n";
        { std::ofstream(dir / ini, std::ios::binary) << broken; }
        std::vector<std::string> problems;
        const tc::Settings kept = tc::load_settings(dir, &problems);
        check(kept.look == host::Look::crt && kept.vsync == d.vsync && kept.volume == 40 &&
                  kept.controls[tc::kCtlStart] == d.controls[tc::kCtlStart],
              "a file with mistakes doesn't stop the start: its good lines are kept");
        check(!problems.empty() && problems[0].find("2 lines") != std::string::npos && problems[0].find(ini + ".bad") != std::string::npos,
              "and the problems are told: two of them");
        check(std::filesystem::exists(dir / (ini + ".bad")) && [&] {
                  std::ifstream in(dir / (ini + ".bad"), std::ios::binary);
                  return std::string(std::istreambuf_iterator<char>(in), {}) == broken;
              }(),
              "the file as it was is kept as <game>.ini.bad");
        std::string e;
        tc::Settings reread;
        check([&] {
                  std::ifstream in(dir / ini, std::ios::binary);
                  return tc::parse_settings(std::string(std::istreambuf_iterator<char>(in), {}), reread, e) && same(reread, kept);
              }(),
              "and <game>.ini is written back clean");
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
