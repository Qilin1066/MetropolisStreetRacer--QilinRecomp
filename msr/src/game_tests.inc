// Metropolis Street Racer's own tests, included by recomp/tests/tests.cpp (whose CHECK they use)
// before its main, which calls test_game: what only this port has, the native launcher, the intro
// movie's ADX sound, Shinobi's settings queries (console.cpp) and the frame rate (frame_rate.cpp,
// with QILIN_TEST_FRAME_RATE: the build gives that test the Dreamcast layer's clock), and that
// the known build's replaced and wrapped functions all have the port's code.
#include "adx.hpp"
#include "console.hpp"
#include "frame_rate.hpp"
#include "game_places.hpp"
#include "signatures.hpp"
#include "../tests/moved_program.hpp"
#include "launcher.hpp"
#include "movie_end.hpp"
#include "picture_time.hpp"
#include <cmath>
#include <thread>
#ifdef QILIN_TEST_WIDESCREEN
#include <cmath>
#include "pvr.hpp"
#include "game.hpp"
#endif

// The North American disc's places (msr/recomp/known_builds.cpp), which the tests' addresses are.
const msr::GamePlaces& usa_places() {
    const msr::GamePlaces* places = msr::game_places(qilin::known_sha256("MSR.BIN", "MK-51012"));
    if (!places) std::abort();  // the known build always has its row
    return *places;
}
#ifdef QILIN_TEST_FRAME_RATE
#include "clock.hpp"
#include "game.hpp"
#include "settings.hpp"

#ifndef QILIN_TEST_WIDESCREEN  // (linked with the Dreamcast layer, its own, which only notes the rate)
namespace dreamcast { void set_blank_rate(double) {} }  // no interrupt hardware in the restart fixture
#endif
#endif

namespace dreamcast::game {  // dreamcast/src/game.hpp's, which console.cpp gives
void set_console(unsigned language, bool stereo);
void on_sound_mode(void (*save)(bool stereo));
}  // namespace dreamcast::game

#ifdef QILIN_TEST_FRAME_RATE
void restart_car_body(rt::Context& c) { rt::st32(c.r[4], rt::b32(100.0f)); }
void restart_world_body(rt::Context& c) {
    c.r[4] = 0x8C200000u;
    rt::wrapped(c, 0x8C03C14Eu, restart_car_body);
}
void restart_tasks_body(rt::Context& c) { rt::wrapped(c, 0x8C03BAD4u, restart_world_body); }
void restart_empty_body(rt::Context&) {}
void test_frame_rate_restart() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    dreamcast::game::set_frame_rate(144, 0);
    rt::st32(0x8C1BB960u, rt::b32(60.0f));
    rt::Context c;
    rt::native_at(0x8C02D0E6u)->fn(c);
    rt::st32(0x8C114888u, 123);
    dreamcast::pause_guest_time(true);
    rt::wrapped(c, 0x8C02CBBCu, restart_tasks_body);
    rt::wrapped(c, 0x8C02CBBCu, restart_empty_body);
    // Simulate a newly loaded image with distinct values in the old car's
    // memory and in the random seed. No old cached write may reach it.
    for (unsigned i = 0; i < 16; ++i) rt::st32(0x8C200000u + 4 * i, rt::b32(1.0f));
    rt::st32(0x8C114888u, 999);
    msr::restart_frame_rate();
    CHECK(rt::g_frame_share == 1.0);
    rt::wrapped(c, 0x8C02CBBCu, restart_empty_body);
    rt::wrapped(c, 0x8C03BAD4u, restart_empty_body);
    CHECK(rt::ld32(0x8C114888u) == 999);
    for (unsigned i = 0; i < 16; ++i) CHECK(rt::ld32(0x8C200000u + 4 * i) == rt::b32(1.0f));
    rt::native_at(0x8C02D0E6u)->fn(c);
    CHECK(rt::ld32(0x8C1BB95Cu) == rt::b32(144.0f));  // player choice survives the restart
    dreamcast::pause_guest_time(false);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// A car the game moves outside the world step (the race's setup putting it on the grid, a restart,
// a new race in the same car's memory) stays where the game put it: the last race's pose isn't put
// back over it (issue #7: races starting in the air, off the track).
constexpr uint32_t kMovedCar = 0x8C200000u;
void moved_car_body(rt::Context& c) { rt::st32(c.r[4], rt::b32(100.0f)); }  // moves +0 only
void moved_world_body(rt::Context& c) {
    c.r[4] = kMovedCar;
    rt::wrapped(c, 0x8C03C14Eu, moved_car_body);
}
void moved_tasks_body(rt::Context& c) { rt::wrapped(c, 0x8C03BAD4u, moved_world_body); }
void place_car(float v) {
    for (unsigned i = 1; i < 16; ++i) rt::st32(kMovedCar + 4 * i, rt::b32(v));
}
bool car_placed(float v) {
    for (unsigned i = 1; i < 16; ++i)
        if (rt::ld32(kMovedCar + 4 * i) != rt::b32(v)) return false;
    return true;
}
void test_frame_rate_moved_car(unsigned frame_rate) {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    dreamcast::game::set_frame_rate(frame_rate, 0);
    rt::st32(0x8C1BB960u, rt::b32(60.0f));
    rt::Context c;
    rt::native_at(0x8C02D0E6u)->fn(c);
    dreamcast::pause_guest_time(true);
    rt::wrapped(c, 0x8C02CBBCu, moved_tasks_body);  // a world step
    CHECK(rt::ld32(kMovedCar) != 0);
    // A restart in the race: the car put on the grid between world steps.
    place_car(5.0f);
    rt::wrapped(c, 0x8C02CBBCu, moved_tasks_body);
    rt::wrapped(c, 0x8C02CBBCu, moved_tasks_body);
    CHECK(car_placed(5.0f));
    // The race over (the menus at the game's own rate), then the next race's grid in the same memory.
    rt::native_at(0x8C02D0D0u)->fn(c);
    CHECK(rt::g_frame_share == 1.0);
    rt::wrapped(c, 0x8C02CBBCu, restart_empty_body);
    place_car(7.0f);
    rt::native_at(0x8C02D0E6u)->fn(c);
    CHECK(rt::g_frame_share == 30.0f / static_cast<float>(frame_rate));
    rt::wrapped(c, 0x8C02CBBCu, moved_tasks_body);
    rt::wrapped(c, 0x8C02CBBCu, moved_tasks_body);
    CHECK(car_placed(7.0f));
    dreamcast::pause_guest_time(false);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// The race's setup run mid-race (a restart) settles the cars on their true values: a velocity the
// physics left at 8 a picture is 8 to it, not the 2 shown at 120 a second, and shown again after.
constexpr uint32_t kSetupCar = 0x8C200000u, kSetupVelocity = kSetupCar + 0x40u;
uint32_t g_setup_saw = 0;
void setup_car_body(rt::Context& c) { rt::st32(c.r[4] + 0x40u, rt::b32(8.0f)); }
void setup_world_body(rt::Context& c) {
    c.r[4] = kSetupCar;
    rt::wrapped(c, 0x8C03C14Eu, setup_car_body);
}
void setup_tasks_body(rt::Context& c) { rt::wrapped(c, 0x8C03BAD4u, setup_world_body); }
void setup_body(rt::Context&) { g_setup_saw = rt::ld32(kSetupVelocity); }
void test_frame_rate_race_setup() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    dreamcast::game::set_frame_rate(120, 0);
    rt::st32(0x8C1BB960u, rt::b32(60.0f));
    rt::Context c;
    rt::native_at(0x8C02D0E6u)->fn(c);
    dreamcast::pause_guest_time(true);
    rt::wrapped(c, 0x8C02CBBCu, setup_tasks_body);  // a world step, the car then shown in the port's units
    CHECK(rt::ld32(kSetupVelocity) == rt::b32(2.0f));
    rt::wrapped(c, 0x8C03B3E2u, setup_body);
    CHECK(g_setup_saw == rt::b32(8.0f));
    CHECK(rt::ld32(kSetupVelocity) == rt::b32(2.0f));
    dreamcast::pause_guest_time(false);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// What samples RAM once a console blank (RetroAchievements) is called after each of the game's
// steps while a race is drawn faster, twice for a step at 30 a second, and sees the game's own
// values: a velocity the physics left at 8 a picture is 8, not the 2 shown at 120 a second. At the
// game's own rate it isn't called: the caller paces itself.
unsigned g_console_blanks = 0;
uint32_t g_console_saw = 0;
void count_console_blank() {
    ++g_console_blanks;
    g_console_saw = rt::ld32(kSetupVelocity);
}
void test_frame_rate_console_blank() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    msr::on_console_blank(count_console_blank);
    g_console_blanks = 0;
    dreamcast::game::set_frame_rate(120, 0);
    rt::st32(0x8C1BB960u, rt::b32(60.0f));
    rt::Context c;
    rt::native_at(0x8C02D0E6u)->fn(c);
    CHECK(msr::drawn_faster());
    CHECK(msr::console_refresh() == 60.0);
    dreamcast::pause_guest_time(true);
    rt::wrapped(c, 0x8C02CBBCu, setup_tasks_body);  // one world step
    CHECK(g_console_blanks == 2);
    CHECK(g_console_saw == rt::b32(8.0f));
    CHECK(rt::ld32(kSetupVelocity) == rt::b32(2.0f));  // shown in the port's units after
    // The game's own rate: no call from the step.
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateOriginal, 0);
    rt::wrapped(c, 0x8C02CBBCu, restart_empty_body);
    CHECK(!msr::drawn_faster());
    g_console_blanks = 0;
    rt::wrapped(c, 0x8C02CBBCu, setup_tasks_body);
    CHECK(g_console_blanks == 0);
    msr::on_console_blank(nullptr);
    dreamcast::pause_guest_time(false);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// Two viewports each fade a car's light once a step, as the original did: the second starts from
