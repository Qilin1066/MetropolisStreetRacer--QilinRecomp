// Tests of the port's own hardware (msr/src), with no lifted code: the real-time clock's
// registers and the accesses it doesn't take, and Shinobi's settings queries (console.cpp). (The
// system software's calls are in recomp/tests/tests.cpp.)
#include <cstdint>
#include <cstdio>

#include "console.hpp"
#include "guest.hpp"
#include "onchip.hpp"
#include "memory.hpp"
#include "rtc.hpp"
#include "system.hpp"

namespace dreamcast::game {  // dreamcast/src/game.hpp's, which console.cpp gives
void set_console(unsigned language, bool stereo);
void on_sound_mode(void (*save)(bool stereo));
}  // namespace dreamcast::game

namespace rt = qilin::rt;

// The tables `qilin lift` generates, for dispatch.cpp: none here.
namespace qilin::rt {
extern const FnEntry g_functions[] = {{0, nullptr, false, false}};
extern const size_t g_function_count = 0;
extern const char g_lifted_sha256[] = "";
extern const JumpSiteEntry g_jump_sites[] = {{0, nullptr}};
extern const size_t g_jump_site_count = 0;
}  // namespace qilin::rt

namespace {

int g_failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::fprintf(stderr, "port_test.cpp:%d: %s\n", line, what);
    ++g_failures;
}
#define CHECK(x) check((x), #x, __LINE__)

// Whether f stops as Unsupported with the value `value`.
template <class F> bool stops_unsupported(F f, uint32_t value) {
    try {
        f();
    } catch (const rt::Stop& s) {
        return s.kind == rt::Stop::Unsupported && s.value == value;
    }
    return false;
}

constexpr uint32_t kRtc = 0xA0710000u;

void test_rtc() {
    msr::map_rtc();
    // The time reads as two halves of a count of seconds since 1950 (in 2026, past 2.4e9).
    const uint32_t high = rt::bus_read(kRtc, 4), low = rt::bus_read(kRtc + 4, 4);
    CHECK(high <= 0xFFFFu && low <= 0xFFFFu);
    CHECK((high << 16 | low) > 2'000'000'000u);
    // Writes need the enable bit.
    rt::bus_write(kRtc + 8, 1, 4);
    CHECK(rt::bus_read(kRtc + 8, 4) == 1);
    rt::bus_write(kRtc + 8, 0, 4);
    CHECK(rt::bus_read(kRtc + 8, 4) == 0);
    // An access it doesn't take stops with its (physical) address as the value: it was the
    // address mixed with the value written, a ^ v << 16, which named neither.
    constexpr uint32_t kPhysical = kRtc & 0x1FFFFFFFu;
    CHECK(stops_unsupported([] { rt::bus_read(kRtc, 2); }, kPhysical));
    CHECK(stops_unsupported([] { rt::bus_read(kRtc + 8, 1); }, kPhysical + 8));
    CHECK(stops_unsupported([] { rt::bus_write(kRtc + 4, 0x1234, 1); }, kPhysical + 4));
    CHECK(stops_unsupported([] { rt::bus_write(kRtc + 8, 0xFFFFu, 2); }, kPhysical + 8));
}

int g_saved_mode = -1;  // what the settings were told: 1 stereo, 0 mono

// Shinobi's language and sound-mode queries, and setting the sound mode.
void test_console() {
    rt::GuestMemory memory;
    CHECK(memory.ok());
    if (!memory.ok()) return;
    rt::g_mem = memory.base();
    msr::install_console_settings();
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
    rt::g_mem = nullptr;
}

// The on-chip registers the game touches: kept and read back, fixed ones refused, the MMU's
// address translation refused (the port has none), and anything else stopping with its address.
void test_onchip() {
    msr::map_onchip();
    constexpr uint32_t kIpra = 0xFFD00004u, kPdtra = 0xFF800030u, kMmucr = 0xFF000010u;
    rt::bus_write(kIpra, 0x1230u, 2);
    CHECK(rt::bus_read(kIpra, 2) == 0x1230u && msr::onchip_value(kIpra) == 0x1230u);
    CHECK(rt::bus_read(kPdtra, 2) == 0);  // VGA
    CHECK(stops_unsupported([] { rt::bus_write(kPdtra, 0x300u, 2); }, kPdtra));
    CHECK(stops_unsupported([] { rt::bus_write(kMmucr, 1u, 4); }, kMmucr));
    CHECK(stops_unsupported([] { rt::bus_read(kIpra, 4); }, kIpra));  // the wrong size
    CHECK(stops_unsupported([] { rt::bus_read(0xFFD00010u, 2); }, 0xFFD00010u));
    CHECK(msr::onchip_value(0xFFD00010u) == 0);
}

}  // namespace

int main() {
    test_rtc();
    test_onchip();
    test_console();
    if (g_failures) {
        std::fprintf(stderr, "port_test: %d failed\n", g_failures);
        return 1;
    }
    std::puts("port_test: all passed");
    return 0;
}
