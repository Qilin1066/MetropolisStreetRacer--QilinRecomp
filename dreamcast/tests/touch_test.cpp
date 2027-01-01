// The controls drawn on the screen (touch_controls.hpp) and the menu under a finger (menu_touch.hpp).
#include "touch_controls.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

#include "menu_touch.hpp"
#include "tilt_steering.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::printf("FAIL line %d: %s\n", line, what);
    ++g_failures;
}
#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

bool close_to(double a, double b) { return std::fabs(a - b) < 0.01; }

using namespace dreamcast;
using Show = TouchControls::Show;

// All of them inside the safe area and none over another, on phones, tablets and small or odd
// windows, at every size, for either hand; the triggers the largest.
void layouts() {
    struct Screen {
        float w, h, unit;
        TouchArea safe;
    };
    const Screen screens[] = {{2400, 1080, 2.625f, {90, 0, 2220, 1040}}, {844, 390, 1, {47, 0, 750, 369}}, {1024, 768, 1, {0, 0, 1024, 748}},
                              {2560, 1600, 2, {0, 0, 2560, 1600}},      {640, 480, 1, {0, 0, 640, 480}},  {320, 240, 1, {0, 0, 320, 240}},
                              {3440, 1440, 1, {0, 0, 3440, 1440}},      {1080, 1200, 2.6f, {20, 60, 1040, 1100}}};
    for (const Screen& screen : screens)
        for (const unsigned size : {50u, 100u, 150u, 900u})
            for (const bool left : {false, true}) {
                const TouchLayout l = touch_layout(screen.safe, screen.unit, size, left);
                std::vector<TouchSpot> all(l.spots.begin(), l.spots.end());
                all.push_back(l.stick);
                bool inside = true, apart = true;
                for (size_t i = 0; i < all.size(); ++i) {
                    const TouchSpot& a = all[i];
                    inside &= a.w > 0 && a.x - a.w >= screen.safe.x && a.x + a.w <= screen.safe.x + screen.safe.w && a.y - a.h >= screen.safe.y &&
                              a.y + a.h <= screen.safe.y + screen.safe.h;
                    for (size_t j = i + 1; j < all.size(); ++j) {
                        const TouchSpot& b = all[j];
                        apart &= i < 4 && j < 4 ? std::hypot(a.x - b.x, a.y - b.y) >= a.w + b.w
                                                : std::fabs(a.x - b.x) >= a.w + b.w || std::fabs(a.y - b.y) >= a.h + b.h;
                    }
                }
                CHECK(inside);
                CHECK(apart);
                CHECK(l.at(TouchKey::R).w > l.at(TouchKey::A).w && (size < 100 || l.at(TouchKey::A).w > l.at(TouchKey::Settings).w));
                CHECK(l.at(TouchKey::Settings).w >= touch_layout(screen.safe, screen.unit, 100, left).at(TouchKey::Settings).w);  // never too small to hit
                CHECK((l.stick.x < l.middle) != left && (l.at(TouchKey::R).x > l.middle) != left);
                CHECK(l.at(TouchKey::X).x < l.at(TouchKey::B).x && l.at(TouchKey::Y).y < l.at(TouchKey::A).y);  // the diamond isn't turned round
            }
}

