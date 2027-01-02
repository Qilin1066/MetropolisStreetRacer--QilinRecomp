// The port's screen (video.hpp).
#include "video.hpp"
#include "aspect.hpp"
#include "battery_notice.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(__ANDROID__)
#include <malloc.h>
#endif

#include <SDL3/SDL.h>

#include "clock.hpp"
#include "computer_battery.hpp"
#include "disc_hand.hpp"
#include "frame_tools.hpp"
#include "freeze_watch.hpp"
#include "held_back.hpp"
#include "late_pictures.hpp"
#include "shown_picture.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/game_mode.hpp"
#include "game.hpp"
#include "guest.hpp"
#include "interrupts.hpp"
#include "menu.hpp"
#include "path.hpp"
#include "program.hpp"
#include "pvr.hpp"
#include "qilin/host/disc_help.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/heat.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/picture_rate.hpp"
#include "qilin/host/player_language.hpp"
#include "qilin/host/quit_request.hpp"
#include "qilin/host/screen_rest.hpp"
#include "qilin/host/short_memory.hpp"
#include "qilin/host/start_mark.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/host/writes_under_way.hpp"
#include "program.hpp"
#include "renderer.hpp"
#include "save_history.hpp"
#include "sound.hpp"
#include "settings.hpp"
#include "steering.hpp"
#include "system.hpp"
#include "ta.hpp"

namespace dreamcast::video {

namespace rt = qilin::rt;

namespace {

std::unique_ptr<qilin::host::Display> g_display;
std::unique_ptr<renderer::Renderer> g_renderer;
uint64_t g_renderers = 0;  // made so far: one after another only when the graphics device was lost
qilin::host::Display::Options g_options;  // the display's, for one in its place
const char* g_lost_while_held = nullptr;  // the device lost while the mouse held the window (draw_again waits for the poll's end)
Settings g_settings;
bool g_draw_distance_offered = false;
std::filesystem::path g_data;
std::unique_ptr<Menu> g_menu;
std::thread::id g_thread;
frame_tools::Captures g_shots, g_dumps;
uint64_t g_pictures = 0, g_picture_limit = 0;
std::vector<uint64_t> g_scene_pictures;  // (the next one last)
uint32_t g_scale = 2, g_last_drawn = 0;
std::optional<uint32_t> g_last_presented;  // renderer framebuffer address, never a Vulkan handle
bool g_showed_own = false;  // the last picture was one of the port's own (show: a movie's), not a drawn one
// QILIN_SHOT_SCREEN=1 (headless): each shot also as the screen shows it (screen_<n>.ppm: the
// window's picture after scaling, SMAA, FSR and the look), at the headless target's size.
bool g_shot_screen = false;
struct ScreenShots {
    uint64_t revision = 0;
    std::vector<uint64_t> pictures;
} g_screen_shots;
bool g_screen_shot_failed = false;
uint32_t g_target_width = 0, g_target_height = 0;
bool g_drawn = false;  // new guest render since the last vertical blank
bool g_present_pending = false;  // the compositor still needs the latest frame

// Which picture each blank shows, and whether it is on the screen already.
ShownPicture g_shown;
// A screen slower than the console's vertical blank (a 50 Hz television or monitor; the game's
// blanks are 60 a second): with vsync each present waited for the screen on the game's thread,
// the blanks after it came late and were merged, and the game, timed by its blanks, ran a sixth
// slow. There a picture is presented at most at the screen's rate, the rest left pending for a
// later blank, so the game keeps its 60. Only at the console's own blank rate: a port drawing
// faster (MSR's frame rates) is paced by its presents on purpose.
bool present_due() {
    static std::chrono::steady_clock::time_point last{};
    static double credit = 2.0;  // presents the screen can take now, at most two
    const auto now = std::chrono::steady_clock::now();
    const double since = last == std::chrono::steady_clock::time_point{} ? 0.0 : std::chrono::duration<double>(now - last).count();
    last = now;
    const double screen = g_settings.vsync ? g_display->refresh_rate() : 0.0, blanks = blank_rate();
    if (!(screen >= 20.0) || !(std::fabs(blanks - 60.0) < 1.0) || screen >= blanks * 0.95) {
        credit = 2.0;
        return true;
    }
    credit = std::min(2.0, credit + since * screen);
    if (credit < 1.0) return false;
    credit -= 1.0;
    return true;
}
// Pressed on a controller or the keyboard (kCtlMute), wherever the game reads them; taken by show_blank.
std::atomic<bool> g_mute_pressed{false};
std::atomic<uint64_t> g_disc_ns{0};  // the game's time spent waiting for reads of the disc image
bool g_stood_still = false;  // paused since the last picture (the menu, another window, the drive): its time isn't stutter
std::atomic<bool> g_screenshot_pressed{false};  // the same, for the control that takes one

// The phone or tablet is hot, or told to save its battery ([display] ease_off): asked every few seconds.
#if defined(__ANDROID__) || defined(QILIN_IOS)
bool ease_off_now() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next{};
    static bool hot = false, saving = false;
    if (const auto now = clock::now(); now >= next) {
        next = now + std::chrono::seconds(5);
        const bool h = qilin::host::hot_after(hot, qilin::host::thermal_status()), s = qilin::host::power_saving();
        if (h != hot) rt::log("the device %s", h ? "is hot: fewer pictures and no extras until it has cooled (ease_off)" : "has cooled");
        if (s != saving) rt::log("the device %s", s ? "saves its battery: fewer pictures and no extras meanwhile (ease_off)" : "no longer saves its battery");
        hot = h, saving = s;
    }
    return hot || saving;
}
#else
// A computer: on its battery (a laptop, a Steam Deck).
bool ease_off_now() {
    static bool battery = false;
    if (const bool b = computer_battery().in_use; b != battery) {
        rt::log("the computer %s", b ? "runs on its battery: fewer pictures and no extras meanwhile (ease_off)" : "no longer runs on its battery");
        battery = b;
    }
    return battery;
}
#endif

// The widening the screen asks for (screen_widening), kept by the window's
// thread for the guest's.
std::atomic<float> g_screen_widening{1.0f};

[[noreturn]] void quit();
bool may_quit();
void draw_again(const char* call);

// What draws: a graphics device lost in it (qilin::host::DeviceLost) is made again (draw_again), with the
// game where it was, and the answer is false: what `draw` was at is to be done again, or left out. On the
// window's thread only, where the next window can be made; elsewhere a lost device ends the program.
template <class Draw>
bool drawn(Draw draw) {
    if (std::this_thread::get_id() != g_thread) {
        draw();
        return true;
    }
    const char* lost = nullptr;
    const bool before = qilin::host::throw_lost(true);
    try {
        draw();
    } catch (const qilin::host::DeviceLost& device) {
        lost = device.call;
    }
    qilin::host::throw_lost(before);
    if (lost) draw_again(lost);
    return !lost;
}

// The window's events; false: the window was closed, or the system asked the program to end
// (Ctrl+C, a closed console, the session ending), which ended it on the spot before, with a save
// still being written.
// A window the player closes stays once while a save isn't on the disk (may_quit).
bool poll_window() {
    if (qilin::host::quit_requested()) return false;
    const bool open = g_display->poll();
    if (g_lost_while_held && !g_display->in_background()) draw_again(std::exchange(g_lost_while_held, nullptr));
    return open || (!may_quit() && g_display->stay_open());
}

bool g_told_unsaved = false;  // the player has been asked to wait with quitting (may_quit)

// What became of the game's saves, said where the hint goes: a save that couldn't be written was
// only in the log, and the game had told the player it saved.
void tell_save_news() {
    const SaveNews news = take_save_news();
    if (news == SaveNews::none || !g_menu) return;
    g_told_unsaved = false;
    if (news == SaveNews::waits)
        g_menu->notify("The save couldn't be written: is the drive full, locked or gone? It is kept, and tried again until it is written.");
    else
        g_menu->notify("The save that had to wait is written now.", 8000);
}

// The player wants to quit. False, once, while a save is only in memory: it is tried again first,
// and the player told. Asked for a second time, or by the system, the program ends.
bool may_quit() {
    if (finish_saves()) return true;
    if (!g_menu || !g_display->sdl_window() || qilin::host::quit_requested() || std::exchange(g_told_unsaved, true)) return true;
    g_menu->quit_refused();
    g_menu->notify("Your last save isn't written yet. Make room or connect its drive, or quit once more to leave without it.", 60000);
    rt::log("saves: asked to quit with a save that isn't written: the game stays once");
    return false;
}

// The window's place and size as they are, for the next start.
void keep_window_place() {
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    if (g_display) (void)g_display->window_geometry(g_settings.window_x, g_settings.window_y, g_settings.window_width, g_settings.window_height, g_settings.window_maximized);
#endif
}

// What a report needs of the computer: no names of the player's, no folders.
void log_computer() {
    const SDL_PowerState power = SDL_GetPowerInfo(nullptr, nullptr);
    rt::log("computer: %s, %d threads, %d MB of memory%s", SDL_GetPlatform(), SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM(),
            power == SDL_POWERSTATE_ON_BATTERY ? ", on battery" : "");
    const auto& gpu = g_display->gpu();
    std::string layers;
    for (const std::string& layer : gpu.layers) layers += (layers.empty() ? "" : ", ") + layer;
    rt::log("graphics: %s, %s; Vulkan layers of other programs: %s", g_display->device_name().c_str(), gpu.driver.c_str(),
            layers.empty() ? "none" : layers.c_str());
    rt::log("settings changed from the defaults: %s", changed_settings(g_settings).c_str());
}

// For the log: a game that stands still (freeze_watch.hpp).
std::atomic<uint64_t> g_drawn_count{0}, g_blank_count{0};
// What the game's thread is waiting in just now, outside its own code.
std::atomic<const char*> g_doing{nullptr};
struct Doing {
    const char* before;
    explicit Doing(const char* what) : before(g_doing.exchange(what, std::memory_order_relaxed)) {}
    ~Doing() { g_doing.store(before, std::memory_order_relaxed); }
    Doing(const Doing&) = delete;
    Doing& operator=(const Doing&) = delete;
};
void watch_pictures() {
    try {
        std::thread([] {
            FreezeWatch watch;
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                const std::chrono::duration<double> now = std::chrono::steady_clock::now().time_since_epoch();
                const std::string line = watch.look({now.count(), g_drawn_count.load(std::memory_order_relaxed), g_blank_count.load(std::memory_order_relaxed),
                                                     guest_clock_paused(), g_doing.load(std::memory_order_relaxed)});
                if (!line.empty()) rt::log("%s", line.c_str());
            }
        }).detach();
    } catch (const std::system_error&) {
        // (No thread to be had: no such line in the log.)
    }
}

