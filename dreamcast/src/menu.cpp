#include "path.hpp"
// The settings menu (menu.hpp), from Punch-Out's, kept in step. Runtime code: no std::format.
#include "menu.hpp"
#include "card_import.hpp"
#include "computer_battery.hpp"

#include <utility>
#include <array>
#include <cfloat>
#include <cmath>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "qilin/host/audio.hpp"
#include "qilin/host/game_mode.hpp"
#include "qilin/host/capture.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/image.hpp"
#include "menu_widgets.hpp"
#include "pad_words.hpp"
#include "steering.hpp"
#include "system.hpp"

#ifndef QILIN_VERSION
#define QILIN_VERSION "?"
#endif

namespace dreamcast {
namespace host = qilin::host;
namespace ImGui = widgets;  // its words in the player's language (menu_text.hpp says how to add one)

namespace {

std::array<ControlNote, kControlCount> g_control_notes{};
const char* said(ControlNote does) {
    switch (does) {
    case ControlNote::gas: return "The gas";
    case ControlNote::brake: return "The brake";
    case ControlNote::gears: return "Gear: LOW or HIGH";
    case ControlNote::reverse: return "Gear: reverse";
    case ControlNote::horn: return "The horn";
    case ControlNote::view: return "The view: from the cab or from behind";
    case ControlNote::none: break;
    }
    return nullptr;
}
// The same in a word, small on the button drawn on the screen.
const char* said_shortly(ControlNote does) {
    switch (does) {
    case ControlNote::gas: return "Gas";
    case ControlNote::brake: return "Brake";
    case ControlNote::gears: return "Gear";
    case ControlNote::reverse: return "Reverse";
    case ControlNote::horn: return "Horn";
    case ControlNote::view: return "Camera";
    case ControlNote::none: break;
    }
    return nullptr;
}

constexpr uint64_t kHintMs = 8000;     // how long the hint shows at the start
constexpr uint64_t kCaptureMs = 6000;  // how long a control waits to be pressed
#if defined(__ANDROID__)
constexpr const char* kHint = "Touch the screen for the controls. Back (controller: Back + Start): settings";
constexpr const char* kKeys = "Back (controller: Back + Start): this menu.";
#elif defined(QILIN_IOS)
constexpr const char* kHint = "Touch the screen for the controls; the cog at the top opens the settings (controller: Back + Start)";
constexpr const char* kKeys = "Controller: Back + Start (keyboard: F1 or Esc): this menu.";
#else
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";
constexpr const char* kKeys = "F1 or Esc (controller: Back + Start): this menu. F3: frame times. F9: capture frames for a report. F11 or Alt+Enter: full screen.";
#endif
constexpr uint64_t kBannerMs = 6000;    // how long a capture's file name shows
constexpr unsigned kCaptureFrames = 4;  // F9: this many pictures in a row
constexpr const char* kLanguages[] = {"", "English", "German", "French", "Spanish"};

// A binding as the menu shows it: a key by the name the player's keyboard layout gives it (the
// file keeps SDL's scancode names, the US layout's: AZERTY's A key was shown as "Q"). The
// scancode's name where the layout has none.
std::string shown_binding(const Binding& b) {
    if (b.kind == Binding::kKey) {
        const SDL_Scancode code = SDL_GetScancodeFromName(b.key.c_str());
        if (code != SDL_SCANCODE_UNKNOWN) {
            const char* name = SDL_GetKeyName(SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false));
            if (name && *name) return name;
        }
    }
    return binding_label(b);
}

// ImGui's Vulkan backend loads its functions through volk's loader.
VkInstance g_instance = VK_NULL_HANDLE;
PFN_vkVoidFunction load(const char* name, void*) { return vkGetInstanceProcAddr(g_instance, name); }
void check(VkResult r) {
    if (r < 0) qilin::rt::log("settings menu: Vulkan error %d", int(r));
}

uint32_t lowest_bit(uint32_t v) { return v & (~v + 1); }

// Where the menu draws: the window less what the system covers (an iPad's
// rounded corners, the home indicator's strip: SDL's safe area; the whole
// window on a desktop), in ImGui's coordinates (the window's).
void usable_area(SDL_Window* window, ImVec2& pos, ImVec2& size) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    pos = vp->WorkPos, size = vp->WorkSize;
    SDL_Rect safe{};
    if (!window || !SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) return;
    const float x0 = std::max(pos.x, vp->Pos.x + float(safe.x)), y0 = std::max(pos.y, vp->Pos.y + float(safe.y));
    const float x1 = std::min(pos.x + size.x, vp->Pos.x + float(safe.x + safe.w));
    const float y1 = std::min(pos.y + size.y, vp->Pos.y + float(safe.y + safe.h));
    if (x1 > x0 && y1 > y0) pos = ImVec2(x0, y0), size = ImVec2(x1 - x0, y1 - y0);
}

// A question over the menu: in the middle of what the system leaves free, its words no wider than that
// (end_question pops the edge).
// Its first answer, the one that loses nothing, is highlighted whatever opened it and wherever a click fell:
// while ImGui's highlight is hidden, as after a mouse or a touch, no key and no controller button presses anything.
bool begin_question(SDL_Window* window, const char* name) {
    ImVec2 at, size;
    usable_area(window, at, size);
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGui::SetNextWindowPos(ImVec2(at.x + size.x / 2, at.y + size.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), size);
    if (!ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return false;
    ImGui::SetNavCursorVisible(true);
    ImGui::PushTextWrapPos(std::max(1.0f, size.x - 2 * st.WindowPadding.x));
    return true;
}
void end_question() {
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}
// Esc, or a controller's B: everything stays as it is.
bool question_left() {
    return ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
}

float menu_scale(SDL_Window* window) {
    float dpi = SDL_GetWindowDisplayScale(window);
    // ImGui's framebuffer scale already accounts for physical pixels per window coordinate.
    const float density = SDL_GetWindowPixelDensity(window);
    if (std::isfinite(density) && density > 0.0f) dpi /= density;
    if (!std::isfinite(dpi) || dpi <= 0.0f) return 1.0f;
#if defined(QILIN_IOS)
    dpi = std::max(1.0f, dpi);
#endif
    return dpi;
}

// `size`: the settings' menu_size, percent. `fingers`: room for them.
void scale_style(float dpi, unsigned size, bool fingers = false) {
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    if (fingers) {
        style.FramePadding = ImVec2(9, 10);
        style.ItemSpacing = ImVec2(9, 8);
        style.TouchExtraPadding = ImVec2(4, 4);
        style.GrabMinSize = 26;
        style.ScrollbarSize = 18;
    }
    style.FontScaleMain = 1.25f * float(size) / 100.0f;
    style.ScaleAllSizes(style.FontScaleMain * dpi);
    style.FontScaleDpi = dpi;
    ImGui::GetStyle() = style;
}

void follow_scale(SDL_Window* window, float& dpi, unsigned& sized, unsigned size, bool& fingers_sized, bool fingers) {
    // (Not while a slider is held: the menu's own size, dragged, would move from under the mouse.)
    if (ImGui::IsAnyItemActive()) return;
    const float current = menu_scale(window);
    size = std::clamp(size, Settings::kMenuSizeLeast, Settings::kMenuSizeMost);
    if (current == dpi && size == sized && fingers == fingers_sized) return;
    scale_style(current, size, fingers);
    dpi = current, sized = size, fingers_sized = fingers;
}

// A button that asks first: true once "do it" is chosen. `question`: what would be lost.
bool asked(SDL_Window* window, const char* button, const char* question, const char* keep, const char* go) {
    bool yes = false;
    ImGui::PushID(button);
    if (ImGui::Button(button)) ImGui::OpenPopup("Sure?");
    if (begin_question(window, "Sure?")) {
        ImGui::TextUnformatted(question);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(keep) || question_left()) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button(go)) {
            yes = true;
            ImGui::CloseCurrentPopup();
        }
        end_question();
    }
    ImGui::PopID();
    return yes;
}

void choose_menu_language(unsigned setting) {
    std::optional<text::Language> language;
    if (setting >= 1 && setting <= text::kLanguages.size()) language = static_cast<text::Language>(setting - 1);
    int count = 0;
    SDL_Locale** wanted = language ? nullptr : SDL_GetPreferredLocales(&count);
    for (int i = 0; wanted && !language && i < count; ++i)
        if (wanted[i]->language) language = text::language_of(wanted[i]->language);
    SDL_free(wanted);
    text::g_language.store(language.value_or(text::Language::English), std::memory_order_relaxed);
}

}  // namespace

Menu::Menu(host::Display& display, Settings& settings, std::filesystem::path folder)
    : display_(display), s_(settings), folder_(std::move(folder)) {
    restore_pending_ = save_restore_pending(folder_);
    choose_menu_language(s_.menu_language);
    auto* window = static_cast<SDL_Window*>(display.sdl_window());
    if (!window) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // the settings file is the only file
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    dpi_ = menu_scale(window);
    sized_ = std::clamp(s_.menu_size, Settings::kMenuSizeLeast, Settings::kMenuSizeMost);
    scale_style(dpi_, sized_);

    sdl_backend_ = ImGui_ImplSDL3_InitForVulkan(window);
    // Every controller works the menu, not only the first one SDL lists
    // (which can be a virtual pad, or a wheel's base).
    if (sdl_backend_) ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    host::Gpu& gpu = display.gpu();
    g_instance = gpu.instance;
    if (!sdl_backend_ || !ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, load)) {
        qilin::rt::log("the settings menu can't start (its SDL or Vulkan side)");
        return;
    }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = gpu.instance;
    ii.PhysicalDevice = gpu.physical;
    ii.Device = gpu.device;
    ii.QueueFamily = gpu.family;
    ii.Queue = gpu.queue;
    ii.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    ii.MinImageCount = std::max(2u, display.swap_image_count());
    ii.ImageCount = ii.MinImageCount;
    ii.PipelineCache = display.pipeline_cache();  // (kept between runs with the game's)
    ii.UseDynamicRendering = true;
    VkFormat format = display.swap_format();
    if (format != VK_FORMAT_UNDEFINED) {
        auto& rendering = ii.PipelineInfoMain.PipelineRenderingCreateInfo;
        rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &format;
    }
    ii.CheckVkResultFn = check;
    vulkan_backend_ = ImGui_ImplVulkan_Init(&ii);
    if (!vulkan_backend_) {
        qilin::rt::log("the settings menu can't start (its Vulkan side)");
        return;
    }
    display.set_overlay([this, format](VkCommandBuffer cb) mutable {
        if (!drawn_) return;
        const VkFormat current = display_.swap_format();
        if (current == VK_FORMAT_UNDEFINED) return;
        if (current != format) {
            // The old swapchain's draws have finished. Match the new attachment before recording.
            ImGui_ImplVulkan_PipelineInfo pipeline{};
            auto& rendering = pipeline.PipelineRenderingCreateInfo;
            rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachmentFormats = &current;
            ImGui_ImplVulkan_CreateMainPipeline(&pipeline);
            format = current;
        }
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cb);
    });
    display.set_event_hook([this](const void* e) { return handle(e); });
    ok_ = true;
#if defined(__ANDROID__)
    // The phone's Back opens and closes the menu, as Esc does (it left the game, its progress with it).
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
#endif
    // At the game's first start only: someone who has settings has seen it (it lay over the picture
    // for eight seconds at every start).
    hint_ = s_.first_start;
    hint_until_ = SDL_GetTicks() + kHintMs;
    qilin::rt::log("%s", kHint);
}

Menu::~Menu() {
    display_.set_overlay(nullptr);
    display_.set_event_hook(nullptr);
    if (vulkan_backend_) {
        vkDeviceWaitIdle(display_.gpu().device);
        ImGui_ImplVulkan_Shutdown();
    }
    if (sdl_backend_) ImGui_ImplSDL3_Shutdown();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
}

void Menu::notify(const std::string& text, uint64_t ms) {
    banner_.say(text, SDL_GetTicks(), ms);
}

