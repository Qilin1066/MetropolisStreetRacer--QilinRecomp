// What this game's port gives the shared Dreamcast code (dreamcast/src/game.hpp).
//
// Interrupts. The game's libraries (Shinobi's) take every interrupt through
// one entry at VBR + 0x600 (copied there by start-up, 0x8C130918). It saves
// the registers, sets IMASK to 15, and calls the handler in a table at
// VBR + 0x200 + (INTEVT - 0x200) / 8 as an ordinary function, with INTEVT in
// r4. Start-up fills that table with 0x8C122F1C, the unhandled-exception
// reporter; libraries put their own handlers in. The entry itself isn't run
// here (it saves state the lifted code keeps elsewhere, and changes the
// floating-point bank under the handlers); the port's interrupt service
// (dreamcast/src/interrupts.cpp) calls the handlers as the entry would.
//
// Runtime code: no std::format.
#include "game.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "frame_rate.hpp"
#include "game_places.hpp"
#include "guest.hpp"
#include "hud.hpp"
#include "pvr.hpp"
#include "system.hpp"

namespace msr {
// The build's places (msr::use_game_places): another region's build has those found in it (a part
// that wasn't is 0); null until the program is known.
const GamePlaces* g_places = nullptr;
void use_game_places(const GamePlaces* places) { g_places = places; }

// Where the cameras of a picture's views are centred, in the game's 640x480 pixels: one for the
// whole screen, two to four with the screen split.
struct Centres {
    std::array<std::array<float, 2>, 4> at{};
    unsigned count = 0;
    void add(std::array<float, 2> centre) {
        for (unsigned i = 0; i < count; ++i)
            if (at[i] == centre) return;
        if (count < at.size() && std::isfinite(centre[0]) && std::isfinite(centre[1])) at[count++] = centre;
    }
};
// Each view's part of the screen (the rest empty).
std::array<dreamcast::hud::Rect, 4> screen_parts(const Centres& centres);
}  // namespace msr

namespace dreamcast::game {

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kVbr = 0x8C000000u;      // the boot ROM's; the game doesn't move it
// Start-up's default for every entry (0x8C122F1C, the unhandled-exception reporter): the build's.
uint32_t unhandled() { return msr::g_places ? msr::g_places->unhandled_exception : 0; }

uint32_t table_handler(uint32_t intevt) {
    // INTEVT codes for interrupts are 0x200 to 0xFE0 in steps of 0x20: another would read a word
    // below the table, or between its entries.
    if (intevt < 0x200u || intevt > 0xFE0u || (intevt & 0x1Fu)) throw rt::Stop{rt::Stop::Unsupported, 0, intevt};
    const uint32_t h = rt::ld32(kVbr + 0x200u + (intevt - 0x200u) / 8u);
    return h == unhandled() ? 0 : h;
}

// The entry's call: IMASK 15, FPSCR 0x00040000 and FPUL 0 (the entry loads both, 0x8C130BE8),
// INTEVT in r4; the registers, FPSCR among them, put back after.
void call_handler(rt::Context& c, uint32_t handler, uint32_t intevt) {
    const rt::Context saved = c;
    c.sr |= 0xF0u;
    rt::lds_fpscr(c.fpscr, 0x00040000u, handler);
    c.fpul = 0;
    c.r[4] = intevt;
    rt::call_guest(c, handler);
    c = saved;
    // The host's rounding back to the interrupted code's: lds_fpscr compared with c.fpscr, already
    // put back, so it did nothing, and code interrupted in round-to-zero went on rounding to
    // nearest (or the other way round), as 18 Wheeler's take() doesn't.
    rt::set_rounding(c.fpscr);
}

// The handler the table has for `intevt`, called; an interrupt enabled with none installed stops.
void take(rt::Context& c, uint32_t intevt) {
    const uint32_t h = table_handler(intevt);
    if (!h) throw rt::Stop{rt::Stop::Unsupported, c.pr, intevt};
    call_handler(c, h, intevt);
}

}  // namespace

void timer_interrupt(rt::Context& c, uint32_t intevt) { take(c, intevt); }

// The level-6 interrupt (IRL 9, INTEVT 0x320): the graphics chip's events.
void graphics_interrupt(rt::Context& c) { take(c, 0x320u); }

// The level-4 interrupt (IRL 11, INTEVT 0x360): the system bus's DMA events
// (GD-ROM, Maple, G2) and the sound chip's. This game's level-4 handler is
// its own (lifted): it reads the status and acknowledges each event itself.
void system_bus_interrupt(rt::Context& c) { take(c, 0x360u); }

