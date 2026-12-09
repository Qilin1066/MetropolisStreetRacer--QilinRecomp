// The port's screen (video.hpp).
#include "video.hpp"
#include "video_options.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iterator>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>

#include "clock.hpp"
#include "game.hpp"
#include "guest.hpp"
#include "menu.hpp"
#include "path.hpp"
#include "pvr.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/paths.hpp"
#include "renderer.hpp"
#include "save_history.hpp"
#include "sound.hpp"
#include "settings.hpp"
#include "system.hpp"
#include "ta.hpp"

namespace dreamcast::video {

namespace rt = qilin::rt;

namespace {

std::unique_ptr<qilin::host::Display> g_display;
std::unique_ptr<renderer::Renderer> g_renderer;
Settings g_settings;
std::filesystem::path g_data;
std::unique_ptr<Menu> g_menu;
std::thread::id g_thread;
std::string g_shot_folder;
uint64_t g_shot_every = 60, g_pictures = 0;
uint64_t g_shot_from = 0, g_shot_to = UINT64_MAX;  // QILIN_SHOT's window of pictures
uint32_t g_scale = 2, g_last_drawn = 0;
std::optional<uint32_t> g_last_presented;  // renderer framebuffer address, never a Vulkan handle
bool g_drawn = false;  // new guest render since the last vertical blank
bool g_present_pending = false;  // the compositor still needs the latest frame
// The widening the screen asks for (screen_widening), kept by the window's
// thread for the guest's.
std::atomic<float> g_screen_widening{1.0f};

// The program ends here (the window closed, Quit in the menu): the pipelines
// made since the saver's last write kept first, as nothing runs after _Exit
// (18 Wheeler's).
[[noreturn]] void quit() {
    if (g_renderer) g_renderer->save_pipelines();
    std::fflush(nullptr);
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
}

void measure_screen() {
    const float aspect = g_display->screen_aspect();
    if (aspect > 0.0f) g_screen_widening.store(std::clamp(aspect * 0.75f, 1.0f, 3.0f), std::memory_order_relaxed);
}

// iPadOS: the app in the background (the display saw it at its last poll):
// the game parks here, on the window's thread, with its time stopped and its
// sound paused, and nothing drawn (the system allows no GPU work there);
// nothing extra is saved. It goes on where it was once the app is in front
// again (the display makes its images again at the next present).
// `time_stopped`: the caller (the settings menu) has stopped the time
// already, and starts it again itself. Nothing to do elsewhere.
void park_in_background(bool time_stopped) {
    if (!g_display->in_background()) return;
    if (!time_stopped) pause_guest_time(true);
    sound::set_paused(true);
    while (g_display->in_background()) {
        if (!g_display->poll()) quit();
        SDL_Delay(50);  // the system suspends the app meanwhile: this only runs on the way in and out
    }
    sound::set_paused(false);
    if (!time_stopped) pause_guest_time(false);
}

// The registers the renderer reads (the console's names).
constexpr uint32_t kFbRCtrl = 0x005F8044u, kFbRSof1 = 0x005F8050u, kFbRSize = 0x005F805Cu, kFbWSof1 = 0x005F8060u,
                   kSpgControl = 0x005F80D0u;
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
// span, at ISP_BACKGND_D's depth.
void background(renderer::Source& src) {
    const uint32_t t = pvr_register(kIspBackgndT);
    const uint32_t at = (pvr_register(kParamBase) & 0x00F00000u) + ((t >> 3) & 0x1FFFFFu) * 4u;
    const uint32_t skip = (t >> 24) & 7u, vertex_words = 3u + skip, offset = t & 7u;
    if (t & (1u << 27)) throw rt::Stop{rt::Stop::Unsupported, 0, t};  // a background with two volumes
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
    if (uint64_t{at} + (3u + (offset + 2u) * uint64_t{vertex_words} + read_words) * 4u > (8u << 20))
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
        uint32_t k = 3u + (offset + n) * vertex_words;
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

void shot(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    if (!w || !h || rgba.size() % 4 != 0 || rgba.size() / 4 != uint64_t(w) * h)
        rt::fatal("QILIN_SHOT: no complete image was read back");
    const std::string path = g_shot_folder + "/frame_" + std::to_string(g_pictures) + ".ppm";
    std::FILE* f = qilin::open_utf8(path, "wb");
    if (!f) rt::fatal("can't write %s: %s", path.c_str(), std::strerror(errno));
    const bool header = std::fprintf(f, "P6\n%u %u\n255\n", w, h) >= 0;
    std::vector<uint8_t> rgb(rgba.size() / 4 * 3);
    for (size_t k = 0, o = 0; k + 3 < rgba.size(); k += 4, o += 3) rgb[o] = rgba[k], rgb[o + 1] = rgba[k + 1], rgb[o + 2] = rgba[k + 2];
    const bool written = header && std::fwrite(rgb.data(), 1, rgb.size(), f) == rgb.size();
    if (std::fclose(f) != 0 || !written) rt::fatal("can't write %s", path.c_str());
}

// The texture packs' folders, as the settings say: in the data folder.
// Called each vblank (the menu may have changed them): only a change, or a
// renderer it hasn't told yet, makes the paths.
void set_texture_packs() {
    static const void* told = nullptr;
    static unsigned last = 0;
    const unsigned now = (g_settings.texture_packs ? 1u : 0u) | (g_settings.dump_textures ? 2u : 0u);
    if (told == g_renderer.get() && last == now) return;
    told = g_renderer.get(), last = now;
    const std::filesystem::path folder = g_data / "textures";
    g_renderer->set_texture_packs(g_settings.texture_packs ? folder / "load" : std::filesystem::path{},
                                  g_settings.dump_textures ? folder / "dump" : std::filesystem::path{});
}

}  // namespace

void start() {
    g_data = qilin::host::user_folder();
    // A restore asked for from the menu: before anything reads the saves.
    if (std::string error; !apply_save_restore(g_data, error))
        rt::log("saves: the restore asked for wasn't done (%s); restore-save.txt is kept", error.c_str());
    std::vector<std::string> settings_problems;
    g_settings = load_settings(g_data, &settings_problems);
    game::set_console(g_settings.language, g_settings.stereo);
    sound::set_device(g_settings.sound_device);
    // The game's own sound option writes the console's setting: keep it.
    game::on_sound_mode([](bool stereo) {
        g_settings.stereo = stereo;
        if (!save_settings(g_data, g_settings)) rt::log("settings: couldn't save the sound mode");
    });
    qilin::host::Display::Options o;
    o.width = 1280, o.height = 960;
    const char* headless = std::getenv("QILIN_HEADLESS");
    o.headless = headless && *headless && *headless != '0';
    // QILIN_SCREEN=<width>x<height>: the headless target's size (the screen's
    // shape, which the picture is widened for), 1280x960 if not given.
    if (const char* screen = std::getenv("QILIN_SCREEN"); screen && o.headless) {
        const auto size = screen_size(screen);
        if (!size) rt::fatal("QILIN_SCREEN must be <width>x<height>, 64 to 8192 each");
        o.width = size->width;
        o.height = size->height;
    }
    o.fullscreen = g_settings.fullscreen;
    o.monitor = g_settings.monitor;
    o.picture = picture_of(g_settings);
    qilin::host::Gpu::prefer(g_settings.gpu);
    g_display = std::make_unique<qilin::host::Display>(o);
    g_thread = std::this_thread::get_id();
    g_scale = g_settings.scale;
    if (g_scale == 0) {  // auto: the smallest whole multiple whose 480 picture lines fill the screen's height
        int h = 0;
        if (auto* w = static_cast<SDL_Window*>(g_display->sdl_window()))
            if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)))
                h = int(float(m->h) * (m->pixel_density > 0 ? m->pixel_density : 1.0f));
        g_scale = h > 0 ? static_cast<uint32_t>(std::clamp((h + 479) / 480, 1, 8)) : 2u;
    }
    if (const char* text = std::getenv("QILIN_SCALE")) {
        const auto scale = render_scale(text);
        if (!scale) rt::fatal("QILIN_SCALE must be 1 to 8");
        g_scale = *scale;
    }
    g_renderer = std::make_unique<renderer::Renderer>(g_display->gpu(), g_scale);
    g_renderer->set_anisotropy(g_settings.anisotropy);
    g_renderer->set_msaa(g_settings.msaa);
    if (const size_t kept = g_renderer->keep_pipelines(g_data / "pipelines.bin"))
        rt::log("renderer: %zu KB of pipelines from earlier runs", kept / 1024);
    set_texture_packs();
    if (!o.headless) {
        g_menu = std::make_unique<Menu>(*g_display, g_settings, g_data);
        if (!settings_problems.empty()) {  // (said on screen: few players read the game's messages)
            std::string text;
            for (const std::string& line : settings_problems) text += (text.empty() ? "" : "\n") + line;
            g_menu->notify(text);
        }
        g_menu->offer_frame_rates(game::frame_rate_choice());
        g_menu->set_running_scale(g_scale);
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
    // QILIN_SHOT=<folder>[,<every>[,<from>-<to>]]: every <every>th picture (60), only from picture
    // <from> to <to> if given (a dense look at a moment without a shot of the whole run).
    if (const std::string shots = qilin::env_utf8("QILIN_SHOT"); !shots.empty()) {
        const auto options = capture_options(shots, true);
        if (!options) rt::fatal("QILIN_SHOT: <folder>[,<every>[,<from>-<to>]], every at least 1");
        g_shot_folder = options->folder;
        g_shot_every = options->every;
        g_shot_from = options->first;
        g_shot_to = options->last;
    }
    measure_screen();
    std::fprintf(stderr, QILIN_APP ": drawing with %s\n", g_display->device_name().c_str());
}