// the true value, not from the one the first showed between steps.
constexpr uint32_t kFadedLight = 0x8C200000u;
void fade_body(rt::Context& c) { rt::st32(c.r[4], rt::b32(rt::f32(rt::ld32(c.r[4])) + 0.25f)); }
void faded_twice(rt::Context&) { CHECK(rt::ld32(kFadedLight) == rt::b32(0.5f)); }
void test_frame_rate_split_screen_fade() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    dreamcast::pause_guest_time(true);
    rt::g_frame_share = 0.5;
    rt::st32(kFadedLight, rt::b32(0.0f));
    rt::Context c;
    rt::wrapped(c, 0x8C02CBBCu, restart_empty_body);  // one of the game's pictures due
    for (uint32_t view = 0; view < 2; ++view) {
        rt::st8(0x8C10AD99u, view);
        c.r[4] = kFadedLight;
        rt::wrapped(c, 0x8C036310u, fade_body);
    }
    CHECK(rt::ld32(kFadedLight) != rt::b32(0.5f));  // shown between steps
    rt::wrapped(c, 0x8C02CBBCu, faded_twice);         // the game's tasks see the true value
    dreamcast::pause_guest_time(false);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

void test_scenery_interpolation() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    dreamcast::pause_guest_time(true);
    rt::g_frame_share = 0.5;

    constexpr uint32_t kTask = 0x8C200000u, kCones = 0x8C210000u;
    constexpr uint32_t kFlag = 0x8C220000u, kNodes = 0x8C221000u, kVertices = 0x8C222000u;
    constexpr uint32_t kSky = 0x8C53B50Cu;
    rt::st32(0x8C5287FCu, 1);
    rt::st32(0x8C528800u, kCones);
    rt::st32(kCones, rt::b32(10.0f));
    rt::st32(0x8C528864u, 1);
    rt::st32(0x8C528868u, kFlag);
    rt::st32(kFlag + 16, 3);
    rt::st32(kFlag + 20, kNodes);
    // Descending and aliased vertices exercise the fallback lookup.
    rt::st32(kNodes + 4, kVertices + 12);
    rt::st32(kNodes + 24, kVertices);
    rt::st32(kNodes + 44, kVertices + 12);
    rt::st32(kVertices, rt::b32(2.0f));
    rt::st32(kVertices + 12, rt::b32(4.0f));
    rt::st32(kSky, rt::b32(350.0f));

    rt::Context c;
    rt::wrapped(c, 0x8C02CBBCu, [](rt::Context& task) {
        task.r[14] = kTask;
        rt::st32(kTask + 8, 0x8C041A90u);
        rt::wrapped(task, 0x8C041A90u, [](rt::Context&) {
            rt::st32(kCones, rt::b32(20.0f));
            rt::st32(0x8C5287FCu, 2);
            rt::st32(kCones + 232, rt::b32(30.0f));
        });
        rt::st32(kTask + 8, 0x8C04334Au);
        rt::wrapped(task, 0x8C04334Au, [](rt::Context&) {
            rt::st32(kVertices, rt::b32(4.0f));
            rt::st32(kVertices + 12, rt::b32(8.0f));
        });
        rt::st32(kTask + 8, 0x8C07660Cu);
        rt::wrapped(task, 0x8C07660Cu, [](rt::Context&) { rt::st32(kSky, rt::b32(10.0f)); });
    });
    CHECK(rt::ld32(kCones) == rt::b32(15.0f));
    CHECK(rt::ld32(kCones + 232) == rt::b32(30.0f));
    CHECK(rt::ld32(kVertices) == rt::b32(3.0f));
    CHECK(rt::ld32(kVertices + 12) == rt::b32(6.0f));
    CHECK(rt::ld32(kSky) == rt::b32(0.0f));

    rt::st32(kCones, rt::b32(99.0f));
    rt::wrapped(c, 0x8C02CBBCu, [](rt::Context&) {
        CHECK(rt::ld32(kCones) == rt::b32(99.0f));
        CHECK(rt::ld32(kVertices) == rt::b32(4.0f));
        CHECK(rt::ld32(kVertices + 12) == rt::b32(8.0f));
        CHECK(rt::ld32(kSky) == rt::b32(10.0f));
    });
    CHECK(rt::ld32(kCones) == rt::b32(99.0f));
    dreamcast::pause_guest_time(false);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// The player's frame_rate against the game's two setters: what a race and the menus are drawn at
