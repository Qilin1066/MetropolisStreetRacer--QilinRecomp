// The native routines for the race's scenery (msr/src/scene.cpp): their vectors (SSE2, NEON)
// against the same file without them, on random points and strips, with denormalised, infinite and
// NaN numbers among them, in both rounding modes. Compared: every register at the return and at
// each interrupt let in (which changes the points here, so a load moved across one shows), each
// store queue sent, and the memory. No game files.
#include <bit>
#include <cfenv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../src/scene.hpp"
#include "guest.hpp"
#include "system.hpp"

namespace rt = qilin::rt;

namespace msr {
void place_points_scalar(rt::Context& c, rt::Body body);
void place_points_clipped_scalar(rt::Context& c, rt::Body body);
void place_vertices_scalar(rt::Context& c, rt::Body body);
void send_strips_scalar(rt::Context& c, rt::Body body);
void send_indexed_scalar(rt::Context& c, rt::Body body);
void send_indexed_reversed_scalar(rt::Context& c, rt::Body body);
}  // namespace msr

using Routine = void (*)(rt::Context&, rt::Body);

#ifdef QILIN_SCENE_LIFTED
extern const Routine g_lifted[6];  // (a local comparison with a disc's lifted code)
void lifted_number_records(rt::Context& c);
#endif

namespace {

constexpr Routine kNative[6] = {msr::place_points, msr::place_points_clipped, msr::place_vertices, msr::send_strips, msr::send_indexed, msr::send_indexed_reversed};
constexpr Routine kScalar[6] = {msr::place_points_scalar, msr::place_points_clipped_scalar, msr::place_vertices_scalar, msr::send_strips_scalar, msr::send_indexed_scalar, msr::send_indexed_reversed_scalar};

// What the routines work on is in the first 64 KB; what they only read is where the disc's build
// has it.
constexpr uint32_t kRam = 0x8C000000u, kRamBytes = 0x1C0000u, kChanged = 0x10000u;
constexpr uint32_t kStack = kRam + 0x400, kRecords = kRam + 0x1000, kRecordCount = 128, kList = kRam + 0x4000, kLists = kRam + 0x800, kInput = kRam + 0x8000;
std::vector<uint8_t> g_ram(kRamBytes + 64);
std::vector<uint32_t> g_sent;  // what left the routine: queues, interrupts
uint32_t g_random = 1, g_interrupts = 0;
bool g_fell_back = false, g_change = false;

uint32_t next() {
    g_random ^= g_random << 13, g_random ^= g_random >> 17, g_random ^= g_random << 5;
    return g_random;
}
void set(uint32_t at, uint32_t v) { std::memcpy(g_ram.data() + (at - kRam), &v, 4); }
void set16(uint32_t at, uint32_t v) { std::memcpy(g_ram.data() + (at - kRam), &v, 2); }

uint32_t number(bool odd_ones) {
    if (odd_ones && next() % 8 == 0) {
        constexpr uint32_t kOdd[] = {0,           0x80000000u, 1,           0x80000001u, 0x007FFFFFu, 0x00800000u, 0x7F800000u, 0xFF800000u,
                                     0x7F800001u, 0x7FC00000u, 0xFFFFFFFFu, 0x7F7FFFFFu, 0x3F800000u, 0x00800001u, 0x20000000u, 0x9F800000u};
        return kOdd[next() % 16];
    }
    if (odd_ones && next() % 16 == 0) return next();
    const float f = static_cast<float>(static_cast<int32_t>(next())) / 1073741824.0f;
    return std::bit_cast<uint32_t>(next() % 4 ? f : f * 700.0f);
}

void interrupt(rt::Context& c) {
    ++g_interrupts;
    g_sent.insert(g_sent.end(), c.r, c.r + 16);
    g_sent.insert(g_sent.end(), &c.fr[0][0], &c.fr[0][0] + 32);
    g_sent.insert(g_sent.end(), {c.pr, c.t, c.fpscr});
    if (g_change) set(kInput + (g_interrupts * 28u % 0x2000u), 0x3F000000u + g_interrupts), set(kRecords + g_interrupts % kRecordCount * 32 + 4, 0x3F000000u + g_interrupts * 9);
    rt::g_irq_pending.store(true);
}

struct Outcome {
    rt::Context c;
    std::vector<uint32_t> sent;
    std::vector<uint8_t> ram;
};

Outcome run(Routine f, const rt::Context& before, const std::vector<uint8_t>& ram) {
    std::memcpy(g_ram.data(), ram.data(), kChanged);
    g_sent.clear();
    g_interrupts = 0;
    std::memset(rt::g_store_queues, 0x55, sizeof rt::g_store_queues);
    rt::g_irq_pending.store(true);
    rt::g_irq_service = interrupt;
    Outcome o{before, {}, {}};
    f(o.c, [](rt::Context&) { g_fell_back = true; });
    uint32_t queues[16];
    std::memcpy(queues, rt::g_store_queues, sizeof queues);
    g_sent.insert(g_sent.end(), queues, queues + 16);
    o.sent = g_sent, o.ram.assign(g_ram.begin(), g_ram.begin() + kChanged);
    return o;
}

bool same(const Outcome& a, const Outcome& b) { return !std::memcmp(&a.c, &b.c, sizeof a.c) && a.sent == b.sent && a.ram == b.ram; }

// Strips for send_strips: `numbers` of records, as a list is until it is first drawn.
void make_strips(uint32_t strips, bool numbers, uint32_t records) {
    uint32_t at = kList;
    for (uint32_t strip = 0; strip < strips; ++strip) {
        const uint32_t entries = 3 + next() % 9;
        set(at, entries), set(at + 4, next() % 3 | (next() % 2 ? 0x10000u : 0u));
        at += 8;
        for (uint32_t k = 0; k < entries; ++k, at += 16) {
            for (uint32_t w = 0; w < 3; ++w) set(at + 4 * w, next());
            const uint32_t record = next() % kRecordCount;
            set(at + 12, numbers ? record : records + record * 32);
        }
    }
}

}  // namespace

