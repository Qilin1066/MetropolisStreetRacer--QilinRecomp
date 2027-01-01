// Tests of the port's own hardware (its src folder), with no lifted code: the real-time clock's
// registers and the accesses it doesn't take, and the on-chip registers. (The system software's
// calls, and what is only one game's, are in recomp/tests/tests.cpp.)
#include <cstdint>
#include <cstdio>

#include "guest.hpp"
#include "onchip.hpp"
#include "rtc.hpp"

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
    shinobi::map_rtc();
    // The time reads as two halves of a count of seconds since 1950 (in 2026, past 2.4e9).
    const uint32_t high = rt::bus_read(kRtc, 4), low = rt::bus_read(kRtc + 4, 4);
    CHECK(high <= 0xFFFFu && low <= 0xFFFFu);
    CHECK((high << 16 | low) > 2'000'000'000u);
    // The clock an earlier start left goes on, and one the game sets is told, each half's write, to be kept.
    {
        static int64_t told = 0;
        const auto read = [] { return int64_t{rt::bus_read(kRtc, 4) << 16 | rt::bus_read(kRtc + 4, 4)}; };
        const int64_t before = read();
        shinobi::keep_rtc(7200, [](int64_t now) { told = now; });
        const int64_t kept = read();
        CHECK(kept - before >= 7200 && kept - before <= 7202);
        rt::bus_write(kRtc + 8, 1, 4);
        const uint32_t set = static_cast<uint32_t>(before - 86400);
        rt::bus_write(kRtc + 4, set & 0xFFFFu, 4);
        rt::bus_write(kRtc, set >> 16, 4);
        CHECK(told <= -86398 && told >= -86402);
        CHECK(read() - int64_t{set} >= 0 && read() - int64_t{set} <= 2);
        shinobi::keep_rtc(0, nullptr);
    }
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

// The on-chip registers the game touches: kept and read back, fixed ones refused, the MMU's
// address translation refused (the port has none), and anything else stopping with its address.
void test_onchip() {
    shinobi::map_onchip();
    constexpr uint32_t kIpra = 0xFFD00004u, kPdtra = 0xFF800030u, kMmucr = 0xFF000010u;
    rt::bus_write(kIpra, 0x1230u, 2);
    CHECK(rt::bus_read(kIpra, 2) == 0x1230u && shinobi::onchip_value(kIpra) == 0x1230u);
    CHECK(rt::bus_read(kPdtra, 2) == 0);  // VGA
    CHECK(stops_unsupported([] { rt::bus_write(kPdtra, 0x300u, 2); }, kPdtra));
    CHECK(stops_unsupported([] { rt::bus_write(kMmucr, 1u, 4); }, kMmucr));
    CHECK(stops_unsupported([] { rt::bus_read(kIpra, 4); }, kIpra));  // the wrong size
    CHECK(stops_unsupported([] { rt::bus_read(0xFFD00010u, 2); }, 0xFFD00010u));
    CHECK(shinobi::onchip_value(0xFFD00010u) == 0);
}

}  // namespace

int main() {
    test_rtc();
    test_onchip();
    if (g_failures) {
        std::fprintf(stderr, "port_test: %d failed\n", g_failures);
        return 1;
    }
    std::puts("port_test: all passed");
    return 0;
}