// (the blanks a picture, the pictures a second the game's timing reads, and the share of one of
// the game's pictures each of the port's is).
void test_frame_rate_choices() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    rt::st32(0x8C1BB960u, rt::b32(60.0f));  // the display's refresh, as the game has it
    rt::Context c;
    const auto drawn = [&](uint32_t setter, uint32_t blanks, float pictures, double share) {
        rt::native_at(setter)->fn(c);
        return rt::ld32(0x8C1AC2B4u) == blanks && rt::ld32(0x8C1BB95Cu) == rt::b32(pictures) && rt::g_frame_share == share;
    };
    constexpr uint32_t kRace = 0x8C02D0E6u, kMenus = 0x8C02D0D0u;
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateOriginal, 0);
    CHECK(drawn(kRace, 2, 30.0f, 1.0));
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateDisplay, 144);
    CHECK(drawn(kRace, 1, 144.0f, 30.0f / 144.0f));
    CHECK(drawn(kMenus, 1, 60.0f, 1.0));  // the menus keep the game's own rate
    // A display refresh unknown or below the game's own: 60.
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateDisplay, 24);
    CHECK(drawn(kRace, 1, 60.0f, 0.5));
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateDisplay, 0);
    CHECK(drawn(kRace, 1, 60.0f, 0.5));
    // Unlimited starts at 60, then follows the pictures measured (the task runner).
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateUnlimited, 0);
    CHECK(drawn(kRace, 1, 60.0f, 0.5));
    // A number no faster than the game's own leaves its rate.
    dreamcast::game::set_frame_rate(30, 0);
    CHECK(drawn(kRace, 2, 30.0f, 1.0));
    dreamcast::game::set_frame_rate(120, 0);
    CHECK(drawn(kRace, 1, 120.0f, 0.25));
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateOriginal, 0);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// Pictures shown at an even pace whose work starts unevenly (10 and 23 ms apart at 60 a second):
// the timeline moves on evenly, by the pictures' pace (issue #14). Unlimited with vsync too: the screen's.
void test_timeline_even(unsigned rate, double display_hz) {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    rt::st32(0x8C1BB960u, rt::b32(60.0f));
    dreamcast::game::set_frame_rate(rate, display_hz);
    constexpr uint64_t kPeriod = 16'666'667;
    bool on_time = false;
    double worst = 0, sum = 0;
    // (A busy computer that comes late to one of them says nothing: tried again.)
    for (int attempt = 0; attempt < 20 && !on_time; ++attempt) {
        msr::restart_frame_rate();
        rt::Context c;
        rt::native_at(0x8C02D0E6u)->fn(c);
        const uint64_t start = dreamcast::guest_ns() + kPeriod;
        on_time = true, worst = 0, sum = 0;
        for (uint64_t k = 0; k < 13; ++k) {
            const uint64_t at = start + k * kPeriod + (k % 2 ? kPeriod / 5 : 0) - (k % 2 ? 0 : kPeriod / 5);
            while (dreamcast::guest_ns() < at) std::this_thread::yield();  // (a sleep wakes too late on Windows)
            on_time &= dreamcast::guest_ns() - at < kPeriod / 8;
            rt::wrapped(c, 0x8C02CBBCu, restart_empty_body);
            if (k == 0) continue;
            worst = std::max(worst, std::fabs(rt::g_frame_elapsed_share - 0.5));
            sum += rt::g_frame_elapsed_share;
        }
    }
    if (on_time) CHECK(worst < 0.05 && sum > 5.7 && sum < 6.3);  // (0.2 off, by the clock alone)
    else std::fprintf(stderr, "  test_timeline_even: this computer was too busy to say\n");
    dreamcast::game::set_frame_rate(dreamcast::kFrameRateOriginal, 0);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// The camera's drawing eases a scale 0.8 of the way left a picture, and in the menus turns an
// angle a picture: drawn at twice the game's rate, two pictures come to one of the game's.
constexpr uint32_t kEasedScale = 0x8C10A014u, kSwayAngle = 0x8C10A03Cu;
void camera_body(rt::Context&) {  // as the game's: the scale eased, the angle turned 4 degrees
    const float scale = rt::f32(rt::ld32(kEasedScale)), target = rt::f32(rt::ld32(0x8C1146FCu));
    rt::st32(kEasedScale, rt::b32(0.8f * scale + 0.2f * target));
    float angle = rt::f32(rt::ld32(kSwayAngle)) + 4.0f;
    if (angle >= 360.0f) angle -= 360.0f;
    rt::st32(kSwayAngle, rt::b32(angle));
}
void test_camera_easing() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    rt::Context c;
    rt::st32(0x8C1146F4u, 0);                 // the target chosen: the first
    rt::st32(0x8C1146FCu, rt::b32(2.0f));     // which is 2
    rt::st32(kEasedScale, rt::b32(1.0f));
    rt::st32(0x8C1AC394u, 1);                 // turning (not in a race)
    rt::st32(kSwayAngle, rt::b32(10.0f));
    rt::g_frame_share = 0.5;
    rt::wrapped(c, 0x8C01CC20u, camera_body);
    CHECK(rt::ld32(kSwayAngle) == rt::b32(12.0f));
    rt::wrapped(c, 0x8C01CC20u, camera_body);
    const float scale = rt::f32(rt::ld32(kEasedScale));
    CHECK(scale > 1.19999f && scale < 1.20001f);  // 2 - 0.8: one of the game's pictures
    CHECK(rt::ld32(kSwayAngle) == rt::b32(14.0f));
    rt::st32(kSwayAngle, rt::b32(359.0f));     // across the wrap: half of 4 degrees on
    rt::wrapped(c, 0x8C01CC20u, camera_body);
    CHECK(rt::ld32(kSwayAngle) == rt::b32(1.0f));
    rt::st32(0x8C53B380u, 1);                  // paused: the game's turn left alone
    rt::st32(kSwayAngle, rt::b32(10.0f));
    rt::wrapped(c, 0x8C01CC20u, camera_body);
    CHECK(rt::ld32(kSwayAngle) == rt::b32(14.0f));
    rt::g_frame_share = 1.0;                   // the game's own rate: its own step
    rt::st32(kEasedScale, rt::b32(1.0f));
    rt::wrapped(c, 0x8C01CC20u, camera_body);
    CHECK(rt::ld32(kEasedScale) == rt::b32(0.8f + 0.4f));
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

constexpr uint32_t kCameraCar = 0x8C200000u;
constexpr uint32_t kCameraVx = kCameraCar + 0x40u, kCameraVz = kCameraCar + 0x48u;

void turn_car_body(rt::Context&) {
    CHECK(rt::ld32(kCameraVx) == rt::b32(8.0f));
    rt::st32(kCameraVx, rt::b32(0.0f));
    rt::st32(kCameraVz, rt::b32(16.0f));
    rt::st32(kCameraCar + 0x30u, rt::b32(20.0f));
}

void turn_world_body(rt::Context& c) {
    c.r[4] = kCameraCar;
    rt::wrapped(c, 0x8C03C14Eu, turn_car_body);
}

void turn_tasks_body(rt::Context& c) { rt::wrapped(c, 0x8C03BAD4u, turn_world_body); }

void turn_camera_body(rt::Context&) {
    CHECK(rt::ld32(kCameraCar + 0x30u) == rt::b32(5.0f));
    CHECK(rt::ld32(kCameraVx) == rt::b32(1.5f));
    CHECK(rt::ld32(kCameraVz) == rt::b32(1.0f));
}

void test_camera_velocity_between_steps() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();
    dreamcast::game::set_frame_rate(120, 0);
    rt::st32(0x8C1BB960u, rt::b32(60.0f));
    rt::st32(kCameraVx, rt::b32(8.0f));
    rt::Context c;
    rt::native_at(0x8C02D0E6u)->fn(c);
    dreamcast::pause_guest_time(true);
    rt::wrapped(c, 0x8C02CBBCu, turn_tasks_body);
    // This picture is one quarter into the turn. Only the camera should see the
    // same fraction of the change in direction as it sees of the pose.
    CHECK(rt::ld32(kCameraVx) == rt::b32(0.0f));
    CHECK(rt::ld32(kCameraVz) == rt::b32(4.0f));
    rt::wrapped(c, 0x8C01CC20u, turn_camera_body);
    CHECK(rt::ld32(kCameraVx) == rt::b32(0.0f));
    CHECK(rt::ld32(kCameraVz) == rt::b32(4.0f));

    // A camera callback can reset a velocity. Preserve its write while
    // restoring the components the drawing only read.
    rt::wrapped(c, 0x8C01CC20u, [](rt::Context& context) {
        turn_camera_body(context);
        rt::st32(kCameraVx, rt::b32(2.0f));
    });
    CHECK(rt::ld32(kCameraVx) == rt::b32(2.0f));
    CHECK(rt::ld32(kCameraVz) == rt::b32(4.0f));
    rt::wrapped(c, 0x8C01CC20u, [](rt::Context&) {
        CHECK(rt::ld32(kCameraVx) == rt::b32(2.0f));
        CHECK(rt::ld32(kCameraVz) == rt::b32(4.0f));
    });
    dreamcast::pause_guest_time(false);
    msr::restart_frame_rate();
    rt::g_mem = saved;
}

// Every function MSR.BIN's known build says the port replaces has a native, and every one it
// says the port wraps has a wrapper (a mismatch otherwise shows only in the game build, as a
// stop the first time the game gets there). After the tests above have installed theirs.
unsigned g_bodies_run = 0;
void counted_body(rt::Context&) { ++g_bodies_run; }
void test_port_tables() {
    msr::install_launcher(usa_places().start_program);
    const qilin::KnownBuild* game = nullptr;
    for (const qilin::KnownBuild& b : qilin::known_builds())
        if (b.file == "MSR.BIN") game = &b;
    CHECK(game != nullptr);
    if (!game) return;
    for (const uint32_t a : game->replaced) {
        const bool native = rt::native_at(a) != nullptr;
        if (!native) std::fprintf(stderr, "  %08X is replaced in known_builds.cpp but has no native\n", a);
        CHECK(native);
    }
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::restart_frame_rate();  // the game's own rate: each wrapper runs its body once
    rt::Context c;
    // The scenery's and the file reader's (scene.cpp, loading.cpp) do the work themselves and are
    // installed from these places by the program; msr_scene_test and msr_loading_test run them.
    const auto& scene = usa_places().scene;
    const auto& loading = usa_places().loading;
    const uint32_t own_work[] = {scene.points, scene.points_clipped, scene.vertices, scene.strips, scene.indexed, scene.indexed_reversed,
                                 loading.unpack_byte, loading.wait_done, loading.read_ahead, loading.next_sector};
    for (const uint32_t a : own_work) CHECK(std::count(game->wrapped.begin(), game->wrapped.end(), a) == 1);
    for (const uint32_t a : game->wrapped) {
        if (std::count(std::begin(own_work), std::end(own_work), a) != 0) continue;
        g_bodies_run = 0;
        bool wrapper = true;
        try {
            rt::wrapped(c, a, counted_body);
        } catch (const rt::Stop&) {
            wrapper = false;
            std::fprintf(stderr, "  %08X is wrapped in known_builds.cpp but has no wrapper\n", a);
        }
        CHECK(wrapper && g_bodies_run == 1);
    }
    msr::restart_frame_rate();
    rt::g_mem = saved;
}
#endif

// The timeline's pace (picture_time.hpp), times in blanks: even for uneven starts, for a screen
// slower than the rate and for a picture every second blank; and no time lost.
void test_picture_time() {
    const auto even = [](double pace, double uneven, double off) {
        msr::PictureTime time;
        double clock = 0, given = 0, worst = 0;
        for (int k = 1; k <= 600; ++k) {
            const double at = k * pace + (k * 7 % 10) * 0.1 * uneven;
            const double step = time.take(at - clock, 1.0);
            clock = at, given += step;
            if (k > 200) worst = std::max(worst, std::fabs(step - pace));
        }
        return worst < off && std::fabs(given - clock) < pace;
    };
    CHECK(even(1.0, 0.0, 1e-9));
    CHECK(even(1.0, 0.4, 0.04));
    CHECK(even(1.001, 0.4, 0.04));  // 119.88 shown of 120
    CHECK(even(1.2, 0.3, 0.04));    // a 100 Hz screen at 120
    CHECK(even(2.0, 0.4, 0.04));    // a 60 Hz one
    // A picture that comes a blank late moves on by two; a long wait is given whole, never back.
    msr::PictureTime time;
    for (int k = 0; k < 10; ++k) CHECK(time.take(1.0, 1.0) == 1.0);
    CHECK(std::fabs(time.take(2.0, 1.0) - 2.0) < 1e-9);
    CHECK(std::fabs(time.take(30.0, 1.0) - 30.0) < 1e-9);
    CHECK(time.take(1.0, 1.0) > 0.0);
    // Starts that come early and very late in turn (4 ms of 240 a second's blank) are a picture each.
    for (const double late : {0.8, 0.9}) {
        time.restart();
        double worst = 0;
        for (int k = 0; k < 400; ++k) {
            const double step = time.take(k % 2 ? 1.0 - late : 1.0 + late, 1.0);
            if (k > 100) worst = std::max(worst, std::fabs(step - 1.0));
        }
        CHECK(worst < 0.05);
    }
    // A rough patch, whose pictures catch up in a burst, doesn't leave a shorter pace behind.
    time.restart();
    for (const double rough : {1.0, 1.9, 0.1, 1.9, 0.1, 0.05, 0.05}) time.take(rough, 1.0);
    double after = 0;
    for (int k = 0; k < 400; ++k) {
        const double step = time.take(k % 2 ? 0.7 : 1.3, 1.0);
        if (k > 200) after = std::max(after, std::fabs(step - 1.0));
    }
    CHECK(after < 0.05);
    // Pictures that come faster than the screen after all: never far ahead of the clock.
    time.restart();
    double clock = 0, given = 0;
    for (int k = 0; k < 3000; ++k) clock += 0.3, given += time.take(0.3, 1.0);
    CHECK(std::fabs(given - clock) < 2.0 && time.take(0.3, 1.0) == 0.3);
    // The time held (paused), and no blank to go by (unlimited): the clock's.
    CHECK(time.take(0.0, 1.0) == 0.0);
    CHECK(time.take(0.37, 0.0) == 0.37);
}