// QILIN_DUMP=<folder>,<picture>[,...]: main RAM (16 MB from 0x8C000000) to
// <folder>/ram_<picture>.bin when that picture is shown, for comparing a
// running game's state between pictures.
static void dump_ram_if_asked() {
    static std::string folder;
    static std::vector<uint64_t> at = [] {
        std::vector<uint64_t> v;
        const std::string all = qilin::env_utf8("QILIN_DUMP");
        if (all.empty()) return v;
        const size_t comma = all.find(',');
        if (comma == 0 || comma == std::string::npos) rt::fatal("QILIN_DUMP: <folder>,<picture>[,...]");
        folder = all.substr(0, comma);
        std::string_view remaining(all);
        remaining.remove_prefix(comma + 1);
        for (;;) {
            const auto next = remaining.find(',');
            uint64_t picture = 0;
            if (!read_decimal(remaining.substr(0, next), picture)) rt::fatal("QILIN_DUMP: invalid picture number");
            v.push_back(picture);
            if (next == std::string_view::npos) break;
            remaining.remove_prefix(next + 1);
        }
        return v;
    }();
    if (std::find(at.begin(), at.end(), g_pictures) == at.end()) return;
    const uint8_t* ram = rt::ram_range(0x8C000000u, 0x01000000u);
    if (!ram) rt::fatal("QILIN_DUMP: main RAM isn't mapped");
    const std::string path = folder + "/ram_" + std::to_string(g_pictures) + ".bin";
    std::FILE* f = qilin::open_utf8(path, "wb");
    const bool written = f && std::fwrite(ram, 1, 0x01000000u, f) == 0x01000000u;
    if (!f || std::fclose(f) != 0 || !written) rt::fatal("QILIN_DUMP: cannot write %s", path.c_str());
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
    // The game's camera widened for the screen (game.hpp): the picture too,
    // but never a movie's, a 4:3 picture as it is.
    game::widen_to(screen_widening());
    src.widen = game::movie_playing() ? 1.0f : std::clamp(game::widening(), 1.0f, 3.0f);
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
    // QILIN_DUMP_SCENE=<picture>: the first render at or after that picture,
    // strip by strip (list, words, vertex count, x/y extent, 1/w range), to stderr.
    static const auto dump_at = []() -> std::optional<uint64_t> {
        const char* text = std::getenv("QILIN_DUMP_SCENE");
        if (!text) return std::nullopt;
        uint64_t picture = 0;
        if (!read_decimal(std::string_view(text), picture)) rt::fatal("QILIN_DUMP_SCENE: invalid picture number");
        return picture;
    }();
    if (dump_at && g_pictures >= *dump_at) {
        static bool dumped = false;
        if (!dumped) {
            dumped = true;
            for_submitted_strip(*src.scene, [&](const ta::Strip& s) {
                float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, z0 = 1e9f, z1 = -1e9f;
                for (uint32_t k = s.first; k < s.first + s.count; ++k) {
                    const ta::Vertex& v = src.scene->vertices[k];
                    x0 = std::min(x0, v.x), x1 = std::max(x1, v.x), y0 = std::min(y0, v.y), y1 = std::max(y1, v.y);
                    z0 = std::min(z0, v.z), z1 = std::max(z1, v.z);
                }
                std::fprintf(stderr, "strip list %d pcw %08X isp %08X tsp %08X tcw %08X n %u x %.1f..%.1f y %.1f..%.1f z %g..%g\n",
                             int(s.list), s.pcw, s.isp, s.tsp[0], s.tcw[0], s.count, x0, x1, y0, y1, z0, z1);
            });
        }
    }
    g_renderer->draw(src);
    g_last_drawn = src.frame_buffer;
    g_drawn = true;
}