// Logged, and shown: only a failure at start-up was shown before, so a full disk or a locked
// file mid-session lost the player's changes without a word.
void Menu::settings_not_saved() {
    const std::string file = qilin::utf8_path(settings_file(folder_));
    qilin::rt::log("the settings can't be saved to %s", file.c_str());
    notify("The settings couldn't be saved to " + file + ": the changes last only until the game closes", kBannerMs);
}

// Written by the file writer's thread: this one draws and presents. A failure comes back through
// settings_failed_, said at the next tick as before.
void Menu::save_soon() {
    save_settings_soon(folder_, s_, [failed = settings_failed_] { failed->store(true); });
}

void Menu::take_written_files() {
    if (settings_failed_->exchange(false)) settings_not_saved();
    std::optional<std::string> banner;
    {
        const std::lock_guard hold(written_->m);
        banner.swap(written_->capture_banner);
        if (written_->saves_asked == saves_asked_) {
            if (written_->restore_pending) restore_pending_ = *std::exchange(written_->restore_pending, std::nullopt);
            if (written_->save_history) save_history_ = *std::exchange(written_->save_history, std::nullopt), history_waiting_ = false;
        }
    }
    if (banner) {
        notify(*banner, kBannerMs);
        qilin::rt::log("%s", banner->c_str());
    }
}

void Menu::ask_saves(bool history) {
    history_waiting_ = history;
    qilin::host::file_writer().post([folder = folder_, history, question = ++saves_asked_, mailbox = written_] {
        const bool pending = save_restore_pending(folder);
        std::optional<std::vector<SaveBackup>> found;
        if (history) found = save_backups(folder);
        const std::lock_guard hold(mailbox->m);
        mailbox->saves_asked = question, mailbox->restore_pending = pending;
        if (history) mailbox->save_history = std::move(found);
    });
}

void Menu::open_for(const std::string& why) {
    if (!ok_ || wants_pause()) return;
    notify(why);
    opening_ = true;
}

void Menu::ask_about_disc() {
    if (!ok_) return;
    disc_question_ = true;
    peek_ = false, moving_ = {};           // (the menu put aside, to look at the picture or move the controls: back to ask)
    active_until_ = SDL_GetTicks() + 500;  // (drawn now, had it been open and at rest)
    if (!wants_pause()) opening_ = true;
}

uint32_t Menu::game_pad_buttons(uint32_t controller, uint32_t buttons) {
    using qilin::MenuShortcut;
    constexpr uint32_t back = qilin::host::kPadBack, start = qilin::host::kPadStart;
    const unsigned physical = ((buttons & back) ? MenuShortcut::kBack : 0u) | ((buttons & start) ? MenuShortcut::kStart : 0u);
    const unsigned shown = menu_shortcut_.game_buttons(controller, physical, SDL_GetTicks());
    return (buttons & ~(back | start)) | ((shown & MenuShortcut::kBack) ? back : 0u) | ((shown & MenuShortcut::kStart) ? start : 0u);
}

bool Menu::take_reload_textures() {
    const bool was = reload_textures_;
    reload_textures_ = false;
    return was;
}

bool Menu::take_controls_changed() {
    const bool was = controls_changed_;
    controls_changed_ = false;
    return was;
}

// Whatever the player or the system does keeps the menu lively for a while (its windows settle over a few frames);
// a stick's or a trigger's trembling about its middle doesn't.
void Menu::note_activity(const SDL_Event& e) {
    constexpr uint64_t kLivelyMs = 500;
    if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_JOYSTICK_AXIS_MOTION) {
        if (e.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) return;
        const std::pair<uint32_t, uint8_t> axis{e.gaxis.which, e.gaxis.axis};
        if (std::abs(int(e.gaxis.value)) > 6000) axes_held_.insert(axis);
        else if (!axes_held_.erase(axis)) return;
    } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
        std::erase_if(axes_held_, [&](const auto& axis) { return axis.first == e.gdevice.which; });
    } else if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE || e.type == SDL_EVENT_JOYSTICK_UPDATE_COMPLETE || e.type == SDL_EVENT_GAMEPAD_UPDATE_COMPLETE) {
        return;
    }
    active_until_ = SDL_GetTicks() + kLivelyMs;
}

bool Menu::resting() const {
    constexpr uint64_t kAgainMs = 250;
    const uint64_t now = SDL_GetTicks();
    if (!open_ || !drawn_ || live_ || close_asked_ || quit_ || capture_ >= 0 || wait_release_ || rumble_until_ || now < active_until_ || now < touch_try_until_) return false;
    if (!axes_held_.empty() || display_.buttons_for_binding() != 0) return false;  // (held, it moves on by itself)
    return now - drawn_at_ < kAgainMs;
}

bool Menu::handle(const void* event) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(event);
    if (!ok_) return false;
    note_activity(e);
    if (e.type == SDL_EVENT_LOCALE_CHANGED && s_.menu_language == 0) choose_menu_language(0);
    switch (e.type) {
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: return finger(e);
        // (SDL gives a finger as the mouse too: it would press everything twice.)
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.which == SDL_TOUCH_MOUSEID) return true;
            if (open_ && moving_.on) return move_touch(Drag::move, kMouseFinger, e.motion.x, e.motion.y);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.which == SDL_TOUCH_MOUSEID) return true;
            if (open_ && moving_.on && e.button.button == SDL_BUTTON_LEFT && display_.focused())
                return move_touch(e.button.down ? Drag::down : Drag::up, kMouseFinger, e.button.x, e.button.y);
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: touch_last_ = false; break;
        default: break;
    }
    const bool lost_focus = e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                            e.type == SDL_EVENT_DID_ENTER_BACKGROUND;
    if (lost_focus) {
        menu_shortcut_.clear();
        preview_input_.clear();
        touch_.release();
        menu_touch_.cancel();
    }
    const bool sync_backend = e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
                              e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
                              e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (sync_backend) ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
        ImGui::GetIO().AddFocusEvent(false);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_GAMEPAD_REMAPPED)
        menu_shortcut_.remove(e.gdevice.which);

    bool pad_shortcut = false;
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)) {
        pad_shortcut = menu_shortcut_.button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             display_.focused() && !peek_ && !preview_input_.waiting() && capture_ < 0 && !wait_release_ && !testing_,
                                             SDL_GetTicks());
    }
    if (capture_ >= 0 && lost_focus) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
    }
    // Another window has the keyboard: what it types isn't the menu's.
    if (!display_.focused() && (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                                e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_WHEEL ||
                                e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
                                e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_TEXT_INPUT))
        return false;
    const auto preview_event = preview_input_.update(e, peek_);
    if (preview_event.reveal) {
        peek_ = false;
        auto& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    if (preview_event.consume) return true;
    // Setting a control: the key pressed (pad buttons and clicks are read in tick).
    if (capture_ >= 0 && e.type == SDL_EVENT_KEY_DOWN) {
        if (!capture_ready()) return true;
        if (!e.key.repeat) {
            const char* name = SDL_GetScancodeName(e.key.scancode);
            if (e.key.scancode == SDL_SCANCODE_ESCAPE || e.key.key == SDLK_AC_BACK) {
                end_capture(0);
                note_.clear();
            } else if (name && *name && !key_reserved(name)) {
                bind({Binding::kKey, 0, name});
            }
        }
        return true;
    }
    const bool shown = open_ || opening_;
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            // Give an active editor or popup the first chance to handle Escape (Android's Back is one
            // here, which ImGui doesn't know as such).
            if ((e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) && open_ &&
                (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))) {
                if (e.key.key != SDLK_AC_BACK) break;
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
                return true;
            }
            if (!e.key.repeat && (e.key.key == SDLK_F1 || e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK)) {
                toggle();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame-time readout, kept in the settings
                s_.performance_overlay = !s_.performance_overlay;
                save_soon();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F12 && !key_bound("F12")) {
                screenshot();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F9) {  // a capture of the next frames, for a report
                if (!frames_wanted_) {
                    frames_wanted_ = kCaptureFrames, frames_.clear();
                    capture_last_frame_ms_ = capture_last_picture_ms_ = SDL_GetTicks();
                }
                return true;
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            if (capture_ >= 0 || wait_release_) break;
            // Back and Start together; with the menu open, Start alone closes it too.
            if (pad_shortcut) {
                toggle();
                return true;
            }
            break;
        }
        default: break;
    }
    // (A key held since before the menu or its question came up only repeats: ImGui would take that for a new press,
    // and answer. It makes its own repeats of the keys it has seen pressed.)
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.repeat) return shown;
    if (!sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
        ImGui_ImplSDL3_ProcessEvent(&e);
    if (!shown) return false;
    switch (e.type) {  // the game doesn't see input while the menu is up
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return true;
        default: return false;
    }
}

void Menu::toggle() {
    if (open_ || opening_) {
        close();
        return;
    }
    opening_ = true;  // the game parks at its next vertical blank (video.cpp); tick() opens then
    touch_.release();
}

bool Menu::controller_connected() const {
    for (unsigned port = 0; port < 4; ++port)
        if (display_.pad_state(port).connected) return true;
    return display_.controllers_connected() != 0;  // (one that hasn't had a button pressed yet)
}

void Menu::place_touch() {
    auto* const window = static_cast<SDL_Window*>(display_.sdl_window());
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0) return;
    SDL_Rect safe{};
    if (!SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) safe = {0, 0, width, height};
    touch_.place(touch_layout({float(safe.x), float(safe.y), float(safe.w), float(safe.h)}, menu_scale(window), s_.touch_size, s_.touch_left_handed, s_.touch_places));
}

bool Menu::update_touch() {
    if (touch_device_ || s_.touch == TouchMode::always || touch_.show() != TouchControls::Show::None) {
        place_touch();
        touch_.update(s_.touch, touch_device_, controller_connected(), SDL_GetTicks());
    }
    return touch_.show() != TouchControls::Show::None;
}

bool Menu::finger(const SDL_Event& e) {
    // (A mouse as a finger, which SDL makes on phones; a laptop's touchpad; a pen, which is the mouse too.)
    if (e.tfinger.touchID == SDL_MOUSE_TOUCHID || e.tfinger.touchID == SDL_PEN_TOUCHID) return open_;
    if (const SDL_TouchDeviceType kind = SDL_GetTouchDeviceType(e.tfinger.touchID);
        kind == SDL_TOUCH_DEVICE_INDIRECT_ABSOLUTE || kind == SDL_TOUCH_DEVICE_INDIRECT_RELATIVE) return open_;
    auto* const window = static_cast<SDL_Window*>(display_.sdl_window());
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height)) return open_;
    const uint64_t id = e.tfinger.fingerID, now = SDL_GetTicks();
    const float x = e.tfinger.x * float(width), y = e.tfinger.y * float(height);
    const bool down = e.type == SDL_EVENT_FINGER_DOWN;
    if (down) touch_last_ = true;
    if (open_) {
        if (moving_.on) return move_touch(down ? Drag::down : e.type == SDL_EVENT_FINGER_MOTION ? Drag::move : Drag::up, id, x, y);
        if (peek_) {  // a touch comes back from looking at the picture, and presses nothing in the menu
            if (down) peek_ = false;
            return true;
        }
        if (down && capture_ >= 0) {  // a control waits for a key or a button: a finger gives it up
            end_capture(0);
            note_.clear();
            return true;
        }
        if (down) menu_touch_.down(id, x, y, 10 * menu_scale(window), now);
        else if (e.type == SDL_EVENT_FINGER_MOTION) menu_touch_.move(id, x, y);
        else if (e.type == SDL_EVENT_FINGER_UP) menu_touch_.up(id);
        else menu_touch_.cancel();
        return true;
    }
    if (opening_) return true;
    if (down) {
        place_touch();
        touch_.down(id, x, y, now);
    } else if (e.type == SDL_EVENT_FINGER_MOTION) {
        touch_.move(id, x, y);
    } else {
        touch_.up(id, e.type == SDL_EVENT_FINGER_UP, now);
    }
    if (touch_.take_settings()) toggle();
    return true;
}

