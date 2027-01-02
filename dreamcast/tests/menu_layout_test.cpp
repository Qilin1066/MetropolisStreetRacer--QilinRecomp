// The settings menu's pages drawn (nowhere: no window, no graphics card) in its five languages at a
// phone's, a tablet's and a computer's size: no row wider than the window, no window past the screen's
// edge or under a phone's cutout. A failure names the size, the language and the page. Built twice:
// dreamcast_menu_layout_phone_test has QILIN_MENU_HANDHELD, a phone's or tablet's pages.
#include "../src/menu.cpp"

#include <cstring>
#include <functional>
#include <memory>

#include <imgui_internal.h>

// The host's display, as far as the menu asks it.
namespace qilin::host {
struct Display::Impl {
    Gpu gpu;
    FrameTimes times;
    std::string note = "fullscreen at 3840x2160 120.00 Hz: the desktop's 144.00 Hz isn't a multiple of 60 Hz (frames would be uneven)";
    std::string name = "NVIDIA GeForce RTX 4070 SUPER";
};
Display::Display(const Options&) : impl_(std::make_unique<Impl>()) {
    impl_->gpu.max_anisotropy = 16;
    impl_->gpu.usable = {impl_->name};
}
Display::~Display() = default;
void Display::set_overlay(std::function<void(VkCommandBuffer)>) {}
void Display::set_event_hook(std::function<bool(const void*)>) {}
void* Display::sdl_window() const { return nullptr; }
Gpu& Display::gpu() { return impl_->gpu; }
VkFormat Display::swap_format() const { return VK_FORMAT_UNDEFINED; }
uint32_t Display::swap_image_count() const { return 3; }
const FrameTimes& Display::frame_times() const { return impl_->times; }
const std::string& Display::mode_note() const { return impl_->note; }
const std::string& Display::device_name() const { return impl_->name; }
uint32_t Display::buttons_for_binding() const { return 0; }
bool Display::focused() const { return true; }
bool Display::cursor_hidden() const { return false; }
Display::PadState Display::pad_state(unsigned) const { return {}; }
unsigned Display::controllers_connected() const { return 0; }
std::string Display::player_controller(unsigned) const { return {}; }
std::vector<std::string> Display::refused_controllers() const { return {}; }
void Display::reset_player_order() {}
std::vector<std::string> Display::monitors() const { return {"DELL U2723QE", "LG TV"}; }
void Display::move_to(const std::string&) {}
bool Display::fullscreen() const { return true; }
void Display::set_fullscreen(bool) {}
void Display::set_picture(const Picture&) {}
double Display::refresh_rate() const { return 120; }
VkPipelineCache Display::pipeline_cache() const { return VK_NULL_HANDLE; }
std::vector<Display::Controller> Display::controllers() const {
    Controller c;
    c.name = "PlayStation DualSense Wireless Controller", c.player = 0, c.buttons = 0x7FFFFF, c.lx = 0.5f, c.rt = 1, c.battery = 80, c.charging = true;
    return {c, c};
}
void Display::rumble(float, float) {}
std::vector<uint8_t> Display::read_back() { return {}; }
}  // namespace qilin::host
namespace qilin::rt {
void log(const char*, ...) {}
}  // namespace qilin::rt

namespace dreamcast {

struct Screen {
    const char* name;
    float w, h;  // what the system leaves free (a phone's cutout taken off)
    float dpi;
};

struct MenuLayoutTest {
    int failures = 0, drawn = 0;
    int questions_open = 0;  // the most that were open at once on the page last drawn