// Full screen as last left (F11, Alt+Enter, the window manager), kept for the
// next start: saved when it changes, not only when the menu closes (Mario
// Kart: Double Dash's).
static void keep_fullscreen() {
    if (!g_display->take_fullscreen_changed() || g_display->fullscreen() == g_settings.fullscreen) return;
    g_settings.fullscreen = g_display->fullscreen();
    if (!save_settings(g_data, g_settings)) rt::log("settings: couldn't save full screen");
}

// The settings menu: once per vertical blank on the window's thread. While
// it's open the game parks here, its time stopped, and the last picture is
// shown again under the menu.
void run_menu() {
    if (!g_menu || std::this_thread::get_id() != g_thread) return;
    g_menu->tick();
    if (!g_menu->wants_pause()) return;
    pause_guest_time(true);
    g_menu->set_parked(true);
    while (g_menu->wants_pause()) {
        if (!g_display->poll()) quit();
        keep_fullscreen();
        park_in_background(true);
        g_menu->tick();
        if (g_menu->quit_requested()) {
            rt::log("quit from the settings menu");
            quit();
        }
        if (!g_menu->wants_pause()) break;
        const auto picture = g_renderer->picture(g_last_presented.value_or(g_last_drawn));
        if (picture.image)
            g_display->present_image(picture.image, picture.view, picture.width, picture.height,
                                     4.0f / 3.0f * picture.widen, picture.height / g_scale, false, picture.revision);
        else
            g_display->present_again();
        if (!g_settings.vsync) SDL_Delay(8);  // without vsync the menu needn't spin
    }
    g_menu->set_parked(false);
    pause_guest_time(false);
}