// set_console and on_sound_mode: msr/src/console.cpp, with Shinobi's settings queries.

// Widescreen: widening and widen_to below, with msr::widen_view. The intro movie is shown by
// video::show, apart from the renderer, so no movie is ever drawn through it.
// The widening of the scene being rendered: widening()'s last answer (video.cpp asks it first).
float g_render_widening = 1.0f;

bool movie_playing() { return false; }

// HUD placement (dreamcast/src/hud.hpp): no menu scene of the game's own,
// and while a race is drawn wider, the 4:3 screen as one player whose safe
// area is the whole screen. The HUD's pieces then keep the game's own
// margins from the screen's edges: those at its corners move out to the wide
// screen's corners, those in the middle stay there. With the screen split, each
// player's part is one of its own: a piece goes to its own part's corner, and two
// players' pieces either side of the seam aren't taken for one.
bool menu_scene() { return false; }
msr::Centres g_render_centres;  // the scene being rendered: where its cameras' views are centred (widening)
hud::Viewports hud_viewports(const ta::Scene&) {
    hud::Viewports out;
    if (!(g_render_widening > 1.0f)) return out;
    for (const hud::Rect& part : msr::screen_parts(g_render_centres)) {
        if (!(part.width > 0.0f)) break;
        out.player[out.count] = out.safe[out.count] = part;
        ++out.count;
    }
    return out;
}

}  // namespace dreamcast::game