// Moved by the player: each by itself, the four buttons together, mirrored for the other hand, never off the screen.
void places() {
    const TouchArea safe{40, 10, 1000, 480};
    for (const bool left : {false, true}) {
        const TouchLayout own = touch_layout(safe, 1, 100, left);
        CHECK(touch_layout(safe, 1, 100, left, TouchPlaces{}) == own);
        for (size_t i = 0; i < size_t(TouchPart::Count); ++i) {
            const TouchPart part = TouchPart(i);
            CHECK(touch_part_at(own, touch_part(own, part).x, touch_part(own, part).y) == part);
            TouchPlaces moved{};
            moved[i] = touch_moved(part, {}, safe, left, -30, 24);
            const TouchLayout l = touch_layout(safe, 1, 100, left, moved);
            for (size_t k = 0; k < kTouchKeys; ++k) {
                const bool goes = part == TouchPart::Buttons ? k < 4 : TouchKey(k) == touch_part_key(part);
                const float dx = l.spots[k].x - own.spots[k].x, dy = l.spots[k].y - own.spots[k].y;
                // (Those at an edge go only as far as it.)
                CHECK(goes ? dx <= 0 && dx >= -30.01f && dy >= 0 && dy <= 24.01f && (dx < 0 || dy > 0) : dx == 0 && dy == 0);
            }
            for (const TouchOffset far : {TouchOffset{1000, 1000}, TouchOffset{-1000, -1000}}) {
                moved[i] = far;
                const TouchSpot s = touch_part(touch_layout(safe, 1, 100, left, moved), part);
                CHECK(s.x - s.w >= safe.x - 0.01f && s.x + s.w <= safe.x + safe.w + 0.01f && s.y - s.h >= safe.y - 0.01f && s.y + s.h <= safe.y + safe.h + 0.01f);
            }
        }
        // The same offsets for the other hand: the mirror image.
        TouchPlaces trigger{};
        trigger[size_t(TouchPart::L)] = {50, 60};
        const TouchSpot a = touch_layout(safe, 1, 100, left, trigger).at(TouchKey::L), b = touch_layout(safe, 1, 100, !left, trigger).at(TouchKey::L);
        CHECK(close_to(a.x - safe.x, safe.x + safe.w - b.x) && close_to(a.y, b.y));
    }
    const TouchLayout l = touch_layout(safe, 1, 100, false);
    CHECK(touch_part_at(l, l.middle, safe.y + safe.h / 2) == TouchPart::Count);
    TouchControls t;
    t.place(l);
    t.update(TouchMode::always, true, false, 0);
    t.down(1, l.at(TouchKey::A).x, l.at(TouchKey::A).y, 0);
    CHECK(t.take_press() && !t.take_press());
    t.down(2, l.stick.x, l.stick.y, 0);
    CHECK(!t.take_press());  // (steering doesn't tick)
}

