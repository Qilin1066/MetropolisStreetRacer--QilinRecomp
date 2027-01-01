// The game's frame rate (docs/runtime.md, "Frame rate").
//
// The game draws a picture every vertical blank in its menus and every second one in a race. Two
// setters choose (called through a table of the game's): 0x8C02D0D0 for every blank, 0x8C02D0E6
// for every second one. Each stores the blanks a picture at 0x8C1AC2B4, which the game's wait for
// the next picture goes by, and the pictures a second at 0x8C1BB95C: the display's refresh, the
// float at 0x8C1BB960 (60.0), divided by the blanks. Both are native: they keep what the game
// asked for, and in a race the player's choice (frame_rate: a number, the display's refresh, or
// unlimited) sets the vertical blank's rate (dreamcast::set_blank_rate), a picture every blank,
// and that float. The menus keep the game's own rate.
//
// The game's timing reads that float in about 80 places, so a race drawn at any rate runs at the
// same speed. Its race clock is an exception: a whole number of milliseconds a picture,
// trunc(1000 / pictures a second), 33 at 30 a second but 16 at 60, which would run the clock 4%
// slow. Those steps are lifted as rt::frame_step (KnownBuild::frame_steps), told here what share
// of one of the game's pictures each of the port's is (rt::g_frame_share), so the clock keeps the
// game's sums.
//
// The cars' physics is the other exception. It keeps velocities per picture and is stepped in
// pictures: its suspension puts the wheels back on the road a fraction of the way a picture, its
// engine and tyres smooth and clamp per picture, and the race's world step works out each car's
// velocity from how far it moved since the last picture. Stepped more often it drives differently
// (the cars pulled away faster at 60), and no rescaling of its constants makes a solver like that
// match. So it runs as the game ran it: the world step (0x8C03BAD4, a task once a picture: every
// car's step, their collisions) at the game's frame rate, from exactly the state it would have
// had, as often as the game ran it (30 a second): each time the time shown passes the last state
// it worked out, a little early, so that every picture shows each car where it is at that moment,
// between its last two states. What reads a car between (the camera, the renderer, the race's
// progress) sees it there. A car's per-picture values (its velocity, rotation and wheel spins)
// are kept in the port's units outside the world step, as the rest of the game reads them (the
// speedometer, the camera, the sound), and put back in the game's for it.
//
// The choice can change at any vertical blank (the settings menu); the game's values are then
// written again.
//
// Runtime code: no std::format.
#include "frame_rate.hpp"
#include "game_places.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <string>

#include "clock.hpp"
#include "game.hpp"
#include "guest.hpp"
#include "interrupts.hpp"
#include "path.hpp"
#include "picture_time.hpp"
#include "settings.hpp"
#include "system.hpp"