// Headless resize regression runs: QILIN_RESIZE=540x960@3000,720x720@3200,...
// Uses real display extents and the normal camera/renderer resize path (Toy Commander's).
bool scripted_resize() {
    struct Resize { unsigned width, height; uint64_t from; };
    static const std::vector<Resize> sizes = [] {
        std::vector<Resize> out;
        const char* raw = std::getenv("QILIN_RESIZE");
        if (!raw) return out;
        std::string_view all = raw;
        for (;;) {
            const size_t comma = all.find(',');
            const std::string_view item = all.substr(0, comma);
            const size_t at = item.find('@');
            const auto size = at == item.npos ? std::nullopt : frame_tools::screen_size(item.substr(0, at));
            uint64_t from = 0;
            if (!size || !frame_tools::number(item.substr(at + 1), from) || (!out.empty() && from <= out.back().from))
                rt::fatal("QILIN_RESIZE: ordered <width>x<height>@<picture>, each side 64 to 8192");
            out.push_back({size->width, size->height, from});
            if (comma == all.npos) break;
            all.remove_prefix(comma + 1);
        }
        return out;
    }();
    static size_t next = 0;
    bool changed = false;
    while (next < sizes.size() && g_pictures >= sizes[next].from) {
        const auto& size = sizes[next++];
        if (g_display->sdl_window()) rt::fatal("QILIN_RESIZE is for headless runs");
        if (!g_display->resize_headless(size.width, size.height))
            rt::fatal("QILIN_RESIZE: cannot resize to %ux%u at picture %llu", size.width, size.height,
                      static_cast<unsigned long long>(size.from));
        changed |= size.width != g_target_width || size.height != g_target_height;
        g_target_width = size.width, g_target_height = size.height;
    }
    return changed;
}

void measure_screen() {
    // The screen's shape, or the shape the settings ask for (aspect): the window letterboxes or
    // pillarboxes a picture of another shape. Below 1 on a portrait screen: each game's
    // widen_to takes what its camera can.
    const float aspect = g_display->screen_aspect();
    if (aspect > 0.0f) g_screen_widening.store(aspect::factor(aspect_ratio(g_settings, aspect)), std::memory_order_relaxed);
}

// iPadOS and Android: the app in the background (since the last poll):
// the game parks here, on the window's thread, with its time stopped and its
// sound paused, and nothing drawn (the system allows no GPU work there).
// It goes on where it was once the app is in front
// again (the display makes its images again at the next present).
// `time_stopped`: the caller (the settings menu) has stopped the time
// already, and starts it again itself. Nothing to do elsewhere.
void park_in_background(bool time_stopped) {
    if (!g_display->in_background()) return;
    if (!time_stopped) pause_guest_time(true);
    sound::set_paused(true);
    g_stood_still = true;
    while (g_display->in_background()) {
        if (!poll_window()) quit();
        SDL_Delay(50);  // the system suspends the app meanwhile: this only runs on the way in and out
    }
    sound::set_paused(false);
    if (!time_stopped) pause_guest_time(false);
}

// Run as the app leaves the front: the system may end it there without another word. What is on its
// way to the disk is waited for, and what is only in memory written: the settings changed in a menu
// still open (closing it saves them otherwise), the pipelines made since the cache's last save.
void keep_before_leaving() {
    if (g_menu && g_menu->wants_pause())
        save_settings_soon(g_data, g_settings, [] { rt::log("settings: couldn't save the menu's changes as the app left the front"); });
    if (!qilin::host::settle_writes(std::chrono::seconds(2))) rt::log("saves: still being written as the app left the front");
    if (g_renderer) g_renderer->save_pipelines();
#if defined(__ANDROID__) || defined(QILIN_IOS)
    // The system ends the largest apps first. (Inside SDL's event pump, which no exception may cross.)
    if (g_renderer) {
        const bool before = qilin::host::throw_lost(true);
        try {
            (void)g_renderer->release_unused();
        } catch (const qilin::host::DeviceLost& lost) {
            g_lost_while_held = lost.call;
        }
        qilin::host::throw_lost(before);
    }
#endif
#if defined(__ANDROID__)
    mallopt(M_PURGE, 0);  // (what the program has freed, which its allocator keeps for later)
#endif
    std::fflush(nullptr);
}

// The last picture again, for a game that stands still. (present_again shows the last one uploaded, a movie's, or
// black: a drawn one is the renderer's.)
void show_last_picture() {
    const renderer::Picture picture = g_renderer && !g_showed_own ? g_renderer->picture(g_last_presented.value_or(g_last_drawn)) : renderer::Picture{};
    if (picture.image)
        g_display->present_image(picture.image, picture.view, picture.width, picture.height, 4.0f / 3.0f * picture.widen,
                                 picture.height / picture.scale, false, picture.revision);
    else
        g_display->present_again();
}

// [display] pause_unfocused: while another window has the focus the game parks as in the
// background, its last picture shown, and says why. Not before the first picture, drawn or a movie's: it would stand on a black screen.
void park_unfocused() {
    const auto away = [] {
        return (g_pictures != 0 || g_showed_own) && g_settings.pause_unfocused && g_display->sdl_window() && !g_display->focused() && !(g_menu && g_menu->wants_pause());
    };
    if (!away()) return;
    pause_guest_time(true);
    sound::set_paused(true);
    // (On Android the other window can keep the focus for good, a handheld's floating panel: a touch on the picture
    // gives it back to the game, GameActivity.java.)
    // (Said at each picture: a graphics device lost meanwhile makes another menu.)
    const auto say = [] {
        if (!g_menu) return;
#if defined(__ANDROID__)
        g_menu->pause_note("Paused: another app is in front. Touch the picture to go on.");
#else
        g_menu->pause_note("Paused: another window is in front.");
#endif
    };
    rt::log("another window has the focus: the game is paused (pause_unfocused)");
    while (away()) {
        if (!poll_window()) quit();
        qilin::host::rest_screen(true);
        if (!g_display->in_background())
            (void)drawn([&] {
                say();
                if (g_menu) g_menu->tick();
                show_last_picture();
            });
        SDL_Delay(30);
    }
    if (g_menu) g_menu->pause_note("");
    rt::log("the game goes on");
    g_stood_still = true;
    qilin::host::rest_screen(false);
    sound::set_paused(false);
    pause_guest_time(false);
}

// The menu opened for the player: the computer slept, or a controller that was playing is gone.
void pause_for_player() {
    if (!g_menu) return;
    if (computer_slept()) {
        rt::log("the computer slept (or the game was held for seconds): that time is left out of the game's");
#if !defined(QILIN_IOS) && !defined(__ANDROID__)  // (there the app is paused and resumed by the system, every time the phone is put down)
        if (g_settings.pause_asleep) g_menu->open_for("Paused: the computer slept.");
#endif
    }
    static unsigned playing = 0;
    unsigned now = 0;
    for (unsigned port = 0; port < 4; ++port) now += g_display->pad_state(port).controller_instance != 0;
    if (now < std::exchange(playing, now) && g_settings.pause_on_disconnect && !g_menu->wants_pause()) {
        rt::log("a controller that was playing was disconnected: the settings menu opens (pause_on_disconnect)");
        g_menu->open_for("A controller was disconnected: the game is paused. Connect it again, then close this menu (Esc).");
    }
}

// The registers the renderer reads (the console's names).
constexpr uint32_t kFbRCtrl = 0x005F8044u, kFbRSof1 = 0x005F8050u, kFbRSize = 0x005F805Cu, kFbWSof1 = 0x005F8060u,
                   kSpgControl = 0x005F80D0u, kFpuCullVal = 0x005F8078u;
constexpr uint32_t kParamBase = 0x005F8020u, kFbXClip = 0x005F8068u, kFbYClip = 0x005F806Cu, kIspBackgndD = 0x005F8088u,
                   kIspBackgndT = 0x005F808Cu, kTextControl = 0x005F80E4u, kIspFeedCfg = 0x005F8098u, kShadowScale = 0x005F8074u, kPalRamCtrl = 0x005F8108u, kFogTable = 0x005F8200u,
                   kFogColRam = 0x005F80B0u, kFogColVert = 0x005F80B4u, kFogDensity = 0x005F80B8u, kFogClampMax = 0x005F80BCu,
                   kFogClampMin = 0x005F80C0u;

float as_float(uint32_t w) {
    float f;
    std::memcpy(&f, &w, 4);
    return f;
}