void test_launcher() {
    std::string program;
    auto args = msr::launcher_arguments("1st_read.bin -DEMO=3 -ZONE=2 -SPEED=0", program);
    CHECK(program == "1ST_READ.BIN");
    CHECK((args == std::vector<std::string>{"-DEMO=-1", "-DEMO=3", "-ZONE=2", "-SPEED=0"}));
    msr::launcher_arguments("\\sg_dpldr.bin", program);
    CHECK(program == "SG_DPLDR.BIN");
    std::vector<uint8_t> block(msr::kArgumentBlockSize, 0xEE);
    CHECK(msr::write_argument_block(block, args));
    const std::string expect = std::string("\\manifest.bin\0-DEMO=-1\0-DEMO=3\0-ZONE=2\0-SPEED=0\0\0\0", 50);
    CHECK(std::equal(expect.begin(), expect.end(), block.begin()));
    CHECK(std::all_of(block.begin() + 50, block.end(), [](uint8_t b) { return b == 0; }));
    CHECK(!msr::write_argument_block(block, {"x"}));                        // too short for the game's count
    CHECK(!msr::write_argument_block(block, {std::string(600, 'a')}));      // doesn't fit
    CHECK(!msr::write_argument_block(block, {std::string("-A\0B", 4)}));   // a NUL would end it early
    // The name alone (14 bytes with its NUL) needs the empty string's NUL and the byte the count
    // reads after it: 16 bytes.
    std::vector<uint8_t> small(16);
    CHECK(msr::write_argument_block(small, {}));
    small.resize(15);
    CHECK(!msr::write_argument_block(small, {}));
    // Separators: any run of spaces, and a leading slash either way.
    args = msr::launcher_arguments("  /1st_read.bin   -ZONE=1  ", program);
    CHECK(program == "1ST_READ.BIN" && (args == std::vector<std::string>{"-DEMO=-1", "-ZONE=1"}));
    args = msr::launcher_arguments("", program);
    CHECK(program.empty() && (args == std::vector<std::string>{"-DEMO=-1"}));
}

// ADX decoding: one mono frame of 32 samples, each error 1 at scale 100.
void test_adx() {
    std::vector<uint8_t> adx = {0x80, 0x00, 0x00, 0x10, 3, 18, 4, 1, 0, 0, 0xAC, 0x44, 0, 0, 0, 32, 0x01, 0xF4, 4, 0};
    adx.resize(0x14, 0);
    // The data starts at the copyright offset (0x10) + 4 = 0x14.
    adx.push_back(0), adx.push_back(100);
    for (int i = 0; i < 16; ++i) adx.push_back(0x11);
    msr::Pcm pcm;
    std::string why;
    CHECK(msr::decode_adx(adx, pcm, why));
    CHECK(pcm.rate == 44100 && pcm.left_right.size() == 64);
    CHECK(pcm.left_right[0] == 100 && pcm.left_right[1] == 100);  // mono, doubled
    CHECK(pcm.left_right[2] > 100);                               // the prediction adds to the next
    const auto saved = pcm.left_right;
    adx[4] = 4;                                                    // the exponential-scale encoding
    CHECK(!msr::decode_adx(adx, pcm, why));
    // More samples than the data holds: the whole frames there are played, not nothing.
    adx[4] = 3, adx[15] = 64;
    pcm = {};
    CHECK(msr::decode_adx(adx, pcm, why));
    CHECK(pcm.rate == 44100 && pcm.left_right == saved);
    adx[12] = adx[13] = adx[14] = adx[15] = 255;
    CHECK(msr::decode_adx(adx, pcm, why));
    CHECK(pcm.left_right == saved);
    // Encrypted (flags 0x08 and 0x09): refused, not played as noise.
    adx[0x13] = 0x08;
    CHECK(!msr::decode_adx(adx, pcm, why) && why.contains("encrypted"));
    adx[0x13] = 0;
    adx[12] = adx[13] = adx[14] = 0; adx[15] = 32;
    adx[2] = adx[3] = 0;
    CHECK(!msr::decode_adx(adx, pcm, why));
    adx[3] = 0x10;
    CHECK(msr::decode_adx(adx, pcm, why) && why.empty());
    adx[9] = 4;  // rate exceeds the playback stream's limit
    CHECK(!msr::decode_adx(adx, pcm, why));
    adx[9] = 0;
    adx[16] = 0xFF;  // high-pass cutoff above Nyquist
    CHECK(!msr::decode_adx(adx, pcm, why));
    adx[16] = 1;
    adx[15] = 0;
    CHECK(!msr::decode_adx(adx, pcm, why) && pcm.left_right == saved);

    // Split reads inside a block and across the next block boundary.
    adx[15] = 64;
    const std::vector<uint8_t> block(adx.begin() + 0x14, adx.end());
    adx.insert(adx.end(), block.begin(), block.end());
    adx.back() = 0x7F;
    CHECK(msr::decode_adx(adx, pcm, why));
    auto stream = msr::AdxDecoder::open(adx, why);
    CHECK(stream.has_value());
    if (stream) {
        std::vector<int16_t> chunked(128);
        CHECK(stream->read(std::span(chunked).first(6)) == 3);
        CHECK(stream->read(std::span(chunked).subspan(6, 62)) == 31);
        CHECK(stream->read(std::span(chunked).subspan(68)) == 30);
        CHECK(stream->remaining() == 0 && chunked == pcm.left_right);
    }

    // A clipped sample: the prediction goes on from the 16-bit value output, not the overshoot.
    // Scale 0x7FFF: the first error (7) far above 32767, the second (-8) far below. From the
    // clipped 32767 the second is below -32768 (clipped there); from the unclipped 229,369 the
    // prediction (about 1.79 times it) would have kept it above 32767.
    std::vector<uint8_t> loud(adx.begin(), adx.begin() + 0x14);
    loud[12] = loud[13] = loud[14] = 0, loud[15] = 32;
    loud.push_back(0x7F), loud.push_back(0xFF), loud.push_back(0x78);
    loud.resize(0x14 + 18, 0);
    CHECK(msr::decode_adx(loud, pcm, why));
    CHECK(pcm.left_right.size() == 64 && pcm.left_right[0] == 32767 && pcm.left_right[2] == -32768);

    // Stereo: a frame is a block for each channel, left first. Errors of 1 at scales 100 and 30;
    // the second sample adds the prediction, 1.7906 times the first at a 500 Hz high-pass and
    // 44,100 a second (CRI's own fixed-point coefficient: 7334 / 4096 = 1.7905).
    std::vector<uint8_t> stereo(adx.begin(), adx.begin() + 0x14);
    stereo[7] = 2, stereo[12] = stereo[13] = stereo[14] = 0, stereo[15] = 32;
    for (const uint8_t scale : {uint8_t{100}, uint8_t{30}}) {
        stereo.push_back(0), stereo.push_back(scale);
        for (int i = 0; i < 16; ++i) stereo.push_back(0x11);
    }
    CHECK(msr::decode_adx(stereo, pcm, why));
    CHECK(pcm.left_right.size() == 64 && pcm.left_right[0] == 100 && pcm.left_right[1] == 30);
    CHECK(pcm.left_right[2] == 279 && pcm.left_right[3] == 84);
    stereo.pop_back();  // the right channel's block one byte short: no whole frame
    CHECK(!msr::decode_adx(stereo, pcm, why));

    // CRI's end-of-stream frame (scale 0x8001) ends the sound there, short of the header's count,
    // instead of being decoded as a full-scale burst.
    std::vector<uint8_t> marked(adx.begin(), adx.begin() + 0x14);
    marked[12] = marked[13] = marked[14] = 0, marked[15] = 64;
    marked.insert(marked.end(), adx.begin() + 0x14, adx.begin() + 0x14 + 18);
    marked.push_back(0x80), marked.push_back(0x01);
    marked.resize(marked.size() + 16, 0x77);
    CHECK(msr::decode_adx(marked, pcm, why));
    CHECK(pcm.left_right.size() == 64 && pcm.left_right[0] == 100);
}

int g_saved_mode = -1;  // what the settings were told: 1 stereo, 0 mono

