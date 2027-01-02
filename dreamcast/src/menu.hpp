// The settings menu over the game, as the other Qilin recomps have it (from
// Punch-Out's, kept in step): F1 or Escape (a controller: Back and Start
// together) open and close it. It has Controls, Display and Game pages;
// while it's open the game is paused (video.hpp: the guest parks at a
// vertical blank and its clock stops), and closing it saves the settings. A
// hint says how to open it for the first seconds of a run.
//
// Controls are set by pressing them: Add on a control's row, then the key,
// the pad's button or a click. The picture's settings show at once
// (Look at the picture hides the menu until any key or button); the
// graphics device waits for the next start.
//
// F12 saves the picture as a PNG in the data folder's screenshots/ (unless F12 is a control).
// F3 switches the frame times, top left. F9 captures the next frames shown
// for a report: the pictures as PNG, the log and the settings, in one tar in
// the data folder's captures/ (from Mario Kart: Double Dash!!'s and Ridge
// Racer 7's).
//
// Dear ImGui (MIT) with its SDL3 backend for input and its Vulkan backend
// drawing over the picture (display.hpp's overlay). Everything here runs on
// the main thread, but for the files it writes in play (the settings, F9's
// capture): those go to the file writer's thread (qilin/host/file_writer.hpp).
// Runtime code: no std::format.
#pragma once

#include "qilin/host/menu_shortcut.hpp"
#include "qilin/host/menu_preview_input.hpp"
#include "banner.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "qilin/host/display.hpp"
#include "menu_touch.hpp"
#include "save_history.hpp"
#include "settings.hpp"
#include "touch_controls.hpp"

struct ImDrawList;
struct ImFont;
union SDL_Event;

// A phone or tablet: the menu leaves out what only a computer has (a window, monitors and their refresh
// rates, other windows). dreamcast_menu_layout_phone_test sets it on a computer.
#if (defined(__ANDROID__) || defined(QILIN_IOS)) && !defined(QILIN_MENU_HANDHELD)
#define QILIN_MENU_HANDHELD 1
#endif

namespace dreamcast {

enum class ControlNote { none, gas, brake, gears, reverse, horn, view };

class Menu {
public:
    // Without a window there is no menu (ok() is false); the game runs as before.
    Menu(qilin::host::Display& display, Settings& settings, std::filesystem::path folder);
    ~Menu();
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    bool ok() const { return ok_; }
    // Open and showing: the main loop shows the paused picture under it
    // (present_again) and gives the game no input.
    bool is_open() const { return open_; }
    // Once per pass of the main loop, after the display's poll: opens once
    // the game has parked, builds the menu's (or the hint's) drawing.
    void tick();
    bool quit_requested() const { return quit_; }
    void quit_refused() { quit_ = false; }  // (a save the disk doesn't take: said first, video.cpp)
    // Said in the hint's place for a while, and in the menu (the settings file's mistakes at start).
    void notify(const std::string& text, uint64_t ms = 20000);
    // Why the game stands still, beside that until the next call; "": it goes on.
    void pause_note(const std::string& why) { banner_.pause(why); }
    // Opens the menu for the player, saying why (the game parks at its next vertical blank).
    void open_for(const std::string& why);
    // The disc image can't be read: the menu opens with that question over it. "Try again" closes it.
    void ask_about_disc();
    // A port can register one game-specific settings tab before opening the window.
    static void set_extra_tab(const char* title, void (*draw)());
    // What a control does in the game at hand, said beneath its name on the Controls page.
    static void set_control_note(Control control, ControlNote does);
    static bool driving_game();  // R is the gas (set_control_note)
    // A game with a choice of frame rates, but another release's disc, in whose program the port didn't find them: the
    // Display page says so.
    static void explain_frame_rate(bool unknown);
    void set_restore_note(const std::string& text) { restore_note_ = text; }
    // Whether the controls changed since the last call (the main loop's
    // table of them is rebuilt).
    bool take_controls_changed();
    // "Reload texture packs" was pressed since the last call.
    bool take_reload_textures();
    // The memory card's screen (48 x 32 dots, a bit each from the top left), as the game last wrote it.
    void set_card_screen(const std::array<uint8_t, 192>& dots) { card_dots_ = dots, card_written_ = true; }
    // The picture as last shown, into screenshots/ (F12, and the control of that name).
    void screenshot();
    // "Hear it" was pressed since the last call.
    bool take_sound_test() { return std::exchange(sound_test_, false); }
    // The game has parked (or is running again).
    void set_parked(bool parked) { parked_ = parked; }
    // Asked to open: the game should park (video.cpp), then tick() opens it.
    bool wants_pause() const { return opening_ || open_; }
    // A controller's buttons (qilin::host::kPad*) as the game may see them: Back
    // and Start held back while they may be the menu's shortcut (menu_shortcut.hpp).
    uint32_t game_pad_buttons(uint32_t controller, uint32_t buttons);
    // What the fingers on the controls drawn on the screen press (port A's: video.cpp).
    // One came down on them since the last call (for a tick of the phone's motor).
    bool take_touch_press() { return touch_.take_press(); }
    // Open, and nothing in it changing: it needn't be drawn again just now (it is a few times a second all the same).
    bool resting() const;
    TouchState touch_state() const { return open_ || opening_ ? TouchState{} : touch_.state(); }
    // The internal resolution that fills the screen the window is on.
    void set_screens_scale(unsigned scale) { screens_scale_ = scale; }  // what "Auto" comes to
    // The game can be drawn at other frame rates (game::frame_rate_choice): the Display page
    // offers the frame rate.
    void offer_frame_rates(bool offer) { frame_rates_ = offer; }
    void offer_draw_distance() { draw_distance_ = true; }
    // Which languages the disc has (bit 1 English to bit 4 Spanish, as the settings number them):
    // the Game page offers the choice where there is more than one.
    void offer_languages(unsigned bits) { languages_ = bits; }
    // The game widens its world to the screen (game::widen_to): the Display page offers the
    // aspect ratio, with a line of the game's own under it (where its HUD goes, say).
    void offer_aspect(std::string note) { aspect_ = true, aspect_note_ = std::move(note); }
    // Lines under the frame-time graph (where the time goes), from the main loop.
    void set_frame_details(std::vector<std::string> lines) { frame_details_ = std::move(lines); }
    bool frame_times_shown() const;
    // F9's capture for a report (captures/capture-<date>-<time>.tar in the
    // data folder: the next frames as PNG, the log so far, the settings and
    // what the program knows of the machine). The source gives the game's
    // last picture as RGBA8, or false when there is none yet; the main loop
    // calls frame_shown() after each new one is shown.
    void set_frame_source(std::function<bool(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height)> source) {
        frame_source_ = std::move(source);
    }
    void frame_shown();

