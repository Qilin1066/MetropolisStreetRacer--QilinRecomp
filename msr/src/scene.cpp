// The routines that draw the race's scenery, written with the host's vectors: the busiest of the
// game while driving. Two kinds:
//
//   points       r6: points of four numbers. Each is taken through the matrix at r5, divided by its
//                depth and kept in a record of 32 bytes at r4: x, y, 1 / depth, and two words of the
//                caller's. One of them also notes which of the view's edges the point is beyond, and
//                gives back what all the points have in common. A third (r4: points, each with two
//                words of its own; r5: the records) makes vertices ready to send, their colour from
//                the table at r7.
//   strips       vertices from such records into the store queues, `pref` sending each: strips kept
//                as a list of 16-byte entries (texture coordinates, colour, the point's record), or
//                as lists of numbers of records.
//
// As 18 Wheeler's (wheeler/src/points.cpp): what the lifted code does one register at a time, kept
// in the context in memory, is four at a time here, and the matrix is made ready once. Everything
// else is the same, and must be: each result's bits (guest.hpp's rules), the order of what reaches
// memory, every point where interrupts are let in, what they find in the registers (they keep them
// on the game's stack), and all registers at the return. Anything unusual is left to the lifted
// code: another precision, or lists outside the main memory.
#include "scene.hpp"

#include <array>
#include <cstring>
#include <span>

#include "game_places.hpp"
#include "vectors.hpp"