// Shinobi's language and sound-mode queries, and setting the sound mode.
void test_console() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    msr::install_console_settings(usa_places());
    msr::install_time_zone(usa_places());  // (its wrapper: test_time_zone)
    dreamcast::game::set_console(3, false);  // French, mono
    dreamcast::game::on_sound_mode([](bool stereo) { g_saved_mode = stereo ? 1 : 0; });
    constexpr uint32_t kGetLanguage = 0x8C1304BCu, kGetSound = 0x8C13043Eu, kSetSound = 0x8C130408u;
    constexpr uint32_t kWorkArea = 0x8C151E08u, kOut = 0x8C200000u;
    rt::Context c;
    const auto call = [&](uint32_t native, uint32_t r4) {
        c.r[4] = r4;
        rt::native_at(native)->fn(c);
        return c.r[0];
    };
    // No work area yet: the queries fail and leave 0; a null r4 fails without a store.
    rt::st32(kOut, 0xDEADBEEFu);
    CHECK(call(kGetLanguage, kOut) == 0xFFFFFFFFu && rt::ld32(kOut) == 0);
    CHECK(call(kGetLanguage, 0) == 0xFFFFFFFFu);
    CHECK(call(kSetSound, 0) == 0xFFFFFFFFu && g_saved_mode == -1);
    // With one: the answers, and the boot ROM's copies the queries leave.
    rt::st32(kWorkArea, 0x8C300000u);
    CHECK(call(kGetLanguage, kOut) == 0 && rt::ld32(kOut) == 3 && rt::ld8(0x8C00007Du) == 3);
    CHECK(call(kGetSound, kOut) == 0 && rt::ld32(kOut) == 1 && rt::ld8(0x8C00007Eu) == 1);
    // Setting it: 0 or 1 only, passed on for the settings file.
    CHECK(call(kSetSound, 2) == 0xFFFFFFFFu && g_saved_mode == -1);
    CHECK(call(kSetSound, 0) == 0 && g_saved_mode == 1);
    CHECK(call(kGetSound, kOut) == 0 && rt::ld32(kOut) == 0);
    rt::g_mem = saved;
}

// The frame-rate places by shape (msr/recomp/game_places.cpp): the two setters as the North
// American disc has them, written out as instructions, and the race clock's step; then, with
// QILIN_MSR_BIN naming a copy of that disc's MSR.BIN, the real program against its row and its
// KnownBuild::frame_steps.
void test_game_places() {
    // Little-endian halfwords from 0x8C02D0D0, literals at 0x8C02D120 (blanks), 0x8C02D124 (base),
    // 0x8C02D128 (the refresh's offset from it).
    const uint16_t setters[] = {
        0xD414, 0xE201, 0xD014, 0xF39D, 0xD111, 0x2122, 0xF246, 0x70FC, 0xF233, 0x000B, 0xF427,  // every blank
        0xF39D, 0xF330, 0xD00F, 0xE302, 0xD40D, 0xD20B, 0x2232, 0xF246, 0x70FC, 0xF233, 0x000B, 0xF427,  // every second
        0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
        0x0000, 0x0000, 0x0000, 0x0000,
        0xC2B4, 0x8C1A, 0xDC5C, 0x8C1A, 0xDD04, 0x0000};
    std::vector<uint8_t> image;
    for (const uint16_t h : setters) image.push_back(static_cast<uint8_t>(h)), image.push_back(static_cast<uint8_t>(h >> 8));
    const auto found = msr::find_frame_rate(image, 0x8C02D0D0u);
    CHECK(found && *found == usa_places().frame_rate);
    // A setter dividing by another number than the blanks it stores isn't one.
    std::vector<uint8_t> wrong = image;
    wrong[2] = 0x02;  // mov #2,r2 in the every-blank setter
    CHECK(!msr::find_frame_rate(wrong, 0x8C02D0D0u));
    // The step: mov.l #pictures_per_second,r1; fmov.s @r1,fr2; float fpul,fr3; fdiv fr3,fr2;
    // fdiv fr2,fr15; ftrc fr15,fpul; rts; nop; the literal.
    const uint16_t step[] = {0xD103, 0xF218, 0xF32D, 0xF233, 0xFF23, 0xFF3D, 0x000B, 0x0009, 0xB95C, 0x8C1B};
    std::vector<uint8_t> clock;
    for (const uint16_t h : step) clock.push_back(static_cast<uint8_t>(h)), clock.push_back(static_cast<uint8_t>(h >> 8));
    CHECK(msr::find_frame_steps(clock, 0x8C07E000u, 0x8C1BB95Cu) == std::vector<uint32_t>{0x8C07E00Au});
    CHECK(msr::find_frame_steps(clock, 0x8C07E000u, 0x8C1BB960u).empty());

    const char* path = std::getenv("QILIN_MSR_BIN");
    if (!path || !*path) return;
    std::FILE* f = std::fopen(path, "rb");
    CHECK(f != nullptr);
    if (!f) return;
    std::vector<uint8_t> program;
    for (int ch; (ch = std::fgetc(f)) != EOF;) program.push_back(static_cast<uint8_t>(ch));
    std::fclose(f);
    const auto real = msr::find_frame_rate(program, 0x8C010000u);
    CHECK(real && *real == usa_places().frame_rate);
    const qilin::KnownBuild* game = qilin::known_build(qilin::known_sha256("MSR.BIN", "MK-51012"));
    const auto steps = msr::find_frame_steps(program, 0x8C010000u, usa_places().frame_rate.pictures_per_second);
    CHECK(game && std::ranges::equal(steps, game->frame_steps));
    std::fprintf(stderr, "game places: the real MSR.BIN's setters %08X %08X, %zu steps, by shape\n", real ? real->every_blank : 0,
                 real ? real->every_second_blank : 0, steps.size());
}

// An unchecked build's launcher and settings places by their shape (game_places.cpp), in a
// program of this test's own: the shapes each finder looks for, one function each; then a second
// language query (two that fit: none taken); then, with QILIN_MSR_BIN, the real program, whose
// finds must be the known build's row.
void test_unchecked_places() {
    constexpr uint32_t kBase = 0x8C010000u, kWork = 0x8C151E08u;
    std::vector<uint8_t> image(0x400, 0);
    const auto h = [&](uint32_t at, uint16_t v) {
        image[at - kBase] = static_cast<uint8_t>(v), image[at - kBase + 1] = static_cast<uint8_t>(v >> 8);
    };
    const auto w = [&](uint32_t at, uint32_t v) { h(at, static_cast<uint16_t>(v)), h(at + 2, static_cast<uint16_t>(v >> 16)); };
    // mov.l @(disp,PC),Rn naming the word at `literal`.
    const auto load = [&](uint32_t pc, unsigned rn, uint32_t literal) {
        h(pc, static_cast<uint16_t>(0xD000u | rn << 8 | ((literal - ((pc & ~3u) + 4u)) / 4u)));
    };
    // The start-a-program: pushes, interrupts masked (stc sr; or #0xF0; ldc sr), the two transfer
    // buffers loaded; its pool also names the argument block.
    h(kBase + 0x00, 0x2FE6), h(kBase + 0x02, 0x4F22), h(kBase + 0x04, 0x0002), h(kBase + 0x06, 0xCBF0);
    h(kBase + 0x08, 0x400E), h(kBase + 0x0E, 0x000B), h(kBase + 0x10, 0x0009);
    load(kBase + 0x0A, 12, kBase + 0x20), load(kBase + 0x0C, 10, kBase + 0x24);
    w(kBase + 0x20, 0x8CFE0000u), w(kBase + 0x24, 0x8CFF0000u), w(kBase + 0x28, kBase + 0x200);
    // A query: the work area's pointer read (mov.l @r2,r5 or r3), then the boot ROM's copy's byte
    // read (mov.b @r3,r5) or, setting the sound mode, written (mov.b r4,@r2).
    const auto query = [&](uint32_t at, uint32_t copy, bool store) {
        load(at, 2, at + 0x20), h(at + 2, store ? 0x6322 : 0x6522);
        load(at + 4, store ? 2 : 3, at + 0x24), h(at + 6, store ? 0x2240 : 0x6530);
        h(at + 8, 0x000B), h(at + 10, 0x0009);
        w(at + 0x20, kWork), w(at + 0x24, copy);
    };
    query(kBase + 0x40, 0x8C00007Eu, true);
    query(kBase + 0x80, 0x8C00007Eu, false);
    query(kBase + 0xC0, 0x8C00007Du, false);
    std::memcpy(image.data() + 0x200, "\\manifest.bin", 14);
    const std::array<uint32_t, 4> functions{kBase, kBase + 0x40, kBase + 0x80, kBase + 0xC0};
    msr::GamePlaces found = msr::find_unchecked_places(image, kBase, functions);
    CHECK(found.start_program == kBase && found.argument_block == kBase + 0x200);
    CHECK(found.set_sound_mode == kBase + 0x40 && found.get_sound_mode == kBase + 0x80 && found.get_language == kBase + 0xC0);
    CHECK(found.settings_work_area == kWork);
    const std::vector<uint32_t> replaced{kBase, kBase + 0x40, kBase + 0x80, kBase + 0xC0};
    CHECK(msr::unchecked_replaced(found) == replaced);
    // qilin lift --unchecked reaches the same through the hook known_builds.cpp registers.
    CHECK(qilin::g_find_unchecked_parts && qilin::g_find_unchecked_parts(image, kBase, functions).replaced == replaced);
    // (And nothing else of the port: none of its other functions is in this program.)
    const msr::UncheckedParts little = msr::find_unchecked_parts(image, kBase, functions);
    CHECK(little.wrapped.empty() && little.idle.empty() && little.frame_steps.empty() && little.extra_entries.empty());
    CHECK(little.functions_matched == 0 && little.functions_known > 100 && little.missing.size() == 6);
    // Without its argument block (a second literal naming it), the launcher isn't replaced.
    std::vector<uint8_t> two_names = image;
    two_names[0x2C] = image[0x28], two_names[0x2D] = image[0x29], two_names[0x2E] = image[0x2A], two_names[0x2F] = image[0x2B];
    found = msr::find_unchecked_places(two_names, kBase, functions);
    CHECK(found.argument_block == 0 && found.start_program == kBase);
    CHECK(msr::unchecked_replaced(found) == std::vector<uint32_t>(replaced.begin() + 1, replaced.end()));
    // A second language query: which is the library's isn't known, so no settings query is taken.
    query(kBase + 0x100, 0x8C00007Du, false);
    const std::array<uint32_t, 5> more{kBase, kBase + 0x40, kBase + 0x80, kBase + 0xC0, kBase + 0x100};
    found = msr::find_unchecked_places(image, kBase, more);
    CHECK(found.settings_work_area == 0 && found.get_language == 0 && found.get_sound_mode == 0 && found.set_sound_mode == 0);
    CHECK(found.start_program == kBase);

    const char* path = std::getenv("QILIN_MSR_BIN");
    if (!path || !*path) return;
    const auto boot = qilin::BootFile::load(path);
    CHECK(boot.has_value());
    if (!boot) return;
    qilin::Cfg cfg(*boot);
    cfg.run();
    std::vector<uint32_t> starts;
    for (const auto& entry : cfg.functions()) starts.push_back(entry.first);
    const msr::GamePlaces real = msr::find_unchecked_places(boot->file_image(), qilin::kBootFileAddress, starts);
    const msr::GamePlaces& usa = usa_places();
    CHECK(real.start_program == usa.start_program && real.argument_block == usa.argument_block);
    CHECK(real.settings_work_area == usa.settings_work_area && real.get_language == usa.get_language &&
          real.get_sound_mode == usa.get_sound_mode && real.set_sound_mode == usa.set_sound_mode);
    std::fprintf(stderr, "unchecked places: the real MSR.BIN's start-a-program %08X, argument block %08X, settings %08X, by shape\n",
                 real.start_program, real.argument_block, real.settings_work_area);
}

