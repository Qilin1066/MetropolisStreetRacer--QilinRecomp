// The native file reader (msr/src/loading.cpp): packed files made here from random bytes and runs
// come out as they went in, each byte once and the state in step; and the waits: what is ready is
// taken at once, what isn't is waited for with the thread asleep, and a sector is asked for once.
// No game files.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../src/loading.hpp"
#include "guest.hpp"
#include "system.hpp"

namespace rt = qilin::rt;

#ifdef QILIN_LOADING_LIFTED
using Lifted = void (*)(rt::Context&, rt::Body);
extern const Lifted g_lifted[4];  // (a local comparison with a disc's lifted code)
void lifted_call(rt::Context& c, uint32_t target);
#endif

namespace {

constexpr uint32_t kRam = 0x8C000000u, kRamBytes = 0x600000u, kStack = kRam + 0x8000u, kState = kRam + 0x100u, kSector = kRam + 0x1000u, kOut = kRam + 0x20000u;
constexpr uint32_t kFile = kRam + 0x200u;
std::vector<uint8_t> g_ram(kRamBytes + 64);
std::vector<uint8_t> g_packed;
size_t g_packed_at = 0;
uint32_t g_random = 1, g_until_ready = 0, g_ready_state = 0, g_asleep = 0, g_requests = 0;
int g_failures = 0;
bool g_poll_always = false;    // (the lifted waits ask without sleeping: an interrupt at each poll)
std::vector<uint32_t> g_seen;  // the registers at each interrupt

uint32_t next() {
    g_random ^= g_random << 13, g_random ^= g_random >> 17, g_random ^= g_random << 5;
    return g_random;
}
uint32_t get(uint32_t at) { return rt::ld32(at); }
void set(uint32_t at, uint32_t v) { rt::st32(at, v); }
void check(bool right, const char* what) {
    if (!right && g_failures++ < 20) std::printf("loading: %s\n", what);
}

// What a wait asks about changes in the interrupt after `g_until_ready` more.
void interrupt(rt::Context& c) {
    g_seen.insert(g_seen.end(), c.r, c.r + 16);
    g_seen.insert(g_seen.end(), {c.pr, c.t});
    if (g_until_ready && --g_until_ready == 0) {
        rt::st16(kFile + 0x4A, g_ready_state);
        set(0x8C5C405Cu + 3 * 128 + 4, 0);
    }
    if (g_poll_always) rt::g_irq_pending.store(true);
}

void fill_sector() {
    for (uint32_t k = 0; k < 2048; ++k) rt::st8(kSector + k, g_packed_at < g_packed.size() ? g_packed[g_packed_at++] : 0);
}

// The game's routine that takes a byte, and the ones the waits call.
void game_code(rt::Context& c, uint32_t target) {
#ifdef QILIN_LOADING_LIFTED
    if (target != msr::g_loading.next_sector && target != msr::g_loading.request && target != msr::g_loading.read_ahead) return lifted_call(c, target);
#endif
    const uint32_t reader = msr::g_loading.reader;
    if (target == msr::g_loading.read_byte) {
        const uint32_t position = get(reader + 12), at = position & 0x7FFu;
        set(reader + 12, position + 1);
        if (at == 0) fill_sector();
        c.r[0] = rt::ld8s(get(reader + 172) + at);
    } else if (target == msr::g_loading.next_sector) {
        fill_sector();
        c.r[0] = kSector;
    } else if (target == msr::g_loading.request) {
        ++g_requests;
        c.r[0] = 0;
    } else if (target == msr::g_loading.status) {
        c.r[0] = rt::ld16s(c.r[4] + 0x4A);
    } else if (target == msr::g_loading.done) {
        c.r[0] = get(0x8C5C405Cu + c.r[4] * 128 + 4) ? 0xFFFFFFFFu : 0;
    } else if (target == msr::g_loading.read_ahead) {
        msr::read_ahead(c, nullptr);
    } else {
        std::abort();
    }
    c.ret = c.pr;
}

// The unpacking, as the format has it, for the bytes the native routine leaves to the game.
[[maybe_unused]] void plain_unpack(rt::Context& c) {
    const uint32_t at = c.r[4];
    const auto byte = [&] {
        rt::Context own = c;
        own.pr = 0x8C010000u;
        game_code(own, msr::g_loading.read_byte);
        return own.r[0] & 0xFFu;
    };
    if (get(at + 16) == 0 && get(at + 32) == 0) {
        uint32_t flags = 0;
        for (int k = 0; k < 4; ++k) flags = flags << 8 | byte();
        set(at + 20, flags), set(at + 24, 14 - (flags & 3)), set(at + 28, 0x3FFFu >> (flags & 3));
    }
    if (get(at + 20) >> 31) {
        if (get(at + 16) == 0) {
            const uint32_t high = byte(), both = high << 8 | byte();
            set(at + 16, (both >> get(at + 24)) + 3), set(at + 12, (both & get(at + 28)) + 1);
        }
        c.r[0] = rt::ld8(get(at + 8) - get(at + 12));
        set(at + 16, get(at + 16) - 1);
    } else {
        c.r[0] = byte();
    }
    if (get(at) == get(at + 4)) c.r[0] |= 0x8000u;
    if (get(at + 16) == 0) set(at + 20, get(at + 20) << 1), set(at + 32, (get(at + 32) + 1) % 30);
    set(at + 8, get(at + 8) + 1), set(at + 4, get(at + 4) + 1);
    c.ret = c.pr;
}

// A packed file: 30 codes behind each four bytes of flags, the last two bits the split.
std::vector<uint8_t> pack(uint32_t bytes) {
    std::vector<uint8_t> out;
    g_packed.clear();
    while (out.size() < bytes) {
        const uint32_t split = next() % 4, dense = next() % 4;
        const size_t flags_at = g_packed.size();
        g_packed.resize(flags_at + 4);
        uint32_t flags = split;
        for (int code = 0; code < 30; ++code) {
            if (out.empty() || next() % 4 >= dense) {
                g_packed.push_back(static_cast<uint8_t>(next())), out.push_back(g_packed.back());
                continue;
            }
            flags |= 0x80000000u >> code;
            const uint32_t farthest = (0x3FFFu >> split) + 1, back = 1 + next() % static_cast<uint32_t>(out.size() < farthest ? out.size() : farthest);
            const uint32_t length = next() % (4u << split), both = length << (14 - split) | (back - 1);
            g_packed.push_back(static_cast<uint8_t>(both >> 8)), g_packed.push_back(static_cast<uint8_t>(both));
            for (uint32_t k = 0; k < length + 3; ++k) out.push_back(out[out.size() - back]);
        }
        for (int k = 0; k < 4; ++k) g_packed[flags_at + k] = static_cast<uint8_t>(flags >> (24 - 8 * k));
    }
    return out;
}

rt::Context registers() {
    rt::Context c;
    for (uint32_t& r : c.r) r = next();
    c.pr = 0x8C010000u, c.r[15] = kStack;
    return c;
}

// A wait: the routine, the state asked about until the interrupt that changes it, and after.
bool same_wait(unsigned routine, uint32_t before, uint32_t after, uint32_t interrupts, uint32_t filling, bool lifted, std::vector<uint32_t>* seen, rt::Context& c) {
    const uint32_t reader = msr::g_loading.reader;
    rt::st16(kFile + 0x4A, interrupts ? before : after), rt::st16(kFile + 0x4C, 1);
    set(0x8C5C405Cu + 3 * 128 + 4, interrupts ? 1u : 0u);
    set(reader, kFile), set(reader + 160, filling), set(reader + 164, 4), set(reader + 168, 0);
    for (uint32_t k = 0; k < 32; ++k) set(reader + 16 + 4 * k, kSector + 0x800 * k);
    g_until_ready = interrupts, g_ready_state = after, g_asleep = g_requests = 0;
    g_seen.clear();
    rt::g_irq_pending.store(g_poll_always);
    c.r[4] = 3;
    constexpr void (*kNative[3])(rt::Context&, rt::Body) = {msr::wait_done, msr::read_ahead, msr::next_sector};
#ifdef QILIN_LOADING_LIFTED
    if (lifted) g_lifted[1 + routine](c, nullptr);
    else
#endif
        kNative[routine](c, nullptr);
    (void)lifted;
    if (seen) *seen = g_seen;
    return g_until_ready == 0;
}

}  // namespace