namespace msr {

namespace rt = qilin::rt;

// (The test, msr/tests/scene_test.cpp, compiles this file a second time without vectors and
// compares the two.)
#ifdef QILIN_VECTORS_SCALAR
#define place_points place_points_scalar
#define place_points_clipped place_points_clipped_scalar
#define place_vertices place_vertices_scalar
#define send_strips send_strips_scalar
#define send_indexed send_indexed_scalar
#define send_indexed_reversed send_indexed_reversed_scalar
#endif

namespace {

using namespace rt::vectors;

constexpr uint32_t kMost = 0x10000;  // points a call: more is no list

bool usual(const rt::Context& c) { return !(c.fpscr & (rt::kFpscrPr | rt::kFpscrSz | rt::kFpscrFr)); }
bool in_ram(uint32_t at, uint32_t bytes) { return at + bytes > at && rt::in_ram(at) && rt::in_ram(at + bytes - 1); }

Four load(uint32_t at) {
    uint32_t w[4];
    std::memcpy(w, rt::g_mem + at, 16);
    return four(w);
}

// Interrupts are let in here. When one is served `keep` first puts the registers it is to find into
// the context.
template <class Keep>
inline void interrupts(rt::Context& c, uint32_t r15, Keep&& keep) {
    if (!rt::g_irq_pending.load(std::memory_order_relaxed)) [[likely]] return;
    if (rt::g_exact_left <= 1) keep();
    rt::poll_irq(c, r15);
}

// ---- points ----

void keep_three(uint32_t* to, Four v) {
    uint32_t w[4];
    store(w, v);
    std::memcpy(to, w, 12);
}

// x, y, 1 / depth.
inline Four over_depth(Four v, Four inverse_depth) {
    uint32_t w[4], i[4];
    store(w, product(v, inverse_depth)), store(i, inverse_depth);
    w[2] = i[0];
    return four(w);
}

template <class Each>
inline void each_point(rt::Context& c, uint32_t r15, const Matrix& matrix, Each&& each) {
    uint32_t* const fr = c.fr[0];
    uint32_t from = c.r[6], to = c.r[4], left = c.r[7];
    Four v = matrix.of(load(from)), placed = four(fr + 8);
    const uint32_t fr11 = fr[11];
    from += 16;
    const auto keep = [&] { store(fr + 4, v), keep_three(fr + 8, placed); };
    do {
        interrupts(c, r15, keep);
        placed = over_depth(v, inverse<2>(v));
        const Four next = load(from);
        from += 16;
        v = matrix.of(next);
        each(to, placed);
        to += 32;
    } while (--left);
    keep();
    fr[11] = fr11;
    c.r[4] = to - 28, c.r[5] += 64, c.r[6] = from, c.r[7] = 0;
}

// The lists of the two routines below: the points (one past the last is read), the records.
bool points_as_usual(const rt::Context& c) {
    const uint32_t n = c.r[7];
    return usual(c) && n - 1 < kMost && in_ram(c.r[6], 16 * n + 16) && in_ram(c.r[4], 32 * n) && in_ram(c.r[5], 64);
}

}  // namespace

void place_points(rt::Context& c, rt::Body body) {
    if (!points_as_usual(c)) return body(c);
    std::memcpy(c.fr[1], rt::g_mem + c.r[5], 64);
    const uint32_t word = c.r[0];
    each_point(c, c.r[15], Matrix(c.fr[1]), [word](uint32_t to, Four placed) {
        uint32_t w[4];
        store(w, placed);
        w[3] = word;
        std::memcpy(rt::g_mem + to + 4, w, 16);
        rt::st32(to + 28, 0);
    });
    c.r[1] = 0;
    c.t = 1;
    c.ret = c.pr;
}

// The view's edges are at `view` (x and y from, x and y to), with the nearest depth's inverse 60
// bytes on.
void place_points_clipped(rt::Context& c, rt::Body body) {
    if (!points_as_usual(c) || !in_ram(c.r[15] - 16, 16) || !in_ram(g_scene.view, 72)) return body(c);
    uint32_t* const fr = c.fr[0];
    const uint32_t saved[3] = {fr[12], fr[13], fr[14]}, r15 = c.r[15];
    for (uint32_t k = 0; k < 3; ++k) rt::st32(r15 - 4 - 4 * k, saved[k]);
    rt::st32(r15 - 16, c.r[8]);
    std::memcpy(fr, rt::g_mem + g_scene.view, 16);
    std::memcpy(c.fr[1], rt::g_mem + c.r[5], 64);
    fr[11] = 0;
    std::memcpy(fr + 12, rt::g_mem + g_scene.view + 60, 12);
    const auto number = [](uint32_t b) { return rt::f32(rt::in(b)); };
    const float left = number(fr[0]), top = number(fr[1]), right = number(fr[2]), bottom = number(fr[3]), nearest = number(fr[12]);
    uint32_t every = 0xFFFFFFFFu, any = 0, beyond = 0;
    each_point(c, r15 - 16, Matrix(c.fr[1]), [&](uint32_t to, Four placed) {
        uint32_t w[4];
        store(w, placed);
        const float x = rt::f32(w[0]), y = rt::f32(w[1]), depth = rt::f32(w[2]);
        const uint32_t before = uint32_t{top > y} << 1 | uint32_t{left > x}, past = uint32_t{y > bottom} << 1 | uint32_t{x > right};
        // (Behind the eye: the edges the other way round.)
        beyond = depth < 0.0f ? 16u | before << 2 | past : past << 2 | before | uint32_t{depth > nearest} << 4;
        w[3] = 24;
        std::memcpy(rt::g_mem + to + 4, w, 16);
        rt::st32(to + 28, beyond);
        every &= beyond, any |= beyond;
    });
    for (uint32_t k = 0; k < 3; ++k) fr[12 + k] = saved[k];
    c.r[0] = every ? 0xFFFFFFFFu : any;
    c.r[1] = beyond, c.r[2] = any, c.r[3] = every, c.r[5] = 0, c.r[15] = r15;
    c.t = every == 0;
    c.ret = c.pr;
}

void place_vertices(rt::Context& c, rt::Body body) {
    uint32_t from = c.r[4], to = c.r[5], left = c.r[6];
    const uint32_t table = c.r[7];
    if (!usual(c) || left - 1 >= kMost || !in_ram(from, 24 * left + 16) || !in_ram(to, 32 * left)) return body(c);
    uint32_t* const fr = c.fr[0];
    const Matrix matrix(c.fr[1]);
    Four v = matrix.of(load(from)), depth = inverse<2>(v);
    from += 16;
    uint32_t r1 = 0, r2 = 0, r3 = 0;
    const auto keep = [&] {
        uint32_t w[4];
        store(fr, v), store(w, depth);
        fr[4] = fr[0], fr[5] = fr[1], fr[6] = w[0];
    };
    do {
        interrupts(c, c.r[15], keep);
        r1 = rt::ld32(from), r2 = rt::ld32(from + 4);
        const Four next = load(from + 8);
        r3 = rt::ld32(table + (r1 & 0xFFu) * 4);
        from += 24;
        uint32_t p[4], i[4];
        store(p, product(v, depth)), store(i, depth);
        v = matrix.of(next);
        const uint32_t w[6] = {r3, r2, r1, i[0], p[1], p[0]};
        std::memcpy(rt::g_mem + to + 4, w, 24);
        depth = inverse<2>(v);
        to += 32;
    } while (--left);
    keep();
    c.r[0] = table, c.r[1] = r1, c.r[2] = r2, c.r[3] = r3, c.r[4] = from, c.r[5] = to + 28, c.r[6] = 0, c.r[7] = 0xFFu;
    c.t = 1;
    c.ret = c.pr;
}

// ---- strips ----

namespace {

constexpr uint32_t kQueues = 0xE0000000u, kLast = 0xF0000000u;  // (also a vertex's first word: one of a strip, its last)

// Where the game keeps how far a list of the picture's has got: its address, and the queues' (their
// area set for it: QACR1's, twice, as the game does).
uint32_t queues_for(uint32_t address) {
    const uint32_t area = static_cast<uint32_t>(static_cast<int32_t>(address) >> 24);
    rt::st32(0xFF00003Cu, area);
    rt::st32(0xFF00003Cu, area);
    return (address & 0x03FFFFFFu) | kQueues;
}

// Words for the queue at `to`: 32 bytes' worth, or their first seven.
template <uint32_t Words>
inline void queue(uint32_t to, const uint32_t* w) {
    if (to % 32 == 0) [[likely]] std::memcpy(rt::g_store_queues + (to & 32u), w, 4 * Words);
    else
        for (uint32_t k = Words; k-- > 0;) rt::st32(to + 4 * k, w[k]);
}

// A vertex of an indexed list: 24 bytes of its record, in order or backwards, behind its first word.
template <bool Reversed>
inline void send_record(uint32_t to, uint32_t record, uint32_t first, uint32_t pc) {
    uint32_t w[8];
    w[0] = first;
    if (rt::in_ram(record) && rt::in_ram(record + 20)) [[likely]] std::memcpy(w + 1, rt::g_mem + record, 24);
    else
        for (uint32_t k = 0; k < 6; ++k) w[1 + (Reversed ? k : 5 - k)] = rt::ld32(record + 4 * (Reversed ? k : 5 - k));
    if constexpr (Reversed)
        for (uint32_t k = 0; k < 3; ++k) std::swap(w[1 + k], w[6 - k]);
    w[7] = 0;
    queue<8>(to, w);
    rt::pref(to, pc);
}

template <bool Reversed>
void indexed(rt::Context& c, rt::Body body) {
    const uint32_t r15 = c.r[15] - 16, tables = g_scene.lists;
    if (!in_ram(r15, 16)) return body(c);
    const uint32_t kept = (rt::ld32(rt::ld32(tables + ScenePlaces::kListTable + 8)) << 2) + rt::ld32(tables + ScenePlaces::kListTable), address = rt::ld32(kept);
    rt::st32(r15 + 12, c.r[14]), rt::st32(r15 + 8, c.r[11]), rt::st32(r15 + 4, c.r[10]);
    const uint32_t records = c.r[4] + 4;
    uint32_t list = c.r[5];
    const uint32_t start = queues_for(address);
    rt::st32(r15, start);
    uint32_t to = start, record = 0, r4 = address;
    const auto next = [&] {
        const uint32_t v = rt::ld16s(rt::g_mem, list);
        list += 2;
        return v;
    };
    const auto keep = [] {};
    while (uint32_t left = next()) {
        for (;;) {
            interrupts(c, r15, keep);
            const bool last = --left == 0;
            if (!last) interrupts(c, r15, keep);
            record = records + (next() << 5);
            rt::pref(record, 0);
            send_record<Reversed>(to, record, last ? kLast : kQueues, (Reversed ? g_scene.indexed_reversed : g_scene.indexed) + (last ? 0x98u : 0x68u));
            to += 32;
            if (last) break;
        }
        r4 = Reversed ? record + 20 : record;
    }
    const uint32_t sent = to - start;
    c.r[0] = 0, c.r[1] = kLast, c.r[2] = start, c.r[3] = rt::ld32(kept) + sent, c.r[4] = r4, c.r[5] = list, c.r[6] = 0, c.r[7] = sent, c.r[15] = r15 + 16;
    rt::st32(kept, c.r[3]);
    c.t = 1;
    c.ret = c.pr;
}

}  // namespace

void send_indexed(rt::Context& c, rt::Body body) { indexed<false>(c, body); }
void send_indexed_reversed(rt::Context& c, rt::Body body) { indexed<true>(c, body); }

// The game's own strips (0x8C0944CC): r5: r6 of them, each a count of entries, a word (its material)
// and the entries, 16 bytes each: texture coordinates, a colour, and the point's record (its number,
// made an address the first time, 0x8C09424E, from the records at r4). A strip that faces away
// whole, or whose points are all beyond one edge of the view, isn't sent; the entries before the
// first and after the last triangle that faces the eye aren't either. A new material sends its own
// 32 bytes first, to the list it belongs to.
namespace {

// Numbers as the context has them, in the host's registers.
inline float number_at(uint32_t at) { return rt::f32(rt::in(rt::ld32(at))); }
inline float done(float f) { return rt::f32(clean(f)); }

// A strip's vertex: an entry's first three words behind its record's second to fourth, and the
// vertex's own word. (The queue's last word stays as it was.)
inline void send_entry(uint32_t to, uint32_t entry, uint32_t record, uint32_t first, uint32_t pc, uint32_t hint_pc) {
    uint32_t w[8];
    if (in_ram(entry, 16) && in_ram(record, 16)) [[likely]] {
        std::memcpy(w, rt::g_mem + record, 16);
        std::memcpy(w + 4, rt::g_mem + entry, 16);
    } else {
        for (const uint32_t k : {2u, 1u, 0u}) w[4 + k] = rt::ld32(entry + 4 * k);
        rt::pref(entry + 16, hint_pc);
        for (const uint32_t k : {3u, 2u, 1u}) w[k] = rt::ld32(record + 4 * k);
    }
    w[0] = first;
    queue<7>(to, w);
    rt::pref(to, pc);
}

}  // namespace

void send_strips(rt::Context& c, rt::Body body) {
    const uint32_t r15 = c.r[15] - 52;
    if (!usual(c) || !in_ram(r15, 52)) return body(c);
    uint8_t* const mem = rt::g_mem;
    uint32_t* const fr = c.fr[0];
    for (uint32_t k = 0; k < 7; ++k) rt::st32(mem, r15 + 48 - 4 * k, c.r[14 - k]);
    rt::st32(mem, r15 + 20, c.pr);
    // The routine's own words on the stack: the triangle at hand, the list the material is for, the
    // strips left, the first triangle that faces the eye, the next strip.
    uint32_t triangle = rt::ld32(mem, r15), list = 0, left = c.r[6], first = rt::ld32(mem, r15 + 12), after = rt::ld32(mem, r15 + 16);
    uint32_t strip = c.r[5], material = 0xFFFFFFFFu, last = 0;
    uint32_t r0 = c.r[0], r2 = rt::ld32(mem, strip + 20), r4 = c.r[4], r5 = strip, to = left, record = c.r[7];
    if ((r2 & 0xFFFFF000u) == 0) {
        c.r[2] = r2, c.r[3] = 0xFFFFF000u, c.r[13] = material, c.r[14] = strip, c.r[15] = r15, c.t = 1;
        c.pr = g_scene.strips + 0x2Eu;
        rt::call(c, g_scene.number_records, g_scene.strips + 0x2Au);
        rt::returned_to(c, g_scene.strips + 0x2Eu, g_scene.strips + 0x2Au);
        r0 = c.r[0], r2 = c.r[2], r4 = c.r[4], r5 = c.r[5], to = c.r[6], record = c.r[7];
    }
    // FR3 to FR8, for an interrupt and the return.
    float f3 = rt::f32(fr[3]), f4 = rt::f32(fr[4]), f5 = rt::f32(fr[5]), f6 = rt::f32(fr[6]), f7 = rt::f32(fr[7]), f8 = rt::f32(fr[8]);
    const auto keep = [&] {
        fr[3] = rt::b32(f3), fr[4] = rt::b32(f4), fr[5] = rt::b32(f5), fr[6] = rt::b32(f6), fr[7] = rt::b32(f7), fr[8] = rt::b32(f8);
    };
    while (static_cast<int32_t>(left) > 0) {
        const uint32_t reached = to & 0x03FFFFFFu;  // how far the list has got
        interrupts(c, r15, keep);
        const uint32_t entries = strip + 8, count = rt::ld32(mem, strip), triangles = count - 2;
        after = entries + count * 16;
        // Which triangles face the eye: the turn from one edge to the next, by the records' x and y;
        // every second one is the other way round.
        r5 = rt::ld32(mem, entries + 12);
        record = rt::ld32(mem, entries + 28);
        uint32_t entry = entries + 32;
        f5 = done(number_at(record + 4) - number_at(r5 + 4));
        f3 = rt::f32(rt::ld32(mem, r5 + 8));
        f8 = done(number_at(record + 8) - number_at(r5 + 8));
        r4 = rt::ld32(mem, r5 + 28) & rt::ld32(mem, record + 28);  // the edges all the points are beyond
        first = last = 0xFFFFFFFFu;
        triangle = 0;
        const auto faces = [&] {
            if (first == 0xFFFFFFFFu) first = triangle;
            last = triangle;
        };
        do {
            interrupts(c, r15, keep);
            r5 = record;
            record = rt::ld32(mem, entry + 12);
            f7 = done(number_at(record + 4) - number_at(r5 + 4));
            f3 = rt::f32(rt::ld32(mem, r5 + 8));
            f6 = done(number_at(record + 8) - number_at(r5 + 8));
            f4 = done(f8 * f7), f5 = done(f5 * f6);
            r4 &= rt::ld32(mem, record + 28);
            entry += 16;
            if (f4 > f5) faces();
            if (static_cast<int32_t>(++triangle) >= static_cast<int32_t>(triangles)) break;
            r5 = record;
            record = rt::ld32(mem, entry + 12);
            f5 = done(number_at(record + 4) - number_at(r5 + 4));
            f8 = done(number_at(record + 8) - number_at(r5 + 8));
            f3 = f6;
            f6 = done(f5 * f3), f4 = done(f8 * f7);
            r4 &= rt::ld32(mem, record + 28);
            entry += 16;
            if (f4 > f6) faces();
        } while (static_cast<int32_t>(++triangle) < static_cast<int32_t>(triangles));
        r0 = 8;
        r2 = first == 0xFFFFFFFFu ? triangle : first ? first : 0xFFFFFFFFu;
        if (static_cast<int32_t>(last) >= 0 && r4 == 0) {
            const uint32_t wanted = rt::ld32(mem, strip + 4);
            if (wanted != material) {
                material = wanted;
                const uint32_t own = g_scene.lists + (wanted & 0xFFFFu) * 24;
                rt::pref(own, g_scene.strips + 0x182u);
                const uint32_t before = list;
                uint32_t r11 = 0xFC000000u;
                if (list) r11 = (rt::ld32(mem, list) & r11) | reached, rt::st32(mem, list, r11);
                // Which list it is for: three bits of its last halfword (0x8C0987B8, which works them
                // out, keeps two registers on the stack).
                const uint32_t kind = rt::ld16(mem, own + 22) >> 13 & 7u, shift = g_scene.field;
                rt::st32(mem, r15 - 4, 3), rt::st32(mem, r15 - 8, shift);
                const uint32_t kept[16] = {kind, 3, own + 22, shift, wanted & 0xFFFFu, g_scene.lists, to, own, last, triangles, kQueues, r11, reached, wanted, strip, r15};
                std::memcpy(c.r, kept, sizeof kept);
                c.t = before == 0;
                c.pr = g_scene.strips + 0x1A0u;
                r0 = list = (kind << 2) + rt::ld32(mem, g_scene.lists + ScenePlaces::kListTable);
                to = queues_for(rt::ld32(mem, list));
                uint32_t w[8] = {0, 0, 0, 0, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
                for (const uint32_t k : {3u, 2u, 1u, 0u}) w[k] = rt::ld32(mem, own + 4 * k);
                queue<8>(to, w);
                rt::pref(to, g_scene.strips + 0x1E0u);
                to += 32;
            }
            if (rt::ld32(mem, g_scene.facing_only) == 0) first = 0, last = rt::ld32(mem, strip) - 3;  // every triangle
            first &= 0xFFFEu;
            entry = entries + first * 16;
            for (int32_t more = static_cast<int32_t>(last - first + 2); more > 0; --more) {
                interrupts(c, r15, keep);
                send_entry(to, entry, rt::ld32(mem, entry + 12), kQueues, g_scene.strips + 0x232u, g_scene.strips + 0x21Cu);
                entry += 16, to += 32;
            }
            record = rt::ld32(mem, entry + 12);
            send_entry(to, entry, record, kLast, g_scene.strips + 0x268u, g_scene.strips + 0x254u);
            to += 32;
            r4 = kLast, r5 = rt::ld32(mem, record + 8);
        }
        --left;
        strip = after;
    }
    uint32_t r1 = 0, r3 = left;
    if (list) {
        r1 = rt::ld32(mem, list), r2 = r3 = list;
        rt::st32(mem, list, (r1 & 0xFC000000u) | (to & 0x03FFFFFFu));
    }
    const uint32_t words[5] = {triangle, list, left, first, after};
    for (uint32_t k = 0; k < 5; ++k) rt::st32(mem, r15 + 4 * k, words[k]);
    keep();
    c.r[0] = r0, c.r[1] = r1, c.r[2] = r2, c.r[3] = r3, c.r[4] = r4, c.r[5] = r5, c.r[6] = to, c.r[7] = record;
    for (uint32_t k = 0; k < 7; ++k) c.r[14 - k] = rt::ld32(mem, r15 + 48 - 4 * k);
    c.r[15] = r15 + 52;
    c.t = list == 0;
    c.pr = rt::ld32(mem, r15 + 20);
    c.ret = c.pr;
}

#ifndef QILIN_VECTORS_SCALAR
ScenePlaces g_scene;

void install_scene(const GamePlaces& places) {
    g_scene = places.scene;
    static std::array<rt::Wrapper, 6> wrappers{{{0, "MSR: the scenery's points", place_points},
                                                {0, "MSR: the scenery's points, clipped", place_points_clipped},
                                                {0, "MSR: the scenery's vertices", place_vertices},
                                                {0, "MSR: the scenery's strips", send_strips},
                                                {0, "MSR: strips by number", send_indexed},
                                                {0, "MSR: strips by number, backwards", send_indexed_reversed}}};
    const uint32_t entries[] = {g_scene.points, g_scene.points_clipped, g_scene.vertices,
                                g_scene.strips, g_scene.indexed, g_scene.indexed_reversed};
    // (Another region's build may have only some of them as they are here.)
    for (size_t k = 0; k < wrappers.size(); ++k)
        if ((wrappers[k].entry = entries[k]) != 0) rt::provide_wrappers(std::span(&wrappers[k], 1));
}
#endif

}  // namespace msr