// The parts of the runtime the routines call.
namespace qilin::rt {
uint32_t bus_read(uint32_t, unsigned) { std::abort(); }
void bus_write(uint32_t a, uint32_t v, unsigned n) {
    if (n != 4) std::abort();
    if (a == 0xFF00003Cu) return g_sent.insert(g_sent.end(), {a, v}), void();
    if ((a & 0xFC000003u) != 0xE0000000u) std::abort();
    std::memcpy(g_store_queues + (a & 0x3Cu), &v, 4);
}
void bus_store32(uint32_t a, uint32_t v) { bus_write(a, v, 4); }
void bus_store_pair(uint32_t a, uint32_t low, uint32_t high) { bus_write(a, low, 4), bus_write(a + 4, high, 4); }
void bus_flush_store_queue(uint32_t a, uint32_t) {
    uint32_t w[8];
    std::memcpy(w, g_store_queues + (a & 32u), 32);
    g_sent.push_back(a);
    g_sent.insert(g_sent.end(), w, w + 8);
}
void provide_wrappers(std::span<const Wrapper>) {}
void nonlocal_return(Context&, uint32_t) { std::abort(); }
// The one routine they call: a list's numbers of records made their addresses (0x8C09424E).
void call(Context& c, uint32_t target, uint32_t) {
    if (target != msr::g_scene.number_records) std::abort();
#ifdef QILIN_SCENE_LIFTED
    lifted_number_records(c);
#else
    uint32_t at = c.r[5];
    for (uint32_t strip = 0; strip < c.r[6]; ++strip) {
        const uint32_t entries = ld32(at);
        at += 8;
        for (uint32_t k = 0; k < entries; ++k, at += 16) st32(at + 12, c.r[4] + ld32(at + 12) * 32);
    }
    c.r[0] = c.r[2] = c.r[3] = c.r[6] = 0, c.r[5] = c.r[7] = at;
    c.ret = c.pr;
#endif
}
}  // namespace qilin::rt