// The background plane: ISP_BACKGND_T points at its instruction words and
// three vertices in the parameter memory (video memory's 32-bit view), which
// the game's library writes there itself. Drawn as the parallelogram they
// span, at ISP_BACKGND_D's depth. With two volumes (bit 27) the words are the
// ISP word, both volumes' TSP and TCW words, then the vertices with each
// volume's data in turn: the background is drawn with its first.
void background(renderer::Source& src) {
    const uint32_t t = pvr_register(kIspBackgndT);
    const uint32_t at = (pvr_register(kParamBase) & 0x00F00000u) + ((t >> 3) & 0x1FFFFFu) * 4u;
    const uint32_t skip = (t >> 24) & 7u, vertex_words = 3u + skip, offset = t & 7u;
    const uint32_t header = (t & (1u << 27)) ? 5u : 3u;
    const auto word = [&](uint32_t k) {
        uint32_t w;
        std::memcpy(&w, vram() + at + k * 4u, 4);
        return w;
    };
    if (uint64_t{at} + 3u * 4u > (8u << 20)) throw rt::Stop{rt::Stop::Unsupported, 0, t};
    const uint32_t isp = word(0);
    const bool textured = (isp >> 25) & 1u, with_offset = (isp >> 24) & 1u, uv16 = (isp >> 22) & 1u;
    // The words each vertex is read for (x y z, u v, base, offset), which the ISP word decides,
    // whatever the skip: the check covers the last of them, not only the skip's size.
    const uint32_t read_words = 3u + (textured ? (uv16 ? 1u : 2u) : 0u) + 1u + (with_offset ? 1u : 0u);
    if (uint64_t{at} + (header + (offset + 2u) * uint64_t{vertex_words} + read_words) * 4u > (8u << 20))
        throw rt::Stop{rt::Stop::Unsupported, 0, t};
    ta::Strip& s = src.background;
    s = {};
    s.list = ta::kOpaque;
    s.isp = isp, s.tsp[0] = word(1), s.tcw[0] = word(2);
    s.textured = textured;
    // The strip's PCW bits the renderer reads: texture, offset, Gouraud.
    s.pcw = (s.textured ? 0x08u : 0u) | (with_offset ? 0x04u : 0u) | ((s.isp >> 23) & 1u ? 0x02u : 0u);
    float depth = as_float(pvr_register(kIspBackgndD) & ~0xFu);
    ta::Vertex* v = src.background_vertices;
    for (uint32_t n = 0; n < 3; ++n) {
        uint32_t k = header + (offset + n) * vertex_words;
        ta::Vertex& o = v[n];
        o = {};
        o.x = as_float(word(k)), o.y = as_float(word(k + 1)), o.z = depth > 0.0f ? depth : as_float(word(k + 2));
        k += 3;
        if (s.textured) {
            if (uv16) {
                o.u[0] = as_float(word(k) & 0xFFFF0000u), o.v[0] = as_float(word(k) << 16);
                k += 1;
            } else {
                o.u[0] = as_float(word(k)), o.v[0] = as_float(word(k + 1));
                k += 2;
            }
        }
        const auto packed = [](uint32_t argb, float out[4]) {
            out[0] = float((argb >> 16) & 255u) / 255.0f, out[1] = float((argb >> 8) & 255u) / 255.0f;
            out[2] = float(argb & 255u) / 255.0f, out[3] = float(argb >> 24) / 255.0f;
        };
        packed(word(k), o.base[0]);
        if (with_offset) packed(word(k + 1), o.offset[0]);
        if (!std::isfinite(o.x) || !std::isfinite(o.y)) return;  // nothing set yet: no plane
    }
    // A strip A, B, C, D with D completing the parallelogram.
    v[3] = v[2];
    v[3].x = v[1].x + v[2].x - v[0].x, v[3].y = v[1].y + v[2].y - v[0].y;
    v[3].u[0] = v[1].u[0] + v[2].u[0] - v[0].u[0], v[3].v[0] = v[1].v[0] + v[2].v[0] - v[0].v[0];
    s.first = 0, s.count = 4;
}

void shot(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, uint64_t picture, const char* name = "frame_") {
    const std::string path = g_shots.folder + "/" + name + std::to_string(picture) + ".ppm";
    static std::vector<uint8_t> rgb;
    if (!frame_tools::ppm_pixels(rgba, w, h, rgb)) rt::fatal("QILIN_SHOT: no valid %ux%u image for %s", w, h, path.c_str());
    const auto published = qilin::host::atomic_write_unique(qilin::native_path(path), [&](std::FILE* f) {
        return std::fprintf(f, "P6\n%u %u\n255\n", w, h) > 0 &&
               std::fwrite(rgb.data(), 1, rgb.size(), f) == rgb.size();
    });
    if (published.empty()) rt::fatal("can't write %s", path.c_str());
}

void prepare_capture_folder(const frame_tools::Captures& captures, const char* option) {
    if (captures.folder.empty()) return;
    if (!captures.exact.empty() && captures.exact.front() == 0)
        rt::fatal("%s: picture numbers start at 1", option);
    if (g_picture_limit && !captures.exact.empty() && captures.exact.back() > g_picture_limit)
        rt::fatal("%s: picture %llu exceeds QILIN_PICTURES", option,
                  static_cast<unsigned long long>(captures.exact.back()));
    std::error_code error;
    std::filesystem::create_directories(qilin::native_path(captures.folder), error);
    if (error) rt::fatal("%s: cannot create %s: %s", option, captures.folder.c_str(), error.message().c_str());
}

void miss_screen_shots(const char* reason) {
    for (const uint64_t picture : g_screen_shots.pictures) {
        rt::log("QILIN_SHOT_SCREEN: picture %llu was not captured (%s)", static_cast<unsigned long long>(picture), reason);
        g_screen_shot_failed = true;
    }
    g_screen_shots.pictures.clear();
}

bool report_incomplete_captures(const frame_tools::Captures& captures, const char* option) {
    const auto next = std::upper_bound(captures.exact.begin(), captures.exact.end(), g_pictures);
    if (next == captures.exact.end()) return false;
    rt::log("%s: %llu requested captures were not written (first missing picture %llu)", option,
            static_cast<unsigned long long>(captures.exact.end() - next), static_cast<unsigned long long>(*next));
    return true;
}

[[noreturn]] void quit() {
    qilin::host::start_done();  // (closed before the first picture, by the player: no failed start)
    if (g_display && g_display->sdl_window() && std::this_thread::get_id() == g_thread) {
        keep_window_place();
        save_settings_soon(g_data, g_settings, [] { rt::log("settings: couldn't save the window's place"); });
        sound::set_paused(true);
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
        // Gone at once: what is left to write is written behind it. (Not as the system signs out: it gives a program
        // whose window shows the time to finish.)
        if (!qilin::host::quit_requested()) SDL_HideWindow(static_cast<SDL_Window*>(g_display->sdl_window()));
#endif
    }
    const bool saved = finish_saves();
    if (!saved) rt::log("saves: quitting with unwritten save data");
    if (g_renderer) g_renderer->save_pipelines();
    sound::finish_capture();
    bool captures_ok = true;
    if (std::this_thread::get_id() == g_thread) {
        if (g_menu) g_menu->finish_pending_capture();
        miss_screen_shots("the run ended before presentation");
        const bool shots_missing = report_incomplete_captures(g_shots, "QILIN_SHOT");
        const bool dumps_missing = report_incomplete_captures(g_dumps, "QILIN_DUMP");
        const bool picture_limit_missed = g_picture_limit && g_pictures < g_picture_limit;
        if (picture_limit_missed)
            rt::log("QILIN_PICTURES: the run ended at picture %llu before reaching %llu",
                    static_cast<unsigned long long>(g_pictures), static_cast<unsigned long long>(g_picture_limit));
        captures_ok = !g_screen_shot_failed && !shots_missing && !dumps_missing && !picture_limit_missed;
    }
    rt::log("the program ends here");
    std::fflush(nullptr);
    qilin::host::quit_done();  // (signing out of Windows waits for this)
    std::_Exit(saved && captures_ok ? EXIT_SUCCESS : EXIT_FAILURE);  // guest threads are parked on host threads
}

// The texture packs' folders, as the settings say: in the data folder.
// Called each vblank (the menu may have changed them): only a change, or a
// renderer it hasn't told yet, makes the paths.
void set_texture_packs() {
    static uint64_t told = 0;
    static unsigned last = 0;
    const unsigned now = (g_settings.texture_packs ? 1u : 0u) | (g_settings.dump_textures ? 2u : 0u);
    if (told == g_renderers && last == now) return;
    told = g_renderers, last = now;
    const std::filesystem::path folder = g_data / "textures";
    g_renderer->set_texture_packs(g_settings.texture_packs ? folder / "load" : std::filesystem::path{},
                                  g_settings.dump_textures ? folder / "dump" : std::filesystem::path{});
}

// The window's place and size and the picture, as the settings have them.
void options_from_settings() {
    qilin::host::Display::Options& o = g_options;
    if (!o.headless) {
        o.width = 1280, o.height = 960;
        if (g_settings.window_width && g_settings.window_height) o.width = g_settings.window_width, o.height = g_settings.window_height;
        o.x = g_settings.window_x, o.y = g_settings.window_y, o.maximized = g_settings.window_maximized;
    }
    o.fullscreen = g_settings.fullscreen;
    o.monitor = g_settings.monitor;
    o.picture = picture_of(g_settings);
}

void open_display() {
    g_display = std::make_unique<qilin::host::Display>(g_options);
    g_display->set_stick_deadzone(g_settings.stick_deadzone);
    g_display->set_background_step(keep_before_leaving);
}

// The multiple that fills the screen the window is on.
uint32_t screens_scale() {
    double across = 0, down = 0;
    if (auto* w = static_cast<SDL_Window*>(g_display->sdl_window()))
        if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w))) {
            const double density = m->pixel_density > 0 ? double(m->pixel_density) : 1.0;
            across = m->w * density, down = m->h * density;
        }
    return frame_tools::screen_scale(across, down);
}

// The internal resolution from the next picture on: QILIN_SCALE's, the settings' (the enhanced picture's, while the
// console's own is shown), or the screen's, which is asked every second: the window may have gone to another.
std::optional<unsigned> g_scale_asked;
void follow_scale_setting() {
    using clock = std::chrono::steady_clock;
    static clock::time_point due{};
    static uint32_t screens = 2;
    if (const auto now = clock::now(); now >= due) {
        due = now + std::chrono::seconds(1);
        screens = screens_scale();
        if (g_menu) g_menu->set_screens_scale(screens);
    }
    const unsigned chosen = g_settings.enhanced_display ? g_settings.enhanced_display->scale : g_settings.scale;
    const uint32_t scale = g_scale_asked ? *g_scale_asked : chosen ? chosen : screens;
    if (scale == g_scale) return;
    g_scale = scale;
    if (g_renderer) rt::log("the internal resolution is %ux now", scale);
}

void make_renderer() {
    g_renderer = std::make_unique<renderer::Renderer>(g_display->gpu(), g_scale);
    ++g_renderers;
    g_renderer->set_anisotropy(g_settings.anisotropy);
    g_renderer->set_msaa(g_settings.msaa);
    if (const size_t kept = g_renderer->keep_pipelines(g_data / "pipelines.bin"))
        rt::log("renderer: %zu KB of pipelines from earlier runs", kept / 1024);
    g_display->set_pipeline_cache(g_renderer->pipeline_cache());  // (SMAA's, FSR's and the looks' are kept with them; the menu's too)
    set_texture_packs();
}

