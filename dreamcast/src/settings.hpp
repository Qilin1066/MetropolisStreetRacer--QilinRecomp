// The settings file: <game>.ini (QILIN_APP, e.g. toycommander.ini) in the game's data folder
// (host/paths.hpp), as the other Qilin recomps keep theirs: [display],
// [controls] and [console] sections, written with every key and its
// comments the first time the game runs. The settings menu (F1 or Esc in the
// game) changes them and saves them back; the file can be edited by hand
// too. A line that can't be read goes back to its default and is
// reported with its line number (load_settings keeps the file as it was
// beside it); a file that can't be read at all stops the program. (From Punch-Out's, kept in step.)
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "qilin/host/picture.hpp"

namespace dreamcast {

// The Dreamcast controller's controls on port A. The pad's stick and
// triggers also work it in full (their own range); these are what digital
// inputs press: the stick's four ways (all the way) and the triggers (all
// the way in).
enum Control : unsigned {
    kCtlA, kCtlB, kCtlX, kCtlY, kCtlStart, kCtlUp, kCtlDown, kCtlLeft, kCtlRight,
    kCtlStickUp, kCtlStickDown, kCtlStickLeft, kCtlStickRight, kCtlL, kCtlR,
    kCtlMute,  // the program's own: the sound off and on, its volume kept (nothing presses it until the player chooses)
    kCtlScreenshot,  // and a screenshot, as F12 (likewise)
    kControlCount
};
const char* control_name(Control c);   // as the file names it: "stick_up"
const char* control_label(Control c);  // as the menu shows it: "Stick up"

// One input that presses a control.
struct Binding {
    enum Kind { kPad, kKey, kMouse } kind = kPad;
    uint32_t pad = 0;  // kPad: a qilin::host::PadButton bit
    std::string key;   // kKey: the key's name, as SDL names keys ("X", "Space", "Left")
    bool operator==(const Binding& o) const { return kind == o.kind && pad == o.pad && key == o.key; }
};
// As the file writes it ("pad:A", "key:Space", "mouse"), and as the menu
// shows it ("Pad A", "Space", "Mouse").
std::string binding_text(const Binding& b);
std::string binding_label(const Binding& b);
// The pad buttons that can be bound, by the file's names.
const char* pad_button_name(uint32_t bit);  // null if it isn't one
// Settings::window_x and window_y for a window centred on its display (qilin::host::Display::Options).
inline constexpr int kWindowCentered = INT32_MIN;
// Keys kept for the program: Escape and F1 (the menu), F3 (frame times), F9 (a capture for a report), F11 (full screen).
bool key_reserved(const std::string& name);

// frame_rate's choices besides a number of pictures a second: the game's own rate, the display's
// refresh, and as fast as it can draw (vsync, if on, then paces it to the display).
inline constexpr unsigned kFrameRateOriginal = 0, kFrameRateDisplay = 1, kFrameRateUnlimited = 2;
inline constexpr unsigned kFrameRateMax = 1000;
// As the file writes it: "original", "display", "unlimited" or the number.
std::string frame_rate_text(unsigned frame_rate);

// [display] menu_language's names (menu_text.hpp's languages).
inline constexpr const char* kMenuLanguages[] = {"english", "german", "french", "spanish", "italian"};

// The controller drawn on the screen for fingers (touch_controls.hpp): by itself on a phone or tablet
// once it is touched with no controller connected, always, or not at all.
enum class TouchMode : uint8_t { automatic, always, off };
// What the player can move of it, and how far each is from its own place, in thousandths of the screen's width
// (away from the edge its side of the controller is at, so that left-handed mirrors it) and height (up).
enum class TouchPart : uint8_t { R, L, Buttons, Pad, Start, Settings, Count };
inline constexpr const char* kTouchPartNames[size_t(TouchPart::Count)] = {"r", "l", "buttons", "pad", "start", "settings"};
struct TouchOffset {
    int in = 0, up = 0;
    bool operator==(const TouchOffset&) const = default;
};
using TouchPlaces = std::array<TouchOffset, size_t(TouchPart::Count)>;

struct Settings {
    static constexpr unsigned kMenuSizeLeast = 60, kMenuSizeMost = 200;
    static constexpr unsigned kTouchSizeLeast = 50, kTouchSizeMost = 150, kTouchOpacityLeast = 10;
    // [display]
    std::shared_ptr<const Settings> enhanced_display;  // set only during Original comparison
    bool fullscreen = false;          // borderless, at the desktop's mode (F11 or Alt+Enter switch it)
    std::string monitor;              // the display's name (empty: the main one)
    // The picture's shape, width:height (aspect = W:H, 4:3 to 4:1): the game's world is widened to
    // it and the window letterboxes or pillarboxes it. 0:0 (auto): the window's own shape, any.
    unsigned aspect_w = 0, aspect_h = 0;
    qilin::host::Scaling scaling = qilin::host::Scaling::fit;
    bool smooth = true;               // bilinear; off: nearest pixel
    qilin::host::Look look = qilin::host::Look::plain;
    unsigned scanlines = 60;          // CRT: the gaps between raster lines, 0-100 (percent dark)
    unsigned mask = 30;               // CRT: the phosphor stripes, 0-100
    unsigned scale = 1;               // internal_scale: 1-8x the console's 640x480; 0: auto (the screen's height)
    unsigned draw_distance = 1;      // render-distance multiplier in games that support it
    unsigned anisotropy = 1;          // filtered textures' filtering: 1 (the console's), 2, 4, 8 or 16
    unsigned msaa = 1;                // multisampling, samples a pixel: 1 (none, the console's), 2, 4 or 8
    bool texture_packs = true;        // draw the replacements in textures/load in the data folder
    bool dump_textures = false;       // save every texture to textures/dump in the data folder
    bool smaa = false;                // SMAA 1x on the picture (antialiasing = smaa)
    bool fsr = false;                 // AMD FSR 1 where the picture is shown larger than drawn, not at whole multiples
    unsigned sharpness = 80;          // FSR's sharpening, 0-100
    // The finished picture's colours, percent: at 100, and with no aid, they are the game's to the bit.
    unsigned brightness = 100, contrast = 100, gamma = 100, saturation = 100;
    qilin::host::ColourAid colour_aid = qilin::host::ColourAid::none;  // for eyes that tell red, green or blue apart less well
    unsigned colour_aid_strength = 100;
    bool vsync = true;                // at the display's refresh (no tearing); off: the lowest latency
    bool low_latency = true;          // with vsync: at most one finished picture waiting for the display
    unsigned frame_rate = 0;          // where the game offers it: kFrameRate* below, or pictures a second (31-1000)
    std::string gpu;                  // the graphics device's name (empty: the best one)
    bool performance_overlay = false; // frame rate, 1% and 0.1% lows and frame times in a corner (F3 switches it)
    bool match_refresh = true;        // fullscreen: a refresh that's a multiple of 60 Hz when the desktop's isn't
    bool variable_refresh = false;    // a G-Sync/FreeSync/VRR display: no mode switch, no locking to the refresh
    bool ease_off = false;            // a phone or tablet that is hot or saves its battery, a computer on its battery: the game's own frame rate, no extras on the picture
    // The window as last left, not full screen: its size (0: 1280x960) and place.
    unsigned window_width = 0, window_height = 0;
    int window_x = kWindowCentered, window_y = kWindowCentered;
    bool window_maximized = false;
    unsigned menu_language = 0;       // the settings menu's own words: 0 the system's language, else 1 + its place in kMenuLanguages
    unsigned menu_size = 100;         // this menu's text and controls, percent (kMenuSizeLeast to kMenuSizeMost)
#if defined(__ANDROID__)
    bool pause_unfocused = true;      // parked while another app has the focus (split screen, the notifications, a call's screen)
#else
    bool pause_unfocused = false;     // parked while another window has the focus
#endif
    bool pause_asleep = true;         // the menu open when the computer wakes
    // [controls]
    bool pause_on_disconnect = false;  // the menu opens when a controller that plays goes away
    bool rumble = true;  // the Jump Pack's rumble on the controller
    unsigned rumble_strength = 100;  // how strong, in percent
    unsigned stick_deadzone = 0;     // a pad's left stick: this much of its travel from the centre reads as the centre, 0-50 percent
    unsigned trigger_deadzone = 0;   // a pad's triggers: this much of their travel reads as let go, 0-50 percent
    unsigned steering_curve = 0;     // the stick's way left and right is finer about the middle: 0 (even, the game's own) to 100 percent
    bool gradual_steering = false;   // keys and buttons move the stick to a side over a moment, not at once
    TouchMode touch = TouchMode::automatic;
    unsigned touch_size = 100, touch_opacity = 60;  // percent: its size, and how solid it is
    bool touch_left_handed = false;  // steered on the right
    TouchPlaces touch_places{};      // moved by the player
    bool tilt_steering = false;      // a phone or tablet steers by being turned like a wheel
    unsigned tilt_lock = 35;         // the turn that is full lock: 15-60 degrees
    bool touch_feel = false;         // a short tick of the phone's motor at each press
    bool phone_rumble = false;       // with no controller connected, the phone's own motor plays the rumble
    unsigned volume = 100;           // the sound's, in percent
    bool mute_unfocused = false;     // silent while another window has the keyboard
    bool muted = false;              // silent until it is switched back; the volume stays as it is
    bool sound_mono = false;         // both sides the same, mixed (one ear, one loudspeaker)
    int sound_balance = 0;           // -100 (left alone) to 100 (right alone)
    bool night_mode = false;         // quiet things louder, loud ones held down
    std::string sound_device;        // the playback device by name (empty: the system's default), from the next start
    std::vector<Binding> controls[kControlCount];
    // [console]: what the game reads as the Dreamcast's own settings
    unsigned language = 1;  // 1 English, 2 German, 3 French, 4 Spanish (the disc's)
    bool stereo = true;     // false: mono

