// The controls drawn on the screen while the intro plays (dreamcast/src/video.cpp's show, called by msr/src/movie.cpp):
// they are there from its first picture, and a press of one skips it (GitHub issue 16). The game draws nothing and has
// no vertical blanks yet, so nothing else looks after them then. No window and no graphics card: the display and the
// menu below stand in for the program's, as far as video.cpp asks them.
#include "../../dreamcast/src/video.cpp"

#include <cstdio>

#include "game.hpp"
#include "../src/kept_clock.hpp"

namespace dreamcast {
struct MenuLayoutTest {  // (the menu's friend)
    static TouchControls& touch(Menu& menu) { return menu.touch_; }
};
}  // namespace dreamcast

namespace {
int g_failures = 0;
int g_ticks = 0;  // the menu's
int g_shown = 0;  // the film's pictures
int g_away = 0;   // turns another window still has the focus for
int g_again = 0;  // the last picture shown again, the game's time stopped
dreamcast::TouchControls::Show g_show_then{};  // the controls as the last of them was shown

void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++g_failures;
}
}  // namespace

// The host's display.
namespace qilin::host {
struct Display::Impl {
    Gpu gpu;
    std::string name;
};
Display::Display(const Options&) : impl_(std::make_unique<Impl>()) {}
Display::~Display() = default;
void Display::present(uint32_t, uint32_t, const uint8_t*, float, uint32_t) {
    ++g_shown;
    g_show_then = dreamcast::MenuLayoutTest::touch(*dreamcast::video::g_menu).show();
}
bool Display::present_image(VkImage, VkImageView, uint32_t, uint32_t, float, uint32_t, bool, uint64_t) { return true; }
void Display::present_again(bool) {
    if (dreamcast::guest_clock_paused()) ++g_again;
    if (g_away) --g_away;
}
bool Display::poll() { return true; }
bool Display::stay_open() { return false; }
uint32_t Display::buttons() const { return 0; }
bool Display::key_down(int) const { return false; }
int Display::key_code(const char*) const { return 0; }
Display::PadState Display::pad_state(unsigned) const { return {}; }
void Display::leave_pads() {}
void Display::read_tilt(bool) {}
float Display::device_tilt() const { return 0; }
std::vector<Display::Controller> Display::controllers() const { return {}; }
void Display::set_stick_deadzone(unsigned) {}
bool Display::focused() const { return g_away == 0; }
bool Display::in_background() const { return false; }
bool Display::take_low_memory() { return false; }
void Display::wait_for_gameplay_release() {}
bool Display::gameplay_input_blocked() const { return false; }
void Display::set_background_step(std::function<void()>) {}
void Display::set_live_resize(std::function<void()>) {}
Display::CardWait Display::wait_for_card(const std::function<bool(unsigned)>&) { return CardWait::None; }
float Display::screen_aspect() const { return 0; }
bool Display::resize_headless(uint32_t, uint32_t) { return false; }
double Display::refresh_rate() const { return 60; }
void Display::rumble(unsigned, float) {}
void Display::phone_rumble(float) {}
void Display::phone_tap() {}
void Display::set_pipeline_cache(VkPipelineCache) {}
Display::PresentStats Display::take_present_stats() { return {}; }
Gpu& Display::gpu() { return impl_->gpu; }
std::vector<uint8_t> Display::read_back() { return {}; }
const std::string& Display::device_name() const { return impl_->name; }
const std::string& Display::mode_note() const { return impl_->name; }
void Display::set_picture(const Picture&) {}
bool Display::fullscreen() const { return false; }
void Display::set_fullscreen(bool) {}
bool Display::take_fullscreen_changed() { return false; }
bool Display::window_geometry(int&, int&, uint32_t&, uint32_t&, bool&) const { return false; }
void* Display::sdl_window() const { return g_away ? const_cast<Display*>(this) : nullptr; }  // (asked for, not used)
}  // namespace qilin::host

// The settings menu: of it, what its tick does for the controls on the screen (update_touch).
namespace dreamcast {
Menu::Menu(qilin::host::Display& display, Settings& settings, std::filesystem::path folder)
    : display_(display), s_(settings), folder_(std::move(folder)) {}
Menu::~Menu() = default;
void Menu::tick() {
    ++g_ticks;
    touch_.place(touch_layout({0, 0, 1280, 720}, 1, 100, false));
    touch_.update(s_.touch, true, false, SDL_GetTicks());
}
void Menu::notify(const std::string&, uint64_t) {}
void Menu::open_for(const std::string&) {}
void Menu::ask_about_disc() {}
void Menu::close() {}
void Menu::frame_shown() {}
void Menu::screenshot() {}
void Menu::finish_pending_capture() {}
bool Menu::take_controls_changed() { return false; }
bool Menu::take_reload_textures() { return false; }
bool Menu::frame_times_shown() const { return false; }
bool Menu::resting() const { return false; }
bool Menu::driving_game() { return false; }
uint32_t Menu::game_pad_buttons(uint32_t, uint32_t buttons) { return buttons; }
}  // namespace dreamcast