void make_menu() {
    // Run from inside SDL's event pump, which no exception may cross.
    g_display->set_live_resize([] {
        if (g_lost_while_held) return;
        const bool before = qilin::host::throw_lost(true);
        try {
            show_last_picture();
        } catch (const qilin::host::DeviceLost& lost) {
            g_lost_while_held = lost.call;
        }
        qilin::host::throw_lost(before);
    });
    g_menu = std::make_unique<Menu>(*g_display, g_settings, g_data);
    g_menu->offer_frame_rates(game::frame_rate_choice());
    unsigned languages = 0;
    for (unsigned i = 1; i <= 4; ++i) languages |= game::has_language(i) ? 1u << i : 0u;
    // (A disc the port has no description of: nobody knows which it has. All are offered, as far as it isn't known.)
    if (program::unchecked() && !(languages & (languages - 1))) languages = 0x1E;
    g_menu->offer_languages(languages);
    if (g_draw_distance_offered) g_menu->offer_draw_distance();
#if defined(QILIN_ASPECT_NOTE)  // (CMake: a game that widens its world, game::widen_to)
    g_menu->offer_aspect(QILIN_ASPECT_NOTE);
#endif
    g_menu->set_screens_scale(screens_scale());
    g_menu->set_frame_source([](std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
        if (!g_renderer || !g_last_presented) return false;
        const auto picture = g_renderer->picture(*g_last_presented);
        if (!picture.image) return false;
        rgba = g_renderer->read_back(*g_last_presented);
        width = picture.width;
        height = picture.height;
        return !rgba.empty() && rgba.size() == size_t{width} * height * 4;
    });
}

// The graphics device is lost: the driver stopped or reset the GPU (a driver's fault or update, a card
// overheating, the computer woken from sleep). The game waits where it is, its time stopped; the window,
// the device, the renderer and the menu are made again, and it goes on. Textures are decoded again from
// video memory, the pipelines come from their file, the controllers stay open. Not brought back: the
// pictures drawn before. The game draws the next one whole; one it drew once and only shows is black
// until it draws again. While no card is there the window waits for one, answers, and can be closed. Lost
// a third time in two minutes, the program ends with the reason. (Billy Hatcher's.)
void draw_again(const char* call) {
    using clock = std::chrono::steady_clock;
    constexpr size_t kLosses = 3;
    static std::vector<clock::time_point> losses;
    const auto now = clock::now();
    std::erase_if(losses, [now](clock::time_point t) { return now - t > std::chrono::minutes(2); });
    losses.push_back(now);
    rt::log("%s: VK_ERROR_DEVICE_LOST: the graphics driver stopped or reset the GPU (%zu in the last two minutes)", call, losses.size());
    const bool stopped_already = guest_clock_paused();  // (in the menu, or parked: whoever stopped it starts it again)
    if (!stopped_already) {
        pause_guest_time(true);
        sound::set_paused(true);
    }
    if (!finish_saves()) rt::log("saves: not all are written yet");
    const bool menu_open = g_menu && g_menu->wants_pause();
    if (menu_open) g_menu->close();  // (its settings are saved)
    if (!qilin::host::steam_game_mode()) g_settings.fullscreen = g_display->fullscreen();
    keep_window_place();
    options_from_settings();
    if (g_options.headless) g_options.width = g_target_width, g_options.height = g_target_height;
    miss_screen_shots("the graphics device was lost before presentation");
    const uint32_t sort_room = g_renderer ? g_renderer->sort_room() : 0;
    g_menu.reset();
    g_display->set_pipeline_cache(VK_NULL_HANDLE);  // (it goes with the renderer)
    g_renderer.reset();
    g_last_presented.reset();
    g_screen_shots.revision = 0;
    g_present_pending = false;
    g_shown.forget();
    g_lost_while_held = nullptr;
    if (losses.size() >= kLosses)
        rt::fatal("The graphics driver stopped %zu times in two minutes, and the game can't go on drawing. Your saves are kept: start the game "
                  "again. If it happens again, update the graphics driver, or lower the internal resolution in the settings.",
                  losses.size());
    // The driver may be away for a while (being updated): the window waits for it, and can be closed.
    bool said = false;
    const auto waited = g_display->wait_for_card([&said](unsigned none_yet) {
        if (none_yet && !std::exchange(said, true)) rt::log("no graphics card can be drawn with just now: the game waits until one can");
        return !qilin::host::quit_requested();
    });
    if (waited == qilin::host::Display::CardWait::Closed) {
        rt::log("closed, or asked to end, while waiting for the graphics driver");
        quit();
    }
    if (waited == qilin::host::Display::CardWait::None) rt::fatal("The graphics driver stopped, and no graphics card came back within 90 seconds.");
    g_display->leave_pads();
    g_display.reset();
    open_display();
    make_renderer();
    g_renderer->expect_sort_room(sort_room);
    constexpr const char* kSaid = "The graphics driver stopped and was started again. The game goes on where it was.";
    if (!g_options.headless) {
        make_menu();
        if (menu_open) g_menu->open_for(kSaid);
        else g_menu->notify(kSaid);
    }
    measure_screen();
    if (!stopped_already) {
        sound::set_paused(false);
        pause_guest_time(false);
    }
    rt::log("drawing again with %s, %.1f s later", g_display->device_name().c_str(), std::chrono::duration<double>(clock::now() - now).count());
}

// QILIN_LOSE_DEVICE=<picture>[,<picture>...] (tests): with that many pictures shown, the driver's answer
// to the next work is taken for a lost device.
void lose_device_if_asked() {
    static std::vector<uint64_t> at = [] {
        std::vector<uint64_t> pictures;
        const char* value = std::getenv("QILIN_LOSE_DEVICE");
        for (std::string_view all = value ? value : ""; !all.empty();) {
            const size_t comma = all.find(',');
            uint64_t picture = 0;
            if (!frame_tools::number(all.substr(0, comma), picture) || (!pictures.empty() && picture <= pictures.back()))
                rt::fatal("QILIN_LOSE_DEVICE: ordered picture numbers, <picture>[,<picture>...]");
            pictures.push_back(picture);
            all = comma == all.npos ? std::string_view{} : all.substr(comma + 1);
        }
        return pictures;
    }();
    if (at.empty() || g_pictures < at.front()) return;
    at.erase(at.begin());
    qilin::host::lose_device_for_test(0);
}

}  // namespace

void offer_draw_distance() { g_draw_distance_offered = true; }
unsigned draw_distance() { return g_draw_distance_offered ? g_settings.draw_distance : 1u; }

void start() {
    if (const char* limit = std::getenv("QILIN_PICTURES");
        limit && (!frame_tools::number(limit, g_picture_limit) || g_picture_limit == 0))
        rt::fatal("QILIN_PICTURES must be a positive picture count");
    if (const char* scene = std::getenv("QILIN_DUMP_SCENE")) {
        for (std::string_view rest = scene; !rest.empty();) {
            const size_t end = rest.find(',');
            uint64_t picture = 0;
            if (!frame_tools::number(rest.substr(0, end), picture)) rt::fatal("QILIN_DUMP_SCENE must be picture numbers");
            g_scene_pictures.push_back(picture);
            rest.remove_prefix(end == rest.npos ? rest.size() : end + 1);
        }
        std::ranges::sort(g_scene_pictures, std::greater<>());
    }
    if (const auto shots = qilin::env_utf8("QILIN_SHOT"); !shots.empty() && !frame_tools::parse_captures(shots, g_shots))
        rt::fatal("QILIN_SHOT: use folder[,every[,first-last]] or folder,@picture[,picture...]; exact picture numbers start at 1");
    if (const auto dumps = qilin::env_utf8("QILIN_DUMP"); !dumps.empty() && !frame_tools::parse_dumps(dumps, g_dumps))
        rt::fatal("QILIN_DUMP: use folder,picture[,picture...]; picture numbers start at 1");
    prepare_capture_folder(g_shots, "QILIN_SHOT");
    prepare_capture_folder(g_dumps, "QILIN_DUMP");
    g_data = qilin::host::user_folder();
    // A restore asked for from the menu: before anything reads the saves.
    std::string restore_problem;
    if (!apply_save_restore(g_data, restore_problem))
        rt::log("saves: restore request: %s", restore_problem.c_str());
    std::vector<std::string> settings_problems;
    g_settings = load_settings(g_data, &settings_problems);
    const char* const no_window = std::getenv("QILIN_HEADLESS");
    if (g_settings.first_start && !(no_window && *no_window && *no_window != '0')) {
        const int own = qilin::host::players_language({"ja", "en", "de", "fr", "es"}, game::has_language);
        if (own > 0 && unsigned(own) != g_settings.language) {
            g_settings.language = unsigned(own);
            save_settings(g_data, g_settings);
            rt::log("settings: the first start, in this computer's language (%d)", own);
        }
    }
    game::set_console(g_settings.language, g_settings.stereo);
    sound::set_device(g_settings.sound_device);
    // The game's own sound option writes the console's setting: keep it.
    game::on_sound_mode([](bool stereo) {
        g_settings.stereo = stereo;
        save_settings_soon(g_data, g_settings, [] { rt::log("settings: couldn't save the sound mode"); });
    });
    qilin::host::Display::Options& o = g_options;
    o.controller_db_folder = qilin::utf8_path(g_data);
    const char* headless = std::getenv("QILIN_HEADLESS");
    o.headless = headless && *headless && *headless != '0';
    options_from_settings();
    if (o.headless) o.width = 1280, o.height = 960;
    // QILIN_SCREEN=<width>x<height>: the headless target's size (the screen's
    // shape, which the picture is widened for), 1280x960 if not given.
    if (const char* screen = std::getenv("QILIN_SCREEN"); screen && o.headless) {
        const auto size = frame_tools::screen_size(screen);
        if (!size) rt::fatal("QILIN_SCREEN must be <width>x<height>, 64 to 8192 each");
        o.width = size->width;
        o.height = size->height;
    }
    o.wait_for_right_stick_release = false;
    qilin::host::Gpu::prefer(g_settings.gpu);
    qilin::host::take_quit_requests(!o.headless);
    if (!o.headless)
        if (const std::string why = qilin::host::begin_start(g_data); !why.empty())
            rt::log("other programs' Vulkan overlays are left out of the game: %s", why.c_str());
    open_display();
    qilin::host::watch_session_end();  // (after SDL has set the program's DPI awareness)
    g_target_width = o.width, g_target_height = o.height;
    const char* screen_too = std::getenv("QILIN_SHOT_SCREEN");
    g_shot_screen = o.headless && !g_shots.folder.empty() && screen_too && *screen_too && *screen_too != '0';
    g_thread = std::this_thread::get_id();
    if (const char* text = std::getenv("QILIN_SCALE")) {
        g_scale_asked = frame_tools::render_scale(text);
        if (!g_scale_asked) rt::fatal("QILIN_SCALE must be 1 to 8");
    }
    follow_scale_setting();
    make_renderer();
    if (!o.headless) {
        make_menu();
        if (!restore_problem.empty()) g_menu->set_restore_note(restore_problem);
        if (!restore_problem.empty() || !settings_problems.empty()) {  // (said on screen: few players read the game's messages)
            std::string text = restore_problem;
            for (const std::string& line : settings_problems) text += (text.empty() ? "" : "\n") + line;
            g_menu->notify(text);
        } else if (const std::string last = program::last_run_error(); !last.empty()) {
            g_menu->notify(last);
        }
    }
    scripted_resize();  // the initial extent can be scheduled at picture zero
    measure_screen();
    std::fprintf(stderr, QILIN_APP ": drawing with %s\n", g_display->device_name().c_str());
    log_computer();
    if (!o.headless) watch_pictures();
}