    // Lines the file had that this version doesn't know (a later version's settings, an unknown
    // [section] with its lines): (section, the line as written), written back in their sections.
    std::vector<std::pair<std::string, std::string>> other_lines;

    // Session state, never written to the INI. A failed recovery must not
    // let a later menu save or autosave discard the original file.
    bool save_allowed = true;
    // No settings file was there: the game's first start.
    bool first_start = false;
};

Settings default_settings();
// A stick's position (x, y each -1 to 1) with the dead zone taken out: inside `percent` of its
// travel from the centre it reads as the centre, and beyond, the rest of its travel is spread
// over the whole range again, in the direction it points.
void apply_stick_deadzone(float& x, float& y, unsigned percent);
// A trigger's travel (0 to 1) with its dead zone taken out: the rest of it is spread over the whole range.
float apply_trigger_deadzone(float travel, unsigned percent);
// The stick's place left and right (-1 to 1), moved less about the middle; the ends stay the ends.
float apply_steering_curve(float x, unsigned percent);
// Where the stick is after `seconds`, pushed by keys from `from` towards `to` (-1, 0 or 1): a third of a second from
// the middle to a side, back to the middle in half that.
float steer_gradually(float from, int to, double seconds);
void set_original_display(Settings& s, bool original);
// The picture's settings as a new file has them; the window, the display and the graphics device stay.
void default_picture(Settings& s);
// The picture's quality in one step: what a weak, a usual and a strong graphics card manage. The window, the
// aspect ratio, the look and the colours stay. The internal resolution counts from the next start.
enum class PicturePreset : uint8_t { light, balanced, best };
void set_picture_preset(Settings& s, PicturePreset preset);
// A press shows as soon as the computer can: no vsync, at most one picture waiting.
void least_delay(Settings& s);
// The settings as they count while a phone or tablet is hot or saves its battery (ease_off).
Settings eased(const Settings& s);
// touch_places as the file writes it ("default", or "r -20 35, pad 0 10"); false for a text that isn't that.
std::string touch_places_text(const TouchPlaces& places);
bool parse_touch_places(const std::string& text, TouchPlaces& places);
// The picture as the display takes it.
qilin::host::Picture picture_of(const Settings& s);
// The shape the picture is drawn at, width / height: the setting's, or with aspect = auto the
// screen's own (`screen`, the window's or the headless target's width / height).
float aspect_ratio(const Settings& s, float screen);

// Read settings from text. On a problem: false, with `error` saying what
// and where ("line 12: ...").
bool parse_settings(const std::string& text, Settings& out, std::string& error);

// The same, past its mistakes: every line that reads is taken, each that
// doesn't is said in `errors` ("line 12: ...") and left at its default.
Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors);