// Functions known by what they do (msr/recomp/signatures.hpp), in programs of this test's own.
struct SmallProgram {
    static constexpr uint32_t kBase = 0x8C010000u;
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x400, 0);
    void h(uint32_t at, std::initializer_list<uint16_t> code) {
        for (const uint16_t v : code) bytes[at] = static_cast<uint8_t>(v), bytes[at + 1] = static_cast<uint8_t>(v >> 8), at += 2;
    }
    void w(uint32_t at, uint32_t v) { h(at, {static_cast<uint16_t>(v), static_cast<uint16_t>(v >> 16)}); }
    // mov.l Ra,@-r15; mov.l <object>,Ra; mov.l <number>,Rb; mov.l @(8,Ra),r0; tst r0,r0; bt over;
    // bsr <callee>; mov r0,r4; over: mov.l Rb,@(12,Ra); rts; mov.l @r15+,Ra: 11 instructions.
    void object_step(uint32_t at, unsigned a, unsigned b, uint32_t object, uint32_t number, uint32_t callee, unsigned offset = 2, uint32_t pool = 0x20) {
        const auto lit = [&](uint32_t pc, uint32_t to) { return static_cast<uint16_t>((to - ((pc & ~3u) + 4)) / 4); };
        h(at, {static_cast<uint16_t>(0x2F06 | a << 4), static_cast<uint16_t>(0xD000 | a << 8 | lit(at + 2, at + pool)),
               static_cast<uint16_t>(0xD000 | b << 8 | lit(at + 4, at + pool + 4)), static_cast<uint16_t>(0x5000 | a << 4 | offset), 0x2008, 0x8901,
               static_cast<uint16_t>(0xB000 | (((callee - (at + 12) - 4) / 2) & 0xFFF)), 0x6403, static_cast<uint16_t>(0x1003 | a << 8 | b << 4),
               0x000B, static_cast<uint16_t>(0x60F6 | a << 8)});
        w(at + pool, object), w(at + pool + 4, number);
    }
    msr::Signature of(uint32_t at, std::span<const uint32_t> functions = {}) const { return msr::signature(bytes, kBase, kBase + at, functions); }
};
void test_signatures() {
    constexpr uint32_t kBase = SmallProgram::kBase;
    SmallProgram one;
    one.object_step(0x40, 14, 3, 0x8C500000u, 0x42700000u, 0x200);
    const msr::Signature s = one.of(0x40);
    CHECK(s.hash && s.insns.size() == 11 && !s.has_switch);
    CHECK((s.refs == std::vector<uint32_t>{0x8C500000u, kBase + 0x200}));  // (the number isn't an address)
    // Elsewhere, its object and the function it calls elsewhere, its literals further off: the same.
    SmallProgram other;
    other.object_step(0x104, 14, 3, 0x8C612340u, 0x42700000u, 0x300, 2, 0x40);
    CHECK(other.of(0x104).hash == s.hash && other.of(0x104).exact == s.exact);
    CHECK((other.of(0x104).refs == std::vector<uint32_t>{0x8C612340u, kBase + 0x300}));
    // With other registers of the same kinds: the same, but not exactly.
    SmallProgram renamed;
    renamed.object_step(0x40, 9, 1, 0x8C500000u, 0x42700000u, 0x200);
    CHECK(renamed.of(0x40).hash == s.hash && renamed.of(0x40).exact != s.exact);
    // Another number (50 for 60), another field, another order of the same: not the same function.
    SmallProgram pal;
    pal.object_step(0x40, 14, 3, 0x8C500000u, 0x42480000u, 0x200);
    CHECK(pal.of(0x40).hash && pal.of(0x40).hash != s.hash);
    SmallProgram field;
    field.object_step(0x40, 14, 3, 0x8C500000u, 0x42700000u, 0x200, 3);
    CHECK(field.of(0x40).hash && field.of(0x40).hash != s.hash);
    // An argument's register isn't the compiler's choice.
    SmallProgram argument = one;
    argument.h(0x40 + 14, {0x6503});
    CHECK(argument.of(0x40).hash != s.hash);
    // Running out of the program: no signature.
    CHECK(one.of(0x3FE).hash == 0);

    // The places it gives away, in another program: once found, twice (none), and two that disagree.
    const msr::AnchorPlace places[] = {{0, false, 0x8C500000u}, {1, false, 0x8C010200u}, {5, true, 0x8C01004Au}};
    const msr::Anchor anchors[] = {{0x8C010040u, s.hash, s.exact, places}};
    const std::vector<uint32_t> functions{kBase + 0x104, kBase + 0x300};
    other.h(0x300, {0x000B, 0x0009});
    const msr::Correspondence there(other.bytes, kBase, functions, anchors);
    CHECK(there.matched() == 1 && there.at(0x8C010040u) == kBase + 0x104 && there.function(0x8C010040u, true) == kBase + 0x104);
    CHECK(there.at(0x8C500000u) == 0x8C612340u && there.at(0x8C010200u) == kBase + 0x300 && there.at(0x8C01004Au) == kBase + 0x10E);
    CHECK(there.at(0x8C500004u) == 0 && there.function(0x8C010200u) == 0);
    SmallProgram twice = other;
    twice.object_step(0x180, 14, 3, 0x8C612340u, 0x42700000u, 0x300);
    const std::vector<uint32_t> three{kBase + 0x104, kBase + 0x180, kBase + 0x300};
    const msr::Correspondence unsure(twice.bytes, kBase, three, anchors);
    CHECK(unsure.matched() == 0 && unsure.at(0x8C010040u) == 0 && unsure.at(0x8C500000u) == 0);
    SmallProgram differ = other;
    differ.object_step(0x180, 14, 3, 0x8C700000u, 0x42480000u, 0x300);
    const msr::Anchor both[] = {anchors[0], {0x8C010080u, pal.of(0x40).hash, pal.of(0x40).exact, std::span(places).first(1)}};
    const msr::Correspondence split(differ.bytes, kBase, three, both);
    CHECK(split.matched() == 2 && split.at(0x8C500000u) == 0 && split.at(0x8C010200u) == kBase + 0x300);

    // A task by its name.
    SmallProgram tasks;
    const std::vector<uint32_t> task_functions{kBase + 0x10, kBase + 0x20, kBase + 0x30};
    std::memcpy(tasks.bytes.data() + 0x100, "BIRDS", 6), std::memcpy(tasks.bytes.data() + 0x110, "SEABIRDS", 9);
    const auto record = [&](uint32_t at, uint32_t draw, uint32_t frame, uint32_t name) {
        tasks.w(at, kBase + 0x10), tasks.w(at + 4, draw), tasks.w(at + 8, frame), tasks.w(at + 12, 0), tasks.w(at + 16, name), tasks.w(at + 20, 5);
    };
    record(0x200, kBase + 0x20, kBase + 0x30, kBase + 0x100);
    record(0x218, kBase + 0x20, kBase + 0x20, kBase + 0x113);  // (the end of a longer name)
    record(0x230, kBase + 0x20, 0, kBase + 0x100);              // (no function for each picture)
    const auto birds = msr::find_task(tasks.bytes, kBase, "BIRDS", task_functions);
    CHECK(birds && (*birds == msr::TaskPlaces{kBase + 0x10, kBase + 0x20, kBase + 0x30, 0}));
    CHECK(!msr::find_task(tasks.bytes, kBase, "PLANE", task_functions));
    record(0x248, kBase + 0x20, kBase + 0x10, kBase + 0x100);  // two that differ
    CHECK(!msr::find_task(tasks.bytes, kBase, "BIRDS", task_functions));

    // The table that ships: every place of the known build's row is named in it, but the refresh,
    // which is found with the setters.
    std::vector<uint32_t> named;
    for (const msr::Anchor& a : msr::anchors()) {
        named.push_back(a.known);
        for (const msr::AnchorPlace& p : a.places) named.push_back(p.known);
    }
    std::ranges::sort(named);
    msr::GamePlaces row = usa_places();
    unsigned unnamed = 0;
    msr::each_place(row, [&](uint32_t& at) { unnamed += at && at != usa_places().frame_rate.refresh && !std::ranges::binary_search(named, at); });
    CHECK(unnamed == 0);
}

