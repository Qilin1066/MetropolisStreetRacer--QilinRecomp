// Runtime code: no std::format.
#include "rtc.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <optional>

#include "bus.hpp"
#include "clock.hpp"
#include "guest.hpp"
#include "system.hpp"

namespace shinobi {

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kBase = 0x00710000u;
constexpr int64_t kFrom1950 = 631152000;  // seconds from 1950-01-01 to 1970-01-01 (20 years, 5 of them leap)

int64_t g_offset = 0;       // the game's time minus the host's, once it sets it
bool g_enabled = false;     // +8 bit 0: writes to the time are allowed
void (*g_changed)(int64_t) = nullptr;  // keep_rtc's

// An access the clock doesn't take: said in full (the stop's value is the address; the bus
// names the instruction), as the on-chip registers' are.
[[noreturn]] void unsupported(uint32_t a, bool write, uint32_t v, unsigned n) {
    rt::log("%s: the game %s the real-time clock at %08X (%u bytes, value %08X), which it doesn't take", rt::app_name(), write ? "writes" : "reads", a, n, v);
    throw rt::Stop{rt::Stop::Unsupported, 0, a};
}

using namespace std::chrono;

// A local date and time as seconds from 1970, as the console's clock counts them (no timezone).
int64_t local_seconds(int y, unsigned mo, unsigned d, int h, int mi, int s) {
    return duration_cast<seconds>(sys_days{year{y} / month{mo} / day{d}}.time_since_epoch() + hours{h} + minutes{mi} + seconds{s}).count();
}

// QILIN_CLOCK=2000-11-30T12:00:00: the clock starts at that local time and runs with guest time,
// not the host's, so a scripted run sees the same time of day (MSR's races follow it) every time.
std::optional<int64_t> fixed_start() {
    static const std::optional<int64_t> start = []() -> std::optional<int64_t> {
        const char* text = std::getenv("QILIN_CLOCK");
        if (!text || !*text) {
            if (!dreamcast::exact_time()) return std::nullopt;
            text = "2000-11-30T12:00:00";
        }
        int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
        char end = 0;
        if (std::sscanf(text, "%4d-%2d-%2dT%2d:%2d:%2d%c", &y, &mo, &d, &h, &mi, &s, &end) != 6 ||
            !year_month_day{year{y}, month{static_cast<unsigned>(mo)}, day{static_cast<unsigned>(d)}}.ok() ||
            y < 1950 || y > 2085 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59)
            rt::fatal("QILIN_CLOCK=%s: give a local date and time as 2000-11-30T12:00:00", text);
        return local_seconds(y, static_cast<unsigned>(mo), static_cast<unsigned>(d), h, mi, s);
    }();
    return start;
}

uint32_t now() {
    if (const auto start = fixed_start())
        return static_cast<uint32_t>(*start + static_cast<int64_t>(dreamcast::guest_ns() / 1'000'000'000u) + kFrom1950 + g_offset);
    // The console's clock has no timezone: MSR treats its date as local time.
    // Encode the host's local calendar as seconds, rather than giving it UTC.
    const std::time_t host = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = host != static_cast<std::time_t>(-1) && localtime_s(&local, &host) == 0;
#else
    const bool converted = host != static_cast<std::time_t>(-1) && localtime_r(&host, &local) != nullptr;
#endif
    if (!converted) rt::fatal("the host's clock can't be read as a local date (for the console's clock)");
    return static_cast<uint32_t>(local_seconds(local.tm_year + 1900, static_cast<unsigned>(local.tm_mon + 1),
                                               static_cast<unsigned>(local.tm_mday), local.tm_hour, local.tm_min, local.tm_sec) +
                                 kFrom1950 + g_offset);
}

uint32_t read(uint32_t a, unsigned n) {
    if (n != 4) unsupported(a, false, 0, n);
    switch (a - kBase) {
    case 0: return now() >> 16;
    case 4: return now() & 0xFFFFu;
    case 8: return g_enabled ? 1u : 0u;
    default: unsupported(a, false, 0, n);
    }
}

void write(uint32_t a, uint32_t v, unsigned n) {
    if (n != 4) unsupported(a, true, v, n);
    switch (a - kBase) {
    case 0:
    case 4: {
        if (!g_enabled) return;  // the hardware ignores it
        // Each register changes its own half. MSR's syRtcSetDate writes low,
        // then high (0x8C121CC8, 0x8C121CD6), and reads the result back. Assuming
        // high first mixed a stale high half into every attempted adjustment.
        const uint32_t current = now();
        const uint32_t set = a == kBase ? (v & 0xFFFFu) << 16 | (current & 0xFFFFu)
                                       : (current & 0xFFFF0000u) | (v & 0xFFFFu);
        g_offset += int64_t{set} - int64_t{current};
        if (g_changed) g_changed(g_offset);
        return;
    }
    case 8: g_enabled = v & 1u; return;
    default: unsupported(a, true, v, n);
    }
}

}  // namespace

bool rtc_scripted() { return fixed_start().has_value(); }

void keep_rtc(int64_t offset, void (*changed)(int64_t)) {
    if (rtc_scripted()) return;
    g_offset = offset, g_changed = changed;
}

void map_rtc() { rt::map({kBase, kBase + 12u, "real-time clock", read, write}); }

}  // namespace shinobi
