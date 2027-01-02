// Native HUD anchors without a GPU or game data.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

#include "aspect.hpp"
#include "hud.hpp"

namespace {
namespace ta = dreamcast::ta;
namespace hud = dreamcast::hud;
namespace aspect = dreamcast::aspect;
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok && ++failures <= 12) std::printf("FAIL %s\n", what);
}
bool near(float a, float b) { return std::abs(a - b) < 0.002f + std::abs(b) * 0.000002f; }
void quad(ta::Scene& scene, float x, float y, float w, float h, float z = 0.9f, bool textured = true) {
    ta::Strip s{};
    s.list = ta::kTranslucent, s.isp = 7u << 29, s.textured = textured;
    s.first = uint32_t(scene.vertices.size()), s.count = 4;
    for (unsigned k = 0; k < 4; ++k) {
        ta::Vertex v{};
        v.x = x + (k & 1u ? w : 0), v.y = y + (k & 2u ? h : 0), v.z = z;
        scene.vertices.push_back(v);
    }
    scene.strips(ta::kTranslucent).push_back(s);
}
}

int main() {
    check(aspect::factor(0.5f) == 0.375f && aspect::factor(8) == 6, "portrait and extreme wide factors have no ratio clamp");
    check(aspect::valid(0) == 1 && aspect::valid(-1) == 1 && aspect::valid(std::numeric_limits<float>::infinity()) == 1,
          "invalid screen factors fall back safely");
    check(aspect::extent(0.01, 16384) == 1 && aspect::extent(1e30, 4096) == 4096 &&
          aspect::extent(std::numeric_limits<double>::quiet_NaN(), 4096) == 1, "image extents stay inside hardware limits");

    // Every corner, asymmetric native borders, both two-player orientations,
    // three and four players. A continuous range, not a list of supported ratios.
    for (unsigned layout = 0; layout < 5; ++layout) {
        hud::Viewports views;
        views.count = layout < 1 ? 1 : layout < 3 ? 2 : layout == 3 ? 3 : 4;
        for (unsigned p = 0; p < views.count; ++p) {
            const bool vertical = layout == 2, grid = layout >= 3;
            const float w = vertical || grid ? 320.0f : 640.0f;
            const float h = layout == 1 || grid ? 240.0f : 480.0f;
            views.player[p] = {vertical || grid ? float(p % 2) * w : 0,
                               layout == 1 ? float(p) * h : grid ? float(p / 2) * h : 0, w, h};
        }
        for (unsigned border : {0u, 4u, 18u, 34u, 50u}) {
            ta::Scene scene;
            for (unsigned p = 0; p < views.count; ++p) {
                const auto& r = views.player[p];
                // The native camera applies absolute insets in each player's viewport.
                const float l = float(border), t = float(50 - border), right = float(border / 2), bottom = float(border / 3);
                views.safe[p] = {r.x + l, r.y + t, r.width - l - right, r.height - t - bottom};
                const auto& s = views.safe[p];
                const float w = r.width * 0.12f, h = r.height * 0.08f;
                quad(scene, s.x + 2, s.y + 2, w, h);
                quad(scene, s.x + s.width - 2 - w, s.y + 2, w, h);
                quad(scene, s.x + 2, s.y + s.height - 2 - h, w, h);
                quad(scene, s.x + s.width - 2 - w, s.y + s.height - 2 - h, w, h);
            }
            for (unsigned n = 1; n <= 1000; ++n) {
                const float wide = aspect::factor(float(n) / 100.0f), ui = aspect::ui_scale(wide);
                const float cx = (wide - ui) * 320, cy = (1 - ui) * 240;
                const auto placement = hud::place(scene, views, 640, 480, wide);
                for (unsigned p = 0; p < views.count; ++p) {
                    const auto& safe = views.safe[p];
                    for (unsigned k = 0; k < 4; ++k) {
                        const auto& strip = scene.strips(ta::kTranslucent)[p * 4 + k];
                        const auto& a = placement[p * 4 + k];
                        const auto& v = scene.vertices[strip.first + (k & 1 ? 1 : 0) + (k & 2 ? 2 : 0)];
                        const float x = v.x * ui + cx + a.x, y = v.y * ui + cy + a.y;
                        const float tx = (k & 1 ? safe.x + safe.width : safe.x) * wide + (k & 1 ? -2 : 2) * ui;
                        const float ty = (k & 2 ? safe.y + safe.height : safe.y) + (k & 2 ? -2 : 2) * ui;
                        check(a.player == int(p) && near(x, tx) && near(y, ty), "all ratios map native safe anchors within each player viewport");
                        if (wide == 1) check(a.x == 0 && a.y == 0, "native 4:3 placement is exactly unchanged");
                    }
                }
            }
        }
    }
    hud::Viewports full;
    full.count = 1, full.player[0] = {0, 0, 640, 480}, full.safe[0] = {4, 4, 631, 471};
    ta::Scene scene;
    quad(scene, 4, 4, 64, 128); // native preview gauge
    quad(scene, 34, 32, 24, 16, 0.91f, false); // gauge needle
    quad(scene, 0, 95, 85, 45, 0.1f); // overlapping menu selector, must stay centred
    quad(scene, 310, 230, 20, 20); // crosshair
    quad(scene, 0, 0, 640, 480, 0.95f, false); // full-screen fade
    quad(scene, 20, 20, 10, 10, 0.1f); // world
    scene.vertices.back().z = 0.2f;
    full.preview = true, full.minimum_depth = 0.879f;
    quad(scene, 2.5f, 4, 3, 471, 0.9f, false);
    quad(scene, 4, 3.5f, 631, 1, 0.9f, false);
    quad(scene, 634.5f, 4, 1, 471, 0.9f, false);
    check(!hud::adjustment_frame(scene, full.safe[0]), "three edges cannot identify the adjustment page");
    quad(scene, 4, 474.5f, 631, 1, 0.9f, false);
    check(hud::adjustment_frame(scene, full.safe[0]), "four native edges identify the preview, including its pulsing selected edge");
    // The renderer may still be consuming this frame after the game updated the insets.
    const auto submitted = hud::adjustment_frame_bounds(scene, {0, 0, 639, 479}, 50, full.minimum_depth);
    check(submitted && *submitted == full.safe[0], "the preview uses the submitted edges while guest input advances");
    check(!hud::adjustment_frame(scene, {9, 4, 626, 471}), "new guest insets cannot identify the previous preview frame");

    ta::Scene zero_edges;
    quad(zero_edges, 0, -0.5f, 640, 1, 0.9f, false);
    quad(zero_edges, 0, 479.5f, 640, 1, 0.9f, false);
    quad(zero_edges, -0.5f, 0, 1, 480, 0.9f, false);
    quad(zero_edges, 639.5f, 0, 1, 480, 0.9f, false);
    auto zero_preview = full;
    zero_preview.safe[0] = {0, 0, 640, 480};
    check(hud::adjustment_frame_bounds(zero_edges, {0, 0, 640, 480}, 50, full.minimum_depth) == zero_preview.safe[0],
          "a zero-border frame spans the submitted viewport");
    check(hud::adjustment_frame_bounds(zero_edges, {0, 0, 639, 479}, 50, full.minimum_depth) == zero_preview.safe[0],
          "a zero-border frame a pixel past the game's 639x479 limits is still found");
    for (const auto& edge : hud::place(zero_edges, zero_preview, 640, 480, 2))
        check(edge.frame, "full-width preview borders are placed as frame edges");

    ta::Scene mixed_edges;
    quad(mixed_edges, 0, 15.5f, 640, 1, 0.9f, false);
    quad(mixed_edges, 0, 463.5f, 640, 1, 0.9f, false);
    quad(mixed_edges, -0.5f, 16, 1, 448, 0.9f, false);
    quad(mixed_edges, 639.5f, 16, 1, 448, 0.7f, false);
    check(!hud::adjustment_frame_bounds(mixed_edges, {0, 0, 639, 479}, 50, full.minimum_depth),
          "with a zero horizontal inset, an edge behind the preview cannot complete its frame");
    quad(mixed_edges, 639.5f, 16, 1, 448, 0.9f, false);
    check(hud::adjustment_frame_bounds(mixed_edges, {0, 0, 639, 479}, 50, full.minimum_depth) == hud::Rect{0, 16, 640, 448},
          "with all four preview edges present, a zero horizontal inset and nonzero vertical inset are valid");

    // Issue #6: the game clears its page bit when it draws the page and raises it at the next
    // update; a render started in between must not lose the preview for a picture.
    {
        const hud::Rect limits{0, 0, 639, 479}, mixed{0, 16, 640, 448};
        hud::AdjustmentPage page;
        check(!page.frame(false, mixed_edges, limits, 50, full.minimum_depth), "a frame on a page never announced is not the preview");
        check(page.frame(true, mixed_edges, limits, 50, full.minimum_depth) == mixed, "the page bit and the frame open the preview");
        check(page.frame(false, mixed_edges, limits, 50, full.minimum_depth) == mixed &&
                  page.frame(false, zero_edges, limits, 50, full.minimum_depth) == zero_preview.safe[0],
              "the preview stays while its frame is drawn, though the page bit is clear");
        check(!page.frame(false, ta::Scene{}, limits, 50, full.minimum_depth) &&
                  !page.frame(false, mixed_edges, limits, 50, full.minimum_depth),
              "a scene without the frame closes the preview until the page bit is seen again");
        check(!page.frame(true, ta::Scene{}, limits, 50, full.minimum_depth) &&
                  !page.frame(false, mixed_edges, limits, 50, full.minimum_depth),
              "the page bit without the frame does not open the preview");
    }

    const auto p = hud::place(scene, full, 640, 480, 2);
    check(p[0] == p[1] && p[0].player == 0, "gauge and needle move as one group");
    for (unsigned k : {2u, 4u, 5u}) check(p[k].player == -1, "menu controls, fades and world stay unchanged");
    check(p[3].x == 0 && p[3].y == 0, "full-screen crosshair stays centred");
    for (unsigned k = 6; k < 10; ++k) check(p[k].frame, "preview frame is separate from corner HUD groups");
    check(hud::place(scene, {}, 640, 480, 2).empty(), "menus/movies/unsupported games have no HUD work");
    hud::Viewports split;
    split.count = 2;
    ta::Scene split_scene;
    for (unsigned k = 0; k < 2; ++k) {
        const float x = float(k) * 320;
        split.player[k] = {x, 0, 320, 480};
        split.safe[k] = {x + 4, 4, 312, 472};
        quad(split_scene, x, 0, 320, 480, 0.9f, false); // per-player tint/fade
        quad(split_scene, x + 4, 4, 64, 32);
        quad(split_scene, x + 150, 230, 20, 20); // player's crosshair
    }
    const auto split_p = hud::place(split_scene, split, 640, 480, 2);
    for (unsigned k = 0; k < 2; ++k) {
        const float x = float(k) * 320;
        check(split_p[k * 3].player == -1 && hud::player_fill(split, split_scene.strips(ta::kTranslucent)[k * 3], split_scene.vertices.data() + k * 12),
              "player tint/fade fills remain world-sized and cannot join HUD corners");
        check(near(x + 4 + 320 + split_p[k * 3 + 1].x, (x + 4) * 2), "split fill cannot prevent corner anchoring");
        check(near(x + 160 + 320 + split_p[k * 3 + 2].x, (x + 160) * 2), "split crosshair stays at its own player's centre");
    }
    // Issue #6: the blue ammo-number shadow must not remain at the old
    // centred position when the foreground counter and icon move to the edge.
    ta::Scene ammo;
    quad(ammo, 4, 397, 64, 64, 0.8998f);
    quad(ammo, 20, 458, 26, 19, 0.8998f);
    quad(ammo, 18, 460, 26, 19, 0.8898f);
    full.preview = true, full.minimum_depth = 0.8798f;
    for (float wide : {0.3214286f, 0.421875f, 0.75f, 1.0f, 4.0f / 3, 4.0f}) {
        const auto together = hud::place(ammo, full, 640, 480, wide);
        check(together[0] == together[1] && together[1] == together[2] && together[0].player == 0,
              "ammo icon, counter and blue shadow share the same transform at every ratio");
    }
    // A zero bottom border can put the shadow a few pixels outside the
    // source frame. It must still join its counter, then fit the player.
    ta::Scene zero_ammo;
    quad(zero_ammo, 0, 401, 64, 64, 0.8998f);
    quad(zero_ammo, 16, 462, 26, 19, 0.8998f);
    quad(zero_ammo, 14, 464, 26, 19, 0.8898f);
    full.safe[0] = {0, 0, 639, 479};
    for (float wide : {0.3214286f, 0.421875f, 0.75f, 1.0f, 4.0f / 3, 4.0f}) {
        const auto together = hud::place(zero_ammo, full, 640, 480, wide);
        check(together[0] == together[1] && together[1] == together[2] && together[0].player == 0,
              "zero native border cannot orphan the counter shadow outside the source frame");
    }
    ta::Scene reticle;
    quad(reticle, 130, 210, 20, 20);
    for (float wide : {0.375f, 2.0f, 4.0f}) {
        const auto marker = hud::place(reticle, split, 640, 480, wide);
        const float ui = aspect::ui_scale(wide);
        check(near(140 * ui + (wide - ui) * 320 + marker[0].x, 140 * wide) &&
              near(220 * ui + (1 - ui) * 240 + marker[0].y, 220),
              "off-centre reticles follow projection while their sprites keep their proportions");
    }
    ta::Scene oversized;
    quad(oversized, -2, 230, 644, 20);
    full.preview = false, full.minimum_depth = 0;
    for (float wide : {0.375f, 1.0f, 4.0f}) {
        const auto message = hud::place(oversized, full, 640, 480, wide);
        check(std::isfinite(message[0].x) && std::isfinite(message[0].y) && near(message[0].x, 0),
              "oversized messages/shadows remain centred without inverted clamp bounds");
    }
    // Toy Racer uses a textured nine-slice panel at a low depth, plus a
    // red corner cursor. Its instruction strip must retain menu placement.
    ta::Scene panel;
    const float xs[] = {4, 36, 603, 635}, ys[] = {4, 36, 443, 475};
    for (unsigned j = 0; j < 3; ++j) for (unsigned i = 0; i < 3; ++i)
        quad(panel, xs[i], ys[j], xs[i + 1] - xs[i], ys[j + 1] - ys[j], 0.00101f, i != 1 || j != 1);
    hud::Viewports racer;
    racer.count = 1, racer.preview = true, racer.frame_tile = 32;
    racer.player[0] = {0, 0, 640, 480}, racer.safe[0] = {4, 4, 631, 471};
    racer.minimum_depth = 0.001009f, racer.maximum_depth = 0.002011f;
    check(hud::adjustment_frame(panel, racer.safe[0], 32), "all nine textured patches identify Toy Racer's preview");
    quad(panel, 3, 3, 5, 5, 0.00201f);
    quad(panel, 400, 425, 200, 20, 0.9999f);
    for (float wide : {0.01f, 0.421875f, 0.75f, 1.0f, 4.0f, 10.0f}) {
        const auto panel_p = hud::place(panel, racer, 640, 480, wide);
        for (unsigned i = 0; i < 9; ++i) check(panel_p[i].frame_sliced, "all panel patches stretch as one continuous frame");
        check(panel_p[9].player == 0 && panel_p[10].player == -1, "corner cursor follows border while instructions stay in menu");
        const float ui = aspect::ui_scale(wide);
        check(near(hud::frame_coordinate(4, 4, 635, 32, wide, ui), 4 * wide) &&
              near(hud::frame_coordinate(635, 4, 635, 32, wide, ui), 635 * wide), "panel reaches both actual viewport edges");
        check(near(hud::frame_coordinate(36, 4, 635, 32, wide, ui) - 4 * wide, 32 * ui), "rounded corners keep their proportions");
        check(near(hud::frame_coordinate(475, 4, 475, 32, 1, ui), 475), "portrait preview reaches native bottom border");
    }
    panel.vertices[3].x = std::numeric_limits<float>::quiet_NaN();
    check(!hud::adjustment_frame(panel, racer.safe[0], 32) &&
          !hud::place(panel, racer, 640, 480, 1.0f)[0].frame,
          "a panel with a nonfinite corner cannot identify or stretch a preview frame");
    panel.strips(ta::kTranslucent).erase(panel.strips(ta::kTranslucent).begin());
    check(!hud::adjustment_frame(panel, racer.safe[0], 32), "incomplete textured panel cannot identify a border preview");
    {
        ta::Scene malformed;
        quad(malformed, 0, 0, 640, 480, 0.9f, false);
        auto& strip = malformed.strips(ta::kTranslucent).front();
        malformed.vertices[3].x = std::numeric_limits<float>::quiet_NaN();
        check(!hud::screen_fill(640, strip, malformed.vertices.data()) &&
              !hud::player_fill(full, strip, malformed.vertices.data()),
              "nonfinite vertices cannot match screen or player fills");
        malformed.vertices[3].x = 640;
        malformed.vertices[3].z = std::numeric_limits<float>::infinity();
        strip.sprite = true;
        strip.textured = true;
        check(!hud::overlay(640, strip, malformed.vertices.data()),
              "sprites with nonfinite depth cannot match overlays");
    }
    // A piece in a centred rectangle (a mirror between two corner panels) stays as drawn and joins
    // nothing: the panels on either side of it still reach their corners.
    {
        hud::Viewports views;
        views.count = 1;
        views.player[0] = views.safe[0] = {0, 0, 640, 480};
        ta::Scene cab;
        quad(cab, 32, 32, 128, 96);    // left panel, 32..160
        quad(cab, 160, 0, 320, 96);    // the mirror, 160..480, touching both
        quad(cab, 480, 32, 128, 96);   // right panel, 480..608
        const float wide = 16.0f / 9.0f * 0.75f;
        const auto joined = hud::place(cab, views, 640, 480, wide);
        check(joined.size() == 3 && near(joined[0].x, joined[2].x), "without a centred rectangle the mirror joins both panels into one group");
        views.centred[0] = {160, 0, 320, 96};
        views.views[0] = views.centred[0];
        const uint8_t mirror_clip[]{5, 0, 14, 2};
        const uint8_t full_clip[]{0, 0, 19, 14};
        check(hud::in_view(views, 2u << 16, mirror_clip), "an inside clip exactly masks the tiled mirror");
        check(!hud::in_view(views, 3u << 16, mirror_clip) && !hud::in_view(views, 2u << 16, full_clip),
              "world strips and strips outside the mirror keep their original transform");
        const auto apart = hud::place(cab, views, 640, 480, wide);
        const float reach = (wide - 1.0f) * 320.0f;
        check(apart.size() == 3 && near(apart[0].x, -reach) && near(apart[2].x, reach) && apart[1].player < 0,
              "a centred mirror stays as drawn, and the panels beside it reach their corners");

        // A map and its frame in the corner, and a word over the screen that touches the frame.
        ta::Scene word;
        quad(word, 32, 320, 128, 128);    // the map's frame
        quad(word, 60, 350, 20, 20);      // a dot on it
        quad(word, 165, 330, 310, 100);   // the word
        quad(word, -160, 128, 512, 512);  // the map itself, far larger, cut to its frame
        auto& map = word.strips(ta::kTranslucent).back();
        map.pcw = (map.pcw & ~0x30000u) | 0x20000u;
        map.clip[0] = 1, map.clip[1] = 10, map.clip[2] = 4, map.clip[3] = 13;
        quad(word, 60, 388, 100, 20);     // a needle about (60, 398), reaching out of the frame's left as it turns
        quad(word, -20, 380, 80, 20);
        const auto taken = hud::place(word, views, 640, 480, wide);
        check(taken[0] == taken[2] && !near(taken[0].x, -reach), "a word across the screen takes what it touches along");
        views.homes[0] = {{32, 320, 128, 128}, 0, false, true, {-65, 273, 250, 250}};
        const auto home = hud::place(word, views, 640, 480, wide);
        check(near(home[0].x, -reach) && home[0] == home[1] && near(home[2].x, 0), "but not a piece with a corner of its own");
        check(home[3] == home[0], "a map larger than its frame goes with the clip that cuts it");
        check(home[4] == home[0] && home[5] == home[0], "a needle goes with its dial, whichever way it points");
    }
    {
        // What is left out of the world round a centred view is the view's place, not that place widened.
        hud::Viewports views;
        views.count = 1;
        views.views[0] = {160, 0, 320, 96};
        const uint8_t mirror_clip[]{5, 0, 14, 2};
        check(hud::round_view(views, 3u << 16, mirror_clip) && !hud::round_view(views, 2u << 16, mirror_clip), "the world round the mirror");
        for (const float wide : {4.0f / 3.0f, 7.0f / 4.0f, 0.75f}) {
            const float ui = aspect::ui_scale(wide);
            const hud::Rect hole = hud::place_in_world({160, 0, 320, 96}, 640, 480, wide);
            check(near(hole.x * wide, 160 * ui + (wide - ui) * 320) && near(hole.width * wide, 320 * ui) && near(hole.height, 96 * ui),
                  "the hole in the world is where the mirror is drawn");
        }
    }
    std::printf("Native HUD/aspect geometry: %d failures\n", failures);
    return failures ? 1 : 0;
}