// Every part of the port in a program the port doesn't know: with QILIN_MSR_BIN, the North
// American program itself (its own row), the same moved about (moved_program.hpp: its row, moved),
// one with functions changed (only their parts left out) and data that is no such program (none).
// QILIN_MSR_MOVED=<file>: the moved program written there, to lift and run.
void test_unchecked_parts() {
    const char* path = std::getenv("QILIN_MSR_BIN");
    if (!path || !*path) return;
    constexpr uint32_t kBase = qilin::kBootFileAddress;
    const auto boot = qilin::BootFile::load(path);
    CHECK(boot.has_value());
    if (!boot) return;
    qilin::Cfg cfg(*boot);
    cfg.run();
    std::vector<uint32_t> functions;
    for (const auto& entry : cfg.functions()) functions.push_back(entry.first);
    const std::vector<uint8_t> program(boot->file_image().begin(), boot->file_image().end());
    const qilin::KnownBuild& game = *qilin::known_build(usa_places().sha256);
    const auto is_known = [&](msr::UncheckedParts parts, auto moved) {
        msr::GamePlaces row = usa_places();
        msr::each_place(row, [&](uint32_t& at) { at = at ? moved(at) : 0; });
        parts.places.sha256 = row.sha256;
        const auto list = [&](std::span<const uint32_t> known, const std::vector<uint32_t>& found) {
            std::vector<uint32_t> want;
            for (const uint32_t a : known) want.push_back(moved(a));
            std::ranges::sort(want);
            return want == found;
        };
        return parts.places == row && parts.missing.empty() && parts.setjmp == moved(game.setjmp) && list(game.replaced, parts.replaced) &&
               list(game.wrapped, parts.wrapped) && list(game.idle, parts.idle) && list(game.frame_steps, parts.frame_steps) &&
               list(game.extra_entries, parts.extra_entries);
    };
    CHECK(is_known(msr::find_unchecked_parts(program, kBase, functions), [](uint32_t a) { return a; }));

    const std::map<uint32_t, uint32_t> gaps{{0x8C011000u, 64},  {0x8C02C000u, 96}, {0x8C03C100u, 32}, {0x8C04B000u, 160},
                                            {0x8C090000u, 1024}, {0x8C0DE000u, 32}, {0x8C0F0000u, 64}};
    const uint32_t swapped[] = {usa_places().race.birds_draw, usa_places().race.car_update, 0x8C092B26u};
    const msr::tests::MovedProgram moved = msr::tests::move_program(program, kBase, functions, gaps, swapped);
    CHECK(moved.places.size() == gaps.size() && moved.bytes != program);
    CHECK(is_known(msr::find_unchecked_parts(moved.bytes, kBase, moved.functions), [&](uint32_t a) { return moved.moved(a); }));
    if (const char* to = std::getenv("QILIN_MSR_MOVED"); to && *to) {
        std::FILE* f = std::fopen(to, "wb");
        CHECK(f && std::fwrite(moved.bytes.data(), 1, moved.bytes.size(), f) == moved.bytes.size());
        if (f) std::fclose(f);
    }

    // One function changed (its first instruction's register, an argument's): what goes by it is left
    // out, and nothing else.
    const auto changed = [&](uint32_t function) {
        std::vector<uint8_t> bytes = program;
        for (const uint32_t pc : msr::signature(program, kBase, function, functions).insns) {
            uint8_t* const at = bytes.data() + (pc - kBase);
            if ((at[1] & 0xF0) != 0xE0) continue;  // a mov #imm,Rn: another number
            at[0] ^= 1;
            break;
        }
        CHECK(bytes != program);
        return msr::find_unchecked_parts(bytes, kBase, functions);
    };
    const auto& race = usa_places().race;
    msr::UncheckedParts parts = changed(race.birds);  // the birds' own step: known by its name, moved a step at a time
    CHECK(parts.missing.size() == 1 && parts.places.race.birds == race.birds && !parts.places.race.flock_list && !parts.places.race.birds_draw);
    CHECK(parts.places.race.task_runner && parts.places.race.train_list == race.train_list && parts.wrapped.size() == game.wrapped.size() - 1);
    parts = changed(race.car_update);  // the cars' physics: no other frame rate, all else as it was
    CHECK(parts.missing.size() == 1 && parts.places.race == msr::RacePlaces{} && parts.frame_steps.empty() && parts.places.view == usa_places().view);
    CHECK(parts.places.scene == usa_places().scene && parts.places.loading == usa_places().loading && parts.places.camera_draw);
    CHECK(!std::ranges::contains(parts.replaced, usa_places().frame_rate.every_blank));
    parts = changed(0x8C092F1Cu);  // what sets the view up: no wide picture
    CHECK(parts.missing.size() == 1 && !parts.places.view && !parts.places.copy_projection && parts.places.race == race);
    parts = changed(usa_places().loading.next_sector);
    CHECK(parts.missing.size() == 1 && !parts.places.loading.next_sector && parts.places.loading.unpack_byte);

    // Not the game: the program backwards, and its halves the wrong way round.
    std::vector<uint8_t> backwards(program.rbegin(), program.rend());
    parts = msr::find_unchecked_parts(backwards, kBase, functions);
    CHECK(parts.functions_matched == 0 && parts.wrapped.empty() && parts.replaced.empty());
    std::fprintf(stderr, "unchecked parts: every place of the real MSR.BIN found, moved and not\n");
}

// Time Zone Select's zone: the computer's offset to the nearest hour, within the list's.
unsigned g_zone_bodies = 0;
void zone_body(rt::Context&) { ++g_zone_bodies; }
void test_time_zone() {
    const auto zone = [](int local_day, int local_hour, int local_min, int utc_day, int utc_hour, int utc_year_offset = 0) {
        std::tm local{}, utc{};
        local.tm_year = 100, utc.tm_year = 100 - utc_year_offset;
        local.tm_yday = local_day, local.tm_hour = local_hour, local.tm_min = local_min;
        utc.tm_yday = utc_day, utc.tm_hour = utc_hour;
        return msr::time_zone_hours(local, utc);
    };
    CHECK(zone(10, 12, 0, 10, 12) == 0);
    CHECK(zone(10, 4, 0, 10, 12) == -8);        // Pacific
    CHECK(zone(10, 13, 0, 10, 12) == 1);        // Paris, winter
    CHECK(zone(10, 17, 30, 10, 12) == 6);       // India, +5:30: the list's "Almaty, Dhaka, Colombo"
    CHECK(zone(10, 17, 45, 10, 12) == 6);       // Nepal, +5:45
    CHECK(zone(10, 8, 30, 10, 12) == -3);       // Newfoundland, -3:30
    CHECK(zone(11, 2, 0, 10, 22) == 4);         // the next day
    CHECK(zone(10, 22, 0, 11, 2) == -4);        // the day before
    CHECK(zone(0, 1, 0, 364, 23, 1) == 2);      // into a new year
    CHECK(zone(11, 2, 0, 10, 12) == 12);        // +14 (Kiribati): the list's last, +12
    CHECK(zone(10, 0, 0, 10, 12) == -11);       // -12: the list's first, -11

    // The wrapper: the first opening after a start writes the computer's zone (not under
    // QILIN_CLOCK), a later one leaves the player's choice, a restart offers it again.
    const char* fixed_clock = std::getenv("QILIN_CLOCK");
    if (fixed_clock && *fixed_clock) return;
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    const msr::GamePlaces& usa = usa_places();
    rt::Context c;
    const std::time_t now = std::time(nullptr);
    std::tm local{}, utc{};
#if defined(_WIN32)
    CHECK(localtime_s(&local, &now) == 0 && gmtime_s(&utc, &now) == 0);
#else
    CHECK(localtime_r(&now, &local) != nullptr && gmtime_r(&now, &utc) != nullptr);
#endif
    const int expected = msr::time_zone_hours(local, utc);
    g_zone_bodies = 0;
    rt::st32(usa.time_zone, static_cast<uint32_t>(-8));
    rt::wrapped(c, usa.time_zone_select, zone_body);
    CHECK(g_zone_bodies == 1 && static_cast<int32_t>(rt::ld32(usa.time_zone)) == expected);
    rt::st32(usa.time_zone, 3u);
    rt::wrapped(c, usa.time_zone_select, zone_body);
    CHECK(g_zone_bodies == 2 && rt::ld32(usa.time_zone) == 3u);
    msr::restart_time_zone();
    rt::st32(usa.time_zone, static_cast<uint32_t>(-8));
    rt::wrapped(c, usa.time_zone_select, zone_body);
    CHECK(static_cast<int32_t>(rt::ld32(usa.time_zone)) == expected);
    msr::restart_time_zone();  // as the game build starts
    rt::g_mem = saved;
}