// The parts of the runtime the routines call.
namespace qilin::rt {
uint32_t bus_read(uint32_t, unsigned) { std::abort(); }
void bus_write(uint32_t, uint32_t, unsigned) { std::abort(); }
void bus_store32(uint32_t, uint32_t) { std::abort(); }
void bus_store_pair(uint32_t, uint32_t, uint32_t) { std::abort(); }
void bus_flush_store_queue(uint32_t, uint32_t) { std::abort(); }
void provide_wrappers(std::span<const Wrapper>) {}
void nonlocal_return(Context&, uint32_t) { std::abort(); }
void call(Context& c, uint32_t target, uint32_t) { game_code(c, target); }
void idle_wait() {
    ++g_asleep;
    g_irq_pending.store(true);
}
}  // namespace qilin::rt

int main() {
    msr::g_loading = {.unpack_byte = 0x8C097054u, .read_byte = 0x8C02E76Cu, .wait_done = 0x8C02D972u, .read_ahead = 0x8C02E30Eu,
                      .next_sector = 0x8C02E388u, .done = 0x8C1239C8u, .status = 0x8C120DFCu, .request = 0x8C120D50u,
                      .reader = 0x8C4E2268u, .reads = 0x8C4F37A4u};
    rt::g_mem = g_ram.data() - kRam;
    rt::g_irq_service = interrupt;
    const uint32_t reader = msr::g_loading.reader;
    size_t unpacked = 0, left_to_the_game = 0;
    static size_t bodies = 0;
#ifdef QILIN_LOADING_LIFTED
    constexpr unsigned kFiles = 4;
#else
    constexpr unsigned kFiles = 40;
#endif
    for (unsigned file = 0; file < kFiles; ++file) {
        g_random = 0x9E3779B9u * (file + 1) | 1u;
        const std::vector<uint8_t> plain = pack(20010);  // (read a little past the end the game is told)
        g_packed_at = 0;
        std::memset(g_ram.data(), 0, 0x40000);
        set(reader + 12, 0), set(reader + 172, kSector);
        set(kState, 20000), set(kState + 8, kOut);
        for (uint32_t k = 0; k < 20010; ++k) {
            rt::Context c = registers();
            c.r[4] = kState;
            const rt::Context before = c;
#ifdef QILIN_LOADING_LIFTED
            // The lifted routine first, on the same memory; then the native one.
            static std::vector<uint8_t> low, words, low_after, words_after;
            const auto keep = [&](std::vector<uint8_t>& a, std::vector<uint8_t>& b) {
                a.assign(g_ram.begin(), g_ram.begin() + 0x9000), b.assign(&g_ram[reader - kRam], &g_ram[reader - kRam] + 256);
            };
            keep(low, words);
            const size_t packed_at = g_packed_at;
            rt::Context other = c;
            g_lifted[0](other, nullptr);
            keep(low_after, words_after);
            std::memcpy(g_ram.data(), low.data(), low.size()), std::memcpy(&g_ram[reader - kRam], words.data(), 256);
            g_packed_at = packed_at;
            msr::unpack_byte(c, [](rt::Context& own) { ++bodies, g_lifted[0](own, nullptr); });
            keep(low, words);
            if (std::memcmp(&c, &other, sizeof c) || low != low_after || words != words_after) return std::printf("loading: byte %u of file %u isn't as lifted\n", k, file), 1;
#else
            msr::unpack_byte(c, [](rt::Context& own) { ++bodies, plain_unpack(own); });
#endif
            check((c.r[0] & 0xFFu) == plain[k], "a byte came out wrong");
            check((c.r[0] >> 15 & 1u) == (k == 20000 ? 1u : 0u), "the end isn't where it is");
            check(!std::memcmp(c.r + 5, before.r + 5, 11 * 4), "a register wasn't kept");
            rt::st8(kOut + k, c.r[0]);
            ++unpacked;
        }
    }
    left_to_the_game = bodies;
    check(left_to_the_game * 50 < unpacked, "too many bytes were left to the game");

    for (unsigned n = 0; n < 600; ++n) {
        g_random = 0x9E3779B9u * (n + 1) | 1u;
        const unsigned routine = n % 3;
        const uint32_t interrupts = n / 3 % 5;
        // (A sector being read: state 1. Read: 0, or 2 for the next sector's wait.)
        const uint32_t after = routine == 2 ? 2 : n / 15 % 2 ? 2 : 0;
        const uint32_t filling = routine == 2 && n / 30 % 2 ? 9 : 5;
        const uint32_t waits = routine == 2 && filling == 9 ? 0 : interrupts;
        rt::Context c = registers();
        const rt::Context before = c;
        std::vector<uint32_t> seen;
        check(same_wait(routine, 1, after, waits, filling, false, &seen, c), "a wait ended early");
        const uint32_t asleep = g_asleep, requests = g_requests;
        check(!std::memcmp(c.r + 8, before.r + 8, 8 * 4), "a wait didn't keep a register");
        if (routine == 0) check(asleep == waits, "a wait for a file didn't sleep");
        if (routine == 1) check(asleep == waits && requests == (after == 0 ? 1u : 0u), "a sector wasn't asked for once");
        if (routine == 2) check(c.r[0] == kSector + 0x800 * 5 && get(reader + 164) == 5, "the next sector isn't the next");
        if (waits == 0) check(asleep == 0, "what was ready was waited for");
#ifdef QILIN_LOADING_LIFTED
        rt::Context own = before, other = before;
        std::vector<uint32_t> seen_lifted;
        g_poll_always = true;
        same_wait(routine, 1, after, waits, filling, false, &seen, own);
        same_wait(routine, 1, after, waits, filling, true, &seen_lifted, other);
        g_poll_always = false;
        if (std::memcmp(&own, &other, sizeof own) || seen != seen_lifted) {
            for (size_t k = 0; k < sizeof c / 4; ++k)
                if (const uint32_t a = reinterpret_cast<const uint32_t*>(&own)[k], b = reinterpret_cast<const uint32_t*>(&other)[k]; a != b) std::printf("  context word %zu: %08X, %08X\n", k, a, b);
            for (size_t k = 0; k < seen.size() && k < seen_lifted.size(); ++k)
                if (seen[k] != seen_lifted[k]) std::printf("  seen %zu: %08X, %08X\n", k, seen[k], seen_lifted[k]);
            return std::printf("loading: wait %u isn't as lifted (%zu, %zu seen)\n", n, seen.size(), seen_lifted.size()), 1;
        }
#endif
    }
    std::printf("loading: %zu bytes unpacked, %zu of them the game's way; %d failures\n", unpacked, left_to_the_game, g_failures);
    return g_failures != 0;
}