namespace msr {

namespace rt = qilin::rt;

namespace {

// The build's places (game_places.hpp, msr/recomp/known_builds.cpp): the blanks a picture, the
// pictures a second (float) and the display's refresh (float) as the game keeps them.
uint32_t g_blanks_per_picture = 0, g_pictures_per_second = 0, g_refresh = 0;
// The refresh the program starts with (60.0 on the North American disc; 50.0 would be a PAL
// build's 50 Hz): the vertical blanks' rate before the game asks for one, and after a restart.
double g_own_refresh = 60.0;
constexpr double kMaxRate = dreamcast::kFrameRateMax;
// Slower than half the game's refresh isn't a rate to draw a race at (30 at 60 Hz, 25 at 50).
double min_rate() { return g_own_refresh / 2; }

// What of the race goes by pictures (RacePlaces: the build's). Empty where the build's weren't
// found: the game then keeps its own rate, and nothing here is installed.
RacePlaces g_race;

uint32_t g_asked = 0;  // the blanks a picture the game last asked for (0: it hasn't yet)
unsigned g_rate = dreamcast::kFrameRateOriginal;  // the player's choice (Settings::frame_rate)
double g_display_hz = 0;                          // the display's refresh, for kFrameRateDisplay; unlimited: where vsync waits for it
// The choice changed (set_frame_rate, from the vertical blank, which comes at any of the lifted
// code's polls: inside a game step, at_game_rate's float and share in force): stored at the next
// task runner, between the game's pictures.
bool g_choice_changed = false;
double g_unlimited_rate = 0;                      // unlimited: the rate the last picture went at (0: none yet)

float refresh() { return rt::f32(rt::ld32(g_refresh)); }
float game_rate() { return refresh() / static_cast<float>(g_asked); }

bool goes_by_display(unsigned rate) { return rate == dreamcast::kFrameRateDisplay || rate == dreamcast::kFrameRateUnlimited; }

// The port's pictures a second in a race, or 0 for the game's own.
double chosen_rate() {
    switch (g_rate) {
    case dreamcast::kFrameRateOriginal: return 0;
    // A display refresh unknown or slower than that: the game's own refresh (60 at 60 Hz).
    case dreamcast::kFrameRateDisplay: return g_display_hz >= min_rate() ? g_display_hz : refresh();
    case dreamcast::kFrameRateUnlimited: return g_unlimited_rate > 0 ? g_unlimited_rate : refresh();
    default: return g_rate;
    }
}

void set_rate(float pictures_per_second) {
    rt::st32(g_pictures_per_second, rt::b32(pictures_per_second));
    rt::g_frame_share = game_rate() / pictures_per_second;
}

// The least time from picture to picture, in the game's pictures (0: none): a vertical blank;
// unlimited, whose blanks don't hold it, the screen's refresh where vsync waits for it.
double least_period() {
    if (g_rate == dreamcast::kFrameRateUnlimited) return g_display_hz > 0 ? game_rate() / g_display_hz : 0.0;
    return game_rate() / chosen_rate();
}

uint64_t g_stores = 0;  // store()s so far: at_game_rate keeps one made inside its body
void store() {
    ++g_stores;
    if (!(refresh() > 0.0f)) rt::fatal("the game's display refresh (0x%08X) is %g", g_refresh, double(refresh()));
    const double rate = g_asked >= 2 ? chosen_rate() : 0;
    if (rate > game_rate()) {  // a race drawn faster than the game's own rate: a picture every blank
        rt::st32(g_blanks_per_picture, 1);
        dreamcast::set_blank_rate(g_rate == dreamcast::kFrameRateUnlimited ? 0.0 : rate);
        set_rate(static_cast<float>(rate));
        return;
    }
    rt::st32(g_blanks_per_picture, g_asked);
    dreamcast::set_blank_rate(refresh());
    rt::st32(g_pictures_per_second, rt::b32(game_rate()));
    rt::g_frame_share = 1.0;
}

void ask(uint32_t blanks) {
    g_asked = blanks;
    store();
}


void every_blank(rt::Context&) { ask(1); }
void every_second_blank(rt::Context&) { ask(2); }

// The game's timeline while it's drawn faster than it asked: in its own pictures, moved on once a
// picture by the task runner (0x8C02CBBC, which runs the game's tasks in order once a picture) by
// the guest time since the last, at most one of the game's pictures (a slower picture slows the
// game, as the original's did, rather than catching up). The game's pictures that fall due in a
// picture (whole ones passed) are how many times the tasks kept at the game's rate run in it.
double g_time = 0;        // in the game's pictures (exact enough as a double for far longer than any session)
unsigned g_due = 0;       // the game's pictures due in this picture
uint64_t g_frame_ns = 0;  // when the last picture began (guest time)
PictureTime g_picture_time;  // what each picture stands for, evened out

double whole_ceil(double t) { return std::ceil(t - 1e-9); }

// The task that counts the game's pictures (0x8C098278, once a picture): unless paused (the word at
// 0x8C53B380), one more picture in the float at 0x8C54571C and the seconds, that count divided by
// the pictures a second, at 0x8C545718; then the tasks of chain 9 (0x8C02CF0C, r4 9). Parts of
// the race (the cars' physics among them) read those seconds. Drawn faster than the game asked, it
// counts the game's pictures due (the timeline), its seconds at the game's rate; chain 9 still
// runs every picture.
void count_one(uint32_t rate) {
    if (rt::ld32(g_race.paused) != 0) return;
    const uint32_t count = rt::fadd(rt::ld32(g_race.picture_count), 0x3F800000u);
    rt::st32(g_race.picture_count, count);
    rt::st32(g_race.seconds, rt::fdiv(count, rate));
}
float g_count_before = 0, g_count_after = 0;  // the count before and after the last of the game's pictures counted
void count_pictures(rt::Context& c) {
    if (rt::g_frame_share >= 1.0) {
        count_one(rt::ld32(g_pictures_per_second));
        g_count_before = g_count_after = rt::f32(rt::ld32(g_race.picture_count));
    } else
        for (unsigned i = 0; i < g_due; ++i) {
            g_count_before = rt::f32(rt::ld32(g_race.picture_count));
            count_one(rt::b32(game_rate()));
            g_count_after = rt::f32(rt::ld32(g_race.picture_count));
        }
    c.r[4] = 9;
    rt::call_guest(c, g_race.run_chain);
}


// A body at the game's own frame rate: the pictures-a-second float and the shared-out steps as
// it asked, as the original ran it.
// Put back on the way out too: an unwind through the body (a guest thread's longjmp) mustn't
// leave the port at the game's rate in a race drawn faster.
void at_game_rate(rt::Context& c, rt::Body body) {
    struct Restore {
        uint32_t fps;
        double share;
        uint64_t stores;
        ~Restore() {
            if (g_stores != stores) return;  // the game asked for a rate meanwhile: that's in force
            rt::st32(g_pictures_per_second, fps);
            rt::g_frame_share = share;
        }
    } restore{rt::ld32(g_pictures_per_second), rt::g_frame_share, g_stores};
    rt::st32(g_pictures_per_second, rt::b32(game_rate()));
    rt::g_frame_share = 1.0;
    body(c);
}

// A car's pose: its matrix, four rows of four floats from +0 (three axes and the position, the
// fourth column padding). Between two poses a 30th of a second apart, a straight line is near
// enough a pose for the pictures between.
constexpr uint32_t kPoseFloats = 16;
// A car's words kept per picture, read outside the physics: velocity, rotation, each wheel's spin
// (108-byte wheels from +5C, spin at +24 of each), each wheel's speed over the road (+2F4) and the
// velocity the update started from (+3A0). In the game's units inside the world step, the port's
// outside. The values the physics left are kept, and put back exactly where nothing outside has
// changed them since (30 / 144 and back isn't exact in floating point).
constexpr uint32_t kPerPicture[] = {0x040, 0x044, 0x048, 0x04C, 0x050, 0x054, 0x080, 0x0EC, 0x158, 0x1C4,
                                    0x2F4, 0x2F8, 0x2FC, 0x300, 0x3A0, 0x3A4, 0x3A8};
constexpr size_t kPerPictureCount = std::size(kPerPicture);
constexpr size_t kVelocityComponents = 3;  // the first three entries of kPerPicture
// Each wheel's angle (+20 of each), turned by its spin, between -10 pi and 10 pi.
constexpr uint32_t kWheelAngles[] = {0x07C, 0x0E8, 0x154, 0x1C0};
constexpr float kWheelTurn = 62.831853f;

struct Car {
    uint32_t at = 0;
    uint32_t before[kPoseFloats] = {};  // its pose as the last world step began
    uint32_t after[kPoseFloats] = {};   // its pose as it left it: the true one
    float wheels_before[4] = {};
    float wheels_after[4] = {};
    uint32_t pose_written[kPoseFloats] = {};  // its pose as the port last wrote it (or the step left it)
    uint32_t wheels_written[4] = {};          // likewise its wheels' angles
    uint32_t per_picture[kPerPictureCount] = {};  // as the physics left them (the game's units)
    uint32_t written[kPerPictureCount] = {};      // as last written in the port's
    float velocity_before[kVelocityComponents] = {};
    bool blend_velocity = false;
};
std::array<Car, 16> g_cars{};
size_t g_car_count = 0;
bool g_in_world_step = false;  // the world step is running (its cars' steps record them)
bool g_stepped = false;        // the cars are shown between their last two states (g_cars)
bool g_corners_due = false;    // a world step has run since the corners task last did (corners)
double g_units = 1;            // the cars' per-picture values are in the game's units times this

// QILIN_PHYSICS_LOG=<file> (development): after each world step, a line: its number, the player's
// throttle, a hash of the player's car (0x8C51F79C, 2 KB) as the physics left it, and the game's
// picture count and seconds; and the car itself, 2 KB a step, in <file>.bin. Two runs driven the
// same way at different frame rates give the same lines: the test that the physics is the game's at
// any rate (docs/runtime.md, "Frame rate").
void log_step() {
    static const std::string path = qilin::env_utf8("QILIN_PHYSICS_LOG");  // (any characters, on Windows too)
    if (path.empty()) return;
    // Asked for and not written would read as a run with nothing to compare: say so and stop.
    static std::FILE* const out = qilin::open_utf8(path, "w");
    if (!out) rt::fatal("QILIN_PHYSICS_LOG: cannot write %s", path.c_str());
    static std::FILE* const raw = qilin::open_utf8(path + ".bin", "wb");
    if (!raw) rt::fatal("cannot write %s.bin", path.c_str());
    static uint64_t step = 0;
    uint64_t hash = 1469598103934665603ull;
    for (uint32_t off = 0; off < 0x800; off += 4)
        if (off != 0x4F0 && off != 0x4FC && off != 0x504)  // the drawing's: its lighting colour, running totals
            hash = (hash ^ rt::ld32(g_race.player + off)) * 1099511628211ull;
    std::fprintf(out, "%llu %g %016llx %.9g %.9g\n", static_cast<unsigned long long>(step++), double(rt::f32(rt::ld32(g_race.player + 0x324))),
                 static_cast<unsigned long long>(hash), double(rt::f32(rt::ld32(g_race.picture_count))), double(rt::f32(rt::ld32(g_race.seconds))));
    if (std::fflush(out) != 0) rt::fatal("QILIN_PHYSICS_LOG: cannot write %s", path.c_str());
    const uint8_t* car = rt::ram_range(g_race.player, 0x800);
    if (!car || std::fwrite(car, 1, 0x800, raw) != 0x800) rt::fatal("cannot write %s.bin", path.c_str());
}

void pose(uint32_t car, uint32_t* to) {
    for (uint32_t i = 0; i < kPoseFloats; ++i) to[i] = rt::ld32(car + 4 * i);
}
// A car's pose and wheels' angles written, and noted as written (taken_as_moved).
void write_pose(Car& car, const uint32_t* from) {
    for (uint32_t i = 0; i < kPoseFloats; ++i) rt::st32(car.at + 4 * i, car.pose_written[i] = from[i]);
}
void write_wheel(Car& car, size_t w, float angle) { rt::st32(car.at + kWheelAngles[w], car.wheels_written[w] = rt::b32(angle)); }
// The pose and wheels as the world step left them: the truth, and what's in RAM.
void note_stepped(Car& car) {
    pose(car.at, car.after);
    std::copy(std::begin(car.after), std::end(car.after), car.pose_written);
    for (size_t w = 0; w < 4; ++w) {
        car.wheels_written[w] = rt::ld32(car.at + kWheelAngles[w]);
        car.wheels_after[w] = rt::f32(car.wheels_written[w]);
    }
}
// Something outside the world step moved the car since the port last wrote it (the race's setup
// putting it on the grid, a restart, a reset onto the road, or a new race using the same car's
// memory): what it wrote is the truth, before and after, and the car is shown there. Putting the
// last step's pose back over it started races in the air, where the last race had left the car
// (issue #7).
void taken_as_moved(Car& car) {
    for (uint32_t i = 0; i < kPoseFloats; ++i) {
        const uint32_t now = rt::ld32(car.at + 4 * i);
        if (now != car.pose_written[i]) {
            car.before[i] = car.after[i] = car.pose_written[i] = now;
            car.blend_velocity = false;
        }
    }
    for (size_t w = 0; w < 4; ++w) {
        const uint32_t now = rt::ld32(car.at + kWheelAngles[w]);
        if (now != car.wheels_written[w]) {
            car.wheels_before[w] = car.wheels_after[w] = rt::f32(now);
            car.wheels_written[w] = now;
        }
    }
}
// A car's per-picture values as the physics left them, its true ones (`units` 1), or in the port's
// units (`units` the share). One something outside has changed since it was written is taken as
// it is, in the units it was written in.
void per_picture_in(Car& car, double units, bool ours_only = false) {
    for (size_t i = 0; i < kPerPictureCount; ++i) {
        const uint32_t at = car.at + kPerPicture[i], now = rt::ld32(at);
        if (ours_only && now != car.written[i]) continue;  // not the port's any more: left as it is
        if (now != car.written[i]) {
            car.per_picture[i] = rt::b32(static_cast<float>(rt::f32(now) / g_units));
            if (i < kVelocityComponents) car.blend_velocity = false;
        }
        const uint32_t v = units == 1.0 ? car.per_picture[i] : rt::b32(static_cast<float>(rt::f32(car.per_picture[i]) * units));
        rt::st32(at, v);
        car.written[i] = v;
    }
}

// The cars as the physics left them: true poses and the game's units. `ours_only`: only the
// words still as the port wrote them (the race over: the cars' memory may be something else's).
void put_back(bool ours_only = false) {
    if (!g_stepped) return;
    for (size_t i = 0; i < g_car_count; ++i) {
        Car& car = g_cars[i];
        taken_as_moved(car);
        write_pose(car, car.after);
        for (size_t w = 0; w < 4; ++w) write_wheel(car, w, car.wheels_after[w]);
        per_picture_in(car, 1.0, ours_only);
    }
    g_units = 1;
}

// The game's own rate again: the cars as the physics left them, and nothing of them kept for the
// next race. The race goes on when the player chose the original rate in it (the game still asks
// for every second blank): then the words the game changed meanwhile are in the port's units and
// are turned into its own; when the game left the race they're left alone.
void forget_cars() {
    put_back(g_asked < 2);
    g_stepped = false;
    g_car_count = 0;
    g_corners_due = false;
}

// Each car `t` of the way from its pose before the last world step to the one after (t 1: exactly
// the latter), in the port's units.
void show(double t) {
    const double units = rt::g_frame_share;
    for (size_t i = 0; i < g_car_count; ++i) {
        Car& car = g_cars[i];
        taken_as_moved(car);
        per_picture_in(car, units);
        if (t >= 1.0) {
            write_pose(car, car.after);
            for (size_t w = 0; w < 4; ++w) write_wheel(car, w, car.wheels_after[w]);
            continue;
        }
        const float f = static_cast<float>(t);
        uint32_t between[kPoseFloats];
        for (uint32_t k = 0; k < kPoseFloats; ++k) {
            const float a = rt::f32(car.before[k]), b = rt::f32(car.after[k]);
            between[k] = rt::b32(a + (b - a) * f);
        }
        write_pose(car, between);
        for (size_t w = 0; w < 4; ++w) {  // the short way across the wrap
            float turn = car.wheels_after[w] - car.wheels_before[w];
            if (turn > 0.5f * kWheelTurn) turn -= kWheelTurn;
            if (turn < -0.5f * kWheelTurn) turn += kWheelTurn;
            write_wheel(car, w, car.wheels_before[w] + turn * f);
        }
    }
    g_units = units;
}

void (*g_console_blank)() = nullptr;  // on_console_blank's hook

// How far the time shown is from the car states before the last world step to those after (1:
// exactly the latter).
double shown() { return 1.0 - (whole_ceil(g_time) - g_time); }

void world_step(rt::Context& c, rt::Body body) {
    if (rt::g_frame_share >= 1.0) {  // the game's own rate (or the choice changed back): as it ran
        forget_cars();
        body(c);
        log_step();
        return;
    }
    // Each of the game's pictures due: the next state worked out from the last, at its rate.
    for (unsigned i = 0; i < g_due; ++i) {
        put_back();
        g_car_count = 0;
        g_in_world_step = true;
        try {
            at_game_rate(c, body);
        } catch (...) {
            // Unwound through (a guest thread's longjmp): the cars are as the game left them, true
            // ones (put back above), and none of this step's records are whole.
            g_in_world_step = g_stepped = g_corners_due = false;
            g_car_count = 0;
            g_units = 1;
            throw;
        }
        g_in_world_step = false;
        log_step();
        for (size_t k = 0; k < g_car_count; ++k) {
            Car& car = g_cars[k];
            note_stepped(car);
            for (size_t j = 0; j < kPerPictureCount; ++j) car.written[j] = car.per_picture[j] = rt::ld32(car.at + kPerPicture[j]);
        }
        g_units = 1;
        g_stepped = true;
        g_corners_due = true;
        // The game's own state, as the console's blanks would see it after this step.
        if (g_console_blank)
            for (uint32_t b = 0; b < g_asked; ++b) g_console_blank();
    }
    if (g_stepped) show(shown());
}


void put_back_shown();
void show_scenery(double t);
void forget_between_steps();
// The game's random numbers (0x8C02FC08: seed at 0x8C114888) are shared by the tasks that use them
// (the boats', traffic's, birds', flags' and sparks' steps among them) and the drawing (the intro
// picks its shots). The original drew once a step; a picture drawn between steps leaves the seed
// as it found it, so the tasks draw the same numbers as at 30.
uint32_t g_seed = 0;
bool g_seed_drawn = false;  // the last picture was drawn between steps, from g_seed
void keep_random_numbers() {
    if (g_seed_drawn && rt::ld32(g_race.random_seed) != g_seed) rt::st32(g_race.random_seed, g_seed);
    g_seed_drawn = false;
}
uint64_t g_step = 0;  // the game's pictures stepped while drawing faster (a new one: the scenery's states moved on)
bool g_in_tasks = false;  // the task runner's tasks are running (not the drawing)

// The task runner (0x8C02CBBC): the game's timeline moved on, then its tasks; then the scenery
// shown between its steps.
void task_runner(rt::Context& c, rt::Body body) {
    keep_random_numbers();
    if (g_choice_changed) {
        g_choice_changed = false;
        g_frame_ns = 0;
        if (g_asked) store();
    }
    const uint64_t now = dreamcast::guest_ns();
    if (rt::g_frame_share >= 1.0) {
        if (rt::g_frame_elapsed_share >= 0.0) rt::reset_frame_steps();
        g_time = 0;
        g_due = 1;
        g_frame_ns = 0;
        g_picture_time.restart();
        put_back_shown();
        forget_between_steps();
        forget_cars();
        g_seed_drawn = false;
        return body(c);
    }
    put_back_shown();
    double games = rt::g_frame_share;
    if (g_frame_ns && now >= g_frame_ns)  // the pictures' own pace, not the moment the thread got here (picture_time.hpp)
        games = g_picture_time.take(static_cast<double>(now - g_frame_ns) * game_rate() / 1e9, least_period());
    else
        g_picture_time.restart();
    const double elapsed = std::min(games, 1.0);
    const double before = g_time;
    g_time += elapsed;
    rt::g_frame_elapsed_share = elapsed;
    g_due = static_cast<unsigned>(whole_ceil(g_time) - whole_ceil(before));
    g_step += g_due;
    g_frame_ns = now;
    if (g_rate == dreamcast::kFrameRateUnlimited && games > 0) {
        // The next picture's rate: this one's. Never down to the game's own, which would take its
        // own rate's path (a share of 1) and measure no more.
        g_unlimited_rate = std::clamp(game_rate() / games, game_rate() * 1.001, kMaxRate);
        set_rate(static_cast<float>(g_unlimited_rate));
    } else if (games > 0) {
        // A rate chosen (a number, the display's) that the PC can't keep: the game's timing was
        // told the chosen rate while the pictures came slower, so what it moves a picture (the
        // race clock, the scenery, the sound's position) went in slow motion beside the physics,
        // which goes by the time. Told the rate the last picture went at, at most the chosen one.
        const double chosen = chosen_rate();
        set_rate(static_cast<float>(std::max(std::min(game_rate() / games, chosen), game_rate() * 1.001)));
    }
    g_in_tasks = true;
    try {
        body(c);
    } catch (...) {
        g_in_tasks = false;
        throw;
    }
    g_in_tasks = false;
    show_scenery(shown());
    g_seed_drawn = g_due == 0;  // drawn now: a picture the original didn't draw
    g_seed = rt::ld32(g_race.random_seed);
}

// Values shown for a picture: each written with the true one kept, and put back (latest first)
// before the game's tasks run, where nothing else has changed it meanwhile. Nothing the game works
// out (the physics, the shared random numbers' users) reads a value shown between steps.
struct Shown {
    uint32_t at, truth, written;
};
std::vector<Shown> g_shown;
void show_word(uint32_t at, uint32_t value) {
    g_shown.push_back({at, rt::ld32(at), value});
    rt::st32(at, value);
}
void put_back_shown() {
    for (auto it = g_shown.rbegin(); it != g_shown.rend(); ++it)
        if (rt::ld32(it->at) == it->written) rt::st32(it->at, it->truth);
    g_shown.clear();
}

// The scenery between its steps. The tasks kept at the game's rate step their objects 30 times a
// second; their drawing (each task's second entry, called for every picture) works the pose out
// from a few fields. For each task, the fields of its live objects (read from the code: docs/
// runtime.md, "The scenery between its steps"), each with how it moves: straight, or round a
// loop (an angle, a closed path's length); and a key that stays the same while an object goes on
// from one step to the next (a spawn, a respawn or a reset changes it, and the object is shown as
// it is). Each picture shows each field the timeline's fraction of the way from its value before
// the task's last step to its value after.
struct Field {
    uint32_t at;
    float loop;     // 0: straight; else the value goes round at this (wrapped by subtraction)
    bool forward;   // only forward: a step back is a reset, shown as it is
    uint64_t key;   // the object's: the same before and after a step it goes on through
};
using Fields = std::vector<Field>;

bool in_ram(uint32_t at, uint32_t bytes) { return at >= 0x8C000000u && bytes <= 0x01000000u && at - 0x8C000000u <= 0x01000000u - bytes; }
float fl(uint32_t at) { return rt::f32(rt::ld32(at)); }
uint64_t key_of(double v) { return std::bit_cast<uint64_t>(v); }
void floats(Fields& out, uint32_t at, unsigned n, uint64_t key, float loop = 0, bool forward = false) {
    for (unsigned i = 0; i < n; ++i) out.push_back({at + 4 * i, loop, forward, key});
}
// A pool: a count at `count_at`, its objects from the pointer at `array_at`, `stride` apart.
template <typename Each> void pool(uint32_t count_at, uint32_t array_at, uint32_t stride, unsigned most, Each each) {
    if (!in_ram(count_at, 4) || !in_ram(array_at, 4)) return;  // (not found in this build)
    const uint32_t n = rt::ld32(count_at), array = rt::ld32(array_at);
    if (n == 0 || n > most || !in_ram(array, n * stride)) return;
    for (uint32_t i = 0; i < n; ++i) each(array + i * stride);
}
// A path's length (+60 of a path object), the loop of a distance along it.
float path_length(uint32_t path) { return in_ram(path, 64) ? fl(path + 60) : 0.0f; }

// LANDSCAPE (0x8C07660C): the sky's turn, degrees, +0x8C53B510 a step, from 360 back by 360.
void landscape(Fields& out, uint64_t) {
    if (g_race.sky_turn) out.push_back({g_race.sky_turn, 360.0f, false, 0});
}
// FLAGS (0x8C04334A): header 0x8C528864 (+0 count, +4 the flags, 48 bytes each). A cloth flag
// (+0 type 0) moves its model's vertices: +16 nodes, +20 the nodes (20 bytes: +0 pinned, +4 a
// vertex's x, y, z). The header's gust angles only feed the cloth.
void flags(Fields& out, uint64_t) {
    pool(g_race.flag_list, g_race.flag_list + 4, 48, 64, [&](uint32_t flag) {
        if (rt::ld32(flag) != 0) return;
        const uint32_t n = rt::ld32(flag + 16), nodes = rt::ld32(flag + 20);
        if (n > 4096 || !in_ram(nodes, n * 20)) return;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t node = nodes + i * 20, vertex = rt::ld32(node + 4);
            if (rt::ld32(node) == 0 && in_ram(vertex, 12)) floats(out, vertex, 3, flag);
        }
    });
}
// PLANE (0x8C04B660): count 0x8C52ACD4, planes at *0x8C52ACD8 (12 bytes: +0 the distance along its
// path, +8 the path, a loop). The trail and the model come from the distance.
void plane(Fields& out, uint64_t) {
    pool(g_race.plane_count, g_race.plane_list, 12, 64, [&](uint32_t e) { out.push_back({e, path_length(rt::ld32(e + 8)), false, rt::ld32(e + 8)}); });
}
// TRAIN (0x8C0516CC): count 0x8C536854, trains at *0x8C536858 (36 bytes: +0 the distance along its
// path, +32 the path: a loop if its +56 has bit 2, else it shuttles between ends, which is smooth).
void train(Fields& out, uint64_t) {
    pool(g_race.train_count, g_race.train_list, 36, 64, [&](uint32_t e) {
        const uint32_t path = rt::ld32(e + 32);
        const bool loops = in_ram(path, 64) && (rt::ld32(path + 56) & 4u);
        out.push_back({e, loops ? path_length(path) : 0.0f, false, path});
    });
}
// CHOPPER (0x8C03FF9C) and BOAT (0x8C03F818): count, objects 24 bytes (+0 the distance along the
// path at +20, a loop; +4 the speed and +8 its change, which tilt the model).
void on_paths(Fields& out, uint32_t count_at, uint32_t array_at) {
    pool(count_at, array_at, 24, 64, [&](uint32_t e) {
        const uint32_t path = rt::ld32(e + 20);
        out.push_back({e, path_length(path), false, path});
        floats(out, e + 4, 2, path);
    });
}
void chopper(Fields& out, uint64_t) { on_paths(out, g_race.chopper_count, g_race.chopper_list); }
void boat(Fields& out, uint64_t) { on_paths(out, g_race.boat_count, g_race.boat_list); }
// TRAFFIC (0x8C0511E6): count 0x8C536830, vehicles at *0x8C536834 (16 bytes: +0 the distance along
// the path; near the path's end the vehicle starts again as another (+12, its kind): a reset).
void traffic(Fields& out, uint64_t) {
    pool(g_race.traffic_count, g_race.traffic_list, 16, 256, [&](uint32_t e) { out.push_back({e, 0.0f, true, rt::ld32(e + 12)}); });
}
// CONES (0x8C041A90): header 0x8C5287F8 (+4 count, +8 the cones, 232 bytes each): the matrix the
// model is drawn with, rotation rows +0..+44 and position +48..+56. They slide and bounce
// smoothly; nothing outside reads them back.
void cones(Fields& out, uint64_t) { pool(g_race.cone_list + 4, g_race.cone_list + 8, 232, 1024, [&](uint32_t e) { floats(out, e, 15, 0); }); }
// BIRDS (0x8C03ECDC): count 0x8C528670, flocks at *0x8C528674 (36 bytes: +28 birds, +32 the birds,
// 64 bytes each: +0 position, +12 the forward direction the model is turned to). The wing's
// frame (+60, 0-9) picks a table entry: it stays a step's.
void birds(Fields& out, uint64_t) {
    if (!g_race.flock_list) return;
    const uint32_t flocks = rt::ld32(g_race.flock_list);
    pool(g_race.flock_count, g_race.flock_list, 36, 64, [&](uint32_t flock) {
        const uint32_t n = rt::ld32(flock + 28), list = rt::ld32(flock + 32);
        if (n > 256 || !in_ram(list, n * 64)) return;
        for (uint32_t i = 0; i < n; ++i) floats(out, list + i * 64, 6, flocks);
    });
}
// SPARKS (0x8C04E8F4): 20 at 0x8C530DD4, 240 bytes each, live while +24 (frames left) is above 0;
// +28 points (at most 8) from +48, 24 bytes each: a position and the one before. Frames left plus
// age (+32) stays the same through a step; a new spark's differs.
void sparks(Fields& out, uint64_t) {
    if (!g_race.spark_list) return;
    for (uint32_t i = 0; i < 20; ++i) {
        const uint32_t e = g_race.spark_list + i * 240;
        const int32_t life = static_cast<int32_t>(rt::ld32(e + 24)), points = static_cast<int32_t>(rt::ld32(e + 28));
        if (life <= 0 || points < 1 || points > 8) continue;
        const uint64_t key = static_cast<uint64_t>(e) << 32 | static_cast<uint32_t>(life + static_cast<int32_t>(rt::ld32(e + 32)));
        for (int32_t k = 0; k < points; ++k) floats(out, e + 48 + 24 * k, 6, key);
    }
}
// SPRAY (0x8C04EBFE): the live nodes, a list from 0x8C5367D8 (+4 the next) in the 240 at
// 0x8C532094 (76 bytes each): +8 position, +48 size. Life (+60) goes down by one a step: life plus
// the step stays the same for a node that goes on; a node freed and taken again differs.
void spray(Fields& out, uint64_t step) {
    if (!g_race.spray_first) return;
    uint32_t node = rt::ld32(g_race.spray_first);
    for (unsigned n = 0; node != 0 && n < 240; ++n, node = rt::ld32(node + 4)) {
        if (node < g_race.spray_nodes || node >= g_race.spray_nodes + 240 * 76 || (node - g_race.spray_nodes) % 76) return;
        const uint64_t key = key_of(double(fl(node + 60)) + double(step)) ^ node;
        floats(out, node + 8, 3, key);
        floats(out, node + 48, 1, key);
    }
}
// RAINDROPS (0x8C04C7BC), when it rains (0x8C1A3F34 at least 2): 300 drops at 0x8C52AFAC, 40 bytes
// each: +0 position, +12 the streak's tail, +36 state (0 falling; a drop that lands or starts
// again changes it).
void raindrops(Fields& out, uint64_t) {
    if (!g_race.weather || static_cast<int32_t>(rt::ld32(g_race.weather)) < 2) return;
    for (uint32_t i = 0; i < 300; ++i) {
        const uint32_t e = g_race.drops + i * 40;
        if (rt::ld32(e + 36) == 0) floats(out, e, 6, 0);
    }
}

// The tasks with fields, by their frame function. The rest kept at the game's rate show nothing
// between steps: PRESENTATION (its camera works from the seconds: intro_camera), SEAGULL (only
// sets the gulls up; they're drawn from the seconds: seagulls), FOGSETUP (the time of day, by
// whole seconds), STOPZONES (no picture), ANIM_TEXT (whole frames of animated textures) and
// PARTICLE (nothing in it ever runs).
struct SceneryTask {
    uint32_t RacePlaces::* frame;
    void (*list)(Fields&, uint64_t step);
};
constexpr std::array<SceneryTask, 12> kScenery{{
    {&RacePlaces::landscape, landscape}, {&RacePlaces::flags, flags},  {&RacePlaces::plane, plane},  {&RacePlaces::train, train},  {&RacePlaces::chopper, chopper},
    {&RacePlaces::boats, boat},      {&RacePlaces::traffic, traffic}, {&RacePlaces::cones, cones}, {&RacePlaces::birds, birds}, {&RacePlaces::sparks, sparks},
    {&RacePlaces::spray, spray},     {&RacePlaces::raindrops, raindrops},
}};
struct Scenery {  // a task's state, kScenery's in order
    uint64_t steps = 0;
    Fields before, after;
    std::vector<uint32_t> was;
    std::vector<size_t> order;
    struct Pair {
        uint32_t at, to;  // the address and true value after the step
        float start, delta, loop;
    };
    std::vector<Pair> pairs;
    bool moved = false;
};
std::array<Scenery, kScenery.size()> g_scenery;
// The task's entry (the runner's r14) names its frame function.
const SceneryTask* scenery_of(rt::Context& c, Scenery*& state) {
    if (!in_ram(c.r[14] + 8, 4)) return nullptr;
    const uint32_t frame = rt::ld32(c.r[14] + 8);
    for (size_t i = 0; i < kScenery.size(); ++i)
        if (g_race.*kScenery[i].frame == frame) return state = &g_scenery[i], &kScenery[i];
    return nullptr;
}

// A value that can be a field: zero, or a finite float neither tiny nor huge. A field listed wrong
// (an integer or an address where a float was read from the code) is shown as it is: an address's
// bits are a float of about 1e-31, an integer's below 1e-38.
bool blendable(uint32_t bits) {
    if ((bits & 0x7FFFFFFFu) == 0) return true;
    const float v = std::fabs(rt::f32(bits));
    return std::isfinite(v) && v > 1e-20f && v < 1e9f;
}

// One of the task's steps, its fields' values before and after paired.
void scenery_step(const SceneryTask& task, Scenery& t, rt::Context& c, rt::Body body) {
    t.before.clear(), t.after.clear(), t.pairs.clear();
    t.moved = false;
    task.list(t.before, t.steps);
    t.was.resize(t.before.size());
    bool ordered = true;
    for (size_t i = 0; i < t.before.size(); ++i) {
        t.was[i] = rt::ld32(t.before[i].at);
        if (i != 0 && t.before[i - 1].at >= t.before[i].at) ordered = false;
    }

    at_game_rate(c, body);
    ++t.steps;
    task.list(t.after, t.steps);
    if (t.before.empty() || t.after.empty()) return;

    const auto pair = [&](const Field& f, size_t i) {
        if (t.before[i].key != f.key) return;
        const uint32_t from = t.was[i], to = rt::ld32(f.at);
        if (from == to) return;
        const float a = rt::f32(from), b = rt::f32(to);
        if (f.forward && b < a) return;
        t.moved = true;  // the birds' wing animation uses this even for a field we cannot blend
        if (!blendable(from) || !blendable(to)) return;
        float delta = b - a;
        if (f.loop > 0.0f) {
            if (delta > 0.5f * f.loop) delta -= f.loop;
            if (delta < -0.5f * f.loop) delta += f.loop;
        }
        t.pairs.push_back({f.at, to, a, delta, f.loop});
    };

    // Most pools already emit addresses in order. Advance through both lists once, including
    // when objects appear or disappear. Keep the original lookup for aliased or unordered fields.
    if (ordered && std::is_sorted(t.after.begin(), t.after.end(), [](const Field& a, const Field& b) { return a.at < b.at; })) {
        size_t i = 0;
        for (const Field& f : t.after) {
            while (i < t.before.size() && t.before[i].at < f.at) ++i;
            if (i == t.before.size()) break;
            if (t.before[i].at == f.at) pair(f, i);
        }
        return;
    }
    t.order.resize(t.before.size());
    for (size_t i = 0; i < t.order.size(); ++i) t.order[i] = i;
    std::sort(t.order.begin(), t.order.end(), [&](size_t a, size_t b) { return t.before[a].at < t.before[b].at; });
    for (const Field& f : t.after) {
        const auto it = std::lower_bound(t.order.begin(), t.order.end(), f.at, [&](size_t i, uint32_t at) { return t.before[i].at < at; });
        if (it != t.order.end() && t.before[*it].at == f.at) pair(f, *it);
    }
}

// After the game's tasks: each field `t` of the way through its last step.
void show_scenery(double t) {
    const float f = static_cast<float>(std::clamp(t, 0.0, 1.0));
    for (const Scenery& task : g_scenery)
        for (const Scenery::Pair& p : task.pairs) {
            if (rt::ld32(p.at) != p.to) continue;  // changed since: that's its value
            float v = p.start + p.delta * f;
            if (p.loop > 0.0f) {
                if (v >= p.loop) v -= p.loop;
                if (v < 0.0f) v += p.loop;
            }
            const uint32_t value = rt::b32(v);
            if (value == p.to) continue;
            g_shown.push_back({p.at, p.to, value});
            rt::st32(p.at, value);
        }
}

// A task kept at the game's rate: run once for each of the game's pictures due, at its rate.
void at_game_pace(rt::Context& c, rt::Body body) {
    if (rt::g_frame_share >= 1.0) return body(c);
    Scenery* state = nullptr;
    const SceneryTask* task = scenery_of(c, state);
    for (unsigned i = 0; i < g_due; ++i) task ? scenery_step(*task, *state, c, body) : at_game_rate(c, body);
}

// SEAGULL's drawing (0x8C04D834, every picture): the gulls circle as a function of the seconds
// (0x8C545718), which move on a step at a time. Drawn faster, it reads the seconds the picture
// shows: the count the timeline's fraction of the way through its last step.
void seagulls(rt::Context& c, rt::Body body) {
    if (rt::g_frame_share >= 1.0) return body(c);
    const uint32_t seconds = rt::ld32(g_race.seconds);
    const float count = g_count_before + (g_count_after - g_count_before) * static_cast<float>(std::clamp(shown(), 0.0, 1.0));
    rt::st32(g_race.seconds, rt::b32(count / game_rate()));
    body(c);
    rt::st32(g_race.seconds, seconds);
}

// The intro's camera (0x8C074532, the intro camera's callback, every picture): its eye and target
// (+64..+84 of the camera at 0x8C53B3A0) from a shot's paths at the shot's fraction (0x8C114318),
// which moves on a step at a time: set by the intro's drawing, after the camera's in the draw
// order, so a new value comes a picture after the step. Shown from the last value to the new one
// over one of the game's pictures from when the new one came; a new shot (its fraction starting
// again) is a cut, shown as it is.
struct IntroCamera {
    bool have = false, have_before = false;
    float shot = 0, shot_before = 0;
    double came = 0;     // the timeline (g_time) when the newest value came
    uint64_t seen = 0;   // guest time of the last call
    uint32_t now[6] = {}, before[6] = {};
};
std::array<IntroCamera, 4> g_intros;  // a viewport each
void intro_camera(rt::Context& c, rt::Body body) {
    body(c);
    const uint32_t view = rt::ld8(g_race.viewport);
    if (rt::g_frame_share >= 1.0 || view >= g_intros.size()) return;
    IntroCamera& cam = g_intros[view];
    const uint64_t now_ns = dreamcast::guest_ns();
    if (now_ns - cam.seen > 250'000'000u) cam.have = false;  // not called for a while: a new intro
    cam.seen = now_ns;
    const float shot = fl(g_race.shot_fraction);
    uint32_t now[6];
    for (unsigned i = 0; i < 6; ++i) now[i] = rt::ld32((g_race.intro_view + 64) + 4 * i);
    if (!cam.have || shot != cam.shot) {
        cam.have_before = cam.have && shot > cam.shot;
        std::copy(std::begin(cam.now), std::end(cam.now), cam.before);
        cam.shot_before = cam.shot;
        std::copy(std::begin(now), std::end(now), cam.now);
        cam.shot = shot, cam.have = true;
        cam.came = g_time;
    }
    if (!cam.have_before) return;
    const float f = static_cast<float>(std::clamp(g_time - cam.came, 0.0, 1.0));
    for (unsigned i = 0; i < 6; ++i) {
        const float a = rt::f32(cam.before[i]), b = rt::f32(now[i]);
        show_word((g_race.intro_view + 64) + 4 * i, rt::b32(a + (b - a) * f));
    }
}

// BIRDS' drawing (0x8C03EC14, every picture): each bird's wings from its frame (+60, 0-9, one on
// a step) as the table at 0x8C528680, ten floats 0.15 sin(2 pi i / 10). Drawn between steps, the
// table is the wing a frame's fraction back: entry k the wing at k - 1 + the timeline's fraction,
// each bird's frame being k after the step. Put back after. Not while the birds stood still (the
// game paused).
void birds_draw(rt::Context& c, rt::Body body) {
    static_assert(kScenery[8].frame == &RacePlaces::birds, "kScenery[8] is BIRDS");
    const Scenery& state = g_scenery[8];  // kScenery[8]: BIRDS
    const double t = shown();
    if (rt::g_frame_share >= 1.0 || !state.moved || t >= 1.0) return body(c);
    uint32_t table[10];
    for (unsigned k = 0; k < 10; ++k) {
        table[k] = rt::ld32(g_race.wing_table + 4 * k);
        const double phase = (static_cast<double>(k) - 1.0 + t) * (2.0 * 3.14159265358979 / 10.0);
        rt::st32(g_race.wing_table + 4 * k, rt::b32(static_cast<float>(0.15 * std::sin(phase))));
    }
    body(c);
    for (unsigned k = 0; k < 10; ++k) rt::st32(g_race.wing_table + 4 * k, table[k]);
}

// The camera's drawing (0x8C01CC20, every picture) eases a scale (0x8C10A014) towards its target
// (the float at 0x8C1146FC + 4 * the word at 0x8C1146F4), 0.8 of the way left a picture; and, while
// the word at 0x8C1AC394 is set (not in a race), turns an angle (0x8C10A03C) by 0x8C10A048's
// degrees a picture. Drawn faster, a picture is a share of the game's: 0.8 to that power, and the
// share of the turn.
void (*g_after_camera)(rt::Context& c) = nullptr;

// The race camera uses the velocity vector at car +40..+48 to frame the car.
// Match it to the pose's position in the same physics step. Only the camera
// should see that sample, and writes made by the camera itself still take effect.
struct CameraVelocity {
    std::array<Shown, std::tuple_size_v<decltype(g_cars)> * kVelocityComponents> samples;
    size_t count = 0;