void (*g_blank_hook)() = nullptr;
void on_blank(void (*hook)()) { g_blank_hook = hook; }
uint64_t pictures_shown() { return g_pictures; }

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

void vblank() {
    if (g_blank_hook) g_blank_hook();
    if (!g_renderer) return;
    measure_screen();
    run_menu();
    // The settings the menu may have changed: each is nothing to do while unchanged.
    g_renderer->set_anisotropy(g_settings.anisotropy);
    g_renderer->set_msaa(g_settings.msaa);
    set_texture_packs();
    if (g_menu && g_menu->take_reload_textures()) g_renderer->reload_texture_packs();
    sound::set_volume(g_settings.volume, g_settings.mute_unfocused && g_display->sdl_window() && !g_display->focused());
    game::set_frame_rate(g_settings.frame_rate, g_settings.frame_rate == kFrameRateDisplay ? g_display->refresh_rate() : 0.0);
    const float strength = g_settings.rumble ? float(g_settings.rumble_strength) / 100.0f : 0.0f;
    for (unsigned port = 0; port < 4; ++port) g_display->rumble(port, strength * maple::vibration(port));
    log_presentation();
    if (!g_drawn && !g_present_pending) return;
    uint32_t address = pvr_register(kFbRSof1) & 0x00FFFFFCu;
    renderer::Picture p = g_renderer->picture(address);
    if (!p.image) {
        address = g_last_drawn;
        p = g_renderer->picture(address);
    }
    if (!p.image) return;
    if (g_drawn) {
        // Keep guest picture numbers, captures and replay timing independent
        // of whether the host compositor can accept this frame immediately.
        g_drawn = false;
        g_present_pending = true;
        ++g_pictures;
        if (!g_shot_folder.empty() && g_pictures % g_shot_every == 0 && g_pictures >= g_shot_from && g_pictures <= g_shot_to)
            shot(g_renderer->read_back(address), p.width, p.height);
        dump_ram_if_asked();
    }
    if (!g_display->present_image(p.image, p.view, p.width, p.height, 4.0f / 3.0f * p.widen, p.height / g_scale, true, p.revision)) return;
    g_last_presented = address;
    g_present_pending = false;
    if (g_menu) g_menu->frame_shown();
}