// The game's side.
namespace dreamcast::game {
void graphics_interrupt(qilin::rt::Context&) {}
void system_bus_interrupt(qilin::rt::Context&) {}
void timer_interrupt(qilin::rt::Context&, uint32_t) {}
void set_console(unsigned, bool) {}
bool has_language(unsigned) { return false; }
void on_sound_mode(void (*)(bool)) {}
float widening() { return 1; }
void widen_to(float) {}
bool movie_playing() { return false; }
bool frame_rate_choice() { return false; }
void set_frame_rate(unsigned, double) {}
bool menu_scene() { return false; }
hud::Viewports hud_viewports(const ta::Scene&) { return {}; }
}  // namespace dreamcast::game

// No lifted code.
namespace qilin::rt {
extern const FnEntry g_functions[] = {{0, nullptr, false, false}};
extern const size_t g_function_count = 0;
extern const char g_lifted_sha256[] = "";
extern const JumpSiteEntry g_jump_sites[] = {{0, nullptr}};
extern const size_t g_jump_site_count = 0;
}  // namespace qilin::rt

int main() {
    using namespace dreamcast;
    using Show = TouchControls::Show;
    const std::vector<uint8_t> picture(4 * 4 * 4);
    for (const TouchMode mode : {TouchMode::always, TouchMode::automatic}) {
        video::g_menu.reset();
        video::g_display = std::make_unique<qilin::host::Display>(qilin::host::Display::Options{});
        video::g_settings.touch = mode;
        video::g_menu = std::make_unique<Menu>(*video::g_display, video::g_settings, std::filesystem::path{});
        video::g_thread = std::this_thread::get_id();
        g_ticks = g_shown = 0;
        TouchControls& touch = MenuLayoutTest::touch(*video::g_menu);

        video::show(4, 4, picture.data());
        check(g_shown == 1 && g_ticks == 1, "the menu has its turn at each of the film's pictures");
        if (mode == TouchMode::always) {
            check(g_show_then == Show::All, "always: the controls are there with the film's first picture");
        } else {
            check(g_show_then == Show::None, "automatic: none before a touch");
            touch.down(1, 640, 400, SDL_GetTicks());  // brings them up, and presses nothing
            check(video::controls(0).buttons == 0, "automatic: the first touch presses nothing");
            touch.up(1, true, SDL_GetTicks());
            video::show(4, 4, picture.data());
            check(g_show_then == Show::All, "automatic: a touch brings them up while the film plays");
        }
        const TouchSpot start = touch.layout().at(TouchKey::Start);
        touch.down(2, start.x, start.y, SDL_GetTicks());
        check((video::controls(0).buttons & maple::kStart) != 0, "Start on the screen is the controller's, which skips the film");
        video::show(4, 4, picture.data());
        check((video::controls(0).buttons & maple::kStart) != 0, "... and stays pressed over the next picture");
    }
    // The film's last picture stands while its last notes play: a touch brings the controls up then, too (#16).
    {
        video::g_menu.reset();
        video::g_menu = std::make_unique<Menu>(*video::g_display, video::g_settings, std::filesystem::path{});
        TouchControls& touch = MenuLayoutTest::touch(*video::g_menu);
        g_ticks = g_again = 0;
        video::hold();
        check(g_ticks == 1 && touch.show() == Show::None, "the menu has its turn while the last picture stands");
        touch.down(3, 640, 400, SDL_GetTicks());
        touch.up(3, true, SDL_GetTicks());
        video::hold();
        check(touch.show() == Show::All, "a touch brings the controls up at the film's end");
    }
    // The clock the player set, kept in a file from start to start.
    check(msr::clock_offset(msr::clock_text(-86400)) == -86400 && msr::clock_offset(msr::clock_text(45)) == 0, "the clock reads back as kept");
    check(msr::kept_zone("-5\n") == -5 && msr::kept_zone("12\r\n") == 12 && !msr::kept_zone("13\n") && !msr::kept_zone("") && !msr::kept_zone("1x"), "the time zone reads back as kept");
    check(msr::clock_offset("") == 0 && msr::clock_offset("offset = 12x\n") == 0 && msr::clock_offset("offset = 99999999999\n") == 0 &&
          msr::clock_offset("offset = 7200\r\n") == 7200, "a damaged clock file is the computer's time");
    // Another window in front ("Pause when another window has the focus"): the film waits as the game does, its last
    // picture kept on the screen, though nothing is drawn yet; not before its first picture.
    video::g_settings.pause_unfocused = true;
    g_away = 3;
    video::g_showed_own = false;
    video::poll();
    check(g_again == 0 && g_away == 3, "no pause before the first picture");
    g_away = 0;
    video::show(4, 4, picture.data());
    g_away = 3;
    video::poll();
    check(g_again == 3 && g_away == 0 && !dreamcast::guest_clock_paused(), "the film waits while another window is in front, then goes on");
    video::g_menu.reset();
    video::g_display.reset();
    std::printf("film_test: %s\n", g_failures ? "FAILED" : "passed");
    std::fflush(stdout);
    return g_failures ? 1 : 0;
}