// QILIN_DUMP=<folder>,<picture>[,...]: main RAM (16 MB from 0x8C000000) to
// <folder>/ram_<picture>.bin when that picture is shown, for comparing a
// running game's state between pictures.
static void dump_ram_if_asked() {
    if (!g_dumps.includes(g_pictures)) return;
    // (Main RAM read as it is, in checked builds too: guest memory is indexed by address.)
    if (!rt::g_mem) rt::fatal("QILIN_DUMP: main RAM isn't mapped");
    const uint8_t* ram = rt::g_mem + 0x8C000000u;
    const std::string path = g_dumps.folder + "/ram_" + std::to_string(g_pictures) + ".bin";
    const auto published = qilin::host::atomic_write_unique(qilin::native_path(path), [&](std::FILE* f) {
        constexpr size_t ram_size = 0x01000000u;
        return std::fwrite(ram, 1, ram_size, f) == ram_size;
    });
    if (published.empty()) rt::fatal("QILIN_DUMP: cannot write %s", path.c_str());
}
float screen_widening() { return g_screen_widening.load(std::memory_order_relaxed); }

// Diagnostics show the original submission order even though drawing
// consumes each hardware list separately. Vertex offsets order the strips.
template <class Visitor>
static void for_submitted_strip(const ta::Scene& scene, Visitor visit) {
    std::span<const ta::Strip> lists[] = {
        scene.strips(ta::kOpaque), scene.strips(ta::kPunchThrough), scene.strips(ta::kTranslucent),
    };
    for (;;) {
        std::span<const ta::Strip>* next = nullptr;
        for (auto& list : lists)
            if (!list.empty() && (!next || list.front().first < next->front().first)) next = &list;
        if (!next) return;
        visit(next->front());
        *next = next->subspan(1);
    }
}

void render() {
    if (!g_renderer) return;
    renderer::Source src;
    src.scene = &ta::scene(pvr_register(kParamBase) & 0x00FFFFFCu);  // the buffer this render's lists are in
    src.frame_buffer = pvr_register(kFbWSof1) & 0x00FFFFFCu;
    // The rectangle written: the frame buffer clip (inclusive).
    const uint32_t xc = pvr_register(kFbXClip), yc = pvr_register(kFbYClip);
    src.clip_x0 = xc & 0x7FFu, src.clip_x1 = (xc >> 16) & 0x7FFu;
    src.clip_y0 = yc & 0x3FFu, src.clip_y1 = (yc >> 16) & 0x3FFu;
    // The frame buffer's size: what the display reads (FB_R_SIZE, in 32-bit
    // words a line at FB_R_CTRL's depth, and lines), at least the clip.
    const uint32_t size = pvr_register(kFbRSize), depth = (pvr_register(kFbRCtrl) >> 2) & 3u;
    const uint32_t bytes_per_pixel = depth < 2 ? 2u : depth == 2 ? 3u : 4u;
    const uint32_t interlaced = (pvr_register(kSpgControl) >> 4) & 1u;
    src.width = std::max(((size & 0x3FFu) + 1u) * 4u / bytes_per_pixel, src.clip_x1 + 1u);
    src.height = std::max((((size >> 10) & 0x3FFu) + 1u) << interlaced, src.clip_y1 + 1u);
    if (src.width > 2048 || src.height > 1024) throw rt::Stop{rt::Stop::Unsupported, 0, size};
    src.palette_format = pvr_register(kPalRamCtrl) & 3u;
    src.stride = pvr_register(kTextControl) & 31u;
    src.punch_alpha_ref = pvr_register(kPtAlphaRef);
    src.cull_value = std::fabs(as_float(pvr_register(kFpuCullVal)));
    src.presort = pvr_register(kIspFeedCfg) & 1u;
    src.shadow_scale = pvr_register(kShadowScale);
    src.fog_colour = pvr_register(kFogColRam) & 0x00FFFFFFu, src.fog_density = pvr_register(kFogDensity) & 0xFFFFu;
    src.fog_vertex_colour = pvr_register(kFogColVert) & 0x00FFFFFFu;
    src.clamp_max = pvr_register(kFogClampMax), src.clamp_min = pvr_register(kFogClampMin);
    for (uint32_t k = 0; k < 128; ++k) src.fog_table[k] = pvr_register(kFogTable + 4 * k) & 0xFFFFu;
    src.palette = pvr_palette();
    src.read = vram64_read;
    src.generation = vram64_generation;
    background(src);
    // Game worlds follow the viewport (a game without a menu scene of its own
    // answers menu_scene false, and one without HUD placement no viewports). Main-menu models and widgets retain
    // their original projection and fit together with text; the preview HUD
    // and its border are then placed against the actual viewport's edges.
    const bool movie = game::movie_playing(), menu = !movie && game::menu_scene();
    const float target = screen_widening();
    game::widen_to(menu ? 1.0f : target);
    const bool main_pass = src.width == 640 && src.height >= 478 && src.height <= 480;
    src.widen = movie ? 1.0f : menu ? (main_pass ? target : 1.0f) : aspect::valid(game::widening());
    src.ui_scene = menu && main_pass;
    // The first split-screen passes can report 478/479 lines; the final
    // player's clip grows the same main frame buffer to 480. They all use
    // the same native 640x480 camera coordinates. Smaller RTTs are excluded.
    if (main_pass)
        src.hud_viewports = game::hud_viewports(*src.scene);
    // QILIN_TRACE_RENDERS: each render's frame buffer and format, the frame
    // buffer the display reads, and any texture read from where a render wrote.
    static const bool trace = std::getenv("QILIN_TRACE_RENDERS") != nullptr;
    if (trace) {
        static uint64_t renders = 0;
        std::fprintf(stderr,
                     "render %llu (picture %llu): FB_W_SOF1 %06X FB_W_CTRL %08X FB_W_LINESTRIDE %u, %ux%u, clip x %08X y %08X, SCALER_CTL %08X, "
                     "REGION_BASE %06X, GLOB_TILE_CLIP %08X; shown FB_R_SOF1 %06X SOF2 %06X FB_R_CTRL %08X FB_R_SIZE %08X VO_STARTY %08X\n",
                     static_cast<unsigned long long>(renders++), static_cast<unsigned long long>(g_pictures), src.frame_buffer,
                     pvr_register(0x005F8048u), pvr_register(0x005F804Cu), src.width, src.height, pvr_register(kFbXClip), pvr_register(kFbYClip),
                     pvr_register(0x005F80F4u), pvr_register(0x005F802Cu), pvr_register(0x005F813Cu), pvr_register(kFbRSof1),
                     pvr_register(0x005F8054u), pvr_register(kFbRCtrl), pvr_register(kFbRSize), pvr_register(0x005F80F0u));
        for_submitted_strip(*src.scene, [](const ta::Strip& s) {
            if (!s.textured) return;
            const uint32_t at = (s.tcw[0] & 0x1FFFFFu) << 3;
            if (at >= 0x100000u && at < 0x800000u && (at & 0xFFF00000u) != 0 && at % 0x1000u == 0)
                std::fprintf(stderr, "  texture at %06X (TCW %08X)\n", at, s.tcw[0]);
        });
    }
    // QILIN_DUMP_SCENE=<picture>[,<picture>...]: the first render at or after that picture,
    // strip by strip (list, words, vertex count, x/y extent, 1/w range), to stderr.
    if (!g_scene_pictures.empty() && g_pictures >= g_scene_pictures.back()) {
        g_scene_pictures.pop_back();
        std::fprintf(stderr, "scene at picture %llu\n", static_cast<unsigned long long>(g_pictures));
        for_submitted_strip(*src.scene, [&](const ta::Strip& s) {
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, z0 = 1e9f, z1 = -1e9f;
            for (uint32_t k = s.first; k < s.first + s.count; ++k) {
                const ta::Vertex& v = src.scene->vertices[k];
                x0 = std::min(x0, v.x), x1 = std::max(x1, v.x), y0 = std::min(y0, v.y), y1 = std::max(y1, v.y);
                z0 = std::min(z0, v.z), z1 = std::max(z1, v.z);
            }
            std::fprintf(stderr, "strip list %d pcw %08X isp %08X tsp %08X tcw %08X n %u x %.1f..%.1f y %.1f..%.1f z %g..%g clip %u-%u,%u-%u\n",
                         int(s.list), s.pcw, s.isp, s.tsp[0], s.tcw[0], s.count, x0, x1, y0, y1, z0, z1,
                         s.clip[0], s.clip[2], s.clip[1], s.clip[3]);
        });
    }
    // (Split screen: each player's half is a render of its own.)
    const bool whole = main_pass && src.clip_x0 == 0 && src.clip_y0 == 0 && src.clip_x1 >= 639 && src.clip_y1 >= 477;
    lose_device_if_asked();
    // (A device lost in it: the scene is still in the game's memory, and is drawn whole on the next one.)
    const Doing doing("it waits for the graphics driver to draw");
    while (!drawn([&] {
        g_renderer->set_scale(g_settings.enhanced_display ? 1 : g_scale);
        g_renderer->draw(src);
    })) {}
    if (const std::string lowered = g_renderer->take_refusal(); !lowered.empty()) {
        rt::log("renderer: %s", lowered.c_str());
        if (g_menu) g_menu->notify(lowered);
    }
    g_last_drawn = src.frame_buffer;
    g_shown.drawn(src.frame_buffer, whole);
    g_drawn = true;
}