// A finger (or the mouse, where there is no touch screen) on a control drags it; one that comes down beside them all is done, and the menu comes back.
bool Menu::move_touch(Drag drag, uint64_t id, float x, float y) {
    if (drag == Drag::down) {
        if (moving_.part != TouchPart::Count) return true;  // (one at a time)
        place_touch();
        const TouchPart part = touch_part_at(touch_.layout(), x, y);
        if (part == TouchPart::Count) moving_ = {}, peek_ = false;
        else moving_ = {true, part, id, x, y, s_.touch_places[size_t(part)]};
        return true;
    }
    if (moving_.part == TouchPart::Count || id != moving_.finger) return true;
    if (drag == Drag::move) {
        auto* const window = static_cast<SDL_Window*>(display_.sdl_window());
        int width = 0, height = 0;
        SDL_Rect safe{};
        if (!SDL_GetWindowSize(window, &width, &height)) return true;
        if (!SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) safe = {0, 0, width, height};
        s_.touch_places[size_t(moving_.part)] = touch_moved(moving_.part, moving_.from, {float(safe.x), float(safe.y), float(safe.w), float(safe.h)},
                                                            s_.touch_left_handed, x - moving_.x, y - moving_.y);
    } else {
        moving_.part = TouchPart::Count;
    }
    return true;
}

void Menu::menu_finger_input() {
    menu_step_ = menu_touch_.step(SDL_GetTicks());
    if (!menu_step_.pointer && !menu_step_.leave) return;
    // (After the backend's own frame, which gives the mouse's place: the finger's is the one that counts.)
    ImGuiIO& io = ImGui::GetIO();
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    if (menu_step_.leave) {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        return;
    }
    io.AddMousePosEvent(menu_step_.x, menu_step_.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, menu_step_.button);
}

void Menu::menu_finger_scroll() {
    if (!menu_step_.scrolls) {
        scroll_window_ = 0;
        return;
    }
    if (!scroll_window_) {
        // The window the finger began on, or the one around it that scrolls (a list is one of its own).
        ImGuiWindow* on = nullptr;
        ImGui::FindHoveredWindowEx(ImVec2(menu_step_.from_x, menu_step_.from_y), false, &on, nullptr);
        while (on && on->ScrollMax.y <= 0 && (on->Flags & ImGuiWindowFlags_ChildWindow)) on = on->ParentWindow;
        if (!on) return;
        scroll_window_ = on->ID;
    }
    if (ImGuiWindow* on = ImGui::FindWindowByID(scroll_window_); on && menu_step_.scroll != 0)
        ImGui::SetScrollY(on, std::clamp(on->Scroll.y - menu_step_.scroll, 0.0f, on->ScrollMax.y));
}

bool Menu::small_button(const char* label) const { return finger_menu_ ? ImGui::Button(label) : ImGui::SmallButton(label); }

// White, on a darker edge so they show over a bright picture; what is held is lit.
float Menu::touch_word_size(const std::string& word, float most, float wide) const {
    ImFont* const font = touch_font_ ? touch_font_ : ImGui::GetFont();
    const float at_most = font->CalcTextSizeA(most, FLT_MAX, 0.0f, word.c_str()).x;
    return at_most > wide ? most * wide / at_most : most;
}

void Menu::draw_touch(ImDrawList* to, const TouchLayout& l, bool whole) const {
    const float u = l.unit, solid = float(s_.touch_opacity) / 100.0f;
    const uint32_t pressed = touch_.pressed();
    const auto ink = [&](float grey, float alpha) { return ImGui::GetColorU32(ImVec4(grey, grey, grey, alpha * solid)); };
    // (Words a good deal more solid than their buttons: a blue B over a blue sky.)
    const float words = std::min(1.0f, solid * 1.6f);
    const auto held = [&](TouchKey k) { return ((pressed >> unsigned(k)) & 1u) != 0; };
    const auto label = [&](ImVec2 at, const char* text, float size, ImVec4 colour) {
        ImFont* const font = touch_font_ ? touch_font_ : ImGui::GetFont();
        const ImVec2 box = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        const ImVec2 from(std::round(at.x - box.x / 2), std::round(at.y - box.y / 2));
        to->AddText(font, size, ImVec2(from.x + u, from.y + u), ImGui::GetColorU32(ImVec4(0, 0, 0, 0.7f * words)), text);
        colour.w = words;
        to->AddText(font, size, from, ImGui::GetColorU32(colour), text);
    };
    // What the control does in this game, beneath its letter and no wider than there is room.
    const auto job = [&](const TouchSpot& s, Control control, float down, float wide) {
        const char* const does = said_shortly(g_control_notes[control]);
        if (!does) return;
        const std::string word = text::say(does);
        label(ImVec2(s.x, s.y + down), word.c_str(), touch_word_size(word, 12 * u, wide), ImVec4(1, 1, 1, 1));
    };
    // Round, or a bar with round ends.
    const auto plate = [&](const TouchSpot& s, ImVec4 fill, bool lit, float corner) {
        const ImVec2 a(s.x - s.w, s.y - s.h), b(s.x + s.w, s.y + s.h);
        fill.w *= solid;
        to->AddRectFilled(a, b, ImGui::GetColorU32(fill), corner);
        to->AddRect(a, b, ink(0, 0.55f), corner, 4.0f * u);
        to->AddRect(a, b, ink(1, lit ? 1.0f : 0.85f), corner, 2.0f * u);
    };
    const auto small = [](const TouchSpot& s) { return std::min(s.w, s.h); };
    {  // the settings' cog
        const auto& s = l.at(TouchKey::Settings);
        const float v = s.w / 18;  // (it doesn't shrink with the rest)
        const bool lit = held(TouchKey::Settings);
        plate(s, lit ? ImVec4(1, 1, 1, 0.5f) : ImVec4(0, 0, 0, 0.35f), lit, small(s));
        for (int k = 0; k < 8; ++k) {
            const float angle = float(k) * 0.7853982f, c = std::cos(angle), n = std::sin(angle);
            to->AddLine(ImVec2(s.x + c * 6 * v, s.y + n * 6 * v), ImVec2(s.x + c * 11 * v, s.y + n * 11 * v), ink(1, 1), 3.6f * v);
        }
        to->AddCircle(ImVec2(s.x, s.y), 6 * v, ink(1, 1), 0, 3.4f * v);
    }
    if (!whole) return;
    // The triggers fill from the foot as far as they are pressed.
    for (const auto& [key, name] : {std::pair{TouchKey::L, "L"}, std::pair{TouchKey::R, "R"}}) {
        const auto& s = l.at(key);
        const float corner = 14 * u, far = touch_.trigger(key);
        plate(s, ImVec4(0, 0, 0, 0.35f), far > 0, corner);
        if (far > 0) to->AddRectFilled(ImVec2(s.x - s.w, s.y + s.h - 2 * s.h * far), ImVec2(s.x + s.w, s.y + s.h), ink(1, 0.5f), corner);
        label(ImVec2(s.x, s.y), name, 30 * u, ImVec4(1, 1, 1, 1));
        job(s, key == TouchKey::L ? kCtlL : kCtlR, 26 * u, 1.9f * s.w);
    }
    struct Key {
        TouchKey key;
        const char* name;
        ImVec4 colour;  // the Dreamcast controller's own
        float text;  // its height, where the button is this high: twice 29, or Start's 32
        float half;
        Control control;
    };
    static const Key kFaces[] = {
        {TouchKey::A, "A", ImVec4(1.0f, 0.38f, 0.33f, 1), 28, 29, kCtlA},   {TouchKey::B, "B", ImVec4(0.45f, 0.68f, 1.0f, 1), 28, 29, kCtlB},
        {TouchKey::X, "X", ImVec4(1.0f, 0.85f, 0.3f, 1), 28, 29, kCtlX},    {TouchKey::Y, "Y", ImVec4(0.35f, 0.85f, 0.35f, 1), 28, 29, kCtlY},
        {TouchKey::Start, "START", ImVec4(1, 1, 1, 1), 14, 16, kCtlStart}};
    for (const Key& k : kFaces) {
        const auto& s = l.at(k.key);
        const bool lit = held(k.key);
        plate(s, lit ? ImVec4(k.colour.x, k.colour.y, k.colour.z, 0.75f) : ImVec4(0, 0, 0, 0.35f), lit, small(s));
        const bool named = k.key != TouchKey::Start && said_shortly(g_control_notes[k.control]);
        label(ImVec2(s.x, s.y - (named ? s.h * 0.2f : 0)), k.name, k.text * s.h / k.half, lit ? ImVec4(1, 1, 1, 1) : k.colour);
        if (named) job(s, k.control, s.h * 0.5f, 1.55f * s.w);  // (the circle's width there)
    }
    {  // the D-pad: a disc with four arrows
        const auto& s = l.at(TouchKey::Pad);
        plate(s, ImVec4(0, 0, 0, 0.35f), false, small(s));
        const uint16_t ways = touch_.pad();
        const auto arrow = [&](float dx, float dy, uint16_t bit) {
            const float r = s.w, x = s.x + dx * r * 0.6f, y = s.y + dy * r * 0.6f, h = r * 0.2f;
            const ImVec2 tip(x + dx * h, y + dy * h), one(x - dx * h - dy * h * 1.3f, y - dy * h + dx * h * 1.3f),
                two(x - dx * h + dy * h * 1.3f, y - dy * h - dx * h * 1.3f);
            if (ways & bit) to->AddCircleFilled(ImVec2(x, y), r * 0.36f, ink(1, 0.45f));
            to->AddTriangleFilled(tip, two, one, ink(1, 1));
        };
        arrow(0, -1, maple::kUp), arrow(0, 1, maple::kDown), arrow(-1, 0, maple::kLeft), arrow(1, 0, maple::kRight);
    }
    // The stick: where the thumb has it, or faintly where it might land.
    const TouchControls::Stick now = touch_.stick();
    const ImVec2 middle(now.held ? now.x : l.stick.x, now.held ? now.y : l.stick.y), top(now.held ? now.at_x : l.stick.x, now.held ? now.at_y : l.stick.y);
    const float faint = now.held ? 1.0f : 0.55f;
    to->AddCircleFilled(middle, l.stick.w, ink(0, 0.3f * faint));
    to->AddCircle(middle, l.stick.w, ink(0, 0.55f * faint), 0, 4.0f * u);
    to->AddCircle(middle, l.stick.w, ink(1, 0.85f * faint), 0, 2.0f * u);
    to->AddCircleFilled(top, 24 * u, ink(1, (now.held ? 0.7f : 0.45f) * faint));
    to->AddCircle(top, 24 * u, ink(0, 0.5f * faint), 0, 1.5f * u);
}