void show(uint32_t width, uint32_t height, const uint8_t* rgba) {
    if (!g_display) return;
    g_display->present(width, height, rgba, 4.0f / 3.0f, height);
}

namespace {
// QILIN_PRESS=<button>@<picture>[,...]: presses a button for ten pictures from
// the given one (button: a, b, x, y, start, up, down, left, right, lt, rt),
// for driving a run without a window; <button>@<first>-<last>/<every>
// presses it every so many pictures, and <button>@<first>+<pictures> holds it.
struct Press {
    uint16_t button;
    bool lt, rt;
    PressTiming timing;
};

std::vector<Press> scripted_presses() {
    std::vector<Press> out;
    const char* s = std::getenv("QILIN_PRESS");
    if (!s) return out;
    static constexpr struct {
        const char* name;
        uint16_t button;
    } kNames[] = {{"a", maple::kA},      {"b", maple::kB},      {"x", maple::kX},        {"y", maple::kY},
                  {"start", maple::kStart}, {"up", maple::kUp}, {"down", maple::kDown}, {"left", maple::kLeft},
                  {"right", maple::kRight}, {"lt", 0},          {"rt", 0}};
    const std::string all = s;
    if (all.ends_with(',')) rt::fatal("QILIN_PRESS: missing input after the last comma");
    for (size_t at = 0; at < all.size();) {
        const size_t end = std::min(all.find(',', at), all.size());
        const std::string item = all.substr(at, end - at);
        at = end + 1;
        const size_t sign = item.find('@');
        if (sign == std::string::npos) rt::fatal("QILIN_PRESS: %s has no @<picture>", item.c_str());
        const std::string name = item.substr(0, sign);
        const auto* button = std::find_if(std::begin(kNames), std::end(kNames), [&](const auto& n) { return name == n.name; });
        if (button == std::end(kNames)) rt::fatal("QILIN_PRESS: no button called %s", name.c_str());
        const auto timing = press_timing(std::string_view(item).substr(sign + 1));
        if (!timing) rt::fatal("QILIN_PRESS: invalid timing in %s (repeat interval must be at least 20)", item.c_str());
        out.push_back({button->button, name == "lt", name == "rt", *timing});
    }
    return out;
}
}  // namespace