static void give_sound_settings();

// Full screen as last left (F11, Alt+Enter, the window manager), kept for the
// next start: saved when it changes, not only when the menu closes (Mario
// Kart: Double Dash's).
static void keep_fullscreen() {
    if (!g_display->take_fullscreen_changed() || g_display->fullscreen() == g_settings.fullscreen) return;
    g_settings.fullscreen = g_display->fullscreen();
    // (On the file writer's thread: this one presents, and the write's sync stopped the picture.)
    save_settings_soon(g_data, g_settings, [] { rt::log("settings: couldn't save full screen"); });
}

// The settings menu: once per vertical blank on the window's thread. While
// it's open the game parks here, its time stopped, and the last picture is
// shown again under the menu.
void run_menu() {
    if (!g_menu || std::this_thread::get_id() != g_thread) return;
    tell_save_news();
    static uint32_t card_shown = 0;
    static const Menu* card_menu = nullptr;  // (a lost device makes another)
    if (const uint32_t now = maple::card_screen_revision(); now != card_shown || (now && card_menu != g_menu.get())) {
        const maple::CardScreen card = maple::card_screen();
        g_menu->set_card_screen(card.dots);
        card_shown = card.revision, card_menu = g_menu.get();
    }
    (void)drawn([] { g_menu->tick(); });
    if (!g_menu->wants_pause()) return;
    g_display->wait_for_gameplay_release();
    pause_guest_time(true);
    if (g_renderer) g_renderer->save_pipelines_soon();  // (never in the middle of play)
    while (g_menu->wants_pause()) {
        g_menu->set_parked(true);  // (each time: a lost device makes another menu)
        if (!poll_window()) {
            // The window closed with the menu open: what was changed in it is saved, as closing
            // the menu saves it (lost before, back as it was at the next start).
            g_menu->close();
            quit();
        }
        qilin::host::rest_screen(true);  // (the game and its sound wait: the screen may go off)
        keep_fullscreen();
        park_in_background(true);
        if (g_menu->resting()) {  // nothing in it changes: a few pictures a second are enough
            SDL_Delay(10);
            continue;
        }
        if (!drawn([] { g_menu->tick(); })) continue;
        tell_save_news();
        give_sound_settings();
        follow_scale_setting();
        if (g_menu->take_sound_test()) sound::play_test();
        if (g_menu->quit_requested() && may_quit()) {
            rt::log("quit from the settings menu");
            quit();
        }
        if (!g_menu->wants_pause()) break;
        (void)drawn(show_last_picture);
        if (!g_settings.vsync) SDL_Delay(8);  // without vsync the menu needn't spin
    }
    g_stood_still = true;
    qilin::host::rest_screen(false);
    g_display->set_stick_deadzone(g_settings.stick_deadzone);
    g_display->wait_for_gameplay_release();
    g_menu->set_parked(false);
    pause_guest_time(false);
}

void (*g_blank_hook)() = nullptr;
static void (*g_gameplay_blank_hook)() = nullptr;
// A debug option: a player's run doesn't fill its errors log (the launcher shows its last lines
// after a crash) with a progress line every few seconds.
void on_blank(void (*hook)()) {
    const char* wanted = std::getenv("QILIN_PROGRESS");
    g_blank_hook = wanted && *wanted && *wanted != '0' ? hook : nullptr;
}
uint64_t pictures_shown() { return g_pictures; }

void on_gameplay_blank(void (*hook)()) { g_gameplay_blank_hook = hook; }

void notify(const std::string& message) {
    if (g_menu) g_menu->notify(message, 5000);
}

// The game stands still while the disc's drive is waited for, on the window's thread: its time and sound stopped, its last
// picture and the reason shown, the window answering, until `over()`.
template <class Over>
static void wait_for_drive(Over over) {
    pause_guest_time(true);
    g_stood_still = true;
    sound::set_paused(true);
    while (!over()) {
        if (!poll_window()) quit();
        if (g_display->in_background()) {
            park_in_background(true);
            sound::set_paused(true);
        }
        (void)drawn([] {
            if (g_menu) {
                g_menu->pause_note("Paused: waiting for the disc image's drive.");
                g_menu->tick();
            }
            show_last_picture();
        });
        if (g_menu && g_menu->quit_requested() && may_quit()) {  // (the menu can be opened meanwhile)
            rt::log("quit from the settings menu");
            quit();
        }
        SDL_Delay(15);
    }
    if (g_menu) g_menu->pause_note("");
    sound::set_paused(false);
    pause_guest_time(false);
}

bool read_disc(const std::function<bool()>& read, const std::function<void(const std::function<void()>&)>& on_window) {
    struct Timed {
        std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
        ~Timed() {
            const auto took = std::chrono::steady_clock::now() - from;
            g_disc_ns.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(took).count()), std::memory_order_relaxed);
        }
    } const timed;
    const Doing doing("it waits for the disc image's drive");
    if (!g_display || !g_display->sdl_window() || !g_menu || !g_menu->ok()) return read();
    // (Never taken down: the program may end with a read still unanswered.)
    static DiscHand& hand = *new DiscHand([] { (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::game); });
    hand.begin(read);
    if (!hand.over(std::chrono::seconds(1))) {
        rt::log("a read of the disc image has gone unanswered for a second: the game is paused until it is over");
        on_window([] { wait_for_drive([] { return hand.over(std::chrono::milliseconds(0)); }); });
        rt::log("the read is over");
    }
    return hand.ok();
}

bool help_disc(const std::function<bool()>& read) {
    if (!g_display || !g_display->sdl_window() || !g_menu || !g_menu->ok() || std::this_thread::get_id() != g_thread)
        return qilin::host::read_patiently(read);
    qilin::host::DiscHelp help;
    std::atomic<bool> done{false};
    std::thread reader = qilin::host::needed_thread([&] {
        help.read(read);
        done.store(true);
    });
    while (!done.load()) {
        wait_for_drive([&] { return done.load() || help.wanted(); });
        if (done.load()) break;
        rt::log("the disc image still can't be read: the player is asked");
        g_menu->ask_about_disc();
        run_menu();  // (until it is answered; a graphics device lost meanwhile makes another menu: asked again)
        help.again();
        while (help.wanted()) SDL_Delay(1);
    }
    reader.join();
    return true;
}

static void log_presentation() {
    if (!g_display->sdl_window()) return;
    using clock = std::chrono::steady_clock;
    static auto next = clock::now() + std::chrono::seconds(10);
    const auto now = clock::now();
    if (now < next) return;
    next = now + std::chrono::seconds(10);
    static const bool verbose = [] {
        const char* value = std::getenv("QILIN_PRESENT_STATS");
        return value && *value && *value != '0';
    }();
    const auto stats = g_display->take_present_stats();
    if (verbose || stats.gpu_timeouts || stats.present_timeouts || stats.acquire_timeouts)
        rt::log("display: %u presents, %.1f ms waiting, %u GPU fence timeouts, %u present timeouts, %u acquire timeouts",
                stats.presents, stats.wait_ms, stats.gpu_timeouts, stats.present_timeouts, stats.acquire_timeouts);
}

static void show_blank();
void vblank() {
    g_blank_count.fetch_add(1, std::memory_order_relaxed);
    if (const double hz = blank_rate(); hz < 200.0) qilin::host::report_game_work(int64_t(1e9 / hz));  // (not "unlimited")
    if (g_blank_hook) g_blank_hook();
    if (g_gameplay_blank_hook) g_gameplay_blank_hook();
    if (!g_renderer) return;
    if (std::this_thread::get_id() == g_thread) pause_for_player();
    run_menu();
    (void)drawn(show_blank);  // (a device lost in it: the next picture is shown)
}

// Silent: as the player switched it, or while another window has the keyboard.
static bool silent() {
    return g_settings.muted || (g_settings.mute_unfocused && g_display && g_display->sdl_window() && !g_display->focused());
}

// The sound's settings, each nothing to do while unchanged; also from the open menu, whose test sound follows them.
static void give_sound_settings() {
    sound::set_device(g_settings.sound_device);
    sound::set_volume(g_settings.volume, silent());
    sound::set_parts(g_settings.music_volume, g_settings.effects_volume);
    sound::set_shape(g_settings.sound_mono, g_settings.sound_balance, g_settings.night_mode);
}

static void switch_mute_if_pressed() {
    if (!g_mute_pressed.exchange(false, std::memory_order_relaxed)) return;
    g_settings.muted = !g_settings.muted;
    save_settings_soon(g_data, g_settings, [] { rt::log("settings: couldn't save the sound's switch"); });
    if (g_menu) g_menu->notify(g_settings.muted ? "The sound is off." : "The sound is on.", 2000);
}

// The rumble: on each port's controller; on a phone with none, on its own motor.
static void play_rumble() {
    const float strength = g_settings.rumble && !g_display->gameplay_input_blocked() ? float(g_settings.rumble_strength) / 100.0f : 0.0f;
#if defined(__ANDROID__) || defined(QILIN_IOS)
    const float phone = g_display->pad_state(0).controller_instance ? 0.0f : maple::vibration_without_controller();
    g_display->phone_rumble(g_settings.phone_rumble ? strength * phone : 0.0f);
    if (g_menu && g_menu->take_touch_press() && g_settings.touch_feel) g_display->phone_tap();
#endif
    for (unsigned port = 0; port < 4; ++port) {
        const auto pad = g_display->pad_state(port);
        g_display->rumble(port, strength * maple::vibration(port, pad.controller_instance));
    }
}