void fingers() {
    const TouchLayout l = touch_layout({0, 0, 900, 420}, 1, 100, false);
    const auto ready = [&](TouchControls& t) {
        t.place(l);
        t.update(TouchMode::always, true, false, 0);
    };
    const auto on = [&](TouchControls& t, uint64_t id, TouchKey k, uint64_t now = 0) { t.down(id, l.at(k).x, l.at(k).y, now); };
    const auto top = [&](TouchKey k) { return l.at(k).y - l.at(k).h; };
    const auto foot = [&](TouchKey k) { return l.at(k).y + l.at(k).h; };
    {  // Each button is its own, and let go with its finger.
        constexpr struct {
            TouchKey key;
            uint16_t button;
        } kKeys[] = {{TouchKey::A, maple::kA}, {TouchKey::B, maple::kB}, {TouchKey::X, maple::kX}, {TouchKey::Y, maple::kY}, {TouchKey::Start, maple::kStart}};
        for (const auto& k : kKeys) {
            TouchControls t;
            ready(t);
            on(t, 1, k.key);
            TouchState want;
            want.buttons = k.button;
            CHECK(t.state() == want);
            t.up(1, true, 500);
            CHECK(t.state() == TouchState{});
        }
        TouchControls t;
        ready(t);
        on(t, 1, TouchKey::Start);
        t.move(1, l.at(TouchKey::A).x, l.at(TouchKey::A).y);  // Start doesn't slide onto the others
        CHECK(t.state() == TouchState{});
    }
    {  // A tap is pressed long enough for a game to read, a cancelled one not.
        TouchControls t;
        ready(t);
        on(t, 1, TouchKey::A, 1000);
        t.up(1, true, 1010);
        CHECK(t.state().buttons == maple::kA);
        t.update(TouchMode::always, true, false, 1000 + TouchControls::kTapMs - 1);
        CHECK(t.state().buttons == maple::kA);
        t.update(TouchMode::always, true, false, 1000 + TouchControls::kTapMs);
        CHECK(t.state() == TouchState{});
        on(t, 1, TouchKey::A, 2000);
        t.up(1, false, 2010);
        CHECK(t.state() == TouchState{});
        on(t, 1, TouchKey::A, 3000);
        t.up(1, true, 3010);
        t.release();  // the menu opened
        CHECK(t.state() == TouchState{});
    }
    {  // The triggers: further the higher the thumb is; held as it slides onto a button, past the edge, or to the other.
        TouchControls t;
        ready(t);
        const TouchSpot &r = l.at(TouchKey::R), &brake = l.at(TouchKey::L), &a = l.at(TouchKey::A);
        t.down(1, r.x, foot(TouchKey::R), 0);
        CHECK(close_to(t.state().rt, 0.25) && t.state().lt == 0);
        t.move(1, r.x, r.y);
        CHECK(t.state().rt > 0.7f && t.state().rt < 0.9f);
        t.move(1, r.x, top(TouchKey::R));
        CHECK(t.state().rt == 1 && t.state().buttons == 0);
        t.move(1, a.x, a.y);
        CHECK(t.state().rt == 1 && t.state().buttons == maple::kA);
        t.move(1, r.x, top(TouchKey::R));
        CHECK(t.state().rt == 1 && t.state().buttons == 0);
        t.move(1, r.x + 2 * r.w, r.y);
        CHECK(t.state().rt > 0.7f);
        t.move(1, brake.x, top(TouchKey::L));
        CHECK(t.state().rt == 0 && t.state().lt == 1);
        t.down(2, r.x, top(TouchKey::R), 0);
        CHECK(t.state().rt == 1 && t.state().lt == 1);
        t.up(1, true, 10);
        CHECK(t.state().rt == 1 && t.state().lt == 0);
        // One that began on a button takes the trigger it slides onto, not before.
        t.up(2, true, 500);
        on(t, 3, TouchKey::A);
        CHECK(t.state().rt == 0 && t.state().lt == 0);
        t.move(3, r.x, r.y);
        CHECK(t.state().rt > 0.7f && t.state().buttons == 0);
    }
    {  // Several at once: steering, the gas and a button; a thumb between two buttons presses both.
        TouchControls t;
        ready(t);
        t.down(1, 160, 300, 0);
        on(t, 2, TouchKey::R);
        on(t, 3, TouchKey::A);
        t.move(1, 160 + l.stick.w, 300);
        CHECK(t.state().x == 1 && t.state().y == 0 && t.state().rt > 0.7f && t.state().buttons == maple::kA);
        const auto &a = l.at(TouchKey::A), &b = l.at(TouchKey::B);
        t.move(3, (a.x + b.x) / 2, (a.y + b.y) / 2);
        CHECK(t.state().buttons == (maple::kA | maple::kB));
        t.move(3, l.face.x - 200, l.face.y);
        CHECK(t.state().buttons == 0);
        t.release();
        CHECK(t.state() == TouchState{});
        t.move(1, 200, 200);  // still down: nobody's until it lands again
        CHECK(t.state() == TouchState{});
    }
    {  // The stick: where the thumb lands is its middle; down is positive; a thumb gone too far turns back at once.
        TouchControls t;
        ready(t);
        t.down(1, 200, 250, 0);
        t.move(1, 202, 250);
        CHECK(t.state().x == 0);  // at rest
        t.move(1, 200, 250 - l.stick.w / 2);
        CHECK(t.state().y < -0.4f && t.state().y > -0.5f);
        t.move(1, 200, 250 - 3 * l.stick.w);
        CHECK(t.state().y == -1);
        t.move(1, 200, 250 - 2 * l.stick.w);
        CHECK(t.state().y == 0);
        t.down(2, 180, 330, 0);  // a second finger on that side doesn't take it
        t.move(2, 0, 330);
        CHECK(t.state().x == 0);
        t.down(3, 500, 250, 0);  // the other side steers nothing
        t.move(3, 600, 250);
        CHECK(t.state().x == 0);
    }
    {  // The D-pad: eight ways, and none in the middle.
        TouchControls t;
        ready(t);
        const auto& p = l.at(TouchKey::Pad);
        t.down(1, p.x, p.y, 0);
        CHECK(t.state().buttons == 0);
        t.move(1, p.x, p.y - 40);
        CHECK(t.state().buttons == maple::kUp);
        t.move(1, p.x + 30, p.y + 30);
        CHECK(t.state().buttons == (maple::kDown | maple::kRight));
        t.move(1, p.x - 200, p.y + 10);  // slid well past its edge
        CHECK(t.state().buttons == maple::kLeft);
    }
    {  // Steering on the right, for the left-handed.
        TouchControls t;
        t.place(touch_layout({0, 0, 900, 420}, 1, 100, true));
        t.update(TouchMode::always, true, false, 0);
        t.down(1, 700, 300, 0);
        t.move(1, 600, 300);
        CHECK(t.state().x == -1);
    }
    {  // By themselves: none until a phone is touched, by a touch that presses nothing; gone with a controller.
        TouchControls t;
        t.place(l);
        t.update(TouchMode::automatic, true, false, 0);
        CHECK(t.show() == Show::None);
        on(t, 1, TouchKey::A);
        CHECK(t.show() == Show::All && t.state() == TouchState{});
        t.up(1, true, 0);
        t.update(TouchMode::automatic, true, false, 60000);
        CHECK(t.show() == Show::All);
        on(t, 1, TouchKey::A);
        CHECK(t.state().buttons == maple::kA);
        t.update(TouchMode::automatic, true, true, 60016);
        CHECK(t.show() == Show::None && t.state() == TouchState{});
        // With one connected a touch brings up the settings button alone, for a while.
        t.down(2, 300, 300, 61000);
        t.update(TouchMode::automatic, true, true, 61016);
        CHECK(t.show() == Show::SettingsOnly && t.state() == TouchState{});
        on(t, 3, TouchKey::A);
        CHECK(t.state() == TouchState{} && !t.take_settings());
        t.down(4, l.at(TouchKey::Settings).x, l.at(TouchKey::Settings).y, 62000);
        CHECK(!t.take_settings());
        t.up(4, true, 62010);
        CHECK(t.take_settings() && !t.take_settings());
        t.update(TouchMode::automatic, true, true, 70000);
        CHECK(t.show() == Show::None);
        // The controller gone, they wait for the next touch.
        t.update(TouchMode::automatic, true, false, 70016);
        CHECK(t.show() == Show::None);
        // Off: the settings button all the same, on a phone.
        t.update(TouchMode::off, true, false, 80000);
        t.down(5, 300, 300, 80000);
        CHECK(t.show() == Show::SettingsOnly);
    }
    {  // On a desktop: never by themselves, whatever touches it; there with Always.
        TouchControls t;
        t.place(l);
        for (const TouchMode mode : {TouchMode::automatic, TouchMode::off}) {
            t.update(mode, false, false, 1000);
            on(t, 1, TouchKey::Settings);
            t.up(1, true, 0);
            CHECK(t.show() == Show::None && !t.take_settings());
        }
        t.update(TouchMode::always, false, true, 2000);
        CHECK(t.show() == Show::All);
        on(t, 1, TouchKey::Settings);
        t.move(1, 300, 300);  // off it before it is let go
        t.up(1, true, 0);
        CHECK(!t.take_settings());
        on(t, 1, TouchKey::Settings);
        t.up(1, false, 0);  // cancelled
        CHECK(!t.take_settings());
    }
}