    CameraVelocity() {
        const float fraction = static_cast<float>(shown());
        if (!g_stepped || fraction >= 1.0f) return;
        for (size_t n = 0; n < g_car_count; ++n) {
            const Car& car = g_cars[n];
            if (!car.blend_velocity) continue;
            bool current = true;
            for (size_t i = 0; i < kVelocityComponents; ++i) {
                current &= rt::ld32(car.at + kPerPicture[i]) == car.written[i] &&
                           std::isfinite(car.velocity_before[i]) && std::isfinite(rt::f32(car.per_picture[i]));
            }
            if (!current) continue;
            for (size_t i = 0; i < kVelocityComponents; ++i) {
                const auto at = car.at + kPerPicture[i];
                const float velocity = std::lerp(car.velocity_before[i], rt::f32(car.per_picture[i]), fraction);
                const auto sample = rt::b32(static_cast<float>(velocity * g_units));
                if (sample == car.written[i]) continue;
                samples[count++] = {at, car.written[i], sample};
                rt::st32(at, sample);
            }
        }
    }

    ~CameraVelocity() {
        for (size_t i = 0; i < count; ++i) {
            const auto [at, truth, written] = samples[i];
            if (rt::ld32(at) == written) rt::st32(at, truth);
        }
    }
};

void camera_draw_body(rt::Context& c, rt::Body body) {
    const double share = rt::g_frame_share;
    if (share >= 1.0 || !g_race.camera_scale) return body(c);
    const CameraVelocity velocity;
    const float sway = fl(g_race.sway_angle);
    const bool swaying = rt::ld32(g_race.sway_on) != 0 && rt::ld32(g_race.paused) == 0;
    // The drawing sets the scale to 0.8 of it plus 0.2 of the target, and uses it: given x such
    // that the result is the target plus 0.8^share of the way left.
    const uint32_t choice = rt::ld32(g_race.scale_choice);
    if (choice < 64) {
        const float scale = fl(g_race.camera_scale), target = fl(g_race.scale_targets + 4 * choice);
        const float wanted = target + (scale - target) * static_cast<float>(std::pow(0.8, share));
        rt::st32(g_race.camera_scale, rt::b32((wanted - 0.2f * target) / 0.8f));
    }
    body(c);
    if (swaying) {
        float turn = fl(g_race.sway_angle) - sway;
        if (turn < -180.0f) turn += 360.0f;
        float v = sway + turn * static_cast<float>(share);
        if (v > 360.0f) v -= 360.0f;
        rt::st32(g_race.sway_angle, rt::b32(v));
    }
}
void camera_draw(rt::Context& c, rt::Body body) {
    camera_draw_body(c, body);
    if (g_after_camera) g_after_camera(c);
}

// The cars' lights fade (0x8C036310, r4 a float, r5 up or down): by the step at 0x8C54C9C0 (0.2),
// held between 0 and 1. The cars' drawing (0x8C036120, through 0x8C036350 and 0x8C0369E8) calls
// it every picture, for each viewport, as the original did once a step. Drawn faster, it moves on
// once for each of the game's pictures due and each viewport, as the original's, and each picture
// shows the value the timeline's fraction of the way from before that to after; the true one is
// put back for the game's tasks.
struct Fade {
    uint32_t at, view, from, to;  // the light, and the viewport drawing it (each did its own fade)
    uint64_t step;
};
std::vector<Fade> g_fades;
void light_fade(rt::Context& c, rt::Body body) {
    if (rt::g_frame_share >= 1.0 || g_in_tasks) return body(c);
    const uint32_t at = c.r[4], view = rt::ld8(g_race.viewport);
    auto it = std::find_if(g_fades.begin(), g_fades.end(), [&](const Fade& f) { return f.at == at && f.view == view; });
    if (it == g_fades.end()) {
        g_fades.push_back({at, view, rt::ld32(at), rt::ld32(at), UINT64_MAX});
        it = g_fades.end() - 1;
    }
    // Another viewport may have shown this light already this picture: its true value is under that.
    for (auto s = g_shown.rbegin(); s != g_shown.rend(); ++s)
        if (s->at == at) {
            if (rt::ld32(at) == s->written) rt::st32(at, s->truth);
            break;
        }
    if (rt::ld32(at) != it->to) it->from = it->to = rt::ld32(at);  // set by something else meanwhile
    // Once for a game picture this light is drawn in, as the original faded it once a drawing: the
    // timeline moves on at most one step a picture, so a gap of more steps is pictures the light
    // wasn't drawn in (its car out of view), and catching those up (up to 8) snapped a rival's
    // lights on as it came back into view instead of fading them in.
    if (it->step != g_step) {
        it->step = g_step;
        it->from = rt::ld32(at);
        body(c);
        it->to = rt::ld32(at);
    }
    if (it->from == it->to) return;
    const float a = rt::f32(it->from), b = rt::f32(it->to);
    show_word(at, rt::b32(a + (b - a) * static_cast<float>(std::clamp(shown(), 0.0, 1.0))));
}

// RAINDROPS' drawing (0x8C04C5A8, every picture, when it rains): it copies its camera matrix (one
// a viewport, at 0x8C52AE80) to the previous one (0x8C52AD80) and the live camera's (64 bytes at
// *0x8C1AC3E8) to it; the streaks stretch by the difference and the next step's drops start
// ahead by it: the camera's move in one of the game's pictures. Drawn faster, the previous one is
// set so the difference is still the last step's move, and the step sees both as the step's.
struct RainCamera {
    uint64_t step = UINT64_MAX;
    float last[16] = {}, now[16] = {};
};
std::array<RainCamera, 4> g_rain;
void rain_draw(rt::Context& c, rt::Body body) {
    const uint32_t view = rt::ld8(g_race.viewport), live_at = rt::ld32(g_race.live_camera);
    if (rt::g_frame_share >= 1.0 || view >= g_rain.size() || !in_ram(live_at, 64) || static_cast<int32_t>(rt::ld32(g_race.weather)) < 2) return body(c);
    const uint32_t current = g_race.rain_camera + view * 64, previous = g_race.rain_camera_before + view * 64;
    RainCamera& r = g_rain[view];
    float live[16];
    for (unsigned i = 0; i < 16; ++i) live[i] = fl(live_at + 4 * i);
    if (r.step != g_step) {
        if (r.step == UINT64_MAX) std::copy(std::begin(live), std::end(live), r.now);
        std::copy(std::begin(r.now), std::end(r.now), r.last);
        std::copy(std::begin(live), std::end(live), r.now);
        r.step = g_step;
    }
    for (unsigned i = 0; i < 16; ++i) rt::st32(current + 4 * i, rt::b32(live[i] - (r.now[i] - r.last[i])));
    body(c);
    for (unsigned i = 0; i < 16; ++i) {  // the step's, for the game's tasks
        g_shown.push_back({previous + 4 * i, rt::b32(r.last[i]), rt::ld32(previous + 4 * i)});
        g_shown.push_back({current + 4 * i, rt::b32(r.now[i]), rt::ld32(current + 4 * i)});
    }
}

// At the game's own rate (the menus, between races, the choice set back): nothing of the last
// race's steps is shown again.
void forget_between_steps() {
    for (Scenery& t : g_scenery) {
        t.pairs.clear();
        t.moved = false;
        t.steps = 0;
    }
    g_fades.clear();
    for (RainCamera& r : g_rain) r.step = UINT64_MAX;
    for (IntroCamera& i : g_intros) i.have = false;
}

// The task after the world step (0x8C03DCBC): every car's wheel and corner positions from its pose,
// and counters on its wheels, which the next world step reads. The game ran it once a picture
// after the world step, on the poses it left: here, once after each world step, on those poses
// (put back for it, then the picture's shown again). Skipped on the pictures between, so what the
// physics reads is what the original's did.
void corners(rt::Context& c, rt::Body body) {
    if (rt::g_frame_share >= 1.0 || !g_stepped) return body(c);
    if (!g_corners_due) return;
    g_corners_due = false;
    put_back();
    at_game_rate(c, body);
    show(shown());
}

// A car's step: inside the world step, the car is noted (with its pose before) for the pictures
// between. Anywhere else, at the game's rate.
void car_step(rt::Context& c, rt::Body body) {
    if (!g_in_world_step) return rt::g_frame_share >= 1.0 ? body(c) : at_game_rate(c, body);
    const uint32_t at = c.r[4];
    bool seen = false;
    for (size_t i = 0; i < g_car_count; ++i) seen |= g_cars[i].at == at;
    if (!seen) {
        if (g_car_count == g_cars.size()) rt::fatal("more than %zu cars in the race's world step", g_cars.size());
        Car& car = g_cars[g_car_count++];
        car.at = at;
        pose(at, car.before);
        for (size_t i = 0; i < kVelocityComponents; ++i)
            car.velocity_before[i] = rt::f32(rt::ld32(at + kPerPicture[i]));
        car.blend_velocity = true;
        for (size_t w = 0; w < 4; ++w) car.wheels_before[w] = rt::f32(rt::ld32(at + kWheelAngles[w]));
    }
    body(c);
}

// Car physics run outside the world step, at the game's rate, on the cars as the physics left them:
// their true poses and per-picture values in the game's units (put back, as corners does), then
// the picture shown again. Run on the cars as shown, a race restarted mid-race settled them from
// velocities in the port's units (a quarter of the game's at 120 a second) and poses between steps.
void on_true_cars(rt::Context& c, rt::Body body) {
    const bool stepped = g_stepped;
    if (stepped) put_back();
    at_game_rate(c, body);
    if (stepped && g_stepped) show(shown());
}

// A car's update on its own (the race's setup calls it): at the game's rate.
void car_update(rt::Context& c, rt::Body body) {
    if (g_in_world_step || rt::g_frame_share >= 1.0) return body(c);
    on_true_cars(c, body);
}

// The race's setup (a task: the cars put on the grid and settled, their updates run in loops):
// at the game's rate throughout, as the original settled them.
void race_setup(rt::Context& c, rt::Body body) {
    if (rt::g_frame_share >= 1.0) return body(c);
    on_true_cars(c, body);
}

struct RaceWrapper {
    uint32_t RacePlaces::* entry;
    const char* name;
    void (*fn)(rt::Context& c, rt::Body body);
};
constexpr std::array<RaceWrapper, 29> kWrappers{{
    {&RacePlaces::task_runner, "MSR: the task runner, the game's timeline", task_runner},
    {&RacePlaces::presentation, "MSR: the race's presentation (PRESENTATION), at the game's rate", at_game_pace},
    {&RacePlaces::animated_text, "MSR: the race's animated text (ANIM_TEXT), at the game's rate", at_game_pace},
    {&RacePlaces::birds, "MSR: birds (BIRDS), at the game's rate", at_game_pace},
    {&RacePlaces::boats, "MSR: boats (BOAT), at the game's rate", at_game_pace},
    {&RacePlaces::chopper, "MSR: the helicopter (CHOPPER), at the game's rate", at_game_pace},
    {&RacePlaces::cones, "MSR: cones (CONES), at the game's rate", at_game_pace},
    {&RacePlaces::flags, "MSR: flags (FLAGS), at the game's rate", at_game_pace},
    {&RacePlaces::fog, "MSR: fog (FOGSETUP), at the game's rate", at_game_pace},
    {&RacePlaces::particles, "MSR: particles (PARTICLE), at the game's rate", at_game_pace},
    {&RacePlaces::plane, "MSR: the plane (PLANE), at the game's rate", at_game_pace},
    {&RacePlaces::raindrops, "MSR: raindrops (RAINDROPS), at the game's rate", at_game_pace},
    {&RacePlaces::seagulls, "MSR: seagulls (SEAGULL), at the game's rate", at_game_pace},
    {&RacePlaces::sparks, "MSR: sparks (SPARKS), at the game's rate", at_game_pace},
    {&RacePlaces::spray, "MSR: spray (SPRAY), at the game's rate", at_game_pace},
    {&RacePlaces::stop_zones, "MSR: stop zones (STOPZONES), at the game's rate", at_game_pace},
    {&RacePlaces::traffic, "MSR: traffic (TRAFFIC), at the game's rate", at_game_pace},
    {&RacePlaces::train, "MSR: the train (TRAIN), at the game's rate", at_game_pace},
    {&RacePlaces::landscape, "MSR: the landscape (its sky's turn) (LANDSCAPE), at the game's rate", at_game_pace},
    {&RacePlaces::seagulls_draw, "MSR: the seagulls' drawing, at the seconds shown", seagulls},
    {&RacePlaces::intro_camera, "MSR: the intro camera, between its steps", intro_camera},
    {&RacePlaces::raindrops_draw, "MSR: the raindrops' drawing, the camera's move a step", rain_draw},
    {&RacePlaces::birds_draw, "MSR: the birds' drawing, their wings between steps", birds_draw},
    {&RacePlaces::light_fade, "MSR: the cars' lights' fade, once a step", light_fade},
    {&RacePlaces::setup, "MSR: the race's setup, at the game's own frame rate", race_setup},
    {&RacePlaces::world_step, "MSR: the race's world step, at the game's own frame rate", world_step},
    {&RacePlaces::car_step, "MSR: a car's step in the race", car_step},
    {&RacePlaces::corners, "MSR: the cars' corners after the world step, at its rate", corners},
    {&RacePlaces::car_update, "MSR: a car's update, at the game's own frame rate", car_update},
}};

}  // namespace