// What holds the frame rate back, said under the frame times (F3): once for each new picture shown.
static void watch_frame_rate(double presented_ms) {
    using clock = std::chrono::steady_clock;
    static HeldBackWatch watch;
    static clock::time_point last{};
    static double card = 0;
    static uint64_t idle = 0;
    static bool on = false;
    const bool wanted = g_menu && g_menu->frame_times_shown();
    if (wanted != on) {
        on = wanted;
        count_idle(on);
        last = {};
        watch.restart();
        if (g_menu) g_menu->set_frame_details({});
    }
    if (!on) return;
    const auto now = clock::now();
    const double card_now = g_renderer->stats().wait_ms, ms = std::chrono::duration<double, std::milli>(now - last).count();
    const uint64_t idle_now = idle_ns();
    const bool first = last == clock::time_point{} || ms > 1000 || card_now < card;  // (paused meanwhile; another renderer)
    const double card_ms = card_now - std::exchange(card, card_now), idle_ms = double(idle_now - std::exchange(idle, idle_now)) / 1e6 + presented_ms;
    last = now;
    if (first) return watch.restart();
    const unsigned rate = game::frame_rate_choice() ? g_settings.frame_rate : kFrameRateOriginal;
    const double screen = g_settings.vsync || rate == kFrameRateDisplay ? g_display->refresh_rate() : 0.0;
    const double asked = rate == kFrameRateOriginal ? blank_rate() : rate == kFrameRateDisplay || rate == kFrameRateUnlimited ? screen : double(rate);
    if (!watch.frame(ms, card_ms, idle_ms, screen > 0 ? std::min(asked, screen) : asked)) return;
    std::vector<std::string> said;
    if (watch.answer() != HeldBack::nothing) said.emplace_back(held_back_text(watch.answer()));
    g_menu->set_frame_details(std::move(said));
}

// Stutter in the log, by its cause (late_pictures.hpp): once for each new picture shown.
static void watch_late_pictures(double presented_ms) {
    using clock = std::chrono::steady_clock;
    static LatePictures late;
    static clock::time_point last{}, next = clock::now() + std::chrono::seconds(30);
    static renderer::Renderer::Stats before;
    static uint64_t disc_before = 0;
    const auto now = clock::now();
    const renderer::Renderer::Stats& s = g_renderer->stats();
    const uint64_t disc = g_disc_ns.load(std::memory_order_relaxed);
    const bool first = last == clock::time_point{} || std::exchange(g_stood_still, false) || s.wait_ms < before.wait_ms;
    if (first) late.paused();
    else
        late.picture(std::chrono::duration<double, std::milli>(now - last).count(),
                     {.card = s.wait_ms - before.wait_ms, .screen = presented_ms, .shaders = s.shaders_ms - before.shaders_ms,
                      .textures = s.textures_ms - before.textures_ms, .disc = double(disc - disc_before) / 1e6});
    last = now, before = s, disc_before = disc;
    if (now < next) return;
    next = now + std::chrono::seconds(30);
    if (const std::string line = late.line(); !line.empty()) rt::log("stutter: %s", line.c_str());
}

// A battery running low, the players' controllers' and the computer's (battery_notice.hpp).
static void tell_low_battery() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now() + std::chrono::seconds(10);
    const auto now = clock::now();
    if (now < next || !g_menu || !g_display->sdl_window()) return;
    next = now + std::chrono::seconds(20);
    static LowBatteries low;
    for (const auto& c : g_display->controllers())
        if (const std::string text = low.controller(c.player, c.name, c.battery, c.charging); !text.empty()) g_menu->notify(text, 10000);
    low.round_done();
#if !defined(__ANDROID__) && !defined(QILIN_IOS)  // (those show it over the game themselves)
    if (const std::string text = low.computer(computer_battery().percent, computer_battery().in_use); !text.empty()) g_menu->notify(text, 10000);
#endif
}

static void show_blank() {
    measure_screen();
    tell_low_battery();
    switch_mute_if_pressed();
    if (g_screenshot_pressed.exchange(false, std::memory_order_relaxed) && g_menu) g_menu->screenshot();
    // The settings the menu may have changed: each is nothing to do while unchanged.
    const bool ease = g_settings.ease_off && ease_off_now();
    static bool eased_before = false;
    if (ease || eased_before) {
        g_display->set_picture(picture_of(ease ? eased(g_settings) : g_settings));
        eased_before = ease;
    }
    g_renderer->set_anisotropy(g_settings.anisotropy);
    g_renderer->set_msaa(ease ? 1 : g_settings.msaa);
    set_texture_packs();
    follow_scale_setting();
    if (g_menu && g_menu->take_reload_textures()) g_renderer->reload_texture_packs();
    give_sound_settings();
    const unsigned chosen = ease ? kFrameRateOriginal : g_settings.frame_rate;
    game::set_frame_rate(chosen, chosen == kFrameRateDisplay || (chosen == kFrameRateUnlimited && g_settings.vsync) ? g_display->refresh_rate() : 0.0);
    // (A number of the player's own, or the game's blanks; no wish where the pictures follow the screen, or nothing.)
    const unsigned rate = game::frame_rate_choice() ? chosen : kFrameRateOriginal;
    qilin::host::ask_picture_rate(rate == kFrameRateOriginal ? int(std::lround(blank_rate())) : rate == kFrameRateDisplay || rate == kFrameRateUnlimited ? 0 : int(rate));
    play_rumble();
    g_display->read_tilt(g_settings.tilt_steering);
    log_presentation();
    uint32_t address = g_shown.buffer(pvr_register(kFbRSof1) & 0x00FFFFFCu, g_settings.low_latency);
    renderer::Picture p = g_renderer->picture(address);
    if (!p.image) {
        address = g_last_drawn;
        p = g_renderer->picture(address);
    }
    if (!p.image) return;
    const bool flipped = g_shown.is_new(p.revision);
    static const bool trace = std::getenv("QILIN_TRACE_RENDERS") != nullptr;
    if (trace)
        std::fprintf(stderr, "blank %llu: %s, shown %06X (render %llu%s), last drawn %06X\n", static_cast<unsigned long long>(g_blank_count.load(std::memory_order_relaxed)),
                     g_drawn ? "a new render" : "none", address, static_cast<unsigned long long>(p.revision), flipped ? ", new" : "", g_last_drawn);
    if (!g_drawn && !g_present_pending && !flipped) return;
    if (g_shot_screen && g_screen_shots.revision != p.revision) {
        miss_screen_shots("the rendering was superseded before presentation");
        g_screen_shots.revision = p.revision;
    }
    if (g_drawn) {
        // Keep guest picture numbers, captures and replay timing independent
        // of whether the host compositor can accept this frame immediately.
        g_drawn = false;
        g_present_pending |= flipped || g_shot_screen || g_showed_own;
        ++g_pictures;
        g_drawn_count.fetch_add(1, std::memory_order_relaxed);
        if (scripted_resize()) {
            miss_screen_shots("the screen was resized before presentation");
            measure_screen();
        }
        dump_ram_if_asked();
        if (g_shots.includes(g_pictures)) {
            shot(g_renderer->read_back(address), p.width, p.height, g_pictures);
            if (g_shot_screen) g_screen_shots.pictures.push_back(g_pictures);
        }
    }
    const Doing doing("it waits for the graphics driver, or the desktop, to show a picture");
    // 4:3, widened as it was drawn: never stretched (a movie is never widened).
    if (!flipped && !g_present_pending) {  // (on the screen already)
    } else if (!present_due()) {
    } else if (const auto from = std::chrono::steady_clock::now();
               g_display->present_image(p.image, p.view, p.width, p.height, 4.0f / 3.0f * p.widen, p.height / p.scale, true, p.revision)) {
        const double presented_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        watch_frame_rate(presented_ms);
        if (g_display->sdl_window()) watch_late_pictures(presented_ms);
        if (!g_screen_shots.pictures.empty()) {
            const auto pixels = g_display->read_back();
            for (const uint64_t picture : g_screen_shots.pictures)
                shot(pixels, g_target_width, g_target_height, picture, "screen_");
            g_screen_shots.pictures.clear();
        }
        g_last_presented = address;
        g_showed_own = false;
        qilin::host::start_done();
        g_present_pending = false;
        g_shown.presented(p.revision);
        if (g_menu) g_menu->frame_shown();  // (F9: a capture takes it)
    }
    // The limit counts pictures drawn (its shot and dump are taken above), so a present the
    // window refused can't let the count step past it and the run go on for ever.
    if (g_picture_limit && g_pictures >= g_picture_limit) {
        rt::log("QILIN_PICTURES: reached %llu", static_cast<unsigned long long>(g_pictures));
        quit();
    }
}

void show(uint32_t width, uint32_t height, const uint8_t* rgba) {
    if (!g_display) return;
    // Startup movie frames are presented before the guest starts generating vertical blanks.
    // Update the menu and touch controls here so the movie's usual pad polling can see them.
    do {
        run_menu();
    } while (!drawn([&] { g_display->present(width, height, rgba, 4.0f / 3.0f, height); }));
    g_showed_own = true;
    g_drawn_count.fetch_add(1, std::memory_order_relaxed);
    qilin::host::start_done();
}

void hold() {
    poll();
    if (!g_display || !g_menu || !g_showed_own) return;
    run_menu();
    (void)drawn([] { g_display->present_again(); });
}

namespace {
// QILIN_PRESS, and QILIN_PRESS_2 to _4 for ports B to D (frame_tools.hpp),
// read at the first use: the Maple driver's first look for controllers can
// come before the window (Toy Commander's). A scripted port is connected
// without a pad, so a headless run takes the real Maple and multiplayer paths.
void apply_scripted(maple::Controls& c, unsigned port, bool accepts_input = true) {
    static const frame_tools::InputScript script = [] {
        const auto text = [](const char* name) {
            const char* value = std::getenv(name);
            return std::string_view(value ? value : "");
        };
        frame_tools::InputScript loaded;
        const auto error = loaded.load_ports({text("QILIN_PRESS"), text("QILIN_PRESS_2"), text("QILIN_PRESS_3"),
                                              text("QILIN_PRESS_4")});
        if (!error.empty()) rt::fatal("QILIN_PRESS: %s", error.c_str());
        return loaded;
    }();
    script.apply(port, g_pictures, c, accepts_input);
}

// The bindings (settings.hpp) with each key's code looked up once, again
// when the menu changes them.
struct Input {
    Binding::Kind kind;
    uint32_t pad;
    int key;
};
std::vector<Input> g_inputs[kControlCount];
bool g_inputs_ready = false;

bool g_left_paddle_free = true, g_right_paddle_free = true;  // LB and RB stand for L and R, as by default, or for nothing
Paddles g_paddles;

void look_up_controls() {
    const auto free_for = [](uint32_t button, unsigned its_own) {
        for (unsigned c = 0; c < kControlCount; ++c)
            for (const Binding& b : g_settings.controls[c])
                if (b.kind == Binding::kPad && b.pad == button && c != its_own) return false;
        return true;
    };
    g_left_paddle_free = free_for(qilin::host::kPadLB, kCtlL), g_right_paddle_free = free_for(qilin::host::kPadRB, kCtlR);
    std::string unknown;  // key names SDL doesn't know (a typo in the file): said, not left dead quietly
    for (unsigned c = 0; c < kControlCount; ++c) {
        g_inputs[c].clear();
        for (const Binding& b : g_settings.controls[c]) {
            const int code = b.kind == Binding::kKey ? g_display->key_code(b.key.c_str()) : -1;
            if (b.kind == Binding::kKey && code < 0) unknown += (unknown.empty() ? "" : ", ") + ("key:" + b.key);
            g_inputs[c].push_back({b.kind, b.pad, code});
        }
    }
    if (!unknown.empty()) {
        const std::string text = "controls: no key is called " + unknown + " (bound in the settings file): those bindings do nothing";
        rt::log("%s", text.c_str());  // (into the log too, which F9's capture carries)
        if (g_menu) g_menu->notify(text);
    }
    g_inputs_ready = true;
}
}  // namespace