    void run(const Screen& screen, unsigned language) {
        Settings s = default_settings();
        s.menu_language = language;
        qilin::host::Display display({});
        Menu menu(display, s, "C:/Users/Player/Saved Games/Game");
        IMGUI_CHECKVERSION();
        ::ImGui::CreateContext();
        ImGuiIO& io = ::ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.DisplaySize = ImVec2(screen.w, screen.h);
#if defined(QILIN_MENU_HANDHELD)
        constexpr bool finger = true;
#else
        constexpr bool finger = false;
#endif
        menu.dpi_ = screen.dpi, menu.sized_ = s.menu_size, menu.finger_menu_ = menu.finger_sized_ = finger;
        scale_style(screen.dpi, s.menu_size, finger);
        menu.offer_aspect("The HUD keeps to the Screen Borders set in the game.");
        menu.offer_frame_rates(true), menu.offer_draw_distance();
        menu.open_ = menu.history_loaded_ = true;
        menu.save_history_ = {{{}, "Memory card / 2026-12-24 18:03:22 (1 of 2)"}, {{}, "Console flash memory / 2026-12-24 17:55:01"}};
        menu.note_ = "Pad paddle P1 moved here from R trigger.";

        // A few frames (a window's size settles over two), then every window's.
        const auto page = [&](const char* name, const std::function<void()>& before, bool hint = false) {
            questions_open = 0;
            for (int frame = 0; frame < 6; ++frame) {
                io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame();
                if (frame == 1 && before) before();
                if (hint) menu.draw_hint();
                else menu.draw_menu();
                questions_open = std::max(questions_open, ::ImGui::GetCurrentContext()->OpenPopupStack.Size);
                ::ImGui::Render();
                if (auto* textures = ::ImGui::GetDrawData()->Textures)
                    for (ImTextureData* t : *textures)
                        if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(t->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
            }
            ++drawn;
            const auto fail = [&](const ImGuiWindow& w, const char* what, float is, float room) {
                std::printf("FAIL %s, %s, %s: %s %s (%.0f of %.0f)\n", screen.name, language ? text::kLanguages[language - 1].name : "", name, w.Name, what, double(is), double(room));
                ++failures;
            };
            for (const ImGuiWindow* w : ::ImGui::GetCurrentContext()->Windows) {
                if (!w->Active || w->Hidden) continue;
                if (w->ContentSize.x > w->WorkRect.GetWidth() + 1) fail(*w, "has a row wider than it", w->ContentSize.x, w->WorkRect.GetWidth());
                if (w->Flags & ImGuiWindowFlags_ChildWindow || w->Size.x < 60) continue;
                if (w->Pos.x < -0.5f || w->Pos.x + w->Size.x > screen.w + 0.5f) fail(*w, "is past the screen's side", w->Pos.x + w->Size.x, screen.w);
                if (w->Pos.y < -0.5f || w->Pos.y + w->Size.y > screen.h + 0.5f) fail(*w, "is past the screen's top or foot", w->Pos.y + w->Size.y, screen.h);
            }
        };
        const auto tab = [](int index) {
            return [index] {
                auto& bars = ::ImGui::GetCurrentContext()->TabBars;
                for (int b = 0; b < bars.GetMapSize(); ++b)
                    if (auto* bar = bars.TryGetMapData(b); bar && index < bar->Tabs.Size) ::ImGui::TabBarQueueFocus(bar, &bar->Tabs[index]);
            };
        };
        // Pressed as by a click: `label` on the menu, or on page `index` (in `outer`'s ID there).
        const auto press = [](const char* label) {
            return [label] { ::ImGui::ActivateItemByID(::ImGui::FindWindowByName("Settings")->GetID(widgets::named(label).c_str())); };
        };
        const auto press_on = [](int index, const char* outer, const char* label) {
            return [index, outer, label] {
                auto& bars = ::ImGui::GetCurrentContext()->TabBars;
                for (int b = 0; b < bars.GetMapSize(); ++b) {
                    auto* bar = bars.TryGetMapData(b);
                    if (!bar || index >= bar->Tabs.Size) continue;
                    ImGuiID id = bar->Tabs[index].ID;
                    if (outer) id = ImHashStr(outer, 0, id);
                    ::ImGui::ActivateItemByID(ImHashStr(widgets::named(label).c_str(), 0, id));
                }
            };
        };
        page("the hint", {}, true);
        menu.notify("The settings couldn't be saved to C:/Users/Player/Saved Games/Game/settings.ini: the changes last only until the game closes", 60000);
        page("a notice", {}, true);
        menu.notify("Drag each control to where you want it. Touch or click between them when you are done.", 60000);
        page("the controls being moved", {}, true);
        // A pause and its end leave the other word where it is.
        menu.pause_note("Paused: another app is in front. Touch the picture to go on.");
        page("a notice, and the pause", {}, true);
        const bool both = *menu.banner_.note(SDL_GetTicks()) && *menu.banner_.paused();
        menu.pause_note("");
        if (!both || !*menu.banner_.note(SDL_GetTicks()) || *menu.banner_.paused()) std::printf("FAIL a pause takes a notice away\n"), ++failures;
        if (menu.banner_.any(SDL_GetTicks() + 61000)) std::printf("FAIL a notice stays for good\n"), ++failures;
        menu.pause_note("Paused: another window is in front.");
        page("the pause alone", {}, true);
        if (!menu.banner_.any(uint64_t{1} << 50)) std::printf("FAIL the pause's word goes before the pause does\n"), ++failures;
        menu.pause_note("");
        page("Controls", {});
        for (const auto& [index, name] : {std::pair{0, "Controls"}, std::pair{1, "Display"}, std::pair{2, "Game"}, std::pair{3, "Graphics"}}) page(name, tab(index));
        s.look = qilin::host::Look::crt, s.fsr = true, s.msaa = 4, s.scale = 3;
        page("Display, a television", tab(1));
        menu.offer_frame_rates(false), Menu::explain_frame_rate(true);
        page("Display, a release without other frame rates", tab(1));
        menu.offer_frame_rates(true), Menu::explain_frame_rate(false);
        page("Display, its colours", press_on(1, nullptr, "Colours"));
        s.colour_aid = qilin::host::ColourAid::deutan, s.touch = TouchMode::always, s.touch_places[0] = {-40, 30};
        page("Display, its colours with the aid", {});
        // The touch buttons' words: legible, and within the button, in every language.
        for (const char* const does : {"Gas", "Brake", "Gear", "Reverse", "Horn", "Camera"}) {
            const float unit = 4, size = menu.touch_word_size(text::say(does), 12 * unit, 1.55f * 29 * unit);
            if (size < 7.5f * unit) std::printf("FAIL the word \"%s\" on a touch button is %.1f high\n", text::say(does).c_str(), double(size / unit)), ++failures;
        }
        for (const auto& [control, does] : {std::pair{kCtlA, ControlNote::gears}, {kCtlB, ControlNote::reverse}, {kCtlX, ControlNote::horn},
                                            {kCtlY, ControlNote::view}, {kCtlL, ControlNote::brake}, {kCtlR, ControlNote::gas}})
            Menu::set_control_note(control, does);
        page("Game", tab(2));
        page("Game, previous saves", press_on(2, nullptr, "Previous saves"));
        // The disc's languages: a choice where it has more than one, no row where it has not.
        for (const bool several : {true, false}) {
            menu.offer_languages(several ? 0x1Eu : 0x02u);
            page("Game, the disc's language", press_on(2, nullptr, "Language"));
            // (On a phone the row lies below the edge: its list opens, and closes again with nobody there to see it.)
            if ((questions_open == 1) != several) std::printf("FAIL the disc's languages: %s\n", several ? "no choice" : "one is offered as a choice"), ++failures;
            if (::ImGui::GetCurrentContext()->OpenPopupStack.Size) ::ImGui::ClosePopupToLevel(0, false);
        }
        page("Quit?", press("Quit the game"));
        if (::ImGui::GetCurrentContext()->OpenPopupStack.Size != 1) std::printf("FAIL the question didn't open\n"), ++failures;
        ::ImGui::ClosePopupToLevel(0, false);
        page("Controls", tab(0));
        s.tilt_steering = true;
        page("Controls, the steering", press_on(0, nullptr, "Steering"));
        page("Controls, the test", press_on(0, nullptr, "Test the controllers"));
        if (!menu.testing_) std::printf("FAIL the test doesn't keep the controllers\n"), ++failures;
        menu.close();
        if (menu.testing_) std::printf("FAIL the menu closed, and the test still has the controllers\n"), ++failures;
        menu.open_ = menu.history_loaded_ = true;
        page("Controls, after the test", {});
        if (menu.testing_) std::printf("FAIL the test is open again by itself\n"), ++failures;
        page("Controls, back to the defaults", press_on(0, "Back to the default controls", "Back to the default controls"));
        if (::ImGui::GetCurrentContext()->OpenPopupStack.Size != 1) std::printf("FAIL the controls' question didn't open\n"), ++failures;
    }

    // A controller works the menu each time it opens (GitHub issue 11: only the first time), with no frame drawn
    // between two visits, as in play, and however the visit before ended: also with a question open.
    void revisit() {
        Settings s = default_settings();
        qilin::host::Display display({});
        Menu menu(display, s, "C:/Users/Player/Saved Games/Game");
        IMGUI_CHECKVERSION();
        ::ImGui::CreateContext();
        ImGuiIO& io = ::ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.DisplaySize = ImVec2(1280, 800);
        menu.dpi_ = 1, menu.sized_ = s.menu_size;
        scale_style(1, s.menu_size, false);
        const auto frame = [&](const std::function<void()>& before = {}) {
            io.DeltaTime = 1.0f / 60;
            ::ImGui::NewFrame();
            if (before) before();
            menu.draw_menu();
            ::ImGui::Render();
            for (ImTextureData* t : *::ImGui::GetDrawData()->Textures)
                if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(ImTextureStatus_OK);
        };
        const auto down = [&] {
            io.AddKeyEvent(ImGuiKey_GamepadDpadDown, true);
            frame(), frame();
            io.AddKeyEvent(ImGuiKey_GamepadDpadDown, false);
            frame(), frame();
            return ::ImGui::GetCurrentContext()->NavId;
        };
        for (int visit = 1; visit <= 4; ++visit) {
            menu.opening_ = true;
            menu.begin_visit();
            for (int i = 0; i < 4; ++i) frame();
            const ImGuiContext& g = *::ImGui::GetCurrentContext();
            if (!g.NavWindow || std::strcmp(g.NavWindow->RootWindow->Name, "Settings") != 0)
                std::printf("FAIL visit %d: the settings window isn't focused\n", visit), ++failures;
            const ImGuiID first = down(), second = down();
            if (first == 0 || first == second) std::printf("FAIL visit %d: the controller doesn't move in the menu\n", visit), ++failures;
            if (visit == 2) {
                frame([] { ::ImGui::ActivateItemByID(::ImGui::FindWindowByName("Settings")->GetID(widgets::named("Quit the game").c_str())); });
                for (int i = 0; i < 4; ++i) frame();
                if (g.OpenPopupStack.Size != 1) std::printf("FAIL the question didn't open\n"), ++failures;
            }
            menu.close();
        }
        // The disc image that can't be read: the question is there at once, the controller in it; its first button closes the menu.
        menu.disc_question_ = menu.opening_ = true;
        menu.begin_visit();
        for (int i = 0; i < 6; ++i) frame();
        const ImGuiContext& g = *::ImGui::GetCurrentContext();
        if (g.OpenPopupStack.Size != 1 || !g.NavWindow || g.NavWindow->PopupId != g.OpenPopupStack[0].PopupId)
            std::printf("FAIL the disc's question isn't there, or the controller isn't in it\n"), ++failures;
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
        frame(), frame();
        io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
        frame(), frame();
        if (!menu.close_asked_ || menu.quit_) std::printf("FAIL the disc's question: Try again isn't its first button\n"), ++failures;
        menu.close_asked_ = false;
        menu.close();
        if (menu.disc_question_) std::printf("FAIL the disc's question stays after the menu closed\n"), ++failures;
    }

    // Every question answers to the first press of a key or of a controller's button, with its first answer, whatever
    // opened it and whatever the mouse did before; what was held as it came up answers nothing.
    enum class By { program, mouse, key };
    enum class Before { nothing, mouse_moved, clicked_beside, mouse_held };
    void question(const char* name, By by, Before before, ImGuiKey press, bool held_before) {
        Settings s = default_settings();
        qilin::host::Display display({});
        Menu menu(display, s, "C:/Users/Player/Saved Games/Game");
        IMGUI_CHECKVERSION();
        ::ImGui::CreateContext();
        ImGuiIO& io = ::ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.DisplaySize = ImVec2(1280, 800);
        menu.dpi_ = 1, menu.sized_ = s.menu_size;
        scale_style(1, s.menu_size, false);
        const auto frames = [&](int count) {
            for (; count; --count) {
                io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame();
                menu.draw_menu();
                ::ImGui::Render();
                for (ImTextureData* t : *::ImGui::GetDrawData()->Textures)
                    if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(ImTextureStatus_OK);
            }
        };
        const auto tap = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true), frames(2);
            io.AddKeyEvent(key, false), frames(2);
        };
        const auto click = [&](float x, float y) {
            io.AddMousePosEvent(x, y), frames(2);
            io.AddMouseButtonEvent(0, true), frames(2);
            io.AddMouseButtonEvent(0, false), frames(2);
        };
        const auto fail = [&](const char* what) {
            std::printf("FAIL %s, opened by %s, %s, %s: %s\n", name, by == By::program ? "the program" : by == By::mouse ? "the mouse" : "a key",
                        before == Before::nothing ? "nothing before" : before == Before::mouse_moved ? "the mouse moved" : before == Before::clicked_beside ? "a click beside it" : "a button of the mouse held",
                        ::ImGui::GetKeyName(press), what);
            ++failures;
        };
        const ImGuiContext& g = *::ImGui::GetCurrentContext();
        const bool disc = std::strcmp(name, "Disc?") == 0;
        const auto open = [&] { return g.OpenPopupStack.Size == 1; };
        menu.opening_ = true;
        if (disc && by == By::program) menu.disc_question_ = true;
        menu.begin_visit();
        if (held_before) io.AddKeyEvent(press, true);
        frames(4);
        if (disc && by != By::program) menu.disc_question_ = true;  // (over the menu at work)
        if (!disc) {
            ImGuiWindow& w = *::ImGui::FindWindowByName("Settings");
            const ImGuiID button = w.GetID(widgets::named("Quit the game").c_str());
            if (by == By::mouse) click(w.WorkRect.Max.x - 10, w.WorkRect.Min.y + 10);
            else {
                for (int k = 0; k < 4 && g.NavId != button; ++k) tap(ImGuiKey_RightArrow);
                if (g.NavId == button) tap(ImGuiKey_Enter);
            }
        } else if (by == By::mouse) {
            click(20, 700);
        }
        if (before == Before::mouse_held) io.AddMousePosEvent(20, 700), frames(1), io.AddMouseButtonEvent(0, true);
        frames(4);
        if (!open()) return fail("the question isn't there");
        if (before == Before::mouse_moved) io.AddMousePosEvent(300, 300), frames(2), io.AddMousePosEvent(320, 310), frames(2);
        if (before == Before::clicked_beside) {
            const ImGuiWindow& w = *g.OpenPopupStack[0].Window;
            click(w.Pos.x + w.Size.x / 2, w.Pos.y + 4);  // (in the question, on nothing)
            click(5, 5);
        }
        if (held_before) {
            frames(60);
            if (!open() || menu.close_asked_ || menu.quit_) return fail("a button held from the game answered");
            io.AddKeyEvent(press, false), frames(2);
        }
        if (before == Before::mouse_held) io.AddMouseButtonEvent(0, false), frames(2);
        if (!g.NavCursorVisible) fail("no answer is highlighted");
        tap(press);
        if (menu.quit_) fail("the first press quits");
        if (!disc && open()) fail("the first press does nothing");
        if (disc && !menu.close_asked_) fail("the first press isn't Try again");
        ++drawn;
    }
    void questions() {
        for (const ImGuiKey press : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown})
            for (const Before before : {Before::nothing, Before::mouse_moved, Before::clicked_beside, Before::mouse_held}) {
                for (const By by : {By::program, By::mouse}) question("Disc?", by, before, press, false);
                for (const By by : {By::mouse, By::key}) question("Quit?", by, before, press, false);
            }
        for (const ImGuiKey press : {ImGuiKey_Enter, ImGuiKey_GamepadFaceDown}) question("Disc?", By::program, Before::nothing, press, true);
        for (const ImGuiKey press : {ImGuiKey_Escape, ImGuiKey_GamepadFaceRight}) question("Quit?", By::mouse, Before::nothing, press, false);
    }

    // The keyboard's own events, through SDL's backend (its dummy driver: no window on any screen): Enter held since
    // the game only repeats, and answers nothing; pressed again, it does.
    void held_key() {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
        SDL_Window* const window = SDL_Init(SDL_INIT_VIDEO) ? SDL_CreateWindow("", 1280, 800, SDL_WINDOW_HIDDEN) : nullptr;
        if (!window) {
            std::printf("FAIL SDL's dummy driver: %s\n", SDL_GetError()), ++failures;
            return;
        }
        {
            Settings s = default_settings();
            qilin::host::Display display({});
            Menu menu(display, s, "C:/Users/Player/Saved Games/Game");
            IMGUI_CHECKVERSION();
            ::ImGui::CreateContext();
            ImGuiIO& io = ::ImGui::GetIO();
            io.IniFilename = nullptr, io.LogFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
            menu.sdl_backend_ = menu.ok_ = ImGui_ImplSDL3_InitForOther(window);
            menu.dpi_ = 1, menu.sized_ = s.menu_size;
            const auto frame = [&] {
                io.DisplaySize = ImVec2(1280, 800), io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame();
                menu.draw_menu();
                ::ImGui::Render();
                for (ImTextureData* t : *::ImGui::GetDrawData()->Textures)
                    if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(ImTextureStatus_OK);
            };
            const auto enter = [&](bool down, bool repeat) {
                SDL_Event e{};
                e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                e.key.windowID = SDL_GetWindowID(window);
                e.key.scancode = SDL_SCANCODE_RETURN, e.key.key = SDLK_RETURN;
                e.key.down = down, e.key.repeat = repeat;
                (void)menu.handle(&e);
            };
            menu.ask_about_disc();
            menu.begin_visit();
            for (int k = 0; k < 40; ++k) enter(true, true), frame();
            if (menu.close_asked_ || menu.quit_) std::printf("FAIL Enter held since the game answers the disc's question\n"), ++failures;
            enter(false, false), frame(), frame();
            enter(true, false), frame(), frame();
            if (!menu.close_asked_ || menu.quit_) std::printf("FAIL Enter pressed anew doesn't try the disc again\n"), ++failures;
        }
        SDL_DestroyWindow(window);
        SDL_Quit();
    }
};

}  // namespace dreamcast

int main() {
    using dreamcast::Screen;
#if defined(QILIN_MENU_HANDHELD)
    // A 2400x1080 phone with its cutout at the left, a 4:3 tablet with its bar at the top, a small tablet.
    constexpr Screen kScreens[] = {{"phone", 2280, 1080, 2.75f}, {"tablet", 2048, 1488, 2.0f}, {"small tablet", 1280, 800, 1.33f}};
#else
    // The window at its first start, a handheld computer, a large monitor at 150%.
    constexpr Screen kScreens[] = {{"960x720", 960, 720, 1.0f}, {"1280x800", 1280, 800, 1.0f}, {"4K", 3840, 2160, 1.5f}};
#endif
    dreamcast::MenuLayoutTest test;
    for (const Screen& screen : kScreens)
        for (unsigned language = 1; language <= dreamcast::text::kLanguages.size(); ++language) test.run(screen, language);
    test.revisit();
    test.questions();
    test.held_key();
    std::printf("%s: %d pages drawn\n", test.failures ? "FAILED" : "ok", test.drawn);
    return test.failures ? 1 : 0;
}