void restart_frame_rate() {
    // The guest image is about to be reloaded. Discard cached writes; putting
    // them back here or in the next frame would corrupt the new image.
    g_asked = 0;
    g_choice_changed = false;
    g_unlimited_rate = 0;
    g_stores = 0;
    g_time = 0;
    g_due = 0;
    g_frame_ns = 0;
    g_picture_time.restart();
    g_count_before = g_count_after = 0;
    g_car_count = 0;
    g_in_world_step = g_stepped = g_corners_due = false;
    g_units = 1;
    g_seed = 0;
    g_seed_drawn = false;
    g_step = 0;
    g_in_tasks = false;
    g_shown.clear();
    g_cars = {};
    g_scenery = {};
    g_intros = {};
    g_rain = {};
    g_fades.clear();
    rt::g_frame_share = 1.0;
    rt::reset_frame_steps();
    // The blanks back at the program's own refresh (the console's 60 Hz), as at the first start: a race drawn faster left them
    // at its rate (1 ms for unlimited), and the restarted game's start-up, until it asks for a
    // frame rate, would run that much faster.
    dreamcast::set_blank_rate(g_own_refresh);
    // Keep the player's chosen rate and display refresh across the restart.
}

void set_after_camera(void (*hook)(rt::Context& c)) { g_after_camera = hook; }
void on_console_blank(void (*hook)()) { g_console_blank = hook; }
bool drawn_faster() { return rt::g_frame_share < 1.0; }
double console_refresh() { return g_own_refresh; }