int main(int argc, char** argv) {
    const unsigned cases = argc > 1 ? static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)) : 12000;
    msr::g_scene = {.points = 0x8C0DE088u, .points_clipped = 0x8C0DE138u, .vertices = 0x8C0DE0E0u, .strips = 0x8C0944CCu,
                    .indexed = 0x8C0DC63Eu, .indexed_reversed = 0x8C0DC586u, .number_records = 0x8C09424Eu, .field = 0x8C0987B8u,
                    .view = 0x8C1AC3F0u, .lists = 0x8C1ADC5Cu, .facing_only = 0x8C1147E0u};
    rt::g_mem = g_ram.data() - kRam;
    size_t sent = 0;
    for (unsigned n = 0; n < cases; ++n) {
        g_random = 0x9E3779B9u * (n + 1) | 1u;
        const unsigned routine = n % 6;
        const bool odd_ones = n / 6 % 2;
        g_change = n / 12 % 2;
        for (uint32_t a = kRam; a < kRam + 0xC000u; a += 4) set(a, number(odd_ones));
        // The view, the materials and the lists they are for.
        for (uint32_t k = 0; k < 18; ++k) set(msr::g_scene.view + 4 * k, number(odd_ones));
        for (uint32_t k = 0; k < 24; ++k) set(msr::g_scene.lists + 4 * k, next());
        const uint32_t table = msr::g_scene.lists + msr::ScenePlaces::kListTable;
        set(table, kLists), set(table + 8, kLists + 64), set(kLists + 64, next() % 8);
        for (uint32_t k = 0; k < 8; ++k) set(kLists + 4 * k, 0x10000000u + (next() % 0x100000u) * 32);
        set(msr::g_scene.facing_only, next() % 4);
        rt::Context c;
        for (uint32_t& r : c.r) r = next();
        for (auto& bank : c.fr)
            for (uint32_t& f : bank) f = number(odd_ones);
        c.fpscr = rt::kFpscrDn, c.pr = 0x8C010000u, c.r[15] = kStack;
        for (uint32_t k = 0; k < kRecordCount; ++k) set(kRecords + 32 * k + 28, next() % 6 ? 0u : 1u << next() % 5);
        const uint32_t count = 1 + next() % 40;
        if (routine < 2) {
            c.r[4] = next() % 4 ? kRecords : kInput + 8, c.r[5] = kInput + 0x3000, c.r[6] = kInput, c.r[7] = count;
        } else if (routine == 2) {
            c.r[4] = kInput, c.r[5] = kRecords, c.r[6] = count, c.r[7] = kInput + 0x3000;
        } else if (routine == 3) {
            const uint32_t strips = next() % 12;
            const bool numbers = next() % 2;
            make_strips(strips, numbers, kRecords);
            c.r[4] = kRecords, c.r[5] = kList, c.r[6] = strips;
        } else {
            uint32_t at = kList;
            for (uint32_t strip = next() % 6; strip > 0; --strip) {
                const uint32_t entries = 1 + next() % 9;
                set16(at, entries), at += 2;
                for (uint32_t k = 0; k < entries; ++k, at += 2) set16(at, next() % kRecordCount);
            }
            set16(at, 0);
            c.r[4] = kRecords, c.r[5] = kList;
        }
        const std::vector<uint8_t> ram(g_ram.begin(), g_ram.begin() + kChanged);
        std::fesetround(n / 24 % 4 == 3 ? FE_TOWARDZERO : FE_TONEAREST);
        const Outcome vectors = run(kNative[routine], c, ram), scalar = run(kScalar[routine], c, ram);
        bool equal = same(vectors, scalar);
#ifdef QILIN_SCENE_LIFTED
        const Outcome lifted = run(g_lifted[routine], c, ram);
        const Outcome& other = equal ? lifted : scalar;
        equal = equal && same(vectors, lifted);
#else
        const Outcome& other = scalar;
#endif
        std::fesetround(FE_TONEAREST);
        if (!equal || g_fell_back) {
            std::printf("scene: case %u (routine %u) differs%s\n", n, routine, g_fell_back ? ": not run natively" : "");
            const auto *a = reinterpret_cast<const uint32_t*>(&vectors.c), *b = reinterpret_cast<const uint32_t*>(&other.c);
            for (size_t k = 0; k < sizeof(rt::Context) / 4; ++k)
                if (a[k] != b[k]) std::printf("  context word %zu: %08X, %08X\n", k, a[k], b[k]);
            for (size_t k = 0; k < vectors.sent.size() && k < other.sent.size(); ++k)
                if (vectors.sent[k] != other.sent[k]) {
                    std::printf("  sent %zu of %zu, %zu: %08X, %08X\n", k, vectors.sent.size(), other.sent.size(), vectors.sent[k], other.sent[k]);
                    break;
                }
            for (size_t k = 0; k < kChanged; ++k)
                if (vectors.ram[k] != other.ram[k]) {
                    std::printf("  memory at %08zX: %02X, %02X\n", kRam + k, vectors.ram[k], other.ram[k]);
                    break;
                }
            return 1;
        }
        sent += vectors.sent.size();
    }
    std::printf("scene: %u cases the same (%zu words sent)\n", cases, sent);
    return 0;
}