void Menu::touch_settings() {
    ImGui::SeparatorText("Controls on the screen");
    static const char* const kShow[] = {"On phones and tablets, when touched", "Always", "Off"};
    int show = int(s_.touch);
    if (ImGui::Combo("Show them", &show, kShow, 3)) s_.touch = TouchMode(show);
    if (touch_device_ && s_.touch != TouchMode::always)
        ImGui::TextDisabled(s_.touch == TouchMode::off ? "(touch the screen for the settings button alone)"
                                                       : "(gone while a controller is connected)");
    if (s_.touch == TouchMode::off || (!touch_device_ && s_.touch != TouchMode::always)) return;
    ImGui::TextWrapped("The higher your thumb is on L or R, the further it is pressed. Slide from one onto A, B, X or Y to hold both.");
    bool trying = false;
    const auto slider = [&](const char* label, unsigned* value, unsigned least, unsigned most) {
        int v = int(*value);
        if (ImGui::SliderInt(label, &v, int(least), int(most), "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = unsigned(v);
        trying |= ImGui::IsItemActive();
    };
    slider("Their size", &s_.touch_size, Settings::kTouchSizeLeast, Settings::kTouchSizeMost);
    slider("How solid they are", &s_.touch_opacity, Settings::kTouchOpacityLeast, 100);
    trying |= ImGui::Checkbox("Left-handed (steer on the right)", &s_.touch_left_handed);
#if !defined(QILIN_IOS)  // (an iPad has no motor, and SDL no haptics there)
    if (touch_device_) {
        ImGui::Checkbox("Feel each press", &s_.touch_feel);
        ImGui::Checkbox("Rumble on this device when no controller is connected", &s_.phone_rumble);
    }
#endif
    if (ImGui::Button("Move them")) moving_ = {}, moving_.on = peek_ = true;
    if (s_.touch_places != TouchPlaces{}) {
        ImGui::SameLine();
        if (ImGui::Button("Back to their own places")) s_.touch_places = {}, trying = true;
    }
    // Shown over the menu while they change.
    const uint64_t now = SDL_GetTicks();
    if (trying) touch_try_until_ = now + 1200;
    if (now < touch_try_until_) {
        place_touch();
        draw_touch(ImGui::GetForegroundDrawList(), touch_.layout(), true);
    }
}

void Menu::close() {
    if (open_) {
        if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
        save_soon();
    }
    if (open_) ImGui::SetWindowFocus(nullptr);
    open_ = opening_ = peek_ = live_ = disc_question_ = false;
    end_test_ |= testing_, testing_ = false;  // (however the menu closes: left on, no controller could work it again)
    moving_ = {};
    preview_input_.clear();
    menu_touch_.cancel();
    touch_try_until_ = 0;
    capture_ = -1;
    drawn_ = false;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
    wait_release_ = false;
}

// The ways the controllers' right sticks are pushed, as bindings have them (pad.hpp).
static uint32_t right_sticks(const host::Display& display) {
    uint32_t held = 0;
    for (const host::Display::Controller& c : display.controllers()) {
        for (const uint32_t way : kRightStickWays) held |= right_stick_push(way, c.rx, c.ry) > 0.5f ? way : 0u;
    }
    return held;
}

void Menu::begin_capture(int control) {
    capture_ = control;
    capture_until_ = SDL_GetTicks() + kCaptureMs;
    capture_held_ = display_.buttons_for_binding() | right_sticks(display_);
    wait_release_ = false;
    note_.clear();
    auto& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags & ~ImGuiConfigFlags_NavEnableGamepad) | ImGuiConfigFlags_NoMouse;
}

void Menu::end_capture(uint32_t release_buttons) {
    capture_ = -1;
    capture_held_ = release_buttons;
    wait_release_ = true;
}

bool Menu::capture_ready() {
    if (!display_.focused()) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
        return false;
    }
    if (SDL_GetTicks() >= capture_until_) {
        end_capture(0);
        note_ = "Nothing was pressed: unchanged.";
        return false;
    }
    return true;
}

void Menu::bind(const Binding& b) {
    note_.clear();
    for (unsigned c = 0; c < kControlCount; ++c) {
        auto& list = s_.controls[c];
        if (!std::erase(list, b)) continue;
        if (int(c) != capture_) note_ = shown_binding(b) + " moved here from " + control_label(Control(c)) + ".";
    }
    s_.controls[capture_].push_back(b);
    controls_changed_ = true;
    uint32_t release_buttons = 0;
    if (b.kind == Binding::kPad) release_buttons = b.pad;
    if (b.kind == Binding::kMouse) release_buttons = b.pad ? b.pad : host::kPadClick;
    end_capture(release_buttons);
}

// The menu opens: what a visit begins with, before its first frame.
void Menu::begin_visit() {
    opening_ = false, open_ = true, hint_ = false;
    active_until_ = SDL_GetTicks() + 500;
    // close() clears ImGui's focus, and ImGui focuses a window by itself only when it is new or missed a frame:
    // with no frames between visits (no overlay up), the window would open unfocused, and a controller or the
    // keyboard can't move in an unfocused window (GitHub issue 11). So focus it at the first frame of every visit.
    focus_next_ = true;
    finger_menu_ = touch_last_ || (touch_device_ && !controller_connected());
    touch_.release();
    // The saves' history as it is now: a save since the last visit added a copy (and may have
    // removed the oldest, which the list still offered, to fail as "the copy is missing").
    history_loaded_ = false;
    ask_saves(false);
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
    ImGui::GetIO().ClearInputMouse();
}

void Menu::tick() {
    if (!ok_) return;
    take_written_files();
    // SDL's ImGui backend otherwise shows its cursor again every NewFrame,
    // including when the only overlay is the startup hint or frame times.
    auto& flags = ImGui::GetIO().ConfigFlags;
    if (display_.cursor_hidden()) flags |= ImGuiConfigFlags_NoMouseCursorChange;
    else flags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    if (opening_ && parked_) begin_visit();
    ImGuiIO& io = ImGui::GetIO();
    if (open_ && capture_ >= 0 && capture_ready()) {
        // A pad button or a click pressed since it began sets the control.
        const uint32_t held = display_.buttons_for_binding() | right_sticks(display_);
        const uint32_t fresh = held & ~capture_held_;
        capture_held_ &= held;  // let go, a button counts again
        if (fresh) {
            const uint32_t bit = lowest_bit(fresh);
            bind(bit == host::kPadClick ? Binding{Binding::kMouse, 0, {}} : Binding{Binding::kPad, bit, {}});
        }
    }
    // The mouse and the pad's navigation come back once the press that set a control is let go.
    if (wait_release_ && (display_.buttons_for_binding() & capture_held_) == 0) {
        io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
        wait_release_ = false;
    }
    // Finish partial reports if the game pauses or no readable frame arrives for a second.
    if (frames_wanted_) {
        const auto now = SDL_GetTicks();
        if (open_ || now - capture_last_picture_ms_ >= 1000) {
            capture_stuck_ = !open_ && now - capture_last_frame_ms_ >= 1000;
            if (!open_) {
                if (capture_stuck_) qilin::rt::log("F9: no new frame for a second: finishing the capture");
                else qilin::rt::log("F9: no readable frame for a second: finishing the capture");
            }
            if (frames_.empty()) take_capture_frame();
            finish_capture();
            capture_stuck_ = false;
        }
    }
    const bool touch = update_touch() && (!open_ || peek_);
    if (((touch_device_ && open_) || touch || touch_try_until_) && !touch_font_) {
        ImFontAtlas* const fonts = ImGui::GetIO().Fonts;
        if (fonts->Fonts.empty()) fonts->AddFontDefault();  // (the menu's stays the first)
        touch_font_ = fonts->AddFontDefaultVector();
    }
    if (!peek_) moving_ = {};  // (a key or a button came back from it)
    if (open_) {
        drawn_at_ = SDL_GetTicks();
        live_ = false;  // (the pages say so again)
        const bool testing = std::exchange(testing_, false);
        touch_drawn_ = {};
        dreamcast::text::name_buttons();
        ImGui_ImplVulkan_NewFrame();
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, sized_, s_.menu_size, finger_sized_, finger_menu_);
        ImGui_ImplSDL3_NewFrame();
        menu_finger_input();
        if (!display_.focused() || peek_ || preview_input_.waiting() || testing)
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        menu_finger_scroll();
        if (moving_.on) place_touch(), draw_touch(ImGui::GetBackgroundDrawList(), touch_.layout(), true);
        else if (touch) draw_touch(ImGui::GetBackgroundDrawList(), touch_.layout(), touch_.show() == TouchControls::Show::All);
        if (moving_.on) say_at_foot("Drag each control to where you want it. Touch or click between them when you are done.");
        if (!peek_) draw_menu();
        ImGui::Render();
        drawn_ = true;
        display_.set_picture(picture_of(s_));  // shown at once, under the menu
        if (rumble_until_) {  // ("Try it": the game's own rumble stands still with the game)
            const bool on = SDL_GetTicks() < rumble_until_ && !close_asked_ && !quit_;
            const float strength = on ? float(s_.rumble_strength) / 100.0f : 0.0f;
            display_.rumble(strength, strength);
            if (!on) rumble_until_ = 0;
        }
        if (close_asked_ || quit_) {
            close_asked_ = false;
            if (quit_) {
                if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
                // (The way out waits for it: video.cpp's quit, through finish_saves.)
                save_settings_soon(folder_, s_, [file = qilin::utf8_path(settings_file(folder_))] {
                    qilin::rt::log("the settings can't be saved to %s", file.c_str());
                });
            } else {
                close();
            }
        }
        return;
    }
    // (Once the controls are up the hint has done its work, and would lie over them.)
    if (hint_ && (SDL_GetTicks() >= hint_until_ || touch_.show() == TouchControls::Show::All)) hint_ = false;
    const bool banner = banner_.any(SDL_GetTicks());
    // The controls alone, and nothing about them changed: the last frame's drawing stays.
    TouchPicture picture;
    const bool card = s_.vmu_screen && card_written_;
    if (touch && !hint_ && !banner && !s_.performance_overlay && !card)
        picture = {touch_.layout(), touch_.show(), touch_.stick(), touch_.pressed(), touch_.pad(), touch_.trigger(TouchKey::L), touch_.trigger(TouchKey::R), s_.touch_opacity};
    if (drawn_ && picture.show != TouchControls::Show::None && picture == touch_drawn_) return;
    touch_drawn_ = picture;
    if (hint_ || banner || s_.performance_overlay || touch || card) {
        dreamcast::text::name_buttons();
        ImGui_ImplVulkan_NewFrame();
        follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, sized_, s_.menu_size, finger_sized_, false);
        ImGui_ImplSDL3_NewFrame();
        if (!display_.focused() || peek_ || preview_input_.waiting())
            ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
        ImGui::NewFrame();
        if (touch) draw_touch(ImGui::GetBackgroundDrawList(), touch_.layout(), touch_.show() == TouchControls::Show::All);
        if (hint_ || banner) draw_hint();
        if (s_.performance_overlay) draw_frame_times();
        if (card) draw_card_screen();
        ImGui::Render();
        drawn_ = true;
        return;
    }
    drawn_ = false;
}

bool Menu::frame_times_shown() const { return s_.performance_overlay; }

void Menu::frame_shown() {
    ++frames_shown_;
    if (!ok_ || !frames_wanted_) return;
    capture_last_frame_ms_ = SDL_GetTicks();
    if (!take_capture_frame()) return;
    capture_last_picture_ms_ = SDL_GetTicks();
    if (--frames_wanted_ == 0) finish_capture();
}

bool Menu::key_bound(const char* name) const {
    for (const auto& list : s_.controls)
        for (const Binding& b : list)
            if (b.kind == Binding::kKey && SDL_strcasecmp(b.key.c_str(), name) == 0) return true;
    return false;
}

// F12: the picture as last shown, at the size it was drawn (the internal resolution's), as a PNG in
// the data folder's screenshots/, named for the moment ("Toy Commander 2026-12-22 18-04-05.png", with
// " (2)" and on for more in one second). Made and written on the file writer's thread; where it went
// is said where the hint goes. (From Punch-Out's.)
// The time of day for a file's name.
static std::string file_stamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = localtime_s(&local, &now) == 0;
#else
    const bool converted = localtime_r(&now, &local) != nullptr;
#endif
    char stamp[32] = "unknown time";
    if (converted) std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &local);
    return stamp;
}

// Each save on the memory card as a .dci, for a real Visual Memory or another program: from the card's file, as the
// game last wrote it, into a folder of its own each time.
void Menu::copy_saves_out() {
    qilin::host::file_writer().post([folder = folder_, out = folder_ / "export-saves" / file_stamp(), mailbox = written_] {
        std::string bytes, said;
        unsigned count = 0;
        bool failed = false;
        if (qilin::host::read_file(folder / "memory_card_a1.bin", bytes, nullptr, card::kCard)) {
            const std::vector<uint8_t> image(bytes.begin(), bytes.end());
            std::error_code ec;
            for (const card::Save& save : card::saves(image)) {
                if (!count && !failed) std::filesystem::create_directories(out, ec);
                const std::vector<uint8_t> dci = card::to_dci(save);
                const std::string name = card::file_name(save, count + (failed ? 1u : 0u));
                if (qilin::host::atomic_write(out / name, std::string(dci.begin(), dci.end()))) ++count;
                else failed = true;
            }
        }
        if (failed) said = "The saves couldn't be copied to " + qilin::utf8_path(out);
        else if (count) said = "Saves copied to " + qilin::utf8_path(out);
        else said = "There is no save on the memory card yet.";
        const std::lock_guard hold(mailbox->m);
        mailbox->capture_banner = said;
    });
}