void set_paddles(uint16_t left, uint16_t right) { g_paddles = {qilin::host::kPadLB, qilin::host::kPadRB, left, right}; }

// A port's controller through the bindings (settings.hpp). Port A always has a
// controller, with keyboard and mouse fallbacks; the others are the host's other
// pads. While the menu owns input, connected controllers report neutral controls.
maple::Controls pad_controls(unsigned port, bool accepts_input) {
    maple::Controls c;
    const auto p = g_display->pad_state(port);
    c.controller_instance = p.controller_instance;
    const bool keyboard = port + 1 == g_settings.keyboard_player;
    c.connected = port == 0 || p.connected || keyboard;
    if (!c.connected || !accepts_input) return c;
    if (!g_inputs_ready || (g_menu && g_menu->take_controls_changed())) look_up_controls();
    using namespace qilin::host;
    // (Back and Start as the game may see them: not while they may be the menu's shortcut.)
    const uint32_t buttons = g_menu ? g_menu->game_pad_buttons(p.controller_instance, p.buttons) : p.buttons;
    // The dead zone first: what a trigger or a pedal says at its rest mustn't count as a press of a button either.
    const float source_pressure[] = {trigger_travel(p.lt, g_settings.trigger_deadzone), trigger_travel(p.rt, g_settings.trigger_deadzone)};
    uint32_t held = buttons | (source_pressure[0] > 0.5f ? uint32_t{kPadLT} : 0u) | (source_pressure[1] > 0.5f ? uint32_t{kPadRT} : 0u);
    for (const uint32_t way : kRightStickWays) held |= right_stick_push(way, p.rx, p.ry) > 0.5f ? way : 0u;
    if (p.wheel) c.buttons |= shifted(held, g_paddles, g_left_paddle_free, g_right_paddle_free);
    float stick_push[4] = {};  // up, down, left, right, by the right stick
    bool on[kControlCount] = {};
    static std::array<std::atomic<bool>, 4> mute_held{};
    float pressure[2] = {};
    bool mapped[2] = {};
    for (unsigned k = 0; k < kControlCount; ++k) {
        for (const Input& in : g_inputs[k]) {
            if (in.kind == Binding::kPad && (in.pad & (kPadRStickUp | kPadRStickDown | kPadRStickLeft | kPadRStickRight)) && k >= kCtlStickUp && k <= kCtlR) {
                // (The Dreamcast's stick and triggers take how far it is pushed.)
                float& to = k == kCtlL ? pressure[0] : k == kCtlR ? pressure[1] : stick_push[k - kCtlStickUp];
                to = std::max(to, right_stick_push(in.pad, p.rx, p.ry));
            } else if (in.kind == Binding::kPad) {
                // A trigger bound to any control no longer drives its native Dreamcast trigger.
                if (in.pad == kPadLT || in.pad == kPadRT) mapped[in.pad == kPadRT ? 1u : 0u] = true;
                if ((k == kCtlL || k == kCtlR) && (in.pad == kPadLT || in.pad == kPadRT)) {
                    const unsigned source = in.pad == kPadRT ? 1u : 0u;
                    const unsigned target = k == kCtlR ? 1u : 0u;
                    pressure[target] = std::max(pressure[target], source_pressure[source]);
                } else {
                    on[k] |= (held & in.pad) != 0;
                }
            } else if (keyboard) {
                if (in.kind == Binding::kKey) on[k] |= in.key >= 0 && g_display->key_down(in.key);
                else if (in.kind == Binding::kMouse) on[k] |= (g_display->buttons() & kPadClick) != 0;
            }
        }
    }
    if (!mute_held[port & 3u].exchange(on[kCtlMute], std::memory_order_relaxed) && on[kCtlMute]) g_mute_pressed.store(true, std::memory_order_relaxed);
    static std::array<std::atomic<bool>, 4> shot_held{};
    if (!shot_held[port & 3u].exchange(on[kCtlScreenshot], std::memory_order_relaxed) && on[kCtlScreenshot]) g_screenshot_pressed.store(true, std::memory_order_relaxed);
    static constexpr struct {
        Control control;
        uint16_t dc;
    } kButtons[] = {{kCtlA, maple::kA}, {kCtlB, maple::kB}, {kCtlX, maple::kX}, {kCtlY, maple::kY}, {kCtlStart, maple::kStart},
                    {kCtlUp, maple::kUp}, {kCtlDown, maple::kDown}, {kCtlLeft, maple::kLeft}, {kCtlRight, maple::kRight}};
    for (const auto& b : kButtons)
        if (on[b.control]) c.buttons |= b.dc;
    // An explicit trigger-to-trigger binding routes that physical axis to
    // its chosen Dreamcast trigger. Unmapped axes retain their native route.
    for (unsigned i = 0; i < 2; ++i)
        if (!mapped[i]) pressure[i] = std::max(pressure[i], source_pressure[i]);
    const auto byte = [](float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    c.lt = on[kCtlL] ? 255 : byte(pressure[0]);
    c.rt = on[kCtlR] ? 255 : byte(pressure[1]);
    static KeptHeld kept[4];
    if (kept[port & 3u].follow(on[kCtlHoldR], c.lt > 64)) c.rt = 255;
    float lx = p.lx, ly = p.ly;
    apply_stick_deadzone(lx, ly, g_settings.stick_deadzone);
    const float push_x = stick_push[3] - stick_push[2], push_y = stick_push[1] - stick_push[0];
    if (std::abs(push_x) > std::abs(lx)) lx = push_x;
    if (std::abs(push_y) > std::abs(ly)) ly = push_y;
    lx = steered(lx, g_settings.steering_reach, g_settings.steering_gentle);
    c.x = static_cast<uint8_t>(std::lround(std::clamp(lx, -1.0f, 1.0f) * 127.5f + 127.5f));
    c.y = static_cast<uint8_t>(std::lround(std::clamp(ly, -1.0f, 1.0f) * 127.5f + 127.5f));
    static KeySteering keys[4];  // (the Maple driver's thread alone)
    const int way = int(on[kCtlStickRight]) - int(on[kCtlStickLeft]);
    if (const float turned = keys[port & 3u].turn(way, g_settings.key_steering, guest_ns()); way != 0 || turned != 0)
        c.x = static_cast<uint8_t>(std::lround(turned * 127.5f + 127.5f));
    if (on[kCtlStickUp] != on[kCtlStickDown]) c.y = on[kCtlStickUp] ? 0 : 255;
    if (port == 0 && g_menu) {  // the controls drawn on the screen: the Dreamcast's own, whatever the bindings
        const TouchState touch = g_menu->touch_state();
        c.buttons |= touch.buttons;
        c.lt = std::max(c.lt, byte(touch.lt)), c.rt = std::max(c.rt, byte(touch.rt));
        if (touch.x != 0 || touch.y != 0) {
            c.x = static_cast<uint8_t>(std::lround(touch.x * 127.5f + 127.5f));
            c.y = static_cast<uint8_t>(std::lround(touch.y * 127.5f + 127.5f));
        }
    }
    // Tilted: the controller, or with none on port A the phone or tablet itself. A stick pushed further goes first. (After
    // the controls on the screen: on a phone the gas is there.)
    static WhileDriving driving[4];
    const bool tilt_steers = !Menu::driving_game() || driving[port & 3u].follow(c.lt > 20 || c.rt > 20, (c.buttons & maple::kStart) != 0, guest_ns());
    if (g_settings.tilt_steering && tilt_steers) {
        const float by_tilt = tilted(p.controller_instance ? p.tilt : port == 0 ? g_display->device_tilt() : 0.0f, g_settings.tilt_full) * 127.5f;
        if (std::abs(by_tilt) > std::abs(float(c.x) - 127.5f)) c.x = static_cast<uint8_t>(std::lround(by_tilt + 127.5f));
    }
    return c;
}

maple::Controls controls(unsigned port) {
    maple::Controls c;
    if (port > 3) return c;
    if (!g_display) {
        // The driver can look for controllers before the window is open.
        c.connected = port == 0;
        apply_scripted(c, port);
        return c;
    }
    const bool accepts_input = !g_display->gameplay_input_blocked() && !(g_menu && g_menu->wants_pause());
    c = pad_controls(port, accepts_input);
    apply_scripted(c, port, accepts_input);
    return c;
}

std::string audio_device() { return g_settings.sound_device; }

void apply_audio_settings(qilin::host::AudioOut& output) {
    output.set_volume(g_settings.volume, silent());
    output.set_shape({g_settings.sound_mono, g_settings.night_mode, g_settings.sound_balance});
}

void poll() {
    if (!g_display || std::this_thread::get_id() != g_thread) return;
    if (!poll_window()) quit();
    keep_fullscreen();
    park_in_background(false);
    if (g_display->take_low_memory() && g_renderer)
        (void)drawn([] {
            if (const uint32_t n = g_renderer->release_unused()) rt::log("the system asked for memory back: %u textures let go", n);
        });
    park_unfocused();
}

}  // namespace dreamcast::video
