// Runtime code: no std::format.
#include "console.hpp"

#include <array>
#include <optional>
#include <cstdlib>
#include <ctime>

#include "clock.hpp"
#include "game.hpp"
#include "game_places.hpp"
#include "guest.hpp"
#include "system.hpp"

namespace msr {

namespace rt = qilin::rt;

namespace {

// From msr.ini's [console] (dreamcast/src/video.cpp calls set_console before the game starts).
uint32_t g_language = 1;  // Shinobi's numbers: 0 Japanese, 1 English, 2 German, 3 French, 4 Spanish, 5 Italian
uint32_t g_sound = 0;     // 0 stereo, 1 mono
void (*g_save_sound_mode)(bool) = nullptr;
bool g_other_region = false;  // set_other_region

// Shinobi's settings library (1.68) in MSR.BIN. Its start (0x8C1303EC) keeps the work area the
// game gives it at 0x8C151E08 (GamePlaces::settings_work_area: the build's) and its end (0x8C1303FE) clears it; both stay lifted, and the
// queries fail (-1) without one. On the console each query first copies the settings block from
// flash memory (block 5 of partition 2, through 0x8C1411D4) to the boot ROM's copy at
// 0x8C000078: the language is its byte 5 (0x8C00007D), the sound mode its byte 6 (0x8C00007E).
// The natives leave that copy as the queries would.
uint32_t g_work_area = 0;  // the build's (install_console_settings)
constexpr uint32_t kLanguageCopy = 0x8C00007Du, kSoundCopy = 0x8C00007Eu;

bool has_work_area() { return rt::ld32(g_work_area) != 0; }

// A query: the value through r4, r0 0; -1 for a null r4 or no work area (r4's word is 0 then,
// as the lifted code leaves it, unless r4 is null).
void answer(rt::Context& c, uint32_t copy, uint32_t value) {
    if (c.r[4] == 0) {
        c.r[0] = 0xFFFFFFFFu;
        return;
    }
    if (!has_work_area()) {
        rt::st32(c.r[4], 0);
        c.r[0] = 0xFFFFFFFFu;
        return;
    }
    rt::st8(copy, static_cast<uint8_t>(value));
    rt::st32(c.r[4], value);
    c.r[0] = 0;
}

// 0x8C1304BC: the language (the game's 0x8C05B630 asks for it once).
void get_language(rt::Context& c) { answer(c, kLanguageCopy, g_language); }

// 0x8C13043E: the sound mode (the game's 0x8C06BB4C: stereo when 0).
void get_sound_mode(rt::Context& c) { answer(c, kSoundCopy, g_sound); }

// 0x8C130408: the game's sound option (0x8C06BB82) sets the mode, r4 0 or 1, else -1. The
// console writes it to the boot ROM's copy and to flash memory; for the port the record is
// msr.ini (video.cpp saves it), so flash memory isn't written.
void set_sound_mode(rt::Context& c) {
    if (!has_work_area() || c.r[4] > 1) {
        c.r[0] = 0xFFFFFFFFu;
        return;
    }
    rt::st8(kSoundCopy, static_cast<uint8_t>(c.r[4]));
    g_sound = c.r[4];
    if (g_save_sound_mode) g_save_sound_mode(g_sound == 0);
    c.r[0] = 0;
}

}  // namespace

void set_other_region(bool other) { g_other_region = other; }

void install_console_settings(const GamePlaces& places) {
    if (!places.settings_work_area) return;  // (not found in this build: its own code answers)
    g_work_area = places.settings_work_area;
    const std::array<rt::Provided, 3> natives{{
        {places.get_language, "Shinobi: the console's language", get_language},
        {places.get_sound_mode, "Shinobi: the console's sound mode", get_sound_mode},
        {places.set_sound_mode, "Shinobi: set the console's sound mode", set_sound_mode},
    }};
    rt::provide(natives);
}

int time_zone_hours(const std::tm& local, const std::tm& utc) {
    // The days between the two calendars' dates (at most one apart), then the minutes.
    int days = local.tm_yday - utc.tm_yday;
    if (local.tm_year != utc.tm_year) days = local.tm_year > utc.tm_year ? 1 : -1;
    const int minutes = days * 24 * 60 + (local.tm_hour - utc.tm_hour) * 60 + (local.tm_min - utc.tm_min);
    // To the nearest hour, half hours up (India's +5:30 is the list's +6, "Almaty, Dhaka, Colombo");
    // the list's ends past them (+13 and +14 are +12, -12 is -11).
    const int hours = minutes >= 0 ? (minutes + 30) / 60 : -((-minutes + 29) / 60);
    return hours < -11 ? -11 : hours > 12 ? 12 : hours;
}

namespace {

uint32_t g_time_zone = 0;      // the build's (install_time_zone)
std::optional<int> g_kept_zone;  // the player's own choice (keep_time_zone)
void (*g_zone_changed)(std::optional<int>) = nullptr;
bool g_zone_offered = false;   // this start of the game has opened Time Zone Select at the computer's zone

std::optional<int> computer_zone() {
    const std::time_t now = std::time(nullptr);
    std::tm local{}, utc{};
#if defined(_WIN32)
    if (localtime_s(&local, &now) != 0 || gmtime_s(&utc, &now) != 0) return std::nullopt;
#else
    if (!localtime_r(&now, &local) || !gmtime_r(&now, &utc)) return std::nullopt;
#endif
    return time_zone_hours(local, utc);
}

void time_zone_select(rt::Context& c, rt::Body body) {
    if (!g_zone_offered) {
        g_zone_offered = true;
        const char* fixed_clock = std::getenv("QILIN_CLOCK");
        if (!(fixed_clock && *fixed_clock) && !dreamcast::exact_time()) {
            if (const auto zone = g_kept_zone ? g_kept_zone : computer_zone()) {
                rt::st32(g_time_zone, static_cast<uint32_t>(*zone));
                rt::log("msr: Time Zone Select starts at %s, GMT %+d", g_kept_zone ? "the zone chosen before" : "the computer's zone", *zone);
            }
        }
    }
    const uint32_t before = rt::ld32(g_time_zone);
    body(c);
    const auto now = static_cast<int32_t>(rt::ld32(g_time_zone));
    if (!g_zone_changed || static_cast<uint32_t>(now) == before || now < -11 || now > 12) return;
    g_kept_zone = now;
    if (computer_zone() == g_kept_zone) g_kept_zone.reset();
    g_zone_changed(g_kept_zone);
}

}  // namespace

void keep_time_zone(std::optional<int> kept, void (*changed)(std::optional<int> zone)) {
    if (kept && (*kept < -11 || *kept > 12)) kept.reset();
    g_kept_zone = kept, g_zone_changed = changed;
}

void install_time_zone(const GamePlaces& places) {
    if (!places.time_zone_select || !places.time_zone) return;
    g_time_zone = places.time_zone;
    static std::array<rt::Wrapper, 1> wrappers{{{0, "MSR: Time Zone Select, at the computer's zone", time_zone_select}}};
    wrappers[0].entry = places.time_zone_select;
    rt::provide_wrappers(wrappers);
}

void restart_time_zone() { g_zone_offered = false; }

}  // namespace msr

namespace dreamcast::game {

void set_console(unsigned language, bool stereo) {
    // Shinobi's numbers are 0 to 5 (the settings file allows 1 to 4): anything else is a caller's
    // mistake the game would read as a language it doesn't have.
    if (language > 5) qilin::rt::fatal("language %u isn't one of Shinobi's (0 to 5)", language);
    msr::g_language = language, msr::g_sound = stereo ? 0u : 1u;
}
// (The North American disc's text is English whatever the setting. Another region's asks the console
// for its language, and has those of its region: the settings' 1 to 4.)
bool has_language(unsigned language) { return language == 1 || (msr::g_other_region && language >= 1 && language <= 4); }
void on_sound_mode(void (*save)(bool stereo)) { msr::g_save_sound_mode = save; }

}  // namespace dreamcast::game