void Menu::screenshot() {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (!frame_source_ || !frame_source_(rgba, w, h)) {
        notify("No picture to take a screenshot of yet.", 4000);
        return;
    }
    std::vector<uint32_t> opaque(size_t{w} * h);  // (its alpha is the console's own business)
    if (rgba.size() < opaque.size() * 4) return;
    std::memcpy(opaque.data(), rgba.data(), opaque.size() * 4);
    for (uint32_t& pixel : opaque) reinterpret_cast<uint8_t*>(&pixel)[3] = 255;
    std::string title = QILIN_APP_TITLE;  // (without what a file's name can't have)
    std::erase_if(title, [](char c) { return std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos; });
    qilin::host::file_writer().post([dir = folder_ / "screenshots", base = title + " " + file_stamp(), w, h, pixels = std::move(opaque), mailbox = written_] {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string said = "The screenshot couldn't be written: too many in one second.", error;
        for (unsigned n = 1; n <= 99; ++n) {
            const std::filesystem::path file = dir / qilin::native_path(base + (n > 1 ? " (" + std::to_string(n) + ")" : std::string()) + ".png");
            const host::NewPng result = host::save_new_png(file, w, h, pixels.data(), error);
            if (result == host::NewPng::kept) continue;  // (one already so named)
            said = result == host::NewPng::written ? "Screenshot: " + qilin::utf8_path(file) : "The screenshot couldn't be written: " + error;
            break;
        }
        const std::lock_guard hold(mailbox->m);
        mailbox->capture_banner = said;
    });
}

// What a report needs of the program and the machine: no folders, no names of the player's devices.
std::string Menu::report_details() const {
    std::string info = std::string(QILIN_APP_TITLE " QilinRecomp ") + QILIN_VERSION + " (" + SDL_GetPlatform() + ")\n";
    info += "computer: " + std::to_string(SDL_GetNumLogicalCPUCores()) + " threads, " + std::to_string(SDL_GetSystemRAM()) + " MB of memory\n";
    info += "graphics device: " + display_.device_name() + "\n";
    info += "driver: " + display_.gpu().driver + "\n";
    std::string layers;
    for (const std::string& layer : display_.gpu().layers) layers += (layers.empty() ? "" : ", ") + layer;
    info += "Vulkan layers of other programs: " + (layers.empty() ? std::string("none") : layers) + "\n";
    info += "internal resolution: " + std::to_string(s_.scale ? s_.scale : screens_scale_) + "x\n";
    info += "settings changed from the defaults: " + changed_settings(s_) + "\n";
    const host::FrameTimes::Summary ft = display_.frame_times().summary();
    char line[192];
    std::snprintf(line, sizeof line, "frame times: %.1f fps (%.2f ms), 1%% low %.1f, 0.1%% low %.1f, worst %.1f ms over %u frames\n", ft.fps,
                  ft.average_ms, ft.low1_fps, ft.low01_fps, ft.worst_ms, unsigned(ft.frames));
    return info + line;
}

void Menu::open_data_folder() {
    // (Saves, screenshots, captures and texture packs are all in it.)
    std::string url = "file://";
    const std::u8string generic = host::plain_folder(folder_).generic_u8string();
    const std::string path(generic.begin(), generic.end());
    if (!path.starts_with('/')) url += '/';
    for (const char ch : path) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c < 0x80 && std::isalnum(c)) || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') {
            url += ch;
        } else {
            char hex[4];
            std::snprintf(hex, sizeof hex, "%%%02X", unsigned(c));
            url += hex;
        }
    }
    about_note_.clear();
    if (!SDL_OpenURL(url.c_str())) about_note_ = std::string("The folder couldn't be opened: ") + SDL_GetError() + ". It is " + qilin::utf8_path(folder_);
}

bool Menu::take_capture_frame() {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (frame_source_ && frame_source_(rgba, w, h)) {
        if (rgba.empty() || rgba.size() != size_t{w} * h * 4) return false;
        // Made a PNG on the file writer's thread, before the archive that takes it: this one draws.
        auto png = std::make_shared<std::vector<uint8_t>>();
        frames_.push_back(png);
        qilin::host::file_writer().post([png, w, h, pixels = std::move(rgba)] { *png = host::png_rgb(pixels, w, h); });
        return true;
    }
    return false;
}

// captures/capture-<date>-<time>.tar in the data folder: the pictures, the
// log so far, the settings, and what the program knows of the machine (from
// Mario Kart: Double Dash!!'s and Ridge Racer 7's).
void Menu::finish_pending_capture() {
    if (frames_wanted_) finish_capture(true);
    // The way out: a capture still being written is waited for, and where it went said.
    if (qilin::host::file_writer().busy()) (void)qilin::host::wait_for_file_writes();
    take_written_files();
}

// What's in it is gathered here; the tar (megabytes, synced to the disk) is written on the file writer's
// thread, and where it went said at a later tick (or at the way out: finish_pending_capture).
void Menu::finish_capture(bool exiting) {
    frames_wanted_ = 0;
    std::fflush(nullptr);  // the log, as far as it has got
    const std::filesystem::path dir = folder_ / "captures";
    const std::string name = qilin::host::capture_archive_name();
    const std::filesystem::path file = dir / (name + ".tar");
    std::string info = report_details();
    for (const std::string& detail : frame_details_) info += detail + "\n";
    info += "frames captured: " + std::to_string(frames_.size()) +
            (exiting ? " (capture ended when the game closed)\n"
             : open_ ?  " (capture ended while settings paused the game)\n"
             : capture_stuck_ ? " (the game stopped drawing before capture completed)\n"
                              : "\n");
    info += "frames shown so far: " + std::to_string(frames_shown_) + "\n";
#if defined(QILIN_IOS)
    const std::filesystem::path game_log = folder_ / "log.txt";  // (stderr, there: host/src/ios.cpp)
    const std::string log_name = name + "/log.txt";
#else
    const std::filesystem::path game_log = folder_ / QILIN_APP ".log";  // (the game's main.cpp)
    const std::string log_name = name + "/" QILIN_APP ".log";
#endif
    qilin::host::file_writer().post([dir, name, file, game_log, log_name, details = std::move(info), pictures = std::move(frames_),
                                     settings = settings_text(s_), mailbox = written_]() mutable {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        host::TarWriter tar(file);
        for (size_t i = 0; i < pictures.size(); ++i)
            if (!pictures[i]->empty()) tar.add(name + "/frame_" + std::to_string(i + 1) + ".png", pictures[i]->data(), pictures[i]->size());
        tar.add_text(name + "/" QILIN_APP ".ini", settings);
        if (!tar.add_text_file(log_name, game_log)) details += "game log unavailable\n";
        tar.add_text(name + "/info.txt", details);
        const bool ok = tar.close();
        const std::lock_guard hold(mailbox->m);
        mailbox->capture_banner =
            ok ? "Captured for a report: " + qilin::utf8_path(file) : "The capture couldn't be written to " + qilin::utf8_path(file);
    });
    frames_.clear();
}

// F3: how evenly frames reach the screen, top left. The lows are the frame
// rates of the slowest 1% and 0.1% of frames over the last 20 s.
void Menu::draw_frame_times() {
    const host::FrameTimes& t = display_.frame_times();
    const host::FrameTimes::Summary s = t.summary();
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(ImVec2(at.x + 8.0f, at.y + 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##frame times", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (s.frames == 0) {
        ImGui::TextUnformatted("frame times: waiting for frames");
    } else {
        ImGui::Text("%.1f fps  %.2f ms", s.fps, s.average_ms);
        ImGui::Text("1%% low %.1f  0.1%% low %.1f", s.low1_fps, s.low01_fps);
        ImGui::Text("worst %.1f ms", s.worst_ms);
        std::array<float, 240> samples;
        const auto recent = t.recent(samples);
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f, ImVec2(240.0f, 48.0f));
    }
    ImGui::PushTextWrapPos(ImGui::GetStyle().WindowPadding.x + std::max(240.0f, 18 * ImGui::GetFontSize()));
    for (const std::string& line : frame_details_) ImGui::TextUnformatted(line.c_str());
    ImGui::PopTextWrapPos();
    ImGui::End();
}

// The memory card's screen, four window points a dot, at the picture's top right.
void Menu::draw_card_screen() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    const float dot = std::max(2.0f, std::floor(size.y / 240.0f)), pad = 2 * dot;
    const ImVec2 from(at.x + size.x - 48 * dot - 3 * pad, at.y + 2 * pad), to(from.x + 48 * dot + pad, from.y + 32 * dot + pad);
    ImDrawList* const list = ImGui::GetBackgroundDrawList();
    list->AddRectFilled(ImVec2(from.x - pad, from.y - pad), to, IM_COL32(170, 190, 160, 235), pad);
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 48;) {
            const auto dark = [&](unsigned i) { return (card_dots_[y * 6 + i / 8] >> (7 - i % 8)) & 1u; };
            if (!dark(x)) {
                ++x;
                continue;
            }
            const unsigned first = x;
            while (x < 48 && dark(x)) ++x;
            list->AddRectFilled(ImVec2(from.x + float(first) * dot, from.y + float(y) * dot), ImVec2(from.x + float(x) * dot, from.y + float(y + 1) * dot),
                                IM_COL32(20, 30, 60, 255));
        }
}

void Menu::draw_hint() {
    const char* const note = banner_.note(SDL_GetTicks());
    const char* const paused = banner_.paused();
    if (*note) say_at_foot(note, paused);
    else say_at_foot(*paused ? paused : kHint);
}

