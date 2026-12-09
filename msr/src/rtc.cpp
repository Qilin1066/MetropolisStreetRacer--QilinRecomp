// Runtime code: no std::format.
#include "rtc.hpp"

#include <chrono>
#include <cstdint>
#include <ctime>

#include "bus.hpp"
#include "guest.hpp"
#include "system.hpp"

namespace msr {

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kBase = 0x00710000u;
constexpr int64_t kFrom1950 = 631152000;  // seconds from 1950-01-01 to 1970-01-01 (20 years, 5 of them leap)

int64_t g_offset = 0;       // the game's time minus the host's, once it sets it
bool g_enabled = false;     // +8 bit 0: writes to the time are allowed

// An access the clock doesn't take: said in full (the stop's value is the address; the bus
// names the instruction), as the on-chip registers' are.
[[noreturn]] void unsupported(uint32_t a, bool write, uint32_t v, unsigned n) {
    rt::log("msr: the game %s the real-time clock at %08X (%u bytes, value %08X), which it doesn't take", write ? "writes" : "reads", a, n, v);
    throw rt::Stop{rt::Stop::Unsupported, 0, a};
}

uint32_t now() {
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
    using namespace std::chrono;
    const auto date = year{local.tm_year + 1900} / month{static_cast<unsigned>(local.tm_mon + 1)} /
                      day{static_cast<unsigned>(local.tm_mday)};
    const auto time = sys_days{date}.time_since_epoch() + hours{local.tm_hour} + minutes{local.tm_min} + seconds{local.tm_sec};
    return static_cast<uint32_t>(duration_cast<seconds>(time).count() + kFrom1950 + g_offset);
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
        return;
    }
    case 8: g_enabled = v & 1u; return;
    default: unsupported(a, true, v, n);
    }
}

}  // namespace

void map_rtc() { rt::map({kBase, kBase + 12u, "real-time clock", read, write}); }

}  // namespace msr
