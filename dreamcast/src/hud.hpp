// Placement of gameplay HUD groups, in the game's pixels. Independent of Vulkan.
#pragma once

#include <array>
#include <limits>
#include <optional>
#include <vector>

#include "ta.hpp"

namespace dreamcast::hud {

struct Rect {
    float x = 0, y = 0, width = 0, height = 0;
    bool operator==(const Rect&) const = default;
};
struct Viewports {
    std::array<Rect, 4> player{};
    // Native safe rectangles, in source pixels. The game has already applied
    // its four border settings to the HUD: map these anchors, not a second inset.
    std::array<Rect, 4> safe{};
    unsigned count = 0;  // zero for menus, movies and games without HUD placement support
    bool preview = false;
    float frame_tile = 0;  // textured nine-slice preview; zero for thin boundary lines
    float maximum_depth = 1.0e30f;
    float minimum_depth = 0;  // preview HUD layer; keep menu labels/selectors separate
    // Pieces wholly inside one of these stay where the game draws them and join
    // no group: a mirror or a prompt between the corners would otherwise join
    // them into one group in the middle. Empty rectangles are unused.
    std::array<Rect, 4> centred{};
    // Where the game draws a piece that belongs in a corner, whatever passes it: all wholly inside goes to that
    // corner together and joins no group (a word across the screen would take it along to the middle, and a map
    // and its frame that don't touch the same things would part). Unused: empty.
    struct Home {
        Rect box;
        unsigned player = 0;
        bool right = false, bottom = false;
        Rect sweep{};  // what turns about this one's middle inside it (a needle, its corners past the box) belongs too
    };
    std::array<Home, 12> homes{};
    // Tile-aligned scene views that keep their original position with the HUD.
    std::array<Rect, 4> views{};
};
struct Placement {
    float x = 0, y = 0;  // translation from the original centred overlay
    int player = -1;     // -1: leave it alone
    bool frame_vertical = false;
    bool frame_sliced = false;
    bool frame = false;  // the native adjustment screen's border, not a HUD group
    bool operator==(const Placement&) const = default;
};

bool overlay(unsigned width, const ta::Strip& strip, const ta::Vertex* vertices);
bool screen_fill(unsigned width, const ta::Strip& strip, const ta::Vertex* vertices);
bool player_fill(const Viewports& viewports, const ta::Strip& strip, const ta::Vertex* vertices);
bool in_view(const Viewports& viewports, uint32_t pcw, const uint8_t (&clip)[4]);
// The world drawn everywhere but in one of `views` (the same clip, turned round): what it leaves out is where that
// view is shown, which place_in_world says in the world's own pixels, before it is spread over the wide screen.
bool round_view(const Viewports& viewports, uint32_t pcw, const uint8_t (&clip)[4]);
Rect place_in_world(const Rect& view, unsigned width, unsigned height, float widening);
// Connected HUD pieces move together: a label and its icon cannot acquire
// different anchors. Central messages/crosshairs use their own player’s centre;
// full-screen/player fills remain world-sized.
// The result is indexed by strip_number: the scene's strips numbered list by
// list, in ta::List's order, each list in the order it was sent.
std::vector<Placement> place(const ta::Scene& scene, const Viewports& viewports, unsigned width,
                             unsigned height, float widening);
size_t strip_number(const ta::Scene& scene, ta::List list, size_t index);

// Identify four thin boundary lines, or all nine native panel patches when
// tile > 0. Require the complete frame before moving any pieces.
bool adjustment_frame(const ta::Scene& scene, const Rect& safe, float tile = 0,
                      float minimum_depth = -std::numeric_limits<float>::infinity());
// Recover the thin-line frame from the submitted picture while the next input is already being applied.
std::optional<Rect> adjustment_frame_bounds(const ta::Scene& scene, const Rect& limits, float max_inset, float minimum_depth);
// The adjustment page told from the scenes themselves. A game can raise its page
// bit while it updates the page and clear it again as it draws it (Toy
// Commander: 0x8C030FBA), so a render started between the two finds the bit
// clear though the scene drawn is still the page's. Once the bit has been seen
// with the frame, the page is on screen for as long as the scenes hold the frame.
class AdjustmentPage {
public:
    std::optional<Rect> frame(bool page_bit, const ta::Scene& scene, const Rect& limits, float max_inset, float minimum_depth);

private:
    bool shown_ = false;
};
float frame_coordinate(float value, float low, float high, float tile, float scale, float ui);

}  // namespace dreamcast::hud