void Menu::say_at_foot(const char* words, const char* more) const {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    const float pad = 12.0f;
    ImGui::SetNextWindowPos(ImVec2(at.x + pad, at.y + size.y - pad), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##hint", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushTextWrapPos(std::max(1.0f, size.x - 2 * pad - ImGui::GetStyle().WindowPadding.x));  // (a long one in lines, not past the edge)
    ImGui::TextUnformatted(words);
    if (*more) ImGui::TextUnformatted(more);
    ImGui::PopTextWrapPos();
    ImGui::End();
}

namespace {
const char* g_extra_tab_title = nullptr;
void (*g_extra_tab_draw)() = nullptr;
}

void Menu::set_control_note(Control control, ControlNote does) { g_control_notes[control] = does; }
bool Menu::driving_game() { return g_control_notes[kCtlR] == ControlNote::gas; }

static bool g_rate_unknown = false;
void Menu::explain_frame_rate(bool unknown) { g_rate_unknown = unknown; }

void Menu::set_extra_tab(const char* title, void (*draw)()) {
    g_extra_tab_title = title;
    g_extra_tab_draw = draw;
}

void Menu::draw_menu() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowBgAlpha(0.88f);
    if (std::exchange(focus_next_, false)) {
        ImGui::SetNextWindowFocus();
        ImGui::SetNavCursorVisible(true);  // (the first press of a controller's A or Enter counts: begin_question)
    }
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(QILIN_APP_TITLE " - settings (the game is paused)");
    // Close and Quit, top right on every page (Quit was at the bottom of the Game page, easy to miss).
    const ImGuiStyle& st = ImGui::GetStyle();
    const float buttons = ImGui::CalcTextSize(finger_menu_ ? "Close" : "Close (Esc)").x + ImGui::CalcTextSize("Quit the game").x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (ImGui::Button(finger_menu_ ? "Close" : "Close (Esc)")) close_asked_ = true;  // tick() closes it, once the frame is built
    if (available >= buttons) ImGui::SameLine();
    // Quit asks first: it is one press beside Close, where the menu opens, and the game's progress
    // since its last save goes with it.
    if (ImGui::Button("Quit the game")) ImGui::OpenPopup("Quit?");
    if (begin_question(static_cast<SDL_Window*>(display_.sdl_window()), "Quit?")) {
        ImGui::TextUnformatted("Quit " QILIN_APP_TITLE "? Progress since the game last saved is lost.");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button("Keep playing") || question_left()) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button("Quit")) {
            quit_ = true;
            ImGui::CloseCurrentPopup();
        }
        end_question();
    }
    if (disc_question_ && !ImGui::IsPopupOpen("Disc?")) ImGui::OpenPopup("Disc?");
    if (begin_question(static_cast<SDL_Window*>(display_.sdl_window()), "Disc?")) {
        ImGui::TextUnformatted("The disc image can't be read. Connect its drive again, then try again.");
        ImGui::TextUnformatted("If the drive is connected, the image may be damaged.");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button("Try again")) {
            close_asked_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Quit")) quit_ = true;  // (refused once with a save unwritten: the question stays)
        end_question();
    }
    if (const char* const note = banner_.note(SDL_GetTicks()); *note) ImGui::TextWrapped("%s", note);
    ImGui::Separator();
    if (ImGui::BeginTabBar("pages")) {
        if (ImGui::BeginTabItem("Controls")) {
            controls_page();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Display")) {
            display_page();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Game")) {
            game_page();
            ImGui::EndTabItem();
        }
        if (draw_distance_ && ImGui::BeginTabItem("Graphics")) {
            // Original shows the console's distance: a choice here would be lost when it's unticked.
            const bool original = bool(s_.enhanced_display);
            ImGui::BeginDisabled(original);
            char label[24];
            std::snprintf(label, sizeof label, s_.draw_distance == 1 ? "Original (1x)" : "%ux", s_.draw_distance);
            if (ImGui::BeginCombo("Draw distance", label)) {
                for (unsigned distance : {1u, 2u, 4u, 8u, 16u}) {
                    std::snprintf(label, sizeof label, distance == 1 ? "Original (1x)" : "%ux", distance);
                    if (ImGui::Selectable(label, s_.draw_distance == distance)) s_.draw_distance = distance;
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            ImGui::TextWrapped(original ? "Original (on the Display page) draws the console's distance: untick it to choose."
                                        : "Higher draw distances can reduce frame rate.");
            ImGui::EndTabItem();
        }
        if (g_extra_tab_draw && ImGui::BeginTabItem(g_extra_tab_title)) {
            g_extra_tab_draw();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

// What each controller does just now: its buttons, its sticks and triggers as the game gets them, its battery.
void Menu::test_controllers() {
    if (std::exchange(end_test_, false)) ImGui::SetNextItemOpen(false);
    if (!ImGui::TreeNode("Test the controllers")) return;
    live_ = true;
    const std::vector<host::Display::Controller> all = display_.controllers();
    // Every button is there to be tried, so none of them works the menu meanwhile: B held for a second ends it.
    testing_ = !all.empty();
    if (testing_) ImGui::TextWrapped("The controller doesn't work this menu during the test. Hold B or Circle for a second to end it.");
    const bool held = std::any_of(all.begin(), all.end(), [](const auto& c) { return c.b_held; });
    if (!held) test_held_since_ = 0;
    else if (const uint64_t now = SDL_GetTicks(); !test_held_since_) test_held_since_ = now;
    else if (now - test_held_since_ >= 1000) end_test_ = true, testing_ = false, test_held_since_ = 0;
    if (all.empty()) ImGui::TextDisabled("No controller is connected.");
    for (size_t i = 0; i < all.size(); ++i) {
        const host::Display::Controller& c = all[i];
        ImGui::PushID(int(i));
        ImGui::Bullet();
        ImGui::TextUnformatted((c.player >= 0 ? c.name + " (" + char('A' + c.player) + ")" : c.name).c_str());
        if (c.battery >= 0) ImGui::TextDisabled(c.charging ? "Battery: %d%%, charging" : "Battery: %d%%", c.battery);
        std::string pressed;
        for (uint32_t bits = c.buttons; bits; bits &= bits - 1) {
            const Binding b{Binding::kPad, lowest_bit(bits), {}};
            if (pad_button_name(b.pad)) pressed += (pressed.empty() ? "" : ", ") + text::say(binding_label(b));
        }
        ImGui::TextUnformatted(pressed.empty() ? "Press its buttons, move its sticks." : pressed.c_str());
        // The sticks as dots in their circles, the left with the dead zone it has in the game; the triggers as bars.
        const float r = ImGui::GetFontSize() * 2, gap = r * 0.5f;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImDrawList* const to = ImGui::GetWindowDrawList();
        const ImU32 edge = ImGui::GetColorU32(ImGuiCol_TextDisabled), dot = ImGui::GetColorU32(ImGuiCol_Text);
        const auto stick = [&](float left, float x, float y) {
            const ImVec2 middle(at.x + left + r, at.y + r);
            to->AddCircle(middle, r, edge);
            to->AddCircleFilled(ImVec2(middle.x + std::clamp(x, -1.0f, 1.0f) * r, middle.y + std::clamp(y, -1.0f, 1.0f) * r), r * 0.15f, dot);
        };
        float x = c.lx, y = c.ly;
        apply_stick_deadzone(x, y, s_.stick_deadzone);
        x = steered(x, s_.steering_reach, s_.steering_gentle);
        stick(0, x, y), stick(2 * r + gap, c.rx, c.ry);
        const auto trigger = [&](float left, float far) {
            const float w = r * 0.4f, h = 2 * r;
            to->AddRectFilled(ImVec2(at.x + left, at.y + h * (1 - std::clamp(far, 0.0f, 1.0f))), ImVec2(at.x + left + w, at.y + h), dot);
            to->AddRect(ImVec2(at.x + left, at.y), ImVec2(at.x + left + w, at.y + h), edge);
        };
        trigger(4 * r + 2 * gap, trigger_travel(c.lt, s_.trigger_deadzone)), trigger(4.4f * r + 3 * gap, trigger_travel(c.rt, s_.trigger_deadzone));
        ImGui::Dummy(ImVec2(4.8f * r + 3 * gap, 2 * r));
        ImGui::PopID();
    }
    ImGui::TreePop();
}

void Menu::steering_settings() {
    if (!ImGui::TreeNode("Steering")) return;
    int reach = int(s_.steering_reach), gentle = int(s_.steering_gentle), keys = int(s_.key_steering);
    if (ImGui::SliderInt("The whole way at", &reach, 20, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.steering_reach = unsigned(reach);
    ImGui::TextDisabled("(of the stick's or the wheel's travel; about 30 for a wheel that turns 900 degrees)");
    if (ImGui::SliderInt("Gentler near the middle", &gentle, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.steering_gentle = unsigned(gentle);
    if (ImGui::SliderInt("Keys turn it over", &keys, 0, 1000, keys ? "%d ms" : "at once", ImGuiSliderFlags_AlwaysClamp)) s_.key_steering = unsigned(keys);
    ImGui::Checkbox("Steer by tilting", &s_.tilt_steering);
    ImGui::TextDisabled(touch_device_ ? "(this device, or a controller with motion sensors, turned like a steering wheel)"
                                      : "(a controller with motion sensors, turned like a steering wheel)");
    if (s_.tilt_steering && driving_game()) ImGui::TextDisabled("(while you use the gas or the brake; a stick pushed further goes first)");
    if (int full = int(s_.tilt_full); s_.tilt_steering && ImGui::SliderInt("Tilted the whole way", &full, 10, 60, "%d°", ImGuiSliderFlags_AlwaysClamp))
        s_.tilt_full = unsigned(full);
    // The left stick's answer, from the middle to its end.
    std::array<float, 33> line;
    for (size_t i = 0; i < line.size(); ++i) line[i] = steered(float(i) / float(line.size() - 1), s_.steering_reach, s_.steering_gentle);
    ImGui::PlotLines("##steering", line.data(), int(line.size()), 0, nullptr, 0.0f, 1.0f, ImVec2(ImGui::GetFontSize() * 8, ImGui::GetFontSize() * 4));
    ImGui::TreePop();
}

void Menu::controls_page() {
    ImGui::SeparatorText("Controllers");
    if (display_.controllers_connected() == 0)
        ImGui::TextDisabled(touch_device_ ? "None connected: touch the screen in the game to play with the controls drawn on it."
                                         : "None connected: the keyboard plays the Dreamcast controller on port A.");
    else ImGui::TextDisabled("Each controller takes the next port when it first has a button pressed.");
    for (unsigned port = 0; port < 4; ++port) {
        const std::string name = display_.player_controller(port);
        const std::string plays = name.empty() ? (port + 1 == s_.keyboard_player && port != 0 ? "the keyboard"
                                                  : port != 0 || s_.keyboard_player != 1     ? "nobody yet"
                                                                : touch_device_ ? "the controls on the screen (and the first controller to press a button)"
                                                                                : "the keyboard (and the first controller to press a button)")
                                               : name + (port + 1 == s_.keyboard_player ? ", and the keyboard" : "");
        ImGui::Bullet();
        ImGui::Text("Port %c: %s", 'A' + port, plays.c_str());
    }
    if (ImGui::IsWindowAppearing() || SDL_GetTicks() - refused_asked_ >= 2000) refused_pads_ = display_.refused_controllers(), refused_asked_ = SDL_GetTicks();
    for (const std::string& name : refused_pads_)
        ImGui::TextWrapped("%s is connected, but this account may not read it: the steam-devices package has the rules that allow it.", name.c_str());
    if (!touch_device_) {
        static constexpr const char* kPorts[] = {"Port A", "Port B", "Port C", "Port D"};
        int port = int(s_.keyboard_player) - 1;
        if (ImGui::Combo("The keyboard plays", &port, kPorts, 4)) s_.keyboard_player = unsigned(port) + 1;
    }
    if (ImGui::Button("Choose the ports again")) display_.reset_player_order();
    ImGui::SameLine();
    ImGui::TextDisabled("(then press a button on each controller, in port order)");
    ImGui::Checkbox("Rumble", &s_.rumble);
    int strength = int(s_.rumble_strength);
    ImGui::BeginDisabled(!s_.rumble);
    if (ImGui::SliderInt("Rumble strength", &strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.rumble_strength = unsigned(strength);
    ImGui::SameLine();
    if (ImGui::Button("Try it")) rumble_until_ = SDL_GetTicks() + 700;
    ImGui::EndDisabled();
    int deadzone = int(s_.stick_deadzone);
    if (ImGui::SliderInt("Stick dead zone", &deadzone, 0, 50, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.stick_deadzone = unsigned(deadzone);
    ImGui::SameLine();
    ImGui::TextDisabled("(0: the game's own; more for a stick that drifts)");
    int play = int(s_.trigger_deadzone);
    if (ImGui::SliderInt("Trigger dead zone", &play, 0, 50, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.trigger_deadzone = unsigned(play);
    ImGui::SameLine();
    ImGui::TextDisabled("(more for a trigger or pedal that doesn't come back all the way)");
    steering_settings();
    ImGui::Checkbox("Show the memory card's screen", &s_.vmu_screen);
    test_controllers();

    touch_settings();

    ImGui::SeparatorText("Dreamcast controller");
    ImGui::TextUnformatted("Trigger-to-trigger bindings preserve analogue control.");
    if (ImGui::BeginTable("bindings", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Button", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ImGui::TableSetupColumn("Pressed by (click one to remove it)", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.15f);
        ImGui::TableHeadersRow();
        for (unsigned c = 0; c < kControlCount; ++c) {
            ImGui::PushID(int(c));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (finger_menu_) ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(control_label(Control(c)));
            if (c == kCtlHoldR) ImGui::TextDisabled(driving_game() ? "(until you press it again, or L: the gas on a long road)" : "(until you press it again, or L)");
            if (const char* const does = said(g_control_notes[c])) ImGui::TextDisabled("%s", text::say(does).c_str());
            ImGui::TableNextColumn();
            if (capture_ == int(c)) {
                const uint64_t left = capture_until_ > SDL_GetTicks() ? (capture_until_ - SDL_GetTicks() + 999) / 1000 : 0;
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Press a key, a pad button or click... (Esc: cancel, %u s)",
                                   unsigned(left));
            } else {
                auto& list = s_.controls[c];
                if (list.empty()) ImGui::TextDisabled("unused");
                for (size_t i = 0; i < list.size(); ++i) {
                    ImGui::PushID(int(i));
                    if (i) ImGui::SameLine();
                    if (small_button(shown_binding(list[i]).c_str())) {
                        list.erase(list.begin() + std::ptrdiff_t(i));
                        controls_changed_ = true;
                        note_.clear();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(capture_ >= 0);
            if (small_button("Add")) {
                begin_capture(int(c));
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!note_.empty()) ImGui::TextUnformatted(note_.c_str());
    if (asked(static_cast<SDL_Window*>(display_.sdl_window()), "Back to the default controls", "Every key and button set here goes back to its default.", "Keep mine", "Back to the defaults")) {
        const Settings d = default_settings();
        for (unsigned c = 0; c < kControlCount; ++c) s_.controls[c] = d.controls[c];
        controls_changed_ = true;
        note_.clear();
    }
    ImGui::TextDisabled("An input on one control moves there from another.");
    ImGui::TextDisabled("%s", kKeys);
}

void Menu::picture_colours() {
    if (!ImGui::TreeNode("Colours")) return;
    const auto percent = [](const char* label, unsigned& value, int least, int most) {
        int v = int(value);
        if (ImGui::SliderInt(label, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
    };
    percent("Brightness", s_.brightness, 50, 150);
    percent("Contrast", s_.contrast, 50, 150);
    percent("Gamma (higher: lighter shadows)", s_.gamma, 50, 200);
    percent("Saturation", s_.saturation, 0, 200);
    static constexpr const char* kAids[] = {"Off", "Weak red", "Weak green", "Weak blue"};
    int aid = int(s_.colour_aid);
    if (ImGui::Combo("Colour blindness aid", &aid, kAids, 4)) s_.colour_aid = host::ColourAid(aid);
    if (s_.colour_aid != host::ColourAid::none) percent("The aid's strength", s_.colour_aid_strength, 0, 100);
    if (ImGui::Button("The game's own colours")) {
        s_.brightness = s_.contrast = s_.gamma = s_.saturation = s_.colour_aid_strength = 100;
        s_.colour_aid = host::ColourAid::none;
    }
    ImGui::TreePop();
}

void Menu::display_page() {
    bool original = bool(s_.enhanced_display);
    if (ImGui::Checkbox("Original", &original)) set_original_display(s_, original);
    if (original) {
        ImGui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        return;
    }
#if !defined(QILIN_MENU_HANDHELD)  // a phone or tablet: the whole screen, always
    ImGui::SeparatorText("Window");
    bool full = qilin::host::steam_game_mode() ? s_.fullscreen : display_.fullscreen();
    if (ImGui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        if (!qilin::host::steam_game_mode()) display_.set_fullscreen(full);  // (there for the desktop only: a window would be blurred)
        s_.fullscreen = full;
    }
    {
        const std::string current = s_.monitor.empty() ? "The main display" : s_.monitor;
        if (ImGui::BeginCombo("Display", current.c_str())) {
            if (ImGui::Selectable("The main display", s_.monitor.empty())) {
                s_.monitor.clear();
                display_.move_to("");
            }
            const std::vector<std::string> names = display_.monitors();
            for (size_t i = 0; i < names.size(); ++i) {
                ImGui::PushID(int(i));
                if (::ImGui::Selectable(names[i].c_str(), names[i] == s_.monitor)) {
                    s_.monitor = names[i];
                    display_.move_to(names[i]);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
#endif

    ImGui::SeparatorText("In one press");
    if (ImGui::Button("Light")) set_picture_preset(s_, PicturePreset::light);
    ImGui::SameLine();
    if (ImGui::Button("Balanced")) set_picture_preset(s_, PicturePreset::balanced);
    ImGui::SameLine();
    if (ImGui::Button("Best")) set_picture_preset(s_, PicturePreset::best);
    ImGui::SameLine();
    if (ImGui::Button("Least delay")) {
        least_delay(s_);
#if !defined(QILIN_MENU_HANDHELD)
        if (display_.fullscreen()) {  // (the mode depends on vsync)
            display_.set_picture(picture_of(s_));
            display_.set_fullscreen(true);
        }
#endif
    }
    if (frame_rates_) ImGui::TextDisabled("These set the resolution, smoothing, filtering and frame rate: Light the game's own frame rate, Balanced and Best the screen's. Light for a weak graphics card, Best for a strong one. Least delay turns vsync off: the picture may tear.");
    else ImGui::TextDisabled("These set the resolution, smoothing and filtering. Light for a weak graphics card, Best for a strong one. Least delay turns vsync off: the picture may tear.");

    ImGui::SeparatorText("Picture");
    if (aspect_) {
        // The picture's shape: the game's world is widened to it (video.cpp); auto is the
        // window's own, whatever it is.
        struct Shape {
            unsigned w, h;
            const char* name;
        };
        static constexpr Shape kShapes[] = {
            {0, 0, "Auto (the screen's shape)"}, {4, 3, "4:3 (the original)"}, {16, 10, "16:10"},
            {16, 9, "16:9"}, {64, 27, "21:9 ultrawide"}, {32, 9, "32:9 super ultrawide"},
        };
        std::string current = std::to_string(s_.aspect_w) + ":" + std::to_string(s_.aspect_h);
        for (const Shape& k : kShapes)
            if (k.w == s_.aspect_w && k.h == s_.aspect_h) current = k.name;
        if (ImGui::BeginCombo("Aspect ratio", current.c_str())) {
            for (const Shape& k : kShapes)
                if (ImGui::Selectable(k.name, k.w == s_.aspect_w && k.h == s_.aspect_h)) s_.aspect_w = k.w, s_.aspect_h = k.h;
            ImGui::EndCombo();
        }
        ImGui::TextDisabled("(wider: more at the sides, never stretched; movies stay 4:3)");
        if (!aspect_note_.empty()) ImGui::TextDisabled("%s", aspect_note_.c_str());
    }
    int mode = int(s_.scaling);
    ImGui::RadioButton("Whole multiples (sharpest)", &mode, int(host::Scaling::integer));
    ImGui::SameLine();
    ImGui::RadioButton("Fit", &mode, int(host::Scaling::fit));
    ImGui::SameLine();
    ImGui::RadioButton("Fill the window", &mode, int(host::Scaling::stretch));
    s_.scaling = host::Scaling(mode);
    picture_colours();
    int look = int(s_.look);
    ImGui::RadioButton("Plain", &look, int(host::Look::plain));
    ImGui::SameLine();
    ImGui::RadioButton("CRT television", &look, int(host::Look::crt));
    s_.look = host::Look(look);
    if (s_.look == host::Look::crt) {
        int scan = int(s_.scanlines), mask = int(s_.mask);
        if (ImGui::SliderInt("Scanlines", &scan, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.scanlines = unsigned(scan);
        if (ImGui::SliderInt("Phosphor stripes", &mask, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.mask = unsigned(mask);
        ImGui::TextDisabled("The raster is the console's own lines: it shows best at Whole multiples, or a large window.");
    } else {
        ImGui::Checkbox("Smooth", &s_.smooth);
        ImGui::SameLine();
    }
    [[maybe_unused]] const bool was_vsync = s_.vsync;
    ImGui::Checkbox("Vsync", &s_.vsync);
    ImGui::BeginDisabled(!s_.vsync);
    ImGui::Checkbox("Low latency (with vsync: at most one frame waiting)", &s_.low_latency);
    ImGui::EndDisabled();
    if (frame_rates_) {
        // The usual rates, the display's and unlimited, and any other number the file has.
        const double hz = display_.refresh_rate();
        std::vector<unsigned> rates = {kFrameRateOriginal, 60, 120, 144, 165, 240, kFrameRateDisplay, kFrameRateUnlimited};
        if (std::find(rates.begin(), rates.end(), s_.frame_rate) == rates.end()) rates.insert(rates.end() - 2, s_.frame_rate);
        const auto label = [&](unsigned r) {
            char text[48];
            if (r == kFrameRateOriginal) return std::string("Original");
            if (r == kFrameRateUnlimited) return std::string("Unlimited (with vsync: the display's)");
            if (r == kFrameRateDisplay) {
                if (hz > 0) std::snprintf(text, sizeof text, "The display's (%.0f)", hz);
                else std::snprintf(text, sizeof text, "The display's");
                return std::string(text);
            }
            std::snprintf(text, sizeof text, "%u", r);
            return std::string(text);
        };
        if (ImGui::BeginCombo("Frame rate", label(s_.frame_rate).c_str())) {
            for (const unsigned r : rates)
                if (ImGui::Selectable(label(r).c_str(), s_.frame_rate == r)) s_.frame_rate = r;
            ImGui::EndCombo();
        }
    } else if (g_rate_unknown) {
        ImGui::TextDisabled("This disc's program differs from the one this port was made with: the game keeps its own frame rate.");
    }
#if defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Ease off when the device is hot or saves its battery", &s_.ease_off);
    ImGui::Checkbox("Frame times", &s_.performance_overlay);
#else
    if (computer_battery().there || s_.ease_off)
        ImGui::Checkbox("Ease off while the computer runs on its battery", &s_.ease_off);
    ImGui::Checkbox("Frame times (F3)", &s_.performance_overlay);
#endif
#if !defined(QILIN_MENU_HANDHELD)  // a phone or tablet: the display's own refresh, no modes to choose
    ImGui::SeparatorText("Refresh rate");
    const bool was_match = s_.match_refresh, was_vrr = s_.variable_refresh;
    ImGui::Checkbox("Fullscreen at a multiple of 60 Hz (120 Hz on a 144 Hz monitor)", &s_.match_refresh);
    ImGui::Checkbox("Variable refresh (G-Sync, FreeSync: on in the driver too)", &s_.variable_refresh);
    // (Vsync too: without it full screen keeps the desktop's mode, so turned on it stayed at 144 Hz with
    // uneven frames until full screen was left and entered again.)
    if ((was_match != s_.match_refresh || was_vrr != s_.variable_refresh || was_vsync != s_.vsync) && display_.fullscreen()) {
        display_.set_picture(picture_of(s_));
        display_.set_fullscreen(true);  // the mode for the new choice
    }
    if (!display_.mode_note().empty()) ImGui::TextWrapped("%s", display_.mode_note().c_str());
#endif
    if (ImGui::Button("Look at the picture")) peek_ = true;
    ImGui::SameLine();
    ImGui::TextDisabled(finger_menu_ ? "(touch the screen to come back)" : "(any key or button comes back)");
    int size = int(s_.menu_size);
    if (ImGui::SliderInt("Menu size", &size, int(Settings::kMenuSizeLeast), int(Settings::kMenuSizeMost), "%d%%", ImGuiSliderFlags_AlwaysClamp))
        s_.menu_size = unsigned(size);
#if defined(QILIN_MENU_HANDHELD)
    constexpr const char* kKept = "Every setting of the picture goes back to its default,\nbut the graphics device.";
#else
    constexpr const char* kKept = "Every setting of the picture goes back to its default,\nbut the window, the display and the graphics device.";
#endif
    if (asked(static_cast<SDL_Window*>(display_.sdl_window()), "Picture settings back to the defaults", kKept,
              "Keep mine", "Back to the defaults")) {
        default_picture(s_);
#if !defined(QILIN_MENU_HANDHELD)
        if (display_.fullscreen()) {
            display_.set_picture(picture_of(s_));
            display_.set_fullscreen(true);
        }
#endif
    }

    ImGui::SeparatorText("Enhancements");
    int scale = int(s_.scale);
    char label[96];
    if (scale == 0) std::snprintf(label, sizeof label, "Auto (the screen's height: %ux now)", screens_scale_);
    else std::snprintf(label, sizeof label, "%dx (%dx%d)", scale, 640 * scale, 480 * scale);
    if (ImGui::SliderInt("Internal resolution", &scale, 0, 8, label, ImGuiSliderFlags_AlwaysClamp)) s_.scale = unsigned(scale);
    ImGui::TextDisabled("The GPU's work grows with the square: 8x is 64 times the pixels of 1x, 4x 16 times.");
    const float limit = display_.gpu().max_anisotropy;
    ImGui::BeginDisabled(limit <= 1.0f);
    static constexpr unsigned kAniso[] = {1, 2, 4, 8, 16};
    std::snprintf(label, sizeof label, s_.anisotropy == 1 ? "%ux (the console's)" : "%ux", s_.anisotropy);
    if (ImGui::BeginCombo("Anisotropic filtering", label)) {
        for (unsigned a : kAniso) {
            if (float(a) > limit && a > 1) continue;
            std::snprintf(label, sizeof label, a == 1 ? "%ux (the console's)" : "%ux", a);
            if (ImGui::Selectable(label, s_.anisotropy == a)) s_.anisotropy = a;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (limit <= 1.0f) ImGui::TextDisabled("This GPU has no anisotropic filtering.");
    else if (float(s_.anisotropy) > limit) ImGui::TextDisabled("This GPU has up to %.0fx: %.0fx is used.", double(limit), double(limit));
    else ImGui::TextDisabled("For the textures the game filters; its unfiltered ones stay as they are.");
    const auto& gpu = display_.gpu();
    static constexpr unsigned kSamples[] = {1, 2, 4, 8};
    std::snprintf(label, sizeof label, s_.msaa == 1 ? "Off (the console's)" : "%ux", s_.msaa);
    if (ImGui::BeginCombo("Anti-aliasing (MSAA)", label)) {
        for (unsigned n : kSamples) {
            if (!gpu.takes_samples(n)) continue;
            std::snprintf(label, sizeof label, n == 1 ? "Off (the console's)" : "%ux", n);
            if (ImGui::Selectable(label, s_.msaa == n)) s_.msaa = n;
        }
        ImGui::EndCombo();
    }
    if (const unsigned used = gpu.samples_up_to(s_.msaa); used != s_.msaa)
        ImGui::TextDisabled("This GPU doesn't take %ux: %ux is used.", s_.msaa, used);
    else ImGui::TextDisabled("Smooths polygons' edges; more samples, more GPU work.");
    ImGui::Checkbox("SMAA anti-aliasing", &s_.smaa);
    ImGui::SameLine();
    ImGui::TextDisabled("(on the picture: every edge, the textures' too; with MSAA or a higher resolution, smoother still)");
    ImGui::Checkbox("AMD FSR 1 upscaling", &s_.fsr);
    ImGui::SameLine();
    ImGui::TextDisabled(s_.scaling == host::Scaling::integer ? "(not at whole multiples)" : "(where the picture is shown larger than it's drawn)");
    if (s_.fsr) {
        int sharp = int(s_.sharpness);
        if (ImGui::SliderInt("FSR sharpness", &sharp, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharpness = unsigned(sharp);
    }
    ImGui::Checkbox("Texture packs", &s_.texture_packs);
    ImGui::SameLine();
    ImGui::BeginDisabled(!s_.texture_packs);
    if (ImGui::Button("Reload")) reload_textures_ = true;
    ImGui::EndDisabled();
    ImGui::TextDisabled("Replacements from textures/load in the data folder, named <width>x<height>_<hash>.png.");
    ImGui::Checkbox("Dump textures", &s_.dump_textures);
    ImGui::TextDisabled("Saves every texture the game draws to textures/dump, so named, to make a pack from.");

    ImGui::SeparatorText("Graphics device");
    const std::string chosen = s_.gpu.empty() ? "The best one" : s_.gpu;
    if (ImGui::BeginCombo("Device", chosen.c_str())) {
        if (ImGui::Selectable("The best one", s_.gpu.empty())) s_.gpu.clear();
        for (const std::string& name : display_.gpu().usable)
            if (ImGui::Selectable(name.c_str(), name == s_.gpu)) s_.gpu = name;
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("In use: %s. A change takes effect the next time the game starts.", display_.device_name().c_str());
}

void Menu::game_page() {
    ImGui::SeparatorText("Save recovery");
    ImGui::TextWrapped("The five latest previous copies of the memory card and of the console's flash memory are kept, each from "
                       "before a save, and the last one of each of the seven days before. Restore restarts the game; the present save is kept as a copy first.");
    if (ImGui::TreeNode("Previous saves")) {
        // (The button drawn every frame, the first included: it isn't cut short by the first load.)
        if (ImGui::Button("Refresh previous saves") || !history_loaded_) ask_saves(true), history_loaded_ = true;
        if (save_history_.empty() && !history_waiting_) ImGui::TextDisabled("No previous saves yet.");
        for (size_t i = 0; i < save_history_.size(); ++i) {
            ImGui::PushID(int(i));
            ImGui::AlignTextToFramePadding();
            ImGui::TextWrapped("%s", save_history_[i].label.c_str());
            ImGui::SameLine();
            if (ImGui::Button("Restore and restart")) {
                if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
                qilin::host::file_writer().wait();  // (an earlier save can't land after this one)
                if (!save_settings(folder_, s_)) restore_note_ = "The settings could not be saved. The restore was not scheduled.";
                else if (request_save_restore(folder_, save_history_[i].file, restore_note_)) {
                    restore_pending_ = true, ++saves_asked_, history_loaded_ = false;  // (an answer on its way is about before)
                    restart_program(restore_note_);
                }
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    ImGui::TextWrapped("Saves from elsewhere: put a .vms with its .vmi, or a .dci, into the folder import-saves in the data folder. They go on the memory card when the game starts.");
    if (ImGui::Button("Copy the saves out of the memory card")) copy_saves_out();
    if (restore_pending_) {
        ImGui::TextUnformatted("A save restore is queued for the next start.");
        if (ImGui::Button("Cancel queued restore") && cancel_save_restore(folder_, restore_note_))
            restore_pending_ = false, ++saves_asked_, history_loaded_ = false;
    }
    if (!restore_note_.empty()) ImGui::TextWrapped("%s", restore_note_.c_str());

    {
        // The menu's own words, at once. Each language by its own name: who can't read the menu finds theirs.
        const unsigned now = s_.menu_language <= text::kLanguages.size() ? s_.menu_language : 0;
        const std::string shown = now ? std::string(text::kLanguages[now - 1].name) : text::say("As the system");
        if (::ImGui::BeginCombo(ImGui::named("The menu's language", ImGui::give_way("The menu's language")).c_str(), shown.c_str())) {
            if (ImGui::Selectable("As the system", now == 0)) s_.menu_language = 0;
            for (unsigned i = 0; i < text::kLanguages.size(); ++i)
                if (::ImGui::Selectable(text::kLanguages[i].name, now == i + 1)) s_.menu_language = i + 1;
            ImGui::EndCombo();
            if (s_.menu_language != now) choose_menu_language(s_.menu_language);
        }
    }

    ImGui::SeparatorText("The Dreamcast's own settings (read the next time the game starts)");
    // The disc's languages; a disc with one has nothing to choose (it was offered four that changed nothing).
    const int lang = std::clamp(int(s_.language), 1, 4);
    if ((languages_ & (languages_ - 1)) && ImGui::BeginCombo("Language", kLanguages[lang])) {
        for (int i = 1; i <= 4; ++i)
            if ((languages_ >> i & 1u) && ImGui::Selectable(kLanguages[i], i == lang)) s_.language = unsigned(i);
        ImGui::EndCombo();
    }
    static constexpr const char* kSound[] = {"Mono", "Stereo"};
    int sound = s_.stereo ? 1 : 0;
    if (ImGui::Combo("Sound", &sound, kSound, 2)) s_.stereo = sound == 1;

    ImGui::SeparatorText("Sound");
    int volume = int(s_.volume);
    if (ImGui::SliderInt("Volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = unsigned(volume);
    int music = int(s_.music_volume), effects = int(s_.effects_volume);
    if (ImGui::SliderInt("Music", &music, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.music_volume = unsigned(music);
    if (ImGui::SliderInt("Engine, voices and effects", &effects, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.effects_volume = unsigned(effects);
    ImGui::Checkbox("Mute", &s_.muted);
    ImGui::SameLine();
    ImGui::TextDisabled("(the Controls page can give it a key or a button)");
    ImGui::Checkbox("Both sides the same (mono)", &s_.sound_mono);
    ImGui::SliderInt("Balance (left, right)", &s_.sound_balance, -100, 100, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::Checkbox("Night mode (quiet things louder, loud ones held down)", &s_.night_mode);
#if !defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Mute when another window has the keyboard", &s_.mute_unfocused);
#endif
#if !defined(QILIN_IOS)
    // The playback device: the system's default (followed when it changes), or one by name.
    // (Not on iPadOS: the system chooses where sound goes.)
    if (ImGui::BeginCombo("Sound device", s_.sound_device.empty() ? "The system's default" : s_.sound_device.c_str())) {
        // Asked each time the list opens: a headset plugged in since shows up.
        if (ImGui::IsWindowAppearing()) sound_devices_ = host::AudioOut::playback_devices();
        if (ImGui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear();
        for (const std::string& name : sound_devices_)
            if (::ImGui::Selectable(name.c_str(), s_.sound_device == name)) s_.sound_device = name;
        ImGui::EndCombo();
    }
#endif
    if (ImGui::Button("Hear it")) sound_test_ = true;
    ImGui::SameLine();
    ImGui::TextDisabled("(left, right, then both)");

#if !defined(QILIN_MENU_HANDHELD)
    ImGui::SeparatorText("Pause by itself");
    ImGui::Checkbox("Pause when another window has the focus", &s_.pause_unfocused);
    ImGui::Checkbox("Pause when the computer sleeps", &s_.pause_asleep);
#else
    ImGui::SeparatorText("Pause by itself");
#if !defined(QILIN_IOS)  // (iPadOS holds an app out of the front by itself)
    ImGui::Checkbox("Pause when another app is in front", &s_.pause_unfocused);  // (split screen, the notifications, a call's screen)
#endif
#endif
    ImGui::Checkbox("Pause when a playing controller is disconnected", &s_.pause_on_disconnect);

    ImGui::SeparatorText("About");
    if (ImGui::Button("Copy details for a report"))
        about_note_ = SDL_SetClipboardText(report_details().c_str()) ? "Copied: paste it into your report." : std::string("It couldn't be copied: ") + SDL_GetError();
    ImGui::SameLine();
    if (ImGui::Button("Save a screenshot")) screenshot();
#if !defined(QILIN_MENU_HANDHELD)
    ImGui::SameLine();
    if (ImGui::Button("Open the data folder")) open_data_folder();
#endif
    if (!about_note_.empty()) ImGui::TextWrapped("%s", about_note_.c_str());
    ImGui::TextWrapped("%s", kKeys);
#if !defined(QILIN_MENU_HANDHELD)
    ImGui::TextWrapped("F12: a screenshot (screenshots/ in the data folder).");
#endif
#if defined(QILIN_MENU_HANDHELD)
    ImGui::TextWrapped(QILIN_APP_TITLE " QilinRecomp %s: a static recompilation, the game's own code compiled for this device.", QILIN_VERSION);
#else
    ImGui::TextWrapped(QILIN_APP_TITLE " QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       QILIN_VERSION);
#endif
    ImGui::TextWrapped("Graphics: Vulkan; SMAA and AMD FidelityFX FSR 1 (MIT). Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT).");
    ImGui::TextWrapped("Settings file: %s", qilin::utf8_path(settings_file(folder_)).c_str());
    ImGui::TextWrapped("Saves and the memory card: %s", qilin::utf8_path(folder_).c_str());
}

}  // namespace dreamcast