namespace {
// The bindings (settings.hpp) with each key's code looked up once, again
// when the menu changes them.
struct Input {
    Binding::Kind kind;
    uint32_t pad;
    int key;
};
std::vector<Input> g_inputs[kControlCount];
bool g_inputs_ready = false;

void look_up_controls() {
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

maple::Controls controls(unsigned port) {
    maple::Controls c;
    if (!g_display || port > 3) return c;
    const auto p = g_display->pad_state(port);
    // Port A always has a controller, with keyboard and mouse fallbacks.
    // Opening the menu neutralizes its inputs without disconnecting it.
    c.connected = port == 0 || (p.connected && (!g_menu || !g_menu->is_open()));
    if (!c.connected || (g_menu && g_menu->is_open())) return c;
    if (!g_inputs_ready || (g_menu && g_menu->take_controls_changed())) look_up_controls();
    using namespace qilin::host;
    const uint32_t held = p.buttons | (p.lt > 0.5f ? uint32_t{kPadLT} : 0u) | (p.rt > 0.5f ? uint32_t{kPadRT} : 0u);
    bool on[kControlCount] = {};
    const float source_pressure[] = {p.lt, p.rt};
    float pressure[2] = {};
    bool mapped[2] = {};
    for (unsigned k = 0; k < kControlCount; ++k) {
        for (const Input& in : g_inputs[k]) {
            if (in.kind == Binding::kPad) {
                // A trigger bound to any control no longer drives its native Dreamcast trigger.
                if (in.pad == kPadLT || in.pad == kPadRT) mapped[in.pad == kPadRT ? 1u : 0u] = true;
                if ((k == kCtlL || k == kCtlR) && (in.pad == kPadLT || in.pad == kPadRT)) {
                    const unsigned source = in.pad == kPadRT ? 1u : 0u;
                    const unsigned target = k == kCtlR ? 1u : 0u;
                    pressure[target] = std::max(pressure[target], source_pressure[source]);
                } else {
                    on[k] |= (held & in.pad) != 0;
                }
            } else if (port == 0) {
                if (in.kind == Binding::kKey) on[k] |= in.key >= 0 && g_display->key_down(in.key);
                else if (in.kind == Binding::kMouse) on[k] |= (g_display->buttons() & kPadClick) != 0;
            }
        }
    }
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
    c.lt = on[kCtlL] ? 255 : byte(pressure[0]), c.rt = on[kCtlR] ? 255 : byte(pressure[1]);
    float lx = p.lx, ly = p.ly;
    apply_stick_deadzone(lx, ly, g_settings.stick_deadzone);
    c.x = static_cast<uint8_t>(std::lround(std::clamp(lx, -1.0f, 1.0f) * 127.5f + 127.5f));
    c.y = static_cast<uint8_t>(std::lround(std::clamp(ly, -1.0f, 1.0f) * 127.5f + 127.5f));
    if (on[kCtlStickLeft] != on[kCtlStickRight]) c.x = on[kCtlStickLeft] ? 0 : 255;
    if (on[kCtlStickUp] != on[kCtlStickDown]) c.y = on[kCtlStickUp] ? 0 : 255;
    if (port != 0) return c;
    static const std::vector<Press> presses = scripted_presses();
    for (const Press& p2 : presses)
        if (p2.timing.active(g_pictures)) {
            c.buttons |= p2.button;
            if (p2.lt) c.lt = 255;
            if (p2.rt) c.rt = 255;
        }
    return c;
}

std::string audio_device() { return g_settings.sound_device; }

void apply_audio_settings(qilin::host::AudioOut& output) {
    output.set_volume(g_settings.volume, g_settings.mute_unfocused && g_display &&
                      g_display->sdl_window() && !g_display->focused());
}

void poll() {
    if (!g_display || std::this_thread::get_id() != g_thread) return;
    if (!g_display->poll()) quit();
    keep_fullscreen();
    park_in_background(false);
}

}  // namespace dreamcast::video