// Widescreen (docs/runtime.md, "Widescreen").
//
// The game has one view, at 0x8C1AC3F0, which the camera's drawing (0x8C01CC20, every picture and
// viewport, wrapped in frame_rate.cpp) sets up through 0x8C092B26 and 0x8C092F1C (or 0x8C01DA0C):
//   +0x10, +0x14  the centre on screen (320, 240 for the whole screen);
//   +0x18         the focal distance d in pixels (960 at the start: 2 atan(320 / 960), about 37
//                 degrees across);
//   +0x28         the vertical scale (0.9, from 0x8C10A01C);
//   +0x2C, +0x34  the left and right sides' plane, (d, half width) made unit length; +0x30, +0x38 the
//                 top and bottom's, (d, half height): what the game culls against;
//   +0x15C        the camera's matrix (world to view);
//   +0x1DC        the projection 0x8C092CE6 builds: x' = d/near x + cx/near z, y' = 0.9 d/near y +
//                 cy/near z, w' = z/near, so a point is drawn at cx + d x/z, cy + 0.9 d y/z;
//   +0x19C        the projection times the camera's matrix (0x8C097A4A, through the copy of the
//                 projection at 0x8C5454A4 that 0x8C0979B0 makes), which the drawing transforms by.
// Widened by w, a point is drawn at cx + (d/w) x/z: the renderer then spreads the picture w times
// wider about its middle (Source::widen), so the world keeps its shape and shows w times as much
// across, and each viewport stays centred on its own centre (cx times w). Nothing else moves: the
// focal distance, which the game also reads for its sizes (sprites, levels of detail), stays.
// After the camera's drawing, so before the world is drawn by the view:
// - the projection's x scale (+0x1DC) is divided by w, and +0x19C worked out again as the game
//   does (0x8C0979B0, 0x8C097A4A);
// - the sides' plane (+0x2C, +0x34) is turned out to w times the half width, so what comes into
//   the wider view isn't culled.
// The camera's drawing rebuilds the projection every picture and the planes only with a new
// viewport, so each value is widened from the game's own: a value still as it was written here
// is taken back to the game's before it is widened again.
namespace msr {

namespace rt = qilin::rt;

namespace {

// The view (GamePlaces::view, 0x8C1AC3F0 on the North American disc) and what's in it.
constexpr uint32_t kSidePlaneAt = 0x2Cu, kSidePlaneXAt = 0x34u;
constexpr uint32_t kCameraMatrixAt = 0x15Cu, kProjectionViewAt = 0x19Cu, kProjectionAt = 0x1DCu;
constexpr uint32_t kTaIspBase = 0x005F8128u, kParamBase = 0x005F8020u;

// A value this port widened: the game's own, and what was written in its place.
struct Widened {
    uint32_t own = 0, written = 0;
    bool valid = false;
    // The game's value now: the one remembered if what's there is still what was written.
    uint32_t game(uint32_t now) const { return valid && now == written ? own : now; }
};
Widened g_scale, g_plane_d, g_plane_x;
std::array<Widened, 4> g_distance;

float g_target = 1.0f;  // what the screen asks for (widen_to), 1 to 3
// The widening each parameter buffer's scene was drawn with (its TA_ISP_BASE when the camera was
// set up), and the renders since a camera was set up: a scene with no camera (a menu) isn't widened.
struct SceneWidening {
    uint32_t base;
    float widen;
    Centres centres;
};
std::array<SceneWidening, 4> g_scenes{};
unsigned g_scene_count = 0;
unsigned g_renders_since_camera = 1000;

bool trace_widening() {
    static const bool on = [] {
        const char* t = std::getenv("QILIN_TRACE_WIDEN");
        return t && *t && *t != '0';
    }();
    return on;
}

uint32_t g_last_base = UINT32_MAX;  // the buffer of the last camera set up: another is another picture
void remember(uint32_t base, float widen, std::array<float, 2> centre) {
    const bool new_picture = base != g_last_base;
    g_last_base = base;
    SceneWidening* scene = nullptr;
    for (unsigned i = 0; i < g_scene_count; ++i)
        if (g_scenes[i].base == base) scene = &g_scenes[i];
    if (!scene) {
        if (g_scene_count == g_scenes.size()) g_scene_count = 0;  // more buffers than a game uses: start again
        scene = &g_scenes[g_scene_count++];
        *scene = {base, widen, {}};
    }
    scene->widen = widen;
    if (new_picture) scene->centres = {};
    scene->centres.add(centre);
}

}  // namespace

void widen_view(rt::Context& c) {
    if (!g_places || !g_places->view) return;  // (only where the camera's drawing is wrapped to call it)
    const uint32_t view = g_places->view;
    const uint32_t kSidePlane = view + kSidePlaneAt, kSidePlaneX = view + kSidePlaneXAt;
    const uint32_t kCameraMatrix = view + kCameraMatrixAt, kProjectionView = view + kProjectionViewAt;
    const uint32_t kProjection = view + kProjectionAt;
    const float w = g_target;
    g_renders_since_camera = 0;
    const uint32_t base = dreamcast::pvr_register(kTaIspBase) & 0x00FFFFFCu;

    const uint32_t scale_now = rt::ld32(kProjection), scale = g_scale.game(scale_now);
    const uint32_t d_now = rt::ld32(kSidePlane), x_now = rt::ld32(kSidePlaneX);
    const uint32_t plane_d = g_plane_d.game(d_now), plane_x = g_plane_x.game(x_now);
    float widen = w;
    if (!(rt::f32(scale) > 0.0f) || !(rt::f32(plane_d) > 0.0f) || !(rt::f32(plane_x) > 0.0f)) widen = 1.0f;  // no view set up yet

    // The projection's x scale, and the projection times the camera's matrix again.
    const uint32_t scale_widened = widen == 1.0f ? scale : rt::b32(rt::f32(scale) / widen);
    if (scale_widened != scale_now) {
        rt::st32(kProjection, scale_widened);
        // As 0x8C092F1C ends: the projection copied to 0x8C5454A4, then multiplied by the camera's
        // matrix into +0x19C. The game's functions, entered as the game enters them (single
        // precision, 32-bit moves, bank 0), with the registers put back after.
        if (c.fpscr & (rt::kFpscrPr | rt::kFpscrSz | rt::kFpscrFr)) throw rt::Stop{rt::Stop::Unsupported, g_places->camera_draw, c.fpscr};
        const rt::Context saved = c;
        c.r[4] = kProjection;
        rt::call_guest(c, g_places->copy_projection);
        c.r[4] = kProjectionView, c.r[5] = kCameraMatrix;
        rt::call_guest(c, g_places->multiply);
        c = saved;
    }
    g_scale = {scale, scale_widened, scale_widened != scale};

    // The sides' plane: (d, half width) made unit length, the half width w times as wide.
    uint32_t d_widened = plane_d, x_widened = plane_x;
    if (widen != 1.0f) {
        const double t = double(rt::f32(plane_x)) / double(rt::f32(plane_d)) * widen;
        const double length = std::sqrt(1.0 + t * t);
        d_widened = rt::b32(static_cast<float>(1.0 / length));
        x_widened = rt::b32(static_cast<float>(t / length));
    }
    if (d_widened != d_now) rt::st32(kSidePlane, d_widened);
    if (x_widened != x_now) rt::st32(kSidePlaneX, x_widened);
    g_plane_d = {plane_d, d_widened, d_widened != plane_d};
    g_plane_x = {plane_x, x_widened, x_widened != plane_x};

    remember(base, widen, {rt::f32(rt::ld32(view + 0x10u)), rt::f32(rt::ld32(view + 0x14u))});
    if (trace_widening())
        std::fprintf(stderr, "widen: camera, buffer %06X, widened %.4f (scale %g, planes %g %g)\n", base, double(widen),
                     double(rt::f32(scale)), double(rt::f32(plane_d)), double(rt::f32(plane_x)));
}

void extend_draw_distance(unsigned multiplier) {
    if (!g_places || !g_places->view) return;
    const uint32_t view = g_places->view;
    // The sphere and box visibility tests read +0x4C. The camera derives
    // the pass cutoff at +0x50 and the reciprocal distances at +0x40/+0x44.
    constexpr std::array<uint32_t, 4> offsets{0x4C, 0x50, 0x40, 0x44};
    const float scale = float(std::clamp(multiplier, 1u, 16u));
    for (size_t i = 0; i < offsets.size(); ++i) {
        const uint32_t address = view + offsets[i];
        const uint32_t current = rt::ld32(address);
        const uint32_t original = g_distance[i].game(current);
        const float value = rt::f32(original);
        if (!(value > 0.0f && std::isfinite(value))) {
            g_distance[i] = {};
            continue;
        }
        const uint32_t extended = rt::b32(i < 2 ? value * scale : value / scale);
        if (current != extended) rt::st32(address, extended);
        g_distance[i] = {original, extended, original != extended};
    }
}

void restart_widescreen() {
    g_distance = {};
    g_scale = g_plane_d = g_plane_x = {};
    g_scene_count = 0;
    g_last_base = UINT32_MAX;
    g_renders_since_camera = 1000;
}

std::array<dreamcast::hud::Rect, 4> screen_parts(const Centres& centres) {
    constexpr float kWidth = 640.0f, kHeight = 480.0f;
    std::array<dreamcast::hud::Rect, 4> parts{};
    parts[0] = {0.0f, 0.0f, kWidth, kHeight};
    if (centres.count < 2) return parts;
    // Side by side, one above the other, or both: halves each way the centres differ.
    bool across = false, down = false;
    for (unsigned i = 1; i < centres.count; ++i) {
        across |= std::fabs(centres.at[i][0] - centres.at[0][0]) > 1.0f;
        down |= std::fabs(centres.at[i][1] - centres.at[0][1]) > 1.0f;
    }
    const float width = across ? kWidth / 2 : kWidth, height = down ? kHeight / 2 : kHeight;
    for (unsigned i = 0; i < centres.count; ++i)
        parts[i] = {across && centres.at[i][0] > kWidth / 2 ? width : 0.0f, down && centres.at[i][1] > kHeight / 2 ? height : 0.0f, width, height};
    // Two views in one part (a mirror, a picture in the picture) aren't a split: one screen.
    for (unsigned i = 0; i < centres.count; ++i)
        for (unsigned j = i + 1; j < centres.count; ++j)
            if (parts[i] == parts[j]) return {dreamcast::hud::Rect{0.0f, 0.0f, kWidth, kHeight}};
    return parts;
}

}  // namespace msr

namespace dreamcast::game {

// The widening of the scene about to be drawn (the parameter buffer PARAM_BASE names): what its
// camera was widened by, or 1 for a scene without one (the menus, the title: drawn as the console
// drew them, at 4:3). A render or two after the last camera still counts (two scenes in flight).
// Called once a render (it counts them); hud_viewports reads its last answer.
float widening() {
    const unsigned since = msr::g_renders_since_camera;
    if (since < 1000) ++msr::g_renders_since_camera;
    float widen = 1.0f;
    if (since <= 2) {
        const uint32_t base = pvr_register(msr::kParamBase) & 0x00FFFFFCu;
        for (unsigned i = 0; i < msr::g_scene_count; ++i)
            if (msr::g_scenes[i].base == base) widen = msr::g_scenes[i].widen, g_render_centres = msr::g_scenes[i].centres;
    }
    g_render_widening = widen;
    return widen;
}

// The screen's widening, which the next camera set up takes (msr::widen_view): at most 3 (4:1),
// at least 1 (a screen narrower than 4:3 shows the game's 4:3).
void widen_to(float target) {
    if (!(target >= 1.0f)) target = 1.0f;
    msr::g_target = std::min(target, 3.0f);
}

}  // namespace dreamcast::game