// The menu under a finger: taps press, drags up and down scroll and press
// nothing, drags sideways and long presses move sliders.
void menu_touch() {
    using dreamcast::MenuTouch;
    {
        MenuTouch t;
        t.down(1, 100, 100, 10, 1000);
        CHECK(!t.step(1000).pointer);
        t.move(1, 103, 104);
        t.up(1);
        auto s = t.step(1016);
        CHECK(s.pointer && s.button && close_to(s.x, 100) && close_to(s.y, 100));
        s = t.step(1032);
        CHECK(s.pointer && !s.button && close_to(s.x, 100) && close_to(s.y, 100));
        CHECK(t.step(1048).leave);
        s = t.step(1064);
        CHECK(!s.pointer && !s.leave && !s.scrolls);
    }
    {  // Scrolled, and running on after; another touch stops it and presses nothing.
        MenuTouch t;
        t.down(1, 100, 300, 10, 1000);
        uint64_t now = 1000;
        float moved = 0;
        for (int k = 1; k <= 10; ++k) {
            t.move(1, 100, 300 - 12.0f * float(k));
            const auto s = t.step(now += 16);
            CHECK(!s.pointer);
            moved += s.scroll;
        }
        CHECK(close_to(moved, -120));
        t.up(1);
        const auto s = t.step(now += 16);
        CHECK(s.scrolls && s.scroll < -3);
        t.down(2, 50, 50, 10, now);
        t.up(2);
        for (int k = 0; k < 4; ++k) {
            const auto after = t.step(now += 16);
            CHECK(!after.pointer && close_to(after.scroll, 0));
        }
        // Left alone, it ends by itself.
        t.down(1, 100, 300, 10, now);
        t.move(1, 100, 200);
        t.step(now += 16);
        t.up(1);
        for (int k = 0; k < 400; ++k) t.step(now += 16);
        CHECK(!t.step(now).scrolls);
    }
    {  // A slider: pressed where the finger landed, then dragged.
        MenuTouch t;
        t.down(1, 100, 100, 10, 1000);
        t.move(1, 130, 105);
        auto s = t.step(1016);
        CHECK(s.pointer && s.button && close_to(s.x, 100));
        s = t.step(1032);
        CHECK(s.button && close_to(s.x, 130));
        t.down(2, 500, 500, 10, 1040);  // a second finger does nothing
        t.move(2, 600, 500);
        CHECK(close_to(t.step(1048).x, 130));
        t.cancel();
        s = t.step(1064);  // taken by the system: let go where nothing is
        CHECK(s.pointer && !s.button && s.x < -1000);
        CHECK(t.step(1080).leave);
    }
    {  // Held still: pressed too.
        MenuTouch t;
        t.down(1, 100, 100, 10, 1000);
        CHECK(!t.step(1000 + MenuTouch::kHoldMs - 1).pointer && t.step(1000 + MenuTouch::kHoldMs).button);
    }
}

}  // namespace

