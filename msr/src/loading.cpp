// The parts of the game's file reader that a loading screen spends its time in:
//
//   unpack_byte   one byte of a packed file, from the sector in memory. The game calls it for every
//                 byte, and it calls another for each byte it takes. Here it is one routine; only a
//                 byte that needs the next sector goes the game's way.
//   the waits     for the disc to have read a sector, and for a file to be done: the game asks
//                 again and again. What it asks about changes only in an interrupt, so from the
//                 second time on these let the thread sleep until there is one (QILIN_IDLE), and
//                 the processor rests while a race loads. (Not the first time: what is ready is
//                 taken at once.)
//
// Everything else is as the lifted code has it, and must be: the memory, the stack's dead words
// with it, all registers at the return, and every point where interrupts are let in.
#include "loading.hpp"

#include <array>
#include <span>

namespace msr {

namespace rt = qilin::rt;

LoadingPlaces g_loading;

namespace {

bool in_ram(uint32_t at, uint32_t bytes) { return rt::in_ram(at) && rt::in_ram(at + bytes - 1); }

// The reader's words (from g_loading.reader).
constexpr uint32_t kFile = 0, kPosition = 12, kSectors = 16, kFilling = 160, kSector = 164, kFull = 168, kBytes = 172;

void push(uint32_t& r15, uint32_t v) { rt::st32(r15 -= 4, v); }
uint32_t pop(uint32_t& r15) {
    const uint32_t v = rt::ld32(r15);
    r15 += 4;
    return v;
}

void call_game(rt::Context& c, uint32_t target, uint32_t from) {
    c.pr = from + 4;
    rt::call(c, target, from);
    rt::returned_to(c, from + 4, from);
}

// Interrupts, while waiting: from the second time on, the next one is waited for.
void wait(rt::Context& c, uint32_t r15, bool again) {
    if (again) QILIN_IDLE(r15);
    else QILIN_POLL_IRQ(r15);
}

}  // namespace

// The packed file's state, at r4.
namespace {
constexpr uint32_t kOut = 0, kOutEnd = 4, kTo = 8, kBack = 12, kRun = 16, kFlags = 20, kShift = 24, kMask = 28, kFlagsUsed = 32;
}

void unpack_byte(rt::Context& c, rt::Body body) {
    uint8_t* const mem = rt::g_mem;
    const uint32_t at = c.r[4], r15 = c.r[15], reader = g_loading.reader;
    if (!in_ram(at, 36) || !in_ram(r15 - 28, 28)) return body(c);
    uint32_t position = rt::ld32(mem, reader + kPosition);
    // (Six bytes at most: four of flags, two of a run.)
    if ((position & 0x7FFu) - 1 >= 0x7FFu - 6) return body(c);
    const uint32_t entry = g_loading.unpack_byte, sector = rt::ld32(mem, reader + kBytes);
    rt::st32(mem, r15 - 4, c.r[14]), rt::st32(mem, r15 - 8, c.r[13]), rt::st32(mem, r15 - 12, c.r[8]), rt::st32(mem, r15 - 16, c.pr);
    const auto next = [&] { return static_cast<uint32_t>(rt::ld8(mem, sector + (position++ & 0x7FFu))); };
    const auto taken = [&](uint32_t from) {  // what the routine that takes a byte leaves
        rt::st32(mem, reader + kPosition, position);
        rt::st32(mem, r15 - 20, at), rt::st32(mem, r15 - 24, g_loading.read_byte), rt::st32(mem, r15 - 28, from + 4);
    };
    uint32_t run = rt::ld32(mem, at + kRun);
    if (run == 0 && rt::ld32(mem, at + kFlagsUsed) == 0) {
        // Thirty flags, and the split of the runs' two bytes that goes with them.
        uint32_t flags = 0;
        for (int k = 0; k < 4; ++k) flags = flags << 8 | next();
        taken(entry + 0x40);
        const uint32_t split = 0u - (flags & 3u);
        rt::st32(mem, at + kFlags, flags);
        rt::st32(mem, at + kShift, split + 14);
        rt::st32(mem, at + kMask, rt::shad(0x3FFFu, split));
    }
    uint32_t value;
    if (static_cast<int32_t>(rt::ld32(mem, at + kFlags)) >= 0) {
        value = next();
        taken(entry + 0xAA);
    } else {
        c.r[1] = run;
        if (run == 0) {  // a run of what came before: its length, and how far back
            uint32_t both = next() << 8;
            both |= next();
            taken(entry + 0x76);
            run = rt::shad(both, 0u - rt::ld32(mem, at + kShift)) + 3;
            c.r[1] = (both & rt::ld32(mem, at + kMask)) + 1;
            rt::st32(mem, at + kBack, c.r[1]);
        }
        value = rt::ld8(mem, rt::ld32(mem, at + kTo) - rt::ld32(mem, at + kBack));
        rt::st32(mem, at + kRun, --run);
    }
    if (rt::ld32(mem, at + kOut) == rt::ld32(mem, at + kOutEnd)) value |= 0x8000u;  // past the end
    c.t = 0;
    if (run == 0) {
        const uint32_t used = rt::ld32(mem, at + kFlagsUsed) + 1;
        rt::st32(mem, at + kFlags, rt::ld32(mem, at + kFlags) << 1);
        c.t = used == 30;
        rt::st32(mem, at + kFlagsUsed, used == 30 ? 0 : used);
    }
    c.r[0] = c.r[4] = value;
    rt::st32(mem, at + kTo, c.r[3] = rt::ld32(mem, at + kTo) + 1);
    rt::st32(mem, at + kOutEnd, c.r[2] = rt::ld32(mem, at + kOutEnd) + 1);
    c.ret = c.pr;
}

void wait_done(rt::Context& c, rt::Body) {
    const uint32_t entry = g_loading.wait_done;
    uint32_t r15 = c.r[15];
    push(r15, c.r[14]), push(r15, c.pr), push(r15, c.r[4]);
    for (bool again = false;; again = true) {
        wait(c, r15, again);
        c.r[4] = rt::ld32(r15), c.r[14] = g_loading.done, c.r[15] = r15;
        call_game(c, g_loading.done, entry + 0xA);
        if (c.r[0] == 0) break;
    }
    c.t = 1;
    r15 = c.r[15] + 4;
    c.pr = pop(r15), c.r[14] = pop(r15), c.r[15] = r15;
    c.ret = c.pr;
}

void read_ahead(rt::Context& c, rt::Body) {
    const uint32_t entry = g_loading.read_ahead, reader = g_loading.reader;
    uint32_t r15 = c.r[15];
    push(r15, c.r[14]), push(r15, c.r[13]), push(r15, c.pr);
    c.r[3] = rt::ld32(g_loading.reads) + 1;
    rt::st32(g_loading.reads, c.r[3]);
    for (;;) {
        c.r[4] = rt::ld32(reader + kFile), c.r[13] = g_loading.status, c.r[14] = reader, c.r[15] = r15;
        call_game(c, g_loading.status, entry + 0x1E);
        const uint32_t status = c.r[0];
        if (status == 0) {
            c.t = 1;
            c.r[0] = kFilling, c.r[2] = g_loading.request, c.r[3] = reader + kSectors, c.r[4] = rt::ld32(reader + kFile), c.r[5] = 2048;
            c.r[6] = rt::ld32(reader + kSectors + rt::ld32(reader + kFilling) * 4);
            call_game(c, g_loading.request, entry + 0x3A);
            c.r[0] = 1;
            break;
        }
        wait(c, r15, status != 2);
        c.r[4] = status, c.t = status == 2;
        if (status == 2) {
            c.r[0] = 0;
            break;
        }
    }
    r15 = c.r[15];
    c.pr = pop(r15), c.r[13] = pop(r15), c.r[14] = pop(r15), c.r[15] = r15;
    c.ret = c.pr;
}

void next_sector(rt::Context& c, rt::Body) {
    const uint32_t entry = g_loading.next_sector, reader = g_loading.reader;
    uint32_t r15 = c.r[15];
    push(r15, c.r[14]), push(r15, c.r[13]), push(r15, c.r[12]), push(r15, c.pr);
    const uint32_t next = (rt::ld32(reader + kSector) + 1) & 31u;
    const auto ask = [&](uint32_t target, uint32_t from) {
        c.r[0] = kFilling, c.r[3] = next, c.r[13] = next, c.r[14] = reader, c.r[15] = r15, c.t = 1;
        call_game(c, target, from);
    };
    if (rt::ld32(reader + kFull) == 0 && rt::ld32(reader + kFilling) == next) ask(g_loading.read_ahead, entry + 0x24);
    bool read = false;
    for (bool again = false; !read && next == rt::ld32(reader + kFilling); again = true) {
        wait(c, r15, again);
        c.r[4] = rt::ld32(reader + kFile), c.r[12] = g_loading.status;
        ask(g_loading.status, entry + 0x32);
        read = c.r[0] == 2;
    }
    c.t = read;
    const uint32_t before = rt::ld32(reader + kSector);
    c.r[1] = reader + kSector;
    rt::st32(reader + kSector, (before + 1) & 31u);
    c.pr = pop(r15), c.r[12] = pop(r15);
    c.r[3] = reader + kSectors;
    c.r[0] = rt::ld32(reader + kSectors + next * 4);
    c.r[13] = pop(r15), c.r[14] = pop(r15), c.r[15] = r15;
    c.ret = c.pr;
}

void install_loading(const GamePlaces& places) {
    g_loading = places.loading;
    static std::array<rt::Wrapper, 4> wrappers{{{0, "MSR: a packed file's byte", unpack_byte},
                                                {0, "MSR: a wait for a file", wait_done},
                                                {0, "MSR: a file read ahead", read_ahead},
                                                {0, "MSR: a file's next sector", next_sector}}};
    const uint32_t entries[] = {g_loading.unpack_byte, g_loading.wait_done, g_loading.read_ahead, g_loading.next_sector};
    // (Another region's build may have only some of them as they are here.)
    for (size_t k = 0; k < wrappers.size(); ++k)
        if ((wrappers[k].entry = entries[k]) != 0) rt::provide_wrappers(std::span(&wrappers[k], 1));
}

}  // namespace msr