// The file's text for the given settings, with comments explaining each part.
std::string settings_text(const Settings& s);

// <game>.ini in `folder`: read it, or write the defaults there if it's
// missing. A file with mistakes doesn't stop the program: the lines that read
// are kept, the file as it was is copied to <game>.ini.bad and written again
// clean, and what went wrong is added to `problems` (for the player; the
// game's messages have it all). A file that reads whole is kept as <game>.ini.last;
// one a power cut left empty, cut short or full of zeros is put aside as <game>.ini.damaged
// and that one read in its place. Nor does a folder that can't be written.
Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems = nullptr);
// Write it back (through a temporary file, so a failure leaves the old one);
// false if it can't be written. A file that has it all already isn't touched (a folder kept in
// step with another computer sent it anew at each visit to the menu); one somebody else changed
// since it was read here is kept beside it as <game>.ini.edited; one that is a link is written
// where it points. (From Road Rage's.)
bool save_settings(const std::filesystem::path& folder, const Settings& s);
// save_settings on the file writer's thread (qilin/host/file_writer.hpp), for the saves made in play (F3,
// F11, the menu closing, the game's sound option): on the thread that draws and presents, the write's sync
// to the disk stopped the picture. A newer one asked before it begins is written in its place. `failed`
// (if given) runs on the writer's thread when it can't be written. A save that must be on the disk before
// what follows (a restore asked for) waits: qilin::host::file_writer().wait(), then save_settings.
void save_settings_soon(const std::filesystem::path& folder, const Settings& s, std::function<void()> failed = {});
// The settings that aren't the defaults', on one line for the log and reports: "msaa = 4, vsync =
// false", or "none". Names of the player's own devices are left out ("(set)"), the window's place too.
std::string changed_settings(const Settings& s);
std::filesystem::path settings_file(const std::filesystem::path& folder);

}  // namespace dreamcast