    void finish_pending_capture();
    // Closes the menu, saving its settings when it was open (also when the window closes under it).
    void close();

private:
    void begin_visit();
    friend struct MenuLayoutTest;  // (tests/menu_layout_test.cpp draws its pages)
    qilin::MenuShortcut menu_shortcut_;
    qilin::MenuPreviewInput preview_input_;
    bool handle(const void* sdl_event);
    void toggle();
    // Fingers: the controller drawn on the screen (touch_controls.hpp), and the menu itself (menu_touch.hpp).
    bool finger(const SDL_Event& e);
    bool controller_connected() const;
    void place_touch();         // the layout for the window as it is now
    bool update_touch();        // once a picture: whether any of it shows
    void menu_finger_input();   // the menu's finger to ImGui, before its frame
    void menu_finger_scroll();  // and what it scrolls, in it
    float touch_word_size(const std::string& word, float most, float wide) const;
    void draw_touch(ImDrawList* to, const TouchLayout& l, bool whole) const;
    void touch_settings();
    bool small_button(const char* label) const;  // a table's; larger where a finger works the menu
    void settings_not_saved();
    void save_soon();             // the settings, on the file writer's thread
    void copy_saves_out();
    void take_written_files();   // what the writer said since: a failed settings save, where F9's capture went
    void draw_menu();
    void controls_page();
    void display_page();
    void game_page();
    void draw_hint();
    void say_at_foot(const char* words, const char* more = "") const;
    void draw_frame_times();
    void draw_card_screen();
    void steering_settings();
    void begin_capture(int control);
    void end_capture(uint32_t release_buttons);
    bool capture_ready();
    void bind(const Binding& b);
    bool take_capture_frame();
    void finish_capture(bool exiting = false);
    void note_activity(const SDL_Event& e);  // for resting()
    void test_controllers();
    void picture_colours();
    enum class Drag { down, move, up };
    static constexpr uint64_t kMouseFinger = ~uint64_t(0);
    bool move_touch(Drag drag, uint64_t id, float x, float y);  // while the controls are being moved
    bool key_bound(const char* name) const;
    std::string report_details() const;
    void open_data_folder();