#ifdef QILIN_TEST_WIDESCREEN
// Widescreen (game.cpp): the camera's view widened from the game's own values each picture, never
// from the ones written before (widened twice over), and a value the game sets again widened anew.
unsigned g_projection_copies = 0, g_multiplies = 0;
void copy_projection_native(rt::Context&) { ++g_projection_copies; }
void multiply_native(rt::Context&) { ++g_multiplies; }
void test_widescreen() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    uint8_t* const saved = rt::g_mem;
    rt::g_mem = memory.base();
    const msr::GamePlaces& usa = usa_places();
    const std::array<rt::Provided, 2> natives{{{usa.copy_projection, "test: copy the projection", copy_projection_native},
                                               {usa.multiply, "test: the projection times the camera", multiply_native}}};
    rt::provide(natives);
    msr::use_game_places(&usa);
    msr::restart_widescreen();
    const uint32_t scale_at = usa.view + 0x1DCu, d_at = usa.view + 0x2Cu, x_at = usa.view + 0x34u;
    const float d = 960.0f / std::sqrt(960.0f * 960.0f + 320.0f * 320.0f), x = 320.0f / std::sqrt(960.0f * 960.0f + 320.0f * 320.0f);
    rt::st32(scale_at, rt::b32(2.0f)), rt::st32(d_at, rt::b32(d)), rt::st32(x_at, rt::b32(x));
    rt::Context c;
    c.fpscr = 0x00040000u;
    // 4:3: nothing changes.
    dreamcast::game::widen_to(1.0f);
    msr::widen_view(c);
    CHECK(rt::ld32(scale_at) == rt::b32(2.0f) && rt::ld32(d_at) == rt::b32(d) && g_multiplies == 0);
    CHECK(dreamcast::game::widening() == 1.0f);
    // 16:9 (4/3 wider): the x scale divided, the sides' plane opened out, the product made again.
    dreamcast::game::widen_to(4.0f / 3.0f);
    msr::widen_view(c);
    const uint32_t scale = rt::ld32(scale_at), plane_d = rt::ld32(d_at), plane_x = rt::ld32(x_at);
    CHECK(scale == rt::b32(2.0f / (4.0f / 3.0f)) && g_projection_copies == 1 && g_multiplies == 1);
    CHECK(std::fabs(rt::f32(plane_x) / rt::f32(plane_d) - (1.0f / 3.0f) * (4.0f / 3.0f)) < 1e-6f);
    CHECK(dreamcast::game::widening() == 4.0f / 3.0f);
    // The next picture, the game's values untouched: the same, not widened again.
    msr::widen_view(c);
    CHECK(rt::ld32(scale_at) == scale && rt::ld32(d_at) == plane_d && rt::ld32(x_at) == plane_x && g_multiplies == 1);
    // The game sets its projection again (every picture): widened from the new value.
    rt::st32(scale_at, rt::b32(3.0f));
    msr::widen_view(c);
    CHECK(rt::ld32(scale_at) == rt::b32(3.0f / (4.0f / 3.0f)) && g_multiplies == 2);
    // Back to 4:3: the game's own values again.
    dreamcast::game::widen_to(1.0f);
    msr::widen_view(c);
    CHECK(rt::ld32(scale_at) == rt::b32(3.0f) && rt::ld32(d_at) == rt::b32(d) && rt::ld32(x_at) == rt::b32(x));
    // The far limit and its screen-size thresholds track the current camera.
    const uint32_t far_at = usa.view + 0x4Cu, pass_at = usa.view + 0x50u, size_at = usa.view + 0x44u;
    rt::st32(far_at, rt::b32(18000.0f));
    rt::st32(pass_at, rt::b32(9000.0f));
    rt::st32(size_at, rt::b32(0.125f));
    msr::extend_draw_distance(16);
    msr::extend_draw_distance(16);
    CHECK(rt::f32(rt::ld32(far_at)) == 288000.0f && rt::f32(rt::ld32(pass_at)) == 144000.0f);
    CHECK(rt::f32(rt::ld32(size_at)) == 0.125f / 16.0f);
    msr::extend_draw_distance(1);
    CHECK(rt::f32(rt::ld32(far_at)) == 18000.0f && rt::f32(rt::ld32(pass_at)) == 9000.0f);
    CHECK(rt::f32(rt::ld32(size_at)) == 0.125f);
    // No camera for a few renders (a menu): drawn at 4:3.
    dreamcast::game::widen_to(4.0f / 3.0f);
    msr::widen_view(c);
    for (int i = 0; i < 4; ++i) dreamcast::game::widening();
    CHECK(dreamcast::game::widening() == 1.0f);
    // The HUD's parts of a wide picture: the whole screen with one view (or a second inside it); each
    // player's half with the screen split, either way; a picture later with one view, the whole again.
    dreamcast::ta::Scene scene;
    const auto view_at = [&](float cx, float cy) {
        rt::st32(usa.view + 0x10u, rt::b32(cx)), rt::st32(usa.view + 0x14u, rt::b32(cy));
        msr::widen_view(c);
    };
    const auto next_picture = [&](uint32_t base) { dreamcast::set_pvr_register(0x005F8128u, base), dreamcast::set_pvr_register(0x005F8020u, base); };
    using Rect = dreamcast::hud::Rect;
    const auto parts = [&] {
        dreamcast::game::widening();
        const auto v = dreamcast::game::hud_viewports(scene);
        return std::vector<Rect>(v.player.begin(), v.player.begin() + v.count);
    };
    const std::vector<Rect> whole{{0, 0, 640, 480}};
    next_picture(0x100000u), view_at(320, 240);
    CHECK(parts() == whole);
    next_picture(0x200000u), view_at(320, 120), view_at(320, 360);
    CHECK((parts() == std::vector<Rect>{{0, 0, 640, 240}, {0, 240, 640, 240}}));
    next_picture(0x100000u), view_at(160, 240), view_at(480, 240);
    CHECK((parts() == std::vector<Rect>{{0, 0, 320, 480}, {320, 0, 320, 480}}));
    next_picture(0x200000u), view_at(320, 240), view_at(320, 60);
    CHECK(parts() == whole);
    next_picture(0x100000u), view_at(320, 240);
    CHECK(parts() == whole);
    msr::restart_widescreen();
    msr::use_game_places(nullptr);
    rt::g_mem = saved;
}
#endif

// The intro's last notes (movie_end.hpp), through an output that plays what it was given by a clock of the test's: all
// heard, in the time they take, also when the game stood still meanwhile (another window in front).
void test_movie_end() {
    constexpr double kRate = 1000, kTarget = 0.1;
    struct Heard {
        size_t given;
        double played, took;
    };
    const auto play = [&](size_t left, size_t stream, double paused_at, double paused_for, double skip_at) {
        double clock = 50, played = 10 * kRate;
        size_t given = size_t((10 + kTarget) * kRate);
        const size_t end = given + stream;
        const auto pass = [&](double time) { clock += time, played = std::min(double(given), played + time * kRate); };
        msr::play_end(10, kRate, kTarget, given, given + left, [&] { return clock; },
                      [&](size_t until) { return given = std::max(given, std::min(until, end)); },
                      [&] {
                          pass(0.01);
                          if (clock - 50 >= paused_at) pass(paused_for), paused_at = 1e9;
                          return clock - 50 < skip_at;
                      });
        return Heard{given, played, clock - 50};
    };
    const auto all = [&](const Heard& h, size_t left, double took) {
        const double last = 10.1 * kRate + double(left);
        return double(h.given) == last && std::fabs(h.played - last) < 0.5 && std::fabs(h.took - took) < 0.05;
    };
    CHECK(all(play(2000, 9000, 1e9, 0, 1e9), 2000, 2.1));
    CHECK(all(play(2000, 9000, 0.5, 7, 1e9), 2000, 9.0));   // (the 0.1 s given ahead are played meanwhile)
    CHECK(all(play(2000, 9000, 2.05, 7, 1e9), 2000, 9.05));  // all given already
    CHECK(all(play(0, 9000, 1e9, 0, 1e9), 0, 0.1));
    CHECK(all(play(2000, 700, 1e9, 0, 1e9), 700, 0.8));  // a stream shorter than it says
    CHECK(play(2000, 9000, 1e9, 0, 0.3).took < 0.32);   // skipped
}

void test_game() {
#ifdef QILIN_TEST_WIDESCREEN
    test_widescreen();
#endif
#ifdef QILIN_TEST_FRAME_RATE
    msr::install_frame_rate(usa_places());
    test_frame_rate_restart();
    test_frame_rate_moved_car(120);
    test_frame_rate_moved_car(144);
    test_frame_rate_race_setup();
    test_frame_rate_console_blank();
    test_frame_rate_split_screen_fade();
    test_scenery_interpolation();
    test_frame_rate_choices();
    test_timeline_even(60, 0);
    test_timeline_even(dreamcast::kFrameRateUnlimited, 60.0);
    test_camera_easing();
    test_camera_velocity_between_steps();
#endif
    test_game_places();
    test_launcher();
    test_picture_time();
    test_movie_end();
    test_adx();
    test_console();
    test_unchecked_places();
    test_signatures();
    test_unchecked_parts();
    test_time_zone();
#ifdef QILIN_TEST_FRAME_RATE
    test_port_tables();  // after test_console and install_frame_rate: every native installed
#endif
}