// A device turned like a wheel (tilt_steering.hpp): held any way round, clockwise is right.
void check_tilt() {
    constexpr float kG = 9.81f;
    for (const int held : {0, 90, 180, -90}) {
        const auto after = [&](float clockwise, float lean) {
            TiltSteering wheel;
            const float across = kG * std::cos(lean), up = (float(held) + clockwise) / 57.29578f;
            float at = 0;
            (void)wheel.steer(kG * std::cos(float(held) / 57.29578f), kG * std::sin(float(held) / 57.29578f), 0, 35);
            for (int i = 0; i < 60; ++i) at = wheel.steer(across * std::cos(up), across * std::sin(up), kG * std::sin(lean), 35);
            return at;
        };
        CHECK(std::abs(after(1, 0.8f)) < 0.01f);  // nearly straight is straight on
        CHECK(after(40, 0.8f) > 0.98f && after(-40, 0.8f) < -0.98f);  // full lock to the right and to the left
        CHECK(after(18, 0) > 0.4f && after(18, 0) < 0.6f);  // half the turn, half the lock
        CHECK(after(50, 1.5f) == 0.0f || std::abs(after(50, 1.5f)) < 0.01f);  // lying flat steers nowhere
    }
    TiltSteering wheel;
    constexpr uint64_t kSecond = 1'000'000'000u;
    CHECK(!wheel.driving(kSecond, false, false) && wheel.driving(2 * kSecond, true, false) && wheel.driving(6 * kSecond, false, false));  // the turn steers from the first touch of a pedal on
    CHECK(!wheel.driving(8 * kSecond, false, false));  // and not five seconds after the last
    (void)wheel.driving(9 * kSecond, true, false);
    CHECK(!wheel.driving(10 * kSecond, false, true));  // nor in the pause menu
}

int main() {
    layouts();
    check_tilt();
    places();
    fingers();
    menu_touch();
    if (g_failures) std::printf("%d failed\n", g_failures);
    else std::printf("all passed\n");
    return g_failures ? 1 : 0;
}