    qilin::host::Display& display_;
    Settings& s_;
    std::filesystem::path folder_;
    bool ok_ = false, opening_ = false, open_ = false, quit_ = false, close_asked_ = false;
    bool sdl_backend_ = false, vulkan_backend_ = false, parked_ = false;
    bool hint_ = false, drawn_ = false, peek_ = false, controls_changed_ = false, reload_textures_ = false, sound_test_ = false;
    bool disc_question_ = false;  // (until the menu closes)
    bool focus_next_ = false;  // focus the settings window at the next draw (each visit's first)
    float dpi_ = 1.0f;
    unsigned sized_ = 100;       // Settings::menu_size as the style has it
    uint64_t rumble_until_ = 0;  // "Try it" (SDL ticks)
    std::vector<std::string> frame_details_;
    uint64_t hint_until_ = 0;  // SDL ticks (ms)
    Banner banner_;            // said in the hint's place (notify, pause_note)
    struct TouchPicture {  // what the controls look like: drawn again only as it changes
        TouchLayout layout;
        TouchControls::Show show = TouchControls::Show::None;
        TouchControls::Stick stick;
        uint32_t pressed = 0;
        uint16_t pad = 0;
        float lt = 0, rt = 0;
        unsigned opacity = 0;
        bool operator==(const TouchPicture&) const = default;
    };
    TouchControls touch_;
    TouchPicture touch_drawn_;
    ImFont* touch_font_ = nullptr;  // sharp at any size
    MenuTouch menu_touch_;
    MenuTouch::Step menu_step_;
    unsigned scroll_window_ = 0;    // the ImGui window the finger scrolls (its id; 0: none yet)
#if defined(QILIN_MENU_HANDHELD)
    const bool touch_device_ = true;
#else
    const bool touch_device_ = false;
#endif
    bool touch_last_ = false;       // the player's last input was a finger's
    bool finger_menu_ = false;      // the menu was opened by one: laid out for fingers until it closes
    bool finger_sized_ = false;     // the style is
    uint64_t touch_try_until_ = 0;  // the controls shown over the menu while their settings change
    // "Move them": the menu away, and a finger drags each to where the player wants it.
    struct Moving {
        bool on = false;
        TouchPart part = TouchPart::Count;
        uint64_t finger = 0;
        float x = 0, y = 0;  // where it came down
        TouchOffset from;
    } moving_;
    bool testing_ = false;   // the controller test had the controllers in the last frame
    bool end_test_ = false;  // it closes when next drawn
    uint64_t test_held_since_ = 0;  // its B, held to end it
    // resting(): when something last happened, when it was last drawn, the sticks held away from their middle, and
    // whether something on the page moves by itself (the controllers' test).
    uint64_t active_until_ = 0, drawn_at_ = 0;
    std::set<std::pair<uint32_t, uint8_t>> axes_held_;
    bool live_ = false;
    // Setting a control by pressing it.
    int capture_ = -1;          // the Control being set, or -1
    uint64_t capture_until_ = 0;
    uint32_t capture_held_ = 0;  // held inputs to ignore during capture, or wait for after it
    bool wait_release_ = false;  // after a pad button was taken: gamepad navigation back once it's let go
    bool history_loaded_ = false;
    std::vector<SaveBackup> save_history_;
    // Asked of the disk on the file writer's thread: a drive asleep or a slow network folder doesn't hold the menu.
    void ask_saves(bool history);
    unsigned saves_asked_ = 0;  // only the newest answer counts
    bool history_waiting_ = false;  // asked for, not answered yet: an empty list doesn't say there are none
    std::vector<std::string> refused_pads_;  // controllers this account may not read (Linux)
    uint64_t refused_asked_ = 0;
    std::string about_note_;     // said under the About page's buttons
    std::string note_;           // said under the table (what moved where)
    bool restore_pending_ = false;
    std::string restore_note_;   // said under the previous saves (why a restore wasn't done)
    std::vector<std::string> sound_devices_;  // the playback devices, as the list last opened
    unsigned screens_scale_ = 1;
    std::array<uint8_t, 192> card_dots_{};
    bool card_written_ = false;
    bool frame_rates_ = false, draw_distance_ = false;
    unsigned languages_ = 0x1E;  // offer_languages
    bool aspect_ = false;
    std::string aspect_note_;
    // F9: the frames still to take, and those taken (PNG); where the capture
    // went is said as notify() says things.
    std::function<bool(std::vector<uint8_t>&, uint32_t&, uint32_t&)> frame_source_;
    unsigned frames_wanted_ = 0;
    std::vector<std::shared_ptr<std::vector<uint8_t>>> frames_;  // (filled on the file writer's thread)
    // When F9 was pressed, and the frames shown by then: with no new frame a
    // second later (the game stuck), the picture as it is, once.
    uint64_t capture_last_frame_ms_ = 0, capture_last_picture_ms_ = 0, frames_shown_ = 0;
    bool capture_stuck_ = false;
    // Set by the file writer's thread (it may outlive the menu): a settings save failed; F9's banner.
    std::shared_ptr<std::atomic<bool>> settings_failed_ = std::make_shared<std::atomic<bool>>(false);
    struct Written {
        std::mutex m;
        std::optional<std::string> capture_banner;
        unsigned saves_asked = 0;  // which question the two below answer
        std::optional<bool> restore_pending;
        std::optional<std::vector<SaveBackup>> save_history;
    };
    std::shared_ptr<Written> written_ = std::make_shared<Written>();
};

}  // namespace dreamcast