void install_frame_rate(const GamePlaces& places, double own_refresh) {
    // The program's own refresh, as it starts (50 or 60; anything else is taken as 60).
    g_own_refresh = own_refresh == 50.0 ? 50.0 : 60.0;
    if (g_own_refresh != 60.0) dreamcast::set_blank_rate(g_own_refresh);  // (the blanks start at 60 Hz)
    // The camera's drawing: the widescreen goes after it too, at the game's own rate or not.
    static std::array<rt::Wrapper, kWrappers.size() + 1> wrappers{};
    size_t used = 0;
    if (places.camera_draw)
        wrappers[used++] = {places.camera_draw, "MSR: the camera's drawing, its easing a picture's share", camera_draw};
    g_race = places.race;
    if (g_race.task_runner) {
        g_blanks_per_picture = places.frame_rate.blanks_per_picture;
        g_pictures_per_second = places.frame_rate.pictures_per_second;
        g_refresh = places.frame_rate.refresh;
        // (The table's names and functions; the addresses this build's.)
        static std::array<rt::Provided, 3> natives{{
            {0, "MSR: a picture every vertical blank", every_blank},
            {0, "MSR: a picture every second vertical blank", every_second_blank},
            {0, "MSR: the count of the game's pictures and seconds", count_pictures},
        }};
        natives[0].entry = places.frame_rate.every_blank;
        natives[1].entry = places.frame_rate.every_second_blank;
        natives[2].entry = places.count_pictures;
        rt::provide(natives);
        for (const RaceWrapper& w : kWrappers)
            if (const uint32_t entry = g_race.*w.entry) wrappers[used++] = {entry, w.name, w.fn};
    }
    rt::provide_wrappers(std::span(wrappers).first(used));
}

}  // namespace msr

namespace dreamcast::game {

// (A build whose race the port doesn't know well enough keeps the game's own rate: nothing to choose.)
bool frame_rate_choice() { return msr::g_race.task_runner != 0; }

void set_frame_rate(unsigned rate, double display_hz) {
    if (rate == msr::g_rate && (!msr::goes_by_display(rate) || display_hz == msr::g_display_hz)) return;
    msr::g_rate = rate;
    msr::g_display_hz = display_hz;
    msr::g_choice_changed = true;
}

}  // namespace dreamcast::game
