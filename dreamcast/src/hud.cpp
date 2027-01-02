#include "hud.hpp"
#include "aspect.hpp"

#include <algorithm>
#include <cmath>
#include <optional>

namespace dreamcast::hud {
namespace {
struct Box { float x0, y0, x1, y1; };
std::optional<Box> bounds(const ta::Strip& s, const ta::Vertex* v) {
    Box b{v[0].x, v[0].y, v[0].x, v[0].y};
    for (unsigned k = 0; k < s.count; ++k) {
        if (!std::isfinite(v[k].x) || !std::isfinite(v[k].y)) return std::nullopt;
        b.x0 = std::min(b.x0, v[k].x), b.x1 = std::max(b.x1, v[k].x);
        b.y0 = std::min(b.y0, v[k].y), b.y1 = std::max(b.y1, v[k].y);
    }
    return b;
}
unsigned frame_edge(const Box& b, const Rect& r) {
    const auto near = [](float a, float c) { return std::abs(a - c) <= 1.01f; };
    const float right = r.x + r.width, bottom = r.y + r.height;
    if (near(b.x0, r.x) && near(b.x1, right) && b.y1 - b.y0 <= 8.01f) {
        if (near((b.y0 + b.y1) * 0.5f, r.y)) return 1;
        if (near((b.y0 + b.y1) * 0.5f, bottom)) return 2;
    }
    if (near(b.y0, r.y) && near(b.y1, bottom) && b.x1 - b.x0 <= 8.01f) {
        if (near((b.x0 + b.x1) * 0.5f, r.x)) return 4;
        if (near((b.x0 + b.x1) * 0.5f, right)) return 8;
    }
    return 0;
}
unsigned frame_slice(const Box& b, const Rect& r, float tile) {
    const float x[] = {r.x, r.x + tile, r.x + r.width - tile, r.x + r.width};
    const float y[] = {r.y, r.y + tile, r.y + r.height - tile, r.y + r.height};
    for (unsigned j = 0; j < 3; ++j) for (unsigned i = 0; i < 3; ++i)
        if (std::abs(b.x0 - x[i]) < 0.1f && std::abs(b.x1 - x[i + 1]) < 0.1f &&
            std::abs(b.y0 - y[j]) < 0.1f && std::abs(b.y1 - y[j + 1]) < 0.1f) return 1u << (j * 3 + i);
    return 0;
}
bool contains(const Rect& r, const Box& b, float tolerance = 0) {
    return r.width > 0 && r.height > 0 && b.x0 >= r.x - tolerance && b.y0 >= r.y - tolerance &&
           b.x1 <= r.x + r.width + tolerance && b.y1 <= r.y + r.height + tolerance;
}
// Font shadows may extend up to a few pixels beyond a zero outer border.
// Include them in the group before clamping it, without crossing internal
// split-screen seams (the game's native internal margins are retained).
bool contains_hud(const Rect& r, const Box& b, unsigned width, unsigned height) {
    return r.width > 0 && r.height > 0 &&
           b.x0 >= r.x - (r.x == 0 ? 4.0f : 0.0f) &&
           b.y0 >= r.y - (r.y == 0 ? 4.0f : 0.0f) &&
           b.x1 <= r.x + r.width + (r.x + r.width >= float(width) - 1 ? 4.0f : 0.0f) &&
           b.y1 <= r.y + r.height + (r.y + r.height >= float(height) - 1 ? 4.0f : 0.0f);
}

}

static bool turns_in(const Rect& sweep, const Box& b) {
    const float x = sweep.x + sweep.width * 0.5f, y = sweep.y + sweep.height * 0.5f;
    return b.x0 <= x + 1 && b.x1 >= x - 1 && b.y0 <= y + 1 && b.y1 >= y - 1;
}

bool overlay(unsigned width, const ta::Strip& s, const ta::Vertex* v) {
    if (s.count < 3) return false;
    // Flat (every vertex at one depth, or a sprite: a rectangle facing the
    // screen, whose corners some games give unrelated depths) and in front.
    float z = v[0].z;
    for (unsigned k = 0; k < s.count; ++k) {
        if (!std::isfinite(v[k].z) || (!s.sprite && v[k].z != v[0].z)) return false;
        z = std::min(z, v[k].z);
    }
    if ((s.isp >> 29) != 7 && !(z >= 0.5f)) return false;
    const auto b = bounds(s, v);
    return b && (s.textured || b->x0 > 0 || b->x1 < float(width));
}

bool screen_fill(unsigned width, const ta::Strip& strip, const ta::Vertex* vertices) {
    if (strip.textured || strip.count < 3) return false;
    for (unsigned k = 1; k < strip.count; ++k) if (vertices[k].z != vertices[0].z) return false;
    const auto b = bounds(strip, vertices);
    return b && b->x0 <= 1.0f && b->x1 >= float(width) - 1.0f;
}

static bool clip_rect(const uint8_t (&clip)[4], Rect& out) {
    if (clip[0] > clip[2] || clip[1] > clip[3]) return false;
    out = {clip[0] * 32.0f, clip[1] * 32.0f, (clip[2] - clip[0] + 1) * 32.0f, (clip[3] - clip[1] + 1) * 32.0f};
    return true;
}
static bool is_view(const Viewports& viewports, const uint8_t (&clip)[4]) {
    Rect bounds;
    return clip_rect(clip, bounds) && std::ranges::find(viewports.views, bounds) != viewports.views.end();
}

bool in_view(const Viewports& viewports, uint32_t pcw, const uint8_t (&clip)[4]) {
    return (pcw >> 16 & 3u) == 2u && is_view(viewports, clip);
}

bool round_view(const Viewports& viewports, uint32_t pcw, const uint8_t (&clip)[4]) {
    return (pcw >> 16 & 3u) == 3u && is_view(viewports, clip);
}

Rect place_in_world(const Rect& view, unsigned width, unsigned height, float widening) {
    const float ui = aspect::ui_scale(widening);
    return {(view.x * ui + (widening - ui) * float(width) * 0.5f) / widening, view.y * ui + (1.0f - ui) * float(height) * 0.5f,
            view.width * ui / widening, view.height * ui};
}

bool player_fill(const Viewports& viewports, const ta::Strip& strip, const ta::Vertex* vertices) {
    if (strip.textured || strip.count < 3) return false;
    const auto b = bounds(strip, vertices);
    if (!b) return false;
    for (unsigned p = 0; p < std::min(viewports.count, 4u); ++p) {
        const Rect& r = viewports.player[p];
        if (contains(r, *b, 1.0f) && b->x1 - b->x0 >= r.width * 0.75f && b->y1 - b->y0 >= r.height * 0.75f) return true;
    }
    return false;
}

float frame_coordinate(float value, float low, float high, float tile, float scale, float ui) {
    if (value <= low + tile) return low * scale + (value - low) * ui;
    if (value >= high - tile) return high * scale + (value - high) * ui;
    return low * scale + tile * ui + (value - low - tile) / (high - low - 2 * tile) *
           ((high - low) * scale - 2 * tile * ui);
}

namespace {
constexpr ta::List kLists[] = {ta::kOpaque, ta::kOpaqueModifier, ta::kTranslucent, ta::kTranslucentModifier, ta::kPunchThrough};
// Every strip of the scene, numbered as strip_number numbers it.
template <class Visit>
void for_each_strip(const ta::Scene& scene, Visit visit) {
    size_t number = 0;
    for (const ta::List list : kLists)
        for (const ta::Strip& s : scene.strips(list)) visit(number++, s);
}
}  // namespace

size_t strip_number(const ta::Scene& scene, ta::List list, size_t index) {
    size_t before = 0;
    for (const ta::List l : kLists) {
        if (l == list) break;
        before += scene.strips(l).size();
    }
    return before + index;
}

bool adjustment_frame(const ta::Scene& scene, const Rect& safe, float tile, float minimum_depth) {
    if (!(safe.width > 0 && safe.height > 0)) return false;
    unsigned edges = 0;
    for_each_strip(scene, [&](size_t, const ta::Strip& s) {
        if (s.count < 3 || size_t(s.first) + s.count > scene.vertices.size()) return;
        const ta::Vertex* vertices = scene.vertices.data() + s.first;
        if (!(vertices[0].z >= minimum_depth)) return;
        const auto b = bounds(s, vertices);
        if (!b) return;
        if (tile > 0) {
            const unsigned patch = frame_slice(*b, safe, tile);
            if (s.textured || patch == 16u) edges |= patch; // native centre is an untextured gradient
        } else if (!s.textured) edges |= frame_edge(*b, safe);
    });
    return edges == (tile > 0 ? 511u : 15u);
}

std::optional<Rect> adjustment_frame_bounds(const ta::Scene& scene, const Rect& limits, float max_inset, float minimum_depth) {
    const float right = limits.x + limits.width, bottom = limits.y + limits.height;
    // The same one-pixel allowance as frame_edge: a line at a zero border can
    // reach a pixel past the native 639/479 limits.
    constexpr float slack = 1.01f;
    const auto within = [](float value, float low, float high) { return value >= low - slack && value <= high + slack; };
    Box frame{right, bottom, limits.x, limits.y};
    for_each_strip(scene, [&](size_t, const ta::Strip& strip) {
        if (strip.textured || strip.count < 3 || size_t(strip.first) + strip.count > scene.vertices.size()) return;
        const ta::Vertex* vertices = scene.vertices.data() + strip.first;
        if (!(vertices[0].z >= minimum_depth)) return;
        const auto box = bounds(strip, vertices);
        if (!box) return;
        const auto& b = *box;
        const float width = b.x1 - b.x0, height = b.y1 - b.y0;
        const float x = (b.x0 + b.x1) * 0.5f, y = (b.y0 + b.y1) * 0.5f;
        if (height <= 8.01f && width >= limits.width - 2 * max_inset - 2 * slack &&
            within(b.x0, limits.x, limits.x + max_inset) && within(b.x1, right - max_inset, right) &&
            (within(y, limits.y, limits.y + max_inset) || within(y, bottom - max_inset, bottom))) {
            frame.x0 = std::min(frame.x0, b.x0);
            frame.x1 = std::max(frame.x1, b.x1);
        }
        if (width <= 8.01f && height >= limits.height - 2 * max_inset - 2 * slack &&
            within(b.y0, limits.y, limits.y + max_inset) && within(b.y1, bottom - max_inset, bottom) &&
            (within(x, limits.x, limits.x + max_inset) || within(x, right - max_inset, right))) {
            frame.y0 = std::min(frame.y0, b.y0);
            frame.y1 = std::max(frame.y1, b.y1);
        }
    });
    const Rect safe{frame.x0, frame.y0, frame.x1 - frame.x0, frame.y1 - frame.y0};
    if (!adjustment_frame(scene, safe, 0, minimum_depth)) return std::nullopt;
    return safe;
}

std::optional<Rect> AdjustmentPage::frame(bool page_bit, const ta::Scene& scene, const Rect& limits, float max_inset,
                                          float minimum_depth) {
    if (!page_bit && !shown_) return std::nullopt;
    const auto safe = adjustment_frame_bounds(scene, limits, max_inset, minimum_depth);
    shown_ = safe.has_value();
    return safe;
}

std::vector<Placement> place(const ta::Scene& scene, const Viewports& viewports, unsigned width,
                             unsigned height, float widening) {
    std::vector<Placement> result;
    if (!viewports.count) return result;
    size_t total = 0;
    for (const ta::List list : kLists) total += scene.strips(list).size();
    result.resize(total);
    struct Group { Box box; unsigned player; std::vector<size_t> strips; };
    std::vector<Group> groups;
    const float ui = aspect::ui_scale(widening);
    const float centred = (widening - ui) * float(width) * 0.5f;
    // Where a piece goes that belongs at these sides of its player's view.
    const auto placed = [&](unsigned player, const Box& b, bool left, bool right, bool top, bool bottom) {
        const Rect& r = viewports.player[player];
        const Rect& safe = viewports.safe[player];
        Placement p;
        p.player = int(player);
        // Preserve the icon's own offset from the native safe boundary. At
        // 4:3 this is exactly the original picture, even with asymmetric borders.
        // Unanchored reticles/markers follow their projected position rather
        // than scaling their distance from the centre with the icon's size.
        const float anchor_x = left ? safe.x : right ? safe.x + safe.width : (b.x0 + b.x1) * 0.5f;
        const float anchor_y = top ? safe.y : bottom ? safe.y + safe.height : (b.y0 + b.y1) * 0.5f;
        p.x = anchor_x * (widening - ui) - centred;
        p.y = (anchor_y - float(height) * 0.5f) * (1.0f - ui);
        // Native text shadows can extend a pixel beyond a zero border. Keep
        // each complete group inside its own player, including on narrow screens.
        const float centre_y = (1.0f - ui) * float(height) * 0.5f;
        const auto fit = [](float value, float low, float high) {
            // An oversized message plus its shadow may be wider than a whole
            // player. Centre/crop that group; clamp requires ordered bounds.
            return low <= high ? std::clamp(value, low, high) : (low + high) * 0.5f;
        };
        p.x = fit(p.x, r.x * widening - b.x0 * ui - centred,
                  (r.x + r.width) * widening - b.x1 * ui - centred);
        p.y = fit(p.y, r.y - b.y0 * ui - centre_y,
                  r.y + r.height - b.y1 * ui - centre_y);
        return p;
    };
    // (Groups join across lists and in any order: what was sent first doesn't matter.)
    for_each_strip(scene, [&](size_t i, const ta::Strip& s) {
        if (size_t(s.first) + s.count > scene.vertices.size()) return;
        const ta::Vertex* v = scene.vertices.data() + s.first;
        if (s.count < 3 || !(v[0].z >= viewports.minimum_depth && v[0].z <= viewports.maximum_depth)) return;
        const auto box = bounds(s, v);
        if (!box) return;
        const Box& b = *box;
        if (viewports.preview && viewports.frame_tile > 0 && frame_slice(b, viewports.safe[0], viewports.frame_tile) &&
            (s.textured || frame_slice(b, viewports.safe[0], viewports.frame_tile) == 16u)) {
            result[i].player = 0;
            result[i].frame = result[i].frame_sliced = true;
            return;
        }
        if (viewports.preview && !s.textured && frame_edge(b, viewports.safe[0])) {
            result[i].player = 0;
            result[i].frame = true;
            result[i].frame_vertical = b.x1 - b.x0 < b.y1 - b.y0;
            if (result[i].frame_vertical) result[i].x = (b.x0 + b.x1) * 0.5f * (widening - 1.0f);
            return;
        }
        bool preview_sprite = viewports.preview && viewports.frame_tile > 0 && s.textured;
        for (unsigned k = 0; preview_sprite && k < s.count; ++k)
            preview_sprite = v[k].z == v[0].z;
        if (!overlay(width, s, v) && !preview_sprite) return;
        for (const Rect& r : viewports.centred)
            if (r.width > 0 && r.height > 0 && contains(r, b, 1.0f)) return;
        Rect cut;
        const bool is_cut = (s.pcw >> 16 & 3u) == 2u && clip_rect(s.clip, cut);
        for (const Viewports::Home& home : viewports.homes)
            if (home.player < viewports.count &&
                (contains(home.box, b, 1.0f) || (is_cut && contains(home.box, {cut.x, cut.y, cut.x + cut.width, cut.y + cut.height})) ||
                 (contains(home.sweep, b, 1.0f) && turns_in(home.sweep, b)))) {
                const Rect& h = home.box;
                result[i] = placed(home.player, {h.x, h.y, h.x + h.width, h.y + h.height}, !home.right, home.right, !home.bottom, home.bottom);
                return;
            }
        for (unsigned p = 0; p < std::min(viewports.count, 4u); ++p) {
            const Rect& r = viewports.player[p];
            if (!contains_hud(r, b, width, height)) continue;
            // A per-player flash/filter/fade is a fill, not a bridge joining
            // all four HUD corners into one group in split screen.
            if (player_fill(viewports, s, v)) break;
            groups.push_back({b, p, {i}});
            break;
        }
    });
    // Join neighbouring pieces transitively, including pieces drawn in different
    // lists/depths (an icon's background, its border and the text above it).
    for (size_t i = 0; i < groups.size(); ++i) {
        bool joined;
        do {
            joined = false;
            for (size_t j = i + 1; j < groups.size();) {
                Group& a = groups[i];
                const Group& b = groups[j];
                const float gap = std::min(viewports.player[a.player].width, viewports.player[a.player].height) / 40.0f;
                if (a.player == b.player && a.box.x0 <= b.box.x1 + gap && a.box.x1 + gap >= b.box.x0 &&
                    a.box.y0 <= b.box.y1 + gap && a.box.y1 + gap >= b.box.y0) {
                    a.box = {std::min(a.box.x0, b.box.x0), std::min(a.box.y0, b.box.y0),
                             std::max(a.box.x1, b.box.x1), std::max(a.box.y1, b.box.y1)};
                    a.strips.insert(a.strips.end(), b.strips.begin(), b.strips.end());
                    groups.erase(groups.begin() + static_cast<std::ptrdiff_t>(j));
                    joined = true;
                } else ++j;
            }
        } while (joined);
    }
    for (const Group& g : groups) {
        const Rect& r = viewports.player[g.player];
        const Box& b = g.box;
        const bool left = b.x0 < r.x + r.width * 0.25f && b.x1 <= r.x + r.width * 0.5f;
        const bool right = b.x1 > r.x + r.width * 0.75f && b.x0 >= r.x + r.width * 0.5f;
        const bool top = b.y0 < r.y + r.height * 0.25f && b.y1 <= r.y + r.height * 0.5f;
        const bool bottom = b.y1 > r.y + r.height * 0.75f && b.y0 >= r.y + r.height * 0.5f;
        const Placement p = placed(g.player, b, left, right, top, bottom);
        for (size_t i : g.strips) result[i] = p;
    }
    return result;
}
}  // namespace dreamcast::hud
