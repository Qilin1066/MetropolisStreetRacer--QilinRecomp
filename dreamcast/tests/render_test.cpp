// The texture decoder and the renderer, without the game: synthetic textures
// decoded and checked texel by texel, then a scene drawn headless and read
// back. The renderer's part skips (exit 77) where there's no Vulkan 1.3
// device, as on CI runners; the decoder's part always runs.
#include <algorithm>
#include <bit>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "qilin/host/display.hpp"
#include "qilin/host/image.hpp"
#include "aica.hpp"
#include "bus.hpp"
#include "guest.hpp"
#include "memory.hpp"
#include "pvr.hpp"
#include "renderer.hpp"
#include "sh4.hpp"
#include "ta.hpp"
#include "texture.hpp"
#include "vram_layout.hpp"

// The runtime's log, for pvr.cpp's messages (no runtime here).
namespace qilin::rt {
void log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}
}  // namespace qilin::rt

// Use the production PVR and tile accelerator without linking the game.
// The bus: RAM's other views only, where a DMA's word path goes across a
// mirror's end and the runtime's lifted code reaches RAM only through its
// cached view (Toy Commander's bus.cpp, ram_view); anything else stops the
// test. (Where RAM's every view is reached directly, nothing comes here.)
namespace qilin::rt {
namespace {
Device ta_input[2]{};
Device texture_ports[2]{};
uint8_t* ram_view(uint32_t a, unsigned n) {
    const uint32_t physical = a & 0x1FFFFFFFu, offset = physical & 0x00FFFFFFu;
    if (a >= 0xE0000000u || (physical & 0x1C000000u) != 0x0C000000u || offset + n > GuestMemory::kRamSize) std::abort();
    return g_mem + 0x8C000000u + offset;
}
}  // namespace
void map(const Device& device) {
    if (device.lo == 0x10000000u) ta_input[0] = device;
    if (device.lo == 0x12000000u) ta_input[1] = device;
    if (device.lo == 0x11000000u) texture_ports[0] = device;
    if (device.lo == 0x13000000u) texture_ports[1] = device;
}
uint32_t bus_read(uint32_t a, unsigned n) {
    uint32_t v = 0;
    std::memcpy(&v, ram_view(a, n), n);
    return v;
}
void bus_write(uint32_t a, uint32_t v, unsigned n) {
    for (const auto& fifo : ta_input) {
        if (a >= fifo.lo && a < fifo.hi) {
            fifo.write(a, v, n);
            return;
        }
    }
    for (const auto& port : texture_ports) {
        if (a >= port.lo && a < port.hi) {
            port.write(a, v, n);
            return;
        }
    }
    std::memcpy(ram_view(a, n), &v, n);
}
void bus_store32(uint32_t a, uint32_t v) { bus_write(a, v, 4); }
void bus_write_block(uint32_t, const uint8_t*, unsigned) { std::abort(); }
}
namespace dreamcast {
bool exact_time() { return false; }
namespace {
Dma2 channel2{};
uint32_t completed_bytes = 0;
}
Dma2 dma_channel2() { return channel2; }
void end_dma_channel2(uint32_t bytes) { completed_bytes = bytes; }
void interrupt_pending() {}
uint8_t audio_dma_ram[128] = {};
void write_sound_ram_dma(uint32_t address, std::span<const uint8_t> first, std::span<const uint8_t> second) {
    const uint32_t at = address - 0x00800000u;
    if (uint64_t(at) + first.size() + second.size() > sizeof audio_dma_ram) std::abort();
    if (!first.empty()) std::memcpy(audio_dma_ram + at, first.data(), first.size());
    if (!second.empty()) std::memcpy(audio_dma_ram + at + first.size(), second.data(), second.size());
}
bool read_sound_ram_dma(uint32_t address, std::span<uint8_t> first, std::span<uint8_t> second) {
    const uint32_t at = address - 0x00800000u;
    if (uint64_t(at) + first.size() + second.size() > sizeof audio_dma_ram) return false;
    if (!first.empty()) std::memcpy(first.data(), audio_dma_ram + at, first.size());
    if (!second.empty()) std::memcpy(second.data(), audio_dma_ram + at + first.size(), second.size());
    return true;
}
}
namespace dreamcast::maple {
void start() { std::abort(); }
void clear_hardware_trigger() {}
}
namespace dreamcast::video { void render() { std::abort(); } }

namespace tex = dreamcast::texture;
namespace ta = dreamcast::ta;

namespace {

int g_failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("render_test: %s\n", what);
        ++g_failures;
    }
}

// A texture control word: format, twiddled or not, address in 8-byte units.
uint32_t tcw(uint32_t format, bool twiddled, uint32_t address = 0) { return format << 27 | (twiddled ? 0u : 1u << 26) | address >> 3; }

void tile_accelerator() {
    // An opaque list with 32-byte vertices, then a translucent list with
    // 64-byte vertices. Split the transfer halfway through its first vertex.
    constexpr uint32_t base = 0x10000, other = 0x20000;
    uint32_t words[13 * 8]{};
    words[0] = 4u << 29;
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t* v = words + (1 + i) * 8;
        v[0] = (7u << 29) | (i == 2 ? 1u << 28 : 0u);
        v[1] = std::bit_cast<uint32_t>(float(i));
        v[6] = 0xFFFF0000;
    }
    words[5 * 8] = (4u << 29) | (uint32_t(ta::kTranslucent) << 24) | 0x18u;
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t* v = words + (6 + 2 * i) * 8;
        v[0] = (7u << 29) | (i == 2 ? 1u << 28 : 0u);
        v[1] = std::bit_cast<uint32_t>(float(i + 10));
        v[8] = v[10] = std::bit_cast<uint32_t>(1.0f);  // opaque green in the second burst
    }
    const auto* data = reinterpret_cast<const uint8_t*>(words);
    ta::map();
    ta::list_init(other);
    qilin::rt::bus_write(0x10000000u, 0, 4);
    ta::list_init(base);
    ta::feed(data, 7u * 32);
    expect(ta::scene(base).vertices.size() == 3, "TA: a split vertex is held until its second burst");
    ta::feed(data + 7u * 32, 6u * 32);
    ta::list_init(other);
    const auto& saved = ta::scene(base);
    const auto& opaque = saved.strips(ta::kOpaque);
    const auto& translucent = saved.strips(ta::kTranslucent);
    expect(saved.vertices.size() == 6 && opaque.size() == 1 && translucent.size() == 1 &&
               opaque[0].first == 0 && opaque[0].count == 3 && translucent[0].first == 3 &&
               translucent[0].count == 3 && saved.vertices[3].x == 10.0f && saved.vertices[3].base[0][1] == 1.0f &&
               saved.lists_ended == (1u << ta::kOpaque | 1u << ta::kTranslucent),
           "TA: mixed burst sizes preserve complete strips in their hardware lists");
    expect(ta::scene(other).vertices.empty() && ta::scene(other).strips(ta::kOpaque).empty(),
           "TA: a new parameter buffer starts with empty lists");
}

uint32_t fbits(float f) { return std::bit_cast<uint32_t>(f); }

void tile_accelerator_reusing_buffers() {
    constexpr uint32_t first = 0x50000, second = 0x60000, current = 0x70000;
    const auto submit = [](float x) {
        uint32_t words[24] = {};
        words[0] = 4u << 29;
        words[8] = 7u << 29 | 1u << 28;
        words[9] = fbits(x);
        ta::feed(reinterpret_cast<const uint8_t*>(words), sizeof words);
    };
    const auto retained = [](uint32_t base, float x) {
        const auto& vertices = ta::scene(base).vertices;
        return vertices.size() == 1 && vertices.front().x == x;
    };
    ta::list_init(first);
    submit(1);
    ta::list_init(second);
    submit(2);
    ta::list_init(current);
    submit(3);
    ta::list_init(current);
    expect(retained(first, 1) && retained(second, 2) && ta::scene(current).vertices.empty(),
           "TA: reinitializing the current buffer preserves both completed scenes");
    submit(4);
    ta::list_init(second);
    expect(retained(first, 1) && retained(current, 4) && ta::scene(second).vertices.empty(),
           "TA: reusing a completed buffer preserves the other two scenes");
}

// Additional parameter types: a sprite, a user tile clip with a modifier
// volume, and a two-volume polygon in intensity colours.
void tile_accelerator_sprites_and_volumes() {
    constexpr uint32_t base = 0x30000;
    ta::list_init(base);
    // A textured sprite: its global parameters' base colour, then one 64-byte
    // vertex with A, B, C and D's x and y (D's z on ABC's plane) and A, B and C's
    // 16-bit texture coordinates (D uses the same plane as A, B and C).
    {
        uint32_t w[8 + 16 + 8]{};
        w[0] = 5u << 29 | 0x08u;
        w[4] = 0xFF102030u;
        uint32_t* v = w + 8;
        v[0] = 7u << 29 | 1u << 28;
        const float corners[11] = {0, 0, 2, 10, 0, 4, 10, 10, 8, 2.5f, 7.5f};
        for (int k = 0; k < 11; ++k) v[1 + k] = fbits(corners[k]);
        v[13] = 0x00000000u;   // A: u 0, v 0
        v[14] = 0x3F800000u;   // B: u 1, v 0
        v[15] = 0x3F803F80u;   // C: u 1, v 1
        w[24] = 0;             // end of list
        ta::feed(reinterpret_cast<const uint8_t*>(w), sizeof w);
    }
    // A user tile clip (tiles 2,1 to 5,3), then an opaque modifier volume's
    // triangle, which takes it.
    {
        uint32_t w[8 + 8 + 16 + 8]{};
        w[0] = 1u << 29;
        w[4] = 2, w[5] = 1, w[6] = 5, w[7] = 3;
        w[8] = 4u << 29 | uint32_t(ta::kOpaqueModifier) << 24;
        uint32_t* v = w + 16;
        v[0] = 7u << 29 | 1u << 28;
        for (int k = 0; k < 9; ++k) v[1 + k] = fbits(float(k + 1));
        w[32] = 0;
        ta::feed(reinterpret_cast<const uint8_t*>(w), sizeof w);
    }
    // Open the opaque list with a 32-byte header. The next header has two
    // volumes and uses both bursts even though its list bits say modifier.
    {
        uint32_t w[8 + 16 + 3 * 8 + 8]{};
        w[0] = 4u << 29;
        w[8] = 4u << 29 | uint32_t(ta::kOpaqueModifier) << 24 | 0x40u | 0x20u;
        const float face[8] = {1.0f, 0.5f, 1.0f, 0.25f, 0.5f, 1.0f, 0.0f, 1.0f};  // A R G B, each volume
        for (int k = 0; k < 8; ++k) w[16 + k] = fbits(face[k]);
        for (uint32_t i = 0; i < 3; ++i) {
            uint32_t* v = w + 24 + i * 8;
            v[0] = 7u << 29 | (i == 2 ? 1u << 28 : 0u);
            v[1] = fbits(float(i)), v[2] = fbits(1.0f), v[3] = fbits(0.5f);
            v[4] = fbits(0.5f), v[5] = fbits(1.0f);  // each volume's intensity
        }
        ta::feed(reinterpret_cast<const uint8_t*>(w), sizeof w);
    }
    constexpr uint32_t status_normal = 0x005F6900u, punch_through_event = 1u << 21;
    dreamcast::set_pvr_register(status_normal, punch_through_event);
    const uint32_t empty_list[8] = {uint32_t(ta::kPunchThrough) << 24};
    ta::feed(reinterpret_cast<const uint8_t*>(empty_list), sizeof empty_list);
    expect((dreamcast::pvr_register(status_normal) & punch_through_event) != 0,
           "TA: an empty list still raises its completion interrupt");
    ta::list_init(base + 0x10000);
    const ta::Scene& s = ta::scene(base);
    const auto& opaque = s.strips(ta::kOpaque);
    expect(opaque.size() == 2 && opaque[0].sprite && opaque[0].count == 4 && opaque[0].textured, "TA: a sprite is a strip of four");
    if (opaque.size() == 2 && s.vertices.size() >= 7) {
        const ta::Vertex* v = s.vertices.data() + opaque[0].first;
        // The strip goes A, B, D, C: D is third.
        expect(v[0].x == 0 && v[1].x == 10 && v[2].x == 2.5f && v[2].y == 7.5f && v[3].x == 10 && v[3].y == 10 && v[2].z == 5.5f,
               "TA: a sprite's corners as a strip, D's depth on ABC's plane");
        expect(v[1].u[0] == 1.0f && v[1].v[0] == 0.0f && v[3].u[0] == 1.0f && v[3].v[0] == 1.0f &&
                   v[2].u[0] == 0.25f && v[2].v[0] == 0.75f,
               "TA: a skewed sprite derives its fourth corner's texture coordinates from the other three");
        expect(v[2].base[0][0] == 0x10 / 255.0f && v[2].base[0][2] == 0x30 / 255.0f && v[2].base[0][3] == 1.0f,
               "TA: a sprite's colour from its global parameters");
        const ta::Strip& two = opaque[1];
        const ta::Vertex& t = s.vertices[two.first + 2];
        expect(two.two_volumes && two.count == 3 && t.x == 2.0f && t.base[0][0] == 0.25f && t.base[0][1] == 0.5f && t.base[0][2] == 0.125f &&
                   t.base[0][3] == 1.0f && t.base[1][0] == 1.0f && t.base[1][1] == 0.0f && t.base[1][2] == 1.0f && t.base[1][3] == 0.5f,
               "TA: two volumes in intensity colours, each volume's face colour times its own intensity");
    }
    const auto& volumes = s.modifiers(ta::kOpaqueModifier);
    expect(volumes.size() == 1 && volumes[0].count == 1 && volumes[0].first == 0 && s.modifier_triangles.size() == 9 &&
               s.modifier_triangles[0] == 1.0f && s.modifier_triangles[8] == 9.0f,
           "TA: a modifier volume's triangle");
    expect(volumes.size() == 1 && volumes[0].clip[0] == 2 && volumes[0].clip[1] == 1 && volumes[0].clip[2] == 5 && volumes[0].clip[3] == 3 &&
               opaque.size() == 2 && opaque[1].clip[2] == 5 && opaque[0].clip[2] == 0x3F,
           "TA: the user tile clip in force when a volume or strip began");
    expect(s.lists_ended == (1u << ta::kOpaque | 1u << ta::kOpaqueModifier | 1u << ta::kPunchThrough) &&
               s.strips(ta::kPunchThrough).empty(),
           "TA: each list's end is recorded, including lists without polygons");
}

void tile_accelerator_control() {
    constexpr uint32_t base = 0x98000u, reset = 0x005F8008u, next_pass = 0x005F8160u;
    ta::map();
    ta::list_init(base);
    uint32_t opaque[16]{};
    opaque[0] = 4u << 29;
    opaque[8] = (7u << 29) | (1u << 28);
    ta::feed(reinterpret_cast<const uint8_t*>(opaque), sizeof opaque);

    // A new pass accepts a different list without losing the previous geometry.
    dreamcast::set_pvr_register(next_pass, 0x80000000u);
    uint32_t translucent[16]{};
    translucent[0] = (4u << 29) | (uint32_t(ta::kTranslucent) << 24);
    translucent[8] = (7u << 29) | (1u << 28);
    ta::feed(reinterpret_cast<const uint8_t*>(translucent), sizeof translucent);
    expect(ta::scene(base).strips(ta::kOpaque).size() == 1 &&
               ta::scene(base).strips(ta::kTranslucent).size() == 1,
           "TA: continuing a buffer begins a new pass without clearing already submitted primitives");

    // A partial burst is abandoned by TA reset, but already-submitted geometry remains.
    qilin::rt::bus_write(0x10000000u, 0, 4);
    dreamcast::set_pvr_register(reset, 1);
    dreamcast::set_pvr_register(reset, 0);
    ta::feed(reinterpret_cast<const uint8_t*>(opaque), sizeof opaque);
    expect(ta::scene(base).strips(ta::kOpaque).size() == 2 &&
               ta::scene(base).strips(ta::kTranslucent).size() == 1,
           "TA: software reset drops partial input and preserves the rendered lists");

    ta::list_init(base);
    for (unsigned word = 0; word < 16; ++word)
        qilin::rt::bus_write(0x12000000u + word * 4, opaque[word], 4);
    expect(ta::scene(base).strips(ta::kOpaque).size() == 1,
           "TA: the mirror FIFO accepts CPU parameter writes");
}

// An object list set parameter (type 2) in a list: ignored, the strips
// around it kept.
void tile_accelerator_object_list_set() {
    constexpr uint32_t base = 0xA8000u;
    ta::list_init(base);
    uint32_t w[8 * 5]{};
    w[0] = 4u << 29;
    w[8] = 7u << 29 | 1u << 28;
    w[16] = 2u << 29;  // object list set
    w[24] = 7u << 29 | 1u << 28;
    w[32] = 0;  // end of list
    bool ok = true;
    try {
        ta::feed(reinterpret_cast<const uint8_t*>(w), sizeof w);
    } catch (const qilin::rt::Stop&) {
        ok = false;
    }
    expect(ok && ta::scene(base).strips(ta::kOpaque).size() == 2, "TA: an object list set parameter is passed over");
}

// Display lists the format has no meaning for: what is wrong is left out, what is around it kept.
void tile_accelerator_odd_input() {
    constexpr uint32_t base = 0xB8000u;
    constexpr uint32_t kPolygon = 4u << 29, kSprite = 5u << 29, kVertex = 7u << 29 | 1u << 28, kEnd = 0;
    const auto feed = [](std::initializer_list<uint32_t> control) {
        std::vector<uint32_t> w;
        for (const uint32_t c : control) {
            w.push_back(c);
            w.resize(w.size() + 7);
        }
        ta::list_init(base);
        try {
            ta::feed(reinterpret_cast<const uint8_t*>(w.data()), static_cast<unsigned>(w.size() * 4));
        } catch (const qilin::rt::Stop&) {
            return false;
        }
        return true;
    };
    const auto strips = [](ta::List l) { return ta::scene(base).strips(l).size(); };
    expect(feed({kVertex, kPolygon, kVertex, kEnd, kVertex}) && strips(ta::kOpaque) == 1 && ta::scene(base).vertices.size() == 1,
           "TA: vertices outside a polygon are left out");
    expect(feed({3u << 29, kPolygon, 6u << 29, kVertex, kEnd}) && strips(ta::kOpaque) == 1, "TA: reserved parameter types are left out");
    for (uint32_t type = 5; type < 8; ++type)
        expect(feed({kPolygon | type << 24, kVertex, kEnd, kPolygon | uint32_t(ta::kTranslucent) << 24, kVertex, kEnd}) &&
                   strips(ta::kOpaque) == 0 && strips(ta::kTranslucent) == 1 && ta::scene(base).lists_ended == 1u << ta::kTranslucent,
               "TA: a list of a reserved type is left out to its end, the next one kept");
    expect(feed({kEnd | 7u << 24, kPolygon, kVertex, kEnd}) && strips(ta::kOpaque) == 1 && ta::scene(base).lists_ended == 1u << ta::kOpaque,
           "TA: the end of a list of a reserved type is passed over");
    // (Its vertices are 64 bytes: the second halves aren't read as parameters.)
    expect(feed({kPolygon | 7u << 24 | 1u << 3 | 1u << 4, kVertex, 3u << 29, kEnd, kPolygon, kVertex, kEnd}) && strips(ta::kOpaque) == 1,
           "TA: a reserved list's 64-byte vertices are left out whole");
    expect(feed({kSprite | uint32_t(ta::kOpaqueModifier) << 24, kVertex, kEnd, kEnd, kPolygon, kVertex, kEnd}) &&
               ta::scene(base).modifiers(ta::kOpaqueModifier).empty() && strips(ta::kOpaque) == 1,
           "TA: a sprite in a modifier volume list is left out");
    ta::list_init(base);
}

// The YUV converter: two YUV420 macroblocks (a 32x16 picture) by word writes
// to 0x10800000, out as YUV422 texels in video memory's 64-bit view, the
// count and normal event 6.
void yuv_converter() {
    constexpr uint32_t base_reg = 0x005F8148u, ctrl_reg = 0x005F814Cu, count_reg = 0x005F8150u, status = 0x005F6900u;
    constexpr uint32_t at = 0x00100000u;
    dreamcast::set_pvr_register(status, 1u << 6);
    dreamcast::set_pvr_register(ctrl_reg, 1u);  // two macroblocks across, one down, YUV420, one texture
    dreamcast::set_pvr_register(base_reg, at);
    for (uint32_t block = 0; block < 2; ++block) {
        uint8_t mb[384];
        for (uint32_t k = 0; k < 64; ++k) mb[k] = uint8_t(0x10 + block), mb[64 + k] = uint8_t(0x20 + block);
        for (uint32_t k = 0; k < 256; ++k) mb[128 + k] = uint8_t(k);  // Y: block (k / 64), row, column
        for (uint32_t k = 0; k < 384; k += 4) {
            uint32_t word;
            std::memcpy(&word, mb + k, 4);
            qilin::rt::bus_write(0x10800000u + k, word, 4);
        }
    }
    uint8_t line[64], last[64];
    dreamcast::vram64_read(at, line, sizeof line);
    dreamcast::vram64_read(at + 15 * 64, last, sizeof last);
    // Row 0, pixel 0: U, Y(0); pixel 1: V, Y(1). Pixel 8 is the second 8x8 Y block's first.
    // Row 15 takes the bottom Y blocks' last rows. Pixel 16 is the second macroblock's.
    expect(line[0] == 0x10 && line[1] == 0 && line[2] == 0x20 && line[3] == 1 && line[17] == 64 &&
               line[32] == 0x11 && line[34] == 0x21 && last[1] == 128 + 56 && last[17] == 192 + 56,
           "YUV converter: macroblocks to YUV422 texels in rows");
    expect(dreamcast::pvr_register(count_reg) == 2 && (dreamcast::pvr_register(status) & (1u << 6)),
           "YUV converter: the macroblocks counted and the end raised");

    // YUV422 input (bit 16): 512 bytes a macroblock, U and V a value for each pixel pair on every line.
    dreamcast::set_pvr_register(ctrl_reg, 1u << 16);  // one macroblock, YUV422
    dreamcast::set_pvr_register(base_reg, at);
    uint8_t mb[512];
    for (uint32_t k = 0; k < 128; ++k) mb[k] = uint8_t(k), mb[128 + k] = uint8_t(0x80 + k);
    for (uint32_t k = 0; k < 256; ++k) mb[256 + k] = uint8_t(k);
    for (uint32_t k = 0; k < 512; k += 4) {
        uint32_t word;
        std::memcpy(&word, mb + k, 4);
        qilin::rt::bus_write(0x10800000u + k, word, 4);
    }
    uint8_t row1[32];
    dreamcast::vram64_read(at + 32, row1, sizeof row1);  // the second line (one macroblock: 32 bytes a line)
    expect(row1[0] == 8 && row1[2] == 0x88 && row1[1] == 8 && row1[4] == 9 && dreamcast::pvr_register(count_reg) == 1,
           "YUV converter: YUV422 macroblocks keep each line's own chroma");
}

void graphics_dma() {
    namespace rt = qilin::rt;
    namespace dc = dreamcast;
    rt::GuestMemory memory;
    expect(memory.ok(), "graphics DMA: guest RAM is available");
    if (!memory.ok()) return;
    uint8_t* const previous = rt::g_mem;
    rt::g_mem = memory.base();
    uint8_t* const main_ram = memory.ram();
    constexpr uint32_t kRamSize = rt::GuestMemory::kRamSize;

    for (const uint32_t start : {0x005F6C18u, 0x005F7C18u, 0x005F7818u, 0x005F7838u, 0x005F7858u, 0x005F7878u}) {
        dc::set_pvr_register(start - 4, 0);  // EN
        dc::set_pvr_register(start, 1);
        expect(dc::pvr_register(start) == 0, "DMA: a disabled Maple, PVR or G2 channel stays idle");
    }
    constexpr uint32_t dma_events = (1u << 11) | (1u << 12) | (15u << 15);
    expect((dc::pvr_register(0x005F6900u) & dma_events) == 0, "DMA: starting a disabled channel raises no completion interrupt");
    dc::set_pvr_register(0x005F6C04u, 0xFFFFFFFFu);
    expect(dc::pvr_register(0x005F6C04u) == 0x1FFFFFE0u, "Maple: MDSTAR masks address and alignment bits");
    for (const uint32_t control : {0x005F6C10u, 0x005F6C14u, 0x005F6CE8u}) {
        dc::set_pvr_register(control, 0xFFFFFFFFu);
        expect(dc::pvr_register(control) == 1, "Maple: one-bit controls discard reserved bits");
    }
    dc::set_pvr_register(0x005F6C80u, 0xFFFFFFFFu);
    expect(dc::pvr_register(0x005F6C80u) == 0xFFFF130Fu, "Maple: MSYS masks reserved bits");
    dc::set_pvr_register(0x005F6C88u, 1);
    expect(dc::pvr_register(0x005F6C88u) == 0, "Maple: hard trigger clear has no readable latch");
    constexpr uint32_t g2_revision = 0x005F7880u;
    expect(dc::pvr_register(g2_revision) == 0x12u, "Holly: G2 bus revision exposes the Dreamcast value");
    dc::set_pvr_register(g2_revision, 0);
    expect(dc::pvr_register(g2_revision) == 0x12u, "Holly: G2 bus revision is read-only");
    constexpr uint32_t status_normal = 0x005F6900u, status_external = 0x005F6904u;
    dc::raise_external_event(1);
    expect(dc::pvr_register(status_external) == 2u && (dc::pvr_register(status_normal) & (1u << 30)),
           "Holly: the normal status summarizes the sound chip's external interrupt");
    dc::set_pvr_register(status_external, 2u);
    dc::set_pvr_register(status_normal, 1u << 30);
    dc::set_pvr_register(0x005F6920u, 3u << 30);
    expect(dc::pvr_register(status_external) == 2u && (dc::pvr_register(status_normal) & (1u << 30)),
           "Holly: writes to status cannot clear an asserted external line or its summary");
    expect(dc::pvr_register(0x005F6920u) == 0u, "Holly: summary bits cannot be enabled as normal interrupts");
    dc::clear_external_event(1);
    expect(dc::pvr_register(status_external) == 0u && !(dc::pvr_register(status_normal) & (1u << 30)),
           "Holly: the external status and its summary follow the device's acknowledgement");

    constexpr uint32_t ram = 0x8CFFFFF0u;
    constexpr uint32_t texture_boundary = 0x117FFFE0u;
    constexpr uint32_t vram_boundary = 0x04FFFFE0u;
    constexpr uint32_t bytes = 64;
    uint8_t input[bytes];
    for (uint32_t k = 0; k < bytes; ++k) input[k] = uint8_t(19 + k * 43);
    std::memcpy(main_ram + kRamSize - 16, input, 16);
    std::memcpy(main_ram, input + 16, bytes - 16);

    dc::channel2 = {ram, bytes / 32, 0x12C1u, 1};
    dc::completed_bytes = 0;
    dc::set_pvr_register(0x005F6884u, 0xFFFFFFFEu);  // 0x11 texture port: interleaved
    dc::set_pvr_register(0x005F6888u, 0xFFFFFFFFu);  // 0x13 texture port: linear
    expect(dc::pvr_register(0x005F6884u) == 0 && dc::pvr_register(0x005F6888u) == 1,
           "Holly: texture-port mode registers only retain bit zero");
    dc::set_pvr_register(0x005F6800u, texture_boundary);
    dc::set_pvr_register(0x005F6804u, bytes);
    dc::set_pvr_register(0x005F6808u, 1);
    uint8_t interleaved[bytes];
    dc::vram64_read(0x7FFFE0u, interleaved, sizeof interleaved);
    expect(std::memcmp(interleaved, input, sizeof interleaved) == 0,
           "graphics DMA: LMMODE0 remains selected across the VRAM and RAM mirrors");
    expect(dc::completed_bytes == bytes && dc::pvr_register(0x005F6800u) == texture_boundary + bytes &&
               dc::pvr_register(0x005F6804u) == 0 && dc::pvr_register(0x005F6808u) == 0 &&
               (dc::pvr_register(0x005F6900u) & (1u << 19)) != 0,
           "graphics DMA: channel 2 advances the texture destination, drains its length and raises its interrupt");

    dc::set_pvr_register(0x005F6800u, 0x13800000u);
    dc::set_pvr_register(0x005F6804u, 32);
    dc::channel2 = {0x8D000010u, 1, 0x12C1u, 1};
    dc::set_pvr_register(0x005F6808u, 1);
    expect(std::memcmp(dc::vram(), input + 32, 32) == 0,
           "graphics DMA: the mirrored texture port uses LMMODE1 even above its VRAM boundary");

    std::memset(main_ram + kRamSize - 16, 0, 16);
    std::memset(main_ram, 0, bytes - 16);
    dc::set_pvr_register(0x005F7C00u, vram_boundary);
    dc::set_pvr_register(0x005F7C04u, ram);
    dc::set_pvr_register(0x005F7C08u, bytes);
    dc::set_pvr_register(0x005F7C0Cu, 1);  // VRAM to RAM
    dc::set_pvr_register(0x005F7C14u, 1);
    dc::set_pvr_register(0x005F7C18u, 1);
    expect(std::memcmp(main_ram + kRamSize - 16, input, 16) == 0 &&
               std::memcmp(main_ram, input + 16, bytes - 16) == 0,
           "graphics DMA: bulk readback crosses the 64-bit to 32-bit view and a RAM mirror");
    expect(dc::pvr_register(0x005F7C18u) == 0 && (dc::pvr_register(0x005F6900u) & (1u << 11)) != 0,
           "graphics DMA: readback finishes and raises its interrupt");
    std::memcpy(main_ram + 0x100, input, bytes);
    dc::channel2 = {0x8C000100u, bytes / 32, 0x02C1u, 1};
    dc::set_pvr_register(0x005F6800u, 0x13000100u);
    dc::set_pvr_register(0x005F6804u, bytes);
    dc::set_pvr_register(0x005F6808u, 1);
    expect(std::memcmp(dc::vram() + 0x100, input, 32) == 0 &&
               std::memcmp(dc::vram() + 0x120, input, 32) == 0,
           "graphics DMA: fixed addressing repeats the 32-byte source burst");

    dc::channel2 = {0x8C000120u, bytes / 32, 0x2241u, 1};
    dc::set_pvr_register(0x005F6800u, 0x13000200u);
    dc::set_pvr_register(0x005F6804u, bytes);
    dc::set_pvr_register(0x005F6808u, 1);
    expect(std::memcmp(dc::vram() + 0x200, input + 32, 32) == 0 &&
               std::memcmp(dc::vram() + 0x220, input, 32) == 0,
           "graphics DMA: decrement addressing reverses the burst order in cycle-steal mode");

    dc::map_pvr();
    rt::bus_write(0x11800010u, 0x12345678u, 4);
    rt::bus_write(0x13800014u, 0x89ABCDEFu, 4);
    uint32_t via_64 = 0, via_32 = 0;
    dc::vram64_read(0x10u, reinterpret_cast<uint8_t*>(&via_64), sizeof via_64);
    std::memcpy(&via_32, dc::vram() + 0x14u, sizeof via_32);
    expect(via_64 == 0x12345678u && via_32 == 0x89ABCDEFu,
           "texture ports: CPU writes also select LMMODE by port");
    constexpr uint32_t pvr = 0x005F7C00u, palette = 0x005F9000u, errors = 0x005F6908u;
    std::memcpy(main_ram + 0x300, input, 32);
    dc::set_pvr_register(pvr, palette);
    dc::set_pvr_register(pvr + 4, 0x0C000300u);
    dc::set_pvr_register(pvr + 8, 32);
    dc::set_pvr_register(pvr + 0xC, 0);
    dc::set_pvr_register(pvr + 0x18, 1);
    expect(std::memcmp(dc::pvr_palette(), input, 32) == 0,
           "PVR DMA: the console can upload palette RAM through the PVR DMA channel");
    std::memset(main_ram + 0x300, 0, 32);
    dc::set_pvr_register(pvr + 0xC, 1);
    dc::set_pvr_register(pvr + 0x18, 1);
    expect(std::memcmp(main_ram + 0x300, input, 32) == 0,
           "PVR DMA: palette reads preserve words and target the reverse direction");
    dc::set_pvr_register(status_normal, 1u << 11);
    dc::set_pvr_register(pvr, 0x02000000u);
    dc::set_pvr_register(pvr + 0x18, 1);
    expect(dc::pvr_register(errors) == (1u << 6) && dc::pvr_register(pvr + 0x18) == 0 &&
               !(dc::pvr_register(status_normal) & (1u << 11)),
           "PVR DMA: an illegal starting address reports the dedicated error and does not signal success");
    dc::set_pvr_register(errors, 1u << 6);
    dc::set_pvr_register(pvr, palette);
    dc::set_pvr_register(pvr + 4, 0x0FFFFFE0u);
    dc::set_pvr_register(pvr + 8, 64);
    dc::set_pvr_register(pvr + 0x18, 1);
    expect(dc::pvr_register(errors) == (1u << 7) && dc::pvr_register(pvr + 0x18) == 0 &&
               !(dc::pvr_register(status_normal) & (1u << 11)),
           "PVR DMA: crossing the end of main RAM reports overrun separately");
    dc::set_pvr_register(errors, 1u << 7);

    constexpr uint32_t g2 = 0x005F7800u;
    std::memcpy(main_ram + 0x240, input, sizeof input);
    dc::set_pvr_register(g2, 0x00800000u);
    dc::set_pvr_register(g2 + 0x04, 0x0C000240u);
    dc::set_pvr_register(g2 + 0x08, 32);
    dc::set_pvr_register(g2 + 0x14, 1);
    dc::set_pvr_register(g2 + 0x18, 1);
    expect(dc::pvr_register(g2) == 0x00800020u && dc::pvr_register(g2 + 4) == 0x0C000260u &&
               dc::pvr_register(g2 + 8) == 0 && dc::pvr_register(g2 + 0x14) == 1,
           "G2 DMA: a transfer advances both addresses and clears its length without disabling repeat mode");
    dc::set_pvr_register(g2 + 0x08, 0x80000020u);
    dc::set_pvr_register(g2 + 0x18, 1);
    expect(std::memcmp(dc::audio_dma_ram, input, sizeof input) == 0 &&
               dc::pvr_register(g2 + 8) == 0 && dc::pvr_register(g2 + 0x14) == 0 &&
               dc::pvr_register(g2 + 0x18) == 0 && (dc::pvr_register(0x005F6900u) & (1u << 15)) != 0,
           "G2 DMA: the next transfer starts from the updated addresses and honors one-shot mode");
    rt::g_mem = previous;
}

void vram_generations() {
    namespace vram = dreamcast::vram_layout;
    static vram::WriteGenerations generations;
    constexpr uint32_t group = 128u << 10;
    generations.mark(0, 4, 1);
    generations.mark(vram::bank_bytes, 4, 2);
    generations.mark(group - 4, 4, 3);
    expect(generations.interleaved(0, 4) == 1 && generations.interleaved(4, 4) == 2,
           "VRAM generations: partial range ignores later writes outside it and distinguishes banks");
    expect(generations.interleaved(0, group * 2) == 3,
           "VRAM generations: full groups include their last page");
    generations.mark(group - 4, 8, 4);
    expect(generations.interleaved(group * 2, 4) == 4,
           "VRAM generations: writes spanning a group update both groups");
    expect(generations.interleaved(vram::total_bytes - 2, 7) == 2 &&
               generations.interleaved(0, vram::total_bytes) == 4,
           "VRAM generations: wrapped and full-memory ranges read the correct generations");

    generations.mark(64, 4, 5);
    expect(generations.interleaved(0, 128) == 2 && generations.interleaved(128, 4) == 5,
           "VRAM generations: an adjacent texture in the same page keeps its generation");
    generations.mark(0, 4096, 6);
    generations.mark(4096 - 4, 8, 7);
    expect(generations.interleaved(128, 4) == 6 && generations.interleaved(8192 - 8, 16) == 7 &&
               generations.interleaved(8192 + 128, 4) == 0,
           "VRAM generations: whole-page stamps survive later partial writes, including a write across a page");
}

void decoder() {
    // Twiddling: (x, y) interleaves y's bits low, x's high; a 2:1 rectangle is two squares.
    expect(tex::twiddle(0, 0, 8, 8) == 0 && tex::twiddle(0, 1, 8, 8) == 1 && tex::twiddle(1, 0, 8, 8) == 2 && tex::twiddle(1, 1, 8, 8) == 3,
           "twiddle: the first 2x2 block");
    expect(tex::twiddle(2, 0, 8, 8) == 8 && tex::twiddle(7, 7, 8, 8) == 63, "twiddle: further out");
    expect(tex::twiddle(8, 0, 16, 8) == 64 && tex::twiddle(0, 8, 8, 16) == 64, "twiddle: rectangles");
    // The decoder's tables give twiddle's place for every texel of every size, squares and rectangles.
    {
        bool same = true;
        static uint32_t cols[tex::kMaxSide], rows[tex::kMaxSide];
        for (uint32_t w = 1; w <= tex::kMaxSide; w *= 2)
            for (uint32_t h = 1; h <= tex::kMaxSide; h *= 2) {
                tex::twiddle_tables(w, h, cols, rows);
                for (uint32_t y = 0; y < h && same; ++y)
                    for (uint32_t x = 0; x < w && same; ++x) same = cols[x] + rows[y] == tex::twiddle(x, y, w, h);
            }
        expect(same, "twiddle tables: twiddle's place for every texel, every size from 1x1 to 1024x1024");
    }

    // Check every packed word against scalar decoding in the same scan order.
    {
        constexpr uint32_t width = 256, height = 256, count = width * height;
        std::vector<uint8_t> raster(2 * count), morton(2 * count);
        std::vector<uint32_t> output(count), reference(count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t at = tex::twiddle(i % width, i / width, width, height);
            raster[2 * i] = morton[2 * at] = static_cast<uint8_t>(i);
            raster[2 * i + 1] = morton[2 * at + 1] = static_cast<uint8_t>(i >> 8);
        }
        for (const auto format : {tex::kArgb1555, tex::kRgb565, tex::kArgb4444}) {
            tex::Params scalar;
            scalar.width = scalar.height = 1, scalar.tcw = tcw(format, false);
            for (uint32_t i = 0; i < count; ++i) tex::decode(scalar, raster.data() + 2 * i, &reference[i]);
            tex::Params p;
            p.width = width, p.height = height;
            p.tcw = tcw(format, false);
            tex::decode(p, raster.data(), output.data());
            expect(output == reference, "packed texture: raster decoding matches each scalar word");
            p.tcw = tcw(format, true);
            scalar.tcw = p.tcw;
            for (uint32_t i = 0; i < count; ++i) tex::decode(scalar, raster.data() + 2 * i, &reference[i]);
            tex::decode(p, morton.data(), output.data());
            expect(output == reference, "packed texture: Morton decoding matches each scalar word");
        }
    }

    // RGB565, raster order, 8x8: texel k = k (so red/green/blue bits vary).
    {
        tex::Params p;
        p.tcw = tcw(tex::kRgb565, false);
        std::vector<uint8_t> d(8 * 8 * 2);
        for (uint32_t k = 0; k < 64; ++k) d[k * 2] = uint8_t(k == 9 ? 0x1F : 0), d[k * 2 + 1] = uint8_t(k == 9 ? 0xF8 : 0);
        expect(tex::bytes(p) == 128, "RGB565: 128 bytes");
        std::vector<uint32_t> out(64);
        tex::decode(p, d.data(), out.data());
        expect(out[9] == 0xFFF800F8u, "RGB565 raster: red and blue extend to 248, alpha stays opaque");
        expect(out[0] == 0xFF000000u, "RGB565: black, opaque");
    }
    {
        // Compare both rectangle orientations with raster data using the
        // per-texel addressing reference to build their Morton input.
        for (const bool tall : {false, true}) {
            tex::Params p;
            p.width = tall ? 8u : 32u;
            p.height = tall ? 32u : 8u;
            p.tcw = tcw(tex::kRgb565, true);
            std::vector<uint8_t> morton(tex::bytes(p)), raster(morton.size());
            for (uint32_t y = 0; y < p.height; ++y) {
                for (uint32_t x = 0; x < p.width; ++x) {
                    const uint32_t i = y * p.width + x;
                    const uint32_t at = tex::twiddle(x, y, p.width, p.height);
                    const uint32_t rgb = (i * 733u) ^ (x << 9);
                    raster[2 * i] = morton[2 * at] = uint8_t(rgb);
                    raster[2 * i + 1] = morton[2 * at + 1] = uint8_t(rgb >> 8);
                }
            }
            std::vector<uint32_t> tiled(p.width * p.height), reference(tiled.size());
            tex::decode(p, morton.data(), tiled.data());
            p.width = p.height = 1;
            for (size_t i = 0; i < reference.size(); ++i) tex::decode(p, raster.data() + 2 * i, &reference[i]);
            expect(tiled == reference, "RGB565: rectangular Morton tiles match the scalar twiddled samples");
        }

        tex::Params p;
        p.width = 64;
        p.tcw = tcw(tex::kRgb565, false) | 1u << 25;
        p.stride = 1;  // 32 source texels per row
        std::vector<uint8_t> data(tex::bytes(p));
        data[2 * 31 + 1] = 0xF8;
        data[2 * 32] = 0x1F;
        std::vector<uint32_t> out(p.width * p.height);
        tex::decode(p, data.data(), out.data());
        expect(out[31] == 0xFF0000F8u && out[32] == 0 && out[63] == 0 && out[64] == 0xFFF80000u,
               "RGB565: a short raster stride pads the right edge and keeps the following row");
    }
    {
        const uint8_t texel[] = {0xFF, 0xFF};
        tex::Params p;
        p.width = p.height = 1;
        uint32_t out = 0;
        p.tcw = tcw(tex::kArgb1555, false);
        tex::decode(p, texel, &out);
        expect(out == 0xFFF8F8F8u, "ARGB1555 raster: one alpha bit expands all the way to full opacity");
        p.tcw = tcw(tex::kArgb4444, false);
        tex::decode(p, texel, &out);
        expect(out == 0xFFF0F0F0u, "ARGB4444 raster: colours zero-extended, full alpha opaque");
        p.tcw = tcw(tex::kArgb4444, true);
        tex::decode(p, texel, &out);
        expect(out == 0xFFFFFFFFu, "ARGB4444 twiddled: every channel repeats its high bits");
        // A row of eight (the vector path), alpha 15, 8 and 0.
        const uint8_t row[16] = {0xFF, 0xFF, 0x00, 0x80, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        uint32_t eight[8] = {};
        p.width = 8;
        p.tcw = tcw(tex::kArgb4444, false);
        tex::decode(p, row, eight);
        expect(eight[0] == 0xFFF0F0F0u && eight[1] >> 24 == 0x88u && eight[2] >> 24 == 0 && eight[7] == 0xFFF0F0F0u,
               "ARGB4444 raster rows: alpha replicated as in single texels");
        // Pixel format 7 is reserved, and read as ARGB1555.
        p.width = p.height = 1;
        p.tcw = tcw(7, true);
        tex::decode(p, texel, &out);
        expect(tex::bytes(p) == 2 && out == 0xFFFFFFFFu, "format 7: decoded as ARGB1555");
    }
    // YUV422: each pair of texels shares U and V, the hardware manual's conversion
    // (here against it in floats), over every U and V and the extremes of Y.
    {
        tex::Params p;
        p.width = 256, p.height = 256;
        p.tcw = tcw(tex::kYuv422, false);
        std::vector<uint8_t> d(tex::bytes(p));
        expect(d.size() == 256u * 256u * 2u, "YUV422: two bytes a texel");
        const auto reference = [](uint32_t y, int u, int v) {
            const auto c = [](float x) { return uint32_t(std::clamp(x, 0.0f, 255.0f)); };
            const float fy = float(y), fu = float(u - 128), fv = float(v - 128);
            return c(fy + 1.375f * fv) | c(fy - 0.34375f * fu - 0.6875f * fv) << 8 | c(fy + 1.71875f * fu) << 16 | 0xFF000000u;
        };
        bool same = true;
        for (const uint32_t ys : {0x00FFu, 0x8040u}) {
            for (uint32_t pair = 0; pair < 256u * 128u; ++pair) {
                const uint32_t u = pair & 255u, v = pair >> 8, y0 = ys & 255u, y1 = ys >> 8;
                d[4 * pair] = uint8_t(u), d[4 * pair + 1] = uint8_t(y0);
                d[4 * pair + 2] = uint8_t(v * 2 + (ys == 0x8040u)), d[4 * pair + 3] = uint8_t(y1);
            }
            std::vector<uint32_t> out(256u * 256u);
            tex::decode(p, d.data(), out.data());
            for (uint32_t pair = 0; pair < 256u * 128u && same; ++pair) {
                const int u = int(pair & 255u), v = int(d[4 * pair + 2]);
                same = out[2 * pair] == reference(ys & 255u, u, v) && out[2 * pair + 1] == reference(ys >> 8, u, v);
            }
        }
        expect(same, "YUV422: every U and V converted as the hardware manual's floats");
    }
    {
        tex::Params p;
        p.tcw = tcw(tex::kYuv422, true);
        std::vector<uint8_t> data(tex::bytes(p));
        expect(data.size() == 128, "YUV422: a twiddled 8x8 texture uses two bytes per texel");
        const uint8_t tile[] = {128, 20, 160, 100, 128, 180, 96, 140};  // (0,0), (0,1), (1,0), (1,1)
        std::memcpy(data.data(), tile, sizeof tile);
        uint32_t out[64]{};
        tex::decode(p, data.data(), out);
        expect(out[0] == 0xFF141414u && out[1] == 0xFFB4B4B4u && out[8] == 0xFF9B6F38u && out[9] == 0xFFC39760u,
               "YUV422: twiddled texels share chroma with their horizontal neighbours");
        p.tcw |= 1u << 31;
        data.assign(tex::bytes(p), 0);
        data[7] = 0xF8;
        tex::decode_level(p, data.data(), 3, out);
        expect(out[0] == 0xFF0000FFu, "YUV422: the 1x1 mip is an RGB565 texel");
    }
    // ARGB1555, twiddled: texel (1,0) is stored third; alpha from bit 15.
    {
        tex::Params p;
        p.tcw = tcw(tex::kArgb1555, true);
        std::vector<uint8_t> d(128, 0);
        d[2 * 2] = 0xE0, d[2 * 2 + 1] = 0x83;  // index 2: A=1, R=0, G=31, B=0
        std::vector<uint32_t> out(64);
        tex::decode(p, d.data(), out.data());
        expect(out[1] == 0xFF00FF00u, "ARGB1555 twiddled: (1,0) green, opaque");
        expect(out[0] == 0u, "ARGB1555 twiddled: (0,0) clear");
    }
    // ARGB4444 mip-mapped 8x8: the largest level after 1+4+16 texels and 6 bytes of padding... (2 + 6 bytes: 1x1 sits at +6).
    {
        tex::Params p;
        p.tcw = tcw(tex::kArgb4444, true) | 1u << 31;
        expect(tex::bytes(p) == (1 + 4 + 16) * 2 + 6 + 128, "ARGB4444 mip-mapped: offset to the largest level");
        expect(tex::levels(p) == 4, "ARGB4444 mip-mapped 8x8: four levels");
        // Each level's first texel marked: 1x1 at byte 6, 2x2 at 8, 4x4 at 16, 8x8 at 48.
        std::vector<uint8_t> d(tex::bytes(p), 0);
        const uint32_t at[4] = {48, 16, 8, 6};
        for (uint32_t l = 0; l < 4; ++l) d[at[l]] = uint8_t(0x0F), d[at[l] + 1] = uint8_t(0xF0 | l);  // A=15, R=l, B=15
        std::vector<uint32_t> out(64);
        for (uint32_t l = 0; l < 4; ++l) {
            tex::decode_level(p, d.data(), l, out.data());
            expect(out[0] == (0xFFu << 24 | 0xFFu << 16 | (l * 17u)), "ARGB4444 mip-mapped: each level from its own place");
        }
    }
    // 4-bit palette, mip-mapped 4x4: the 1x1 level is nibble 3 (byte 1's high nibble), 2x2 from byte 2.
    {
        std::vector<uint32_t> pal(1024, 0);
        pal[7] = 0xFF0000FFu, pal[9] = 0xFF00FF00u;
        tex::Params p;
        p.tcw = tcw(tex::kPalette4, true) | 1u << 31;
        p.width = p.height = 4;
        p.palette = pal.data(), p.palette_format = 3;
        std::vector<uint8_t> d(tex::bytes(p), 0);
        expect(d.size() == 2 + 2 + 8, "4-bit mip-mapped 4x4: 1x1 and 2x2 in four bytes, then 4x4");
        d[1] = 0x70, d[2] = 0x09;
        std::vector<uint32_t> out(16);
        tex::decode_level(p, d.data(), 2, out.data());
        expect(out[0] == 0xFFFF0000u, "4-bit mip-mapped: the 1x1 texel in a high nibble");
        tex::decode_level(p, d.data(), 1, out.data());
        expect(out[0] == 0xFF00FF00u, "4-bit mip-mapped: the 2x2 level from the next byte");
    }
    // 8-bit palette, through ARGB8888 palette entries.
    {
        std::vector<uint32_t> pal(1024, 0);
        pal[256 + 5] = 0x80112233u;
        tex::Params p;
        p.tcw = tcw(tex::kPalette8, true) | 1u << 25;  // palette bank 1 (entries 256-511)
        p.palette = pal.data(), p.palette_format = 3;
        std::vector<uint8_t> d(64, 0);
        d[3] = 5;  // twiddled index 3: (1,1)
        std::vector<uint32_t> out(64);
        tex::decode(p, d.data(), out.data());
        expect(out[9] == 0x80332211u, "8-bit palette: entry 261 at (1,1)");
    }
    // What a texture pack names a texture by (issue #16): a byte counts exactly when some level shows it.
    {
        std::mt19937 random(16);
        std::vector<uint32_t> pal(1024);
        for (uint32_t& e : pal) e = random();
        const auto shown = [](const tex::Params& p, const std::vector<uint8_t>& d) {
            std::vector<uint32_t> all, level(64);
            for (uint32_t l = 0; l < tex::levels(p); ++l) {
                tex::decode_level(p, d.data(), l, level.data());
                all.insert(all.end(), level.begin(), level.begin() + std::ptrdiff_t((8u >> l) * (8u >> l)));
            }
            return all;
        };
        const auto named = [](const tex::Params& p, std::vector<uint8_t> d) {
            tex::blank_unread(p, d.data());
            return d;
        };
        const uint32_t kMip = 1u << 31, kVq = 1u << 30;
        for (const uint32_t word : {tcw(tex::kRgb565, true) | kMip, tcw(tex::kArgb1555, true) | kMip, tcw(tex::kArgb4444, true) | kMip,
                                    tcw(tex::kRgb565, true), tcw(tex::kRgb565, false), tcw(tex::kPalette8, true) | kMip,
                                    tcw(tex::kPalette4, true) | kMip, tcw(tex::kPalette8, true), tcw(tex::kPalette4, true),
                                    tcw(tex::kRgb565, true) | kVq, tcw(tex::kRgb565, true) | kVq | kMip}) {
            tex::Params p;
            p.tcw = word, p.palette = pal.data(), p.palette_format = 3;
            std::vector<uint8_t> d(tex::bytes(p));
            for (uint8_t& b : d) b = uint8_t(random());
            const auto picture = shown(p, d);
            const auto name = named(p, d);
            bool same = shown(p, name) == picture, exact = true;
            for (size_t k = 0; k < d.size() * 2; ++k) {  // each half byte: a 4-bit texel's own
                auto other = d;
                other[k / 2] ^= uint8_t(k & 1u ? 0x90 : 0x09);
                exact = exact && (shown(p, other) == picture) == (named(p, other) == name);
            }
            expect(same, "texture names: what no level reads is blanked, the picture stays");
            expect(exact, "texture names: every byte a level reads counts, no other");
        }
        // A strided row past the texture's width (a 16-texel width in rows of 32).
        tex::Params p;
        p.tcw = tcw(tex::kRgb565, false) | 1u << 25, p.width = 16, p.stride = 1;
        std::vector<uint8_t> d(tex::bytes(p), 0xAB);
        tex::blank_unread(p, d.data());
        expect(d[31] == 0xAB && d[32] == 0 && d[63] == 0 && d[64] == 0xAB, "texture names: a strided row counts to the width");
        // The palette: the entries the texels name, wherever the bank is.
        p = {}, p.tcw = tcw(tex::kPalette4, true) | 2u << 21, p.palette = pal.data();
        d.assign(tex::bytes(p), 0x31);
        uint32_t entries[256];
        tex::palette_read(p, d.data(), entries);
        expect(entries[1] == (pal[33] & 0xFFFFu) && entries[3] == (pal[35] & 0xFFFFu) && entries[0] == 0 && entries[2] == 0 && entries[15] == 0,
               "texture names: only the palette entries the texels name");
    }
    // Vector quantised RGB565: each codebook entry is a 2x2 block, in Morton order.
    {
        tex::Params p;
        p.tcw = tcw(tex::kRgb565, true) | 1u << 30;
        std::vector<uint8_t> d(2048 + 16, 0);
        constexpr uint16_t colours[] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
        for (uint32_t k = 0; k < 4; ++k) {
            d[(4 + k) * 2] = uint8_t(colours[k]);
            d[(4 + k) * 2 + 1] = uint8_t(colours[k] >> 8);
        }
        d[2048] = 1;
        expect(tex::bytes(p) == 2048 + 16, "VQ: codebook and indices");
        std::vector<uint32_t> out(64);
        tex::decode(p, d.data(), out.data());
        expect(out[0] == 0xFF0000FFu && out[1] == 0xFFFF0000u && out[8] == 0xFF00FF00u &&
                   out[9] == 0xFFFFFFFFu && out[2] == 0xFF000000u,
               "VQ: four distinct colours in the top-left block map to the right texels");

        p.tcw |= 1u << 31;
        d.resize(tex::bytes(p));
        tex::decode_level(p, d.data(), 3, out.data());
        expect(out[0] == 0xFFFFFFFFu, "VQ: the smallest mip uses texel 3 of its indexed block");
    }
    // Bump maps: S (high byte) and R (low byte) kept as green and red, twiddled and raster (the vector path too).
    {
        tex::Params p;
        p.tcw = tcw(tex::kBump, true);
        std::vector<uint8_t> d(tex::bytes(p), 0);
        expect(d.size() == 128, "bump: two bytes per texel");
        d[4] = 0x34, d[5] = 0x12;  // twiddled index 2: (1,0)
        std::vector<uint32_t> out(64);
        tex::decode(p, d.data(), out.data());
        expect(out[1] == 0xFF001234u && out[0] == 0xFF000000u, "bump twiddled: R in red, S in green");
        p.tcw = tcw(tex::kBump, false);
        for (uint32_t k = 0; k < 8; ++k) d[2 * k] = uint8_t(k), d[2 * k + 1] = uint8_t(0x80 + k);
        tex::decode(p, d.data(), out.data());
        bool row = true;
        for (uint32_t k = 0; k < 8; ++k) row = row && out[k] == (0xFF000000u | (0x80u + k) << 8 | k);
        expect(row, "bump raster: a row of eight");
    }
    // The mip-map bit of a raster texture is ignored: one level, no smaller ones before it.
    {
        tex::Params p;
        p.tcw = tcw(tex::kRgb565, false) | 1u << 31;
        expect(!tex::mipmapped(p.tcw) && tex::levels(p) == 1 && tex::bytes(p) == 128, "raster with the mip-map bit: one level");
        p.tcw = tcw(tex::kYuv422, false) | 1u << 31;
        expect(tex::bytes(p) == 128, "raster YUV422 with the mip-map bit: one level");
        p.tcw = tcw(tex::kRgb565, false) | 1u << 25 | 1u << 31, p.stride = 1;
        expect(tex::bytes(p) == 32 * 8 * 2, "strided with the mip-map bit: decoded by its stride");
    }
}

bool vulkan_13_device() {
    if (volkInitialize() != VK_SUCCESS || volkGetInstanceVersion() < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
    volkLoadInstance(inst);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst, &n, devs.data());
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}

// Video memory for the scene: an 8x8 RGB565 texture, all blue, at 0.
uint8_t g_vram[384];
dreamcast::vram_layout::WriteGenerations g_texture_generations;
void read_vram(uint32_t offset, uint8_t* out, uint32_t n) { std::memcpy(out, g_vram + offset, n); }
uint64_t generation(uint32_t, uint32_t) { return 1; }

ta::Vertex vertex(float x, float y, float z, float r, float g, float b, float u = 0, float v = 0) {
    ta::Vertex o{};
    o.x = x, o.y = y, o.z = z, o.u[0] = u, o.v[0] = v;
    o.base[0][0] = r, o.base[0][1] = g, o.base[0][2] = b, o.base[0][3] = 1.0f;
    return o;
}

int renderer() {
    if (!vulkan_13_device()) {
        std::puts("render_test: no Vulkan 1.3 device here: the renderer's part skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;  // CI under Xvfb and Mesa: a skip is a failure
    }
    qilin::host::Display::Options o;
    o.headless = true, o.width = 64, o.height = 48;
    qilin::host::Display display(o);
    dreamcast::renderer::Renderer r(display.gpu(), 1);
    for (int k = 0; k < 64; ++k) g_vram[k * 2] = 0x1F, g_vram[k * 2 + 1] = 0;  // RGB565 blue

    ta::Scene scene;
    // Opaque, Gouraud, depth "greater or equal": a far red quad over the whole 64x48 picture,
    // then a near green one over its left half, then a farther blue one over the right half
    // (hidden by the red), then a textured quad (blue texels, modulated by white) top right.
    const uint32_t gouraud = 0x02u, isp_ge = 6u << 29;
    auto quad = [&](float x0, float y0, float x1, float y1, float z, float r_, float g_, float b_, bool textured) {
        ta::Strip s{};
        s.list = ta::kOpaque;
        s.pcw = gouraud | (textured ? 0x08u : 0u);
        s.isp = isp_ge;
        s.textured = textured;
        s.tsp[0] = 1u << 6;  // modulate; 8x8
        s.tcw[0] = tcw(tex::kRgb565, true);
        s.first = uint32_t(scene.vertices.size()), s.count = 4;
        scene.vertices.push_back(vertex(x0, y0, z, r_, g_, b_, 0, 0));
        scene.vertices.push_back(vertex(x1, y0, z, r_, g_, b_, 1, 0));
        scene.vertices.push_back(vertex(x0, y1, z, r_, g_, b_, 0, 1));
        scene.vertices.push_back(vertex(x1, y1, z, r_, g_, b_, 1, 1));
        scene.strips(s.list).push_back(s);
    };
    quad(0, 0, 64, 48, 0.1f, 1, 0, 0, false);
    quad(0, 0, 32, 48, 0.5f, 0, 1, 0, false);
    quad(32, 24, 64, 48, 0.05f, 0, 0, 1, false);
    quad(48, 0, 64, 16, 0.2f, 1, 1, 1, true);
    dreamcast::renderer::Source src;
    src.scene = &scene, src.width = 64, src.height = 48;
    src.read = read_vram, src.generation = generation;
    r.draw(src);
    const std::vector<uint8_t> px = r.read_back();
    auto at = [&](int x, int y) { return &px[size_t(y * 64 + x) * 4]; };
    auto is = [&](int x, int y, uint8_t red, uint8_t green, uint8_t blue) {
        const uint8_t* p = at(x, y);
        return p[0] == red && p[1] == green && p[2] == blue;
    };
    expect(is(10, 10, 0, 255, 0), "renderer: the near quad covers the far one");
    expect(is(40, 40, 255, 0, 0), "renderer: the farther quad is hidden");
    expect(is(40, 10, 255, 0, 0), "renderer: the far quad shows where nothing is nearer");
    expect(is(56, 8, 0, 0, 255), "renderer: the texture, modulated by white");
    expect(r.stats().textures == 1, "renderer: one texture decoded");
    {
        ta::Scene mirrored = scene;
        mirrored.strips(ta::kOpaque).back().tcw[0] |= tex::kMirroredAddressBit;
        auto source = src;
        source.scene = &mirrored;
        source.read = [](uint32_t offset, uint8_t* out, uint32_t n) {
            if (offset == 0) read_vram(offset, out, n);
            else std::fill_n(out, n, uint8_t{});
        };
        r.draw(source);
        expect(r.stats().textures == 1 && r.stats().uploads == 0 && r.read_back() == px,
               "renderer: mirrored TCW address uses the same picture and texture cache entry");
        mirrored.strips(ta::kOpaque).back().tcw[0] |= 1u << 26;
        source.frame_buffer = 0x190080;
        r.draw(source);
        const auto raster = r.read_back();
        expect(raster[(8 * 64 + 56) * 4 + 2] == 248, "renderer: raster RGB565 keeps the blue channel's low bits clear");
    }
    r.set_scale(2);
    const auto enhanced = r.draw(src);
    expect(enhanced.width == 128 && enhanced.height == 96 && enhanced.scale == 2, "renderer: enhanced picture at twice the resolution");
    r.set_scale(1);
    expect(r.picture(src.frame_buffer).scale == 2, "renderer: an existing picture keeps the scale it was drawn at");
    const auto native_picture = r.draw(src);
    expect(native_picture.width == 64 && native_picture.height == 48 && native_picture.scale == 1,
           "renderer: Original redraws the same target at native resolution");
    {
        ta::Scene tiles;
        ta::Strip tile{};
        tile.list = ta::kOpaque, tile.textured = true;
        tile.pcw = gouraud | 0x08u, tile.isp = isp_ge, tile.count = 4;
        tile.tsp[0] = 1u << 13;  // 8x8 bilinear, repeat on both axes
        tile.tcw[0] = tcw(tex::kRgb565, false, 0x168000);
        tiles.strips(tile.list).push_back(tile);
        tiles.vertices = {vertex(4, 4, 0.5f, 1, 1, 1, 0, 0), vertex(12, 4, 0.5f, 1, 1, 1, 1, 0),
                          vertex(4, 12, 0.5f, 1, 1, 1, 0, 1), vertex(12, 12, 0.5f, 1, 1, 1, 1, 1)};
        auto source = src;
        source.scene = &tiles, source.frame_buffer = 0x169000;
        source.read = [](uint32_t offset, uint8_t* out, uint32_t size) {
            for (uint32_t i = 0; i < size; ++i) {
                const uint32_t byte = offset - 0x168000u + i;
                const uint32_t texel = byte / 2;
                const uint16_t colour = texel % 8 == 7 || texel / 8 == 7 ? 0xF800 : 0x001F;
                out[i] = uint8_t(colour >> ((byte % 2) * 8));
            }
        };
        r.set_scale(2);
        r.draw(source);
        const auto image = r.read_back();
        const size_t corner = (8 * 128 + 8) * 4;
        expect(image[corner] == 0 && image[corner + 2] >= 248, "upscaled quad: the first texel does not pick up the opposite edges");
        for (auto& v : tiles.vertices) v.x += 0.5f, v.y += 0.5f;  // (Toy Racer's title: a speck beside its flag)
        r.draw(source);
        const auto between = r.read_back();
        const size_t first = (9 * 128 + 9) * 4;
        expect(between[first] == 0 && between[first + 2] >= 248, "upscaled quad: nor does one that lies between the pixels");
        for (auto& v : tiles.vertices) v.x -= 0.5f, v.y -= 0.5f;
        for (auto& v : tiles.vertices) v.u[0] += 1.0f;
        r.draw(source);
        const auto repeated = r.read_back();
        expect(repeated[corner] > 0 && repeated[corner + 2] > 0, "upscaled quad: coordinates outside the tile still repeat");
        // Two tiles kept in one texture, its left half red and its right half blue (the title's right column):
        // neither takes in the other's colour, smooth or flat shaded, whichever way round the strip goes.
        source.read = [](uint32_t offset, uint8_t* out, uint32_t size) {
            for (uint32_t i = 0; i < size; ++i) {
                const uint32_t byte = offset - 0x168000u + i;
                const uint16_t colour = byte / 2 % 8 < 4 ? 0xF800 : 0x001F;
                out[i] = uint8_t(colour >> ((byte % 2) * 8));
            }
        };
        tiles.vertices = {vertex(4, 4, 0.5f, 1, 1, 1, 0.5f, 0), vertex(8, 4, 0.5f, 1, 1, 1, 1, 0),
                          vertex(4, 12, 0.5f, 1, 1, 1, 0.5f, 1), vertex(8, 12, 0.5f, 1, 1, 1, 1, 1)};
        source.generation = [](uint32_t, uint32_t) -> uint64_t { return 2; };
        for (const bool turned : {false, true}) {
            if (turned) std::swap(tiles.vertices[1], tiles.vertices[2]);
            for (const bool smooth : {true, false}) {
                tiles.strips(ta::kOpaque).front().pcw = (smooth ? gouraud : 0u) | 0x08u;
                r.draw(source);
                const auto half = r.read_back();
                bool whole = true;
                for (size_t y = 8; y < 24; ++y)
                    for (size_t x = 8; x < 16; ++x) whole = whole && half[(y * 128 + x) * 4] == 0 && half[(y * 128 + x) * 4 + 2] >= 248;
                expect(whole, "upscaled quad: a tile takes in nothing of the one beside it in its texture");
            }
        }
        // Nor in a window narrower than 4:3, where a menu is drawn smaller, a pixel and a half to one of its own here.
        tiles.strips(ta::kOpaque).front().pcw = gouraud | 0x08u;
        source.widen = 0.75f, source.ui_scene = true;
        for (const unsigned samples : {1u, 4u}) {
            r.set_msaa(samples);
            const auto narrow = r.draw(source);
            const auto image_narrow = r.read_back(narrow);
            int blue = 0, red = 0;
            for (size_t k = 0; k + 3 < image_narrow.size(); k += 4) blue = std::max(blue, int(image_narrow[k + 2])), red = std::max(red, int(image_narrow[k]));
            std::printf("render_test: narrow window, %u samples: blue %d, red %d\n", samples, blue, red);
            if (samples == 1) expect(blue >= 248 && red == 0, "narrow window: a tile takes in nothing of the one beside it in its texture");
        }
        r.set_msaa(1);
        source.widen = 1.0f, source.ui_scene = false;
        // A tile that is a whole texture, its corners of colours no cut keeps: still not repeated at its edges.
        source.read = [](uint32_t offset, uint8_t* out, uint32_t size) {
            for (uint32_t i = 0; i < size; ++i) {
                const uint32_t byte = offset - 0x168000u + i, texel = byte / 2;
                const uint16_t colour = texel % 8 == 7 || texel / 8 == 7 ? 0xF800 : 0x001F;
                out[i] = uint8_t(colour >> ((byte % 2) * 8));
            }
        };
        source.generation = [](uint32_t, uint32_t) -> uint64_t { return 3; };
        tiles.vertices = {vertex(4, 4, 0.5f, 1, 1, 1, 0, 0), vertex(12, 4, 0.5f, 1, 1, 1, 1, 0),
                          vertex(4, 12, 0.5f, 1, 1, 1, 0, 1), vertex(12, 12, 0.5f, 1, 0.25f, 1, 1, 1)};
        tiles.strips(ta::kOpaque).front().pcw = gouraud | 0x08u;
        r.draw(source);
        const auto uneven = r.read_back();
        expect(uneven[corner] == 0 && uneven[corner + 2] >= 248, "upscaled quad: one with uneven colours does not pick up the opposite edges");
        // See-through and sorted by pixel, at every size and with multisampling: blended once everywhere, its
        // cuts unseen (one plain colour, half its alpha over black).
        source.read = [](uint32_t, uint8_t* out, uint32_t size) { std::memset(out, 0xFF, size); };
        source.generation = [](uint32_t, uint32_t) -> uint64_t { return 4; };
        for (auto& v : tiles.vertices) v.base[0][1] = 1.0f, v.base[0][3] = 0.5f;
        tile.list = ta::kTranslucent, tile.isp = isp_ge | 1u << 26;
        tile.tsp[0] = 1u << 13 | 1u << 20 | 3u << 6 | 4u << 29 | 5u << 26 | 2u << 22;
        tiles.strips(ta::kOpaque).clear(), tiles.strips(ta::kTranslucent).push_back(tile);
        source.presort = false;
        for (const unsigned samples : {1u, 4u})
            for (const uint32_t scale : {2u, 3u}) {
                r.set_msaa(samples), r.set_scale(scale);
                r.draw(source), r.draw(source);
                const auto glass = r.read_back();
                const size_t width = size_t{64} * scale;
                const uint8_t* const middle = &glass[(8 * scale * width + 8 * scale) * 4];
                bool plain = middle[0] > 64;
                for (size_t y = 4 * scale; y < 12 * scale; ++y)
                    for (size_t x = 4 * scale; x < 12 * scale; ++x)
                        for (size_t c = 0; c < 3; ++c) plain = plain && std::abs(int(glass[(y * width + x) * 4 + c]) - int(middle[c])) <= 1;
                expect(plain, "upscaled quad: a see-through tile's cuts are not seen");
            }
        const double made = r.stats().shaders_ms;
        for (const unsigned samples : {1u, 4u}) r.set_msaa(samples), r.set_scale(3), r.draw(source);
        expect(r.stats().shaders_ms == made, "a number of samples drawn with before makes no pipeline again");
        r.set_msaa(1);
        r.set_scale(1);
    }
    // Drawn again with nothing changed: no new upload.
    r.draw(src);
    expect(r.stats().uploads == 0, "renderer: a texture unchanged isn't uploaded again");
    // Anisotropic filtering on: the samplers and the sets naming them are made
    // again, and the picture is the same (the quad faces the screen).
    r.set_anisotropy(16);
    r.draw(src);
    const std::vector<uint8_t> again = r.read_back();
    expect(again == px, "renderer: the same picture with anisotropic filtering on");
    r.set_anisotropy(1);

    {
        ta::Scene minified = scene;
        auto& strip = minified.strips(ta::kOpaque).back();
        strip.tcw[0] = tcw(tex::kRgb565, true) | 1u << 30 | 1u << 31;
        for (uint32_t i = strip.first; i < strip.first + strip.count; ++i) {
            minified.vertices[i].u[0] *= 64.0f;
            minified.vertices[i].v[0] *= 64.0f;
        }
        auto source = src;
        source.scene = &minified;
        source.frame_buffer = 0x190040;
        source.read = [](uint32_t, uint8_t* out, uint32_t n) {
            std::fill_n(out, n, uint8_t{});
            out[0] = 0x1Fu;   // block texel 0 is blue
            out[6] = 0xFFu;
            out[7] = 0xFFu;   // block texel 3 is white
        };
        r.draw(source);
        const auto minified_pixels = r.read_back();
        const size_t pixel = (8 * 64 + 56) * 4;
        expect(minified_pixels[pixel] == 255 && minified_pixels[pixel + 1] == 255 && minified_pixels[pixel + 2] == 255,
               "renderer: highly minified VQ sampling reaches the white codebook texel 3");
    }

    // Two adjacent textures share both physical pages but use separate
    // regions. A write to just one must upload only that one on the next draw.
    {
        constexpr uint32_t first = 128, second = 256;
        const auto write_texture = [](uint32_t offset, uint16_t rgb, uint64_t stamp) {
            for (uint32_t i = offset; i < offset + 128; i += 2) {
                g_vram[i] = static_cast<uint8_t>(rgb);
                g_vram[i + 1] = static_cast<uint8_t>(rgb >> 8);
            }
            g_texture_generations.mark(offset / 2, 64, stamp);
            g_texture_generations.mark(dreamcast::vram_layout::bank_bytes + offset / 2, 64, stamp);
        };
        write_texture(first, 0x001F, 1);
        write_texture(second, 0x07E0, 2);
        ta::Scene pair = scene;
        auto& strips = pair.strips(ta::kOpaque);
        strips.back().tcw[0] = tcw(tex::kRgb565, true, first);
        ta::Strip adjacent = strips.back();
        adjacent.first = static_cast<uint32_t>(pair.vertices.size());
        adjacent.tcw[0] = tcw(tex::kRgb565, true, second);
        for (uint32_t i = strips.back().first; i < strips.back().first + 4; ++i) {
            ta::Vertex v = pair.vertices[i];
            v.x -= 16.0f;
            pair.vertices.push_back(v);
        }
        strips.push_back(adjacent);
        // Repeat the same binding within the render.
        strips.push_back(adjacent);
        auto source = src;
        source.scene = &pair;
        source.frame_buffer = 0x190000;
        source.generation = [](uint32_t offset, uint32_t bytes) { return g_texture_generations.interleaved(offset, bytes); };
        r.draw(source);
        expect(r.stats().uploads == 2, "renderer: each adjacent texture uploads once on first use");

        write_texture(second, 0xFFFF, 3);
        r.draw(source);
        const auto pixels = r.read_back();
        expect(r.stats().uploads == 1, "renderer: only the modified adjacent texture uploads");
        const auto* blue = &pixels[(8 * 64 + 56) * 4];
        const auto* white = &pixels[(8 * 64 + 40) * 4];
        expect(blue[0] == 0 && blue[1] == 0 && blue[2] == 255 &&
                   white[0] == 255 && white[1] == 255 && white[2] == 255,
               "renderer: adjacent textures still bind separately and show the modified pixels");
    }

    // Change the texture data and the geometry in each render. Submit all
    // three before reading any target, so the previous frame can be in flight.
    {
        constexpr uint32_t kRawSize = 512 * 512 * 2, kTarget = 0x1A0000;
        static uint64_t upload_generation = 0;
        ta::Scene large;
        for (uint32_t i = 0; i < 3; ++i) {
            ta::Strip s{};
            s.list = ta::kOpaque;
            s.pcw = gouraud | 0x08u;
            s.isp = isp_ge;
            s.textured = true;
            s.tsp[0] = 1u << 6 | 6u << 3 | 6u;  // modulate; 512x512
            s.tcw[0] = tcw(tex::kRgb565, true, (i + 1) * kRawSize);
            s.first = static_cast<uint32_t>(large.vertices.size()), s.count = 4;
            const float x = float(i * 16);
            large.vertices.push_back(vertex(x, 0, 0.25f, 1, 1, 1, 0, 0));
            large.vertices.push_back(vertex(x + 16, 0, 0.25f, 1, 1, 1, 1, 0));
            large.vertices.push_back(vertex(x, 16, 0.25f, 1, 1, 1, 0, 1));
            large.vertices.push_back(vertex(x + 16, 16, 0.25f, 1, 1, 1, 1, 1));
            large.strips(s.list).push_back(s);
        }
        auto source = src;
        source.scene = &large;
        source.generation = [](uint32_t, uint32_t) { return upload_generation; };
        source.read = [](uint32_t offset, uint8_t* out, uint32_t bytes) {
            constexpr uint16_t colours[3] = {0xF800, 0x07E0, 0x001F};
            const uint16_t colour = colours[(offset / kRawSize - 1 + upload_generation) % 3];
            for (uint32_t k = 0; k < bytes; k += 2) {
                out[k] = static_cast<uint8_t>(colour);
                out[k + 1] = static_cast<uint8_t>(colour >> 8);
            }
        };
        for (uint32_t i = 0; i < 3; ++i) {
            source.frame_buffer = kTarget + i * 0x10000;
            upload_generation = i + 1;
            r.draw(source);
            expect(r.stats().uploads == 3, "texture staging: all three changed textures upload");
            for (ta::Vertex& v : large.vertices) v.y += 4.0f;
        }
        for (uint32_t i = 0; i < 3; ++i) {
            const auto pixels = r.read_back(kTarget + i * 0x10000);
            expect(pixels.size() == 64 * 48 * 4, "texture staging: each target is available");
            if (pixels.size() != 64 * 48 * 4) continue;
            for (uint32_t t = 0; t < 3; ++t) {
                const uint32_t x = 8 + t * 16;
                const uint8_t* colour = &pixels[((1 + 4 * i) * 64 + x) * 4];
                const uint8_t* outside = &pixels[((16 + 4 * i) * 64 + x) * 4];
                const uint32_t channel = (t + i + 1) % 3;
                expect(colour[channel] == 255 && colour[(channel + 1) % 3] == 0 && colour[(channel + 2) % 3] == 0 &&
                           outside[0] == 0 && outside[1] == 0 && outside[2] == 0,
                       "mapped buffers: consecutive renders keep their own textures and geometry");
            }
        }
    }

    // Multisampling: the quads' edges lie on pixels' edges, so 4x gives the
    // same picture (drawn twice: the first render makes it whole, the second
    // loads the samples and resolves its clip). A triangle's diagonal edge
    // gets pixels of both colours mixed; without multisampling, none.
    {
        r.set_msaa(4);
        expect(r.msaa() == display.gpu().samples_up_to(4), "renderer: 4x multisampling, or the device's most");
        r.draw(src);
        expect(r.read_back() == px, "renderer: the same picture multisampled (the edges on pixels' edges)");
        r.draw(src);
        expect(r.read_back() == px, "renderer: and again, into a picture already made");
        ta::Scene diag;
        auto strip = [&](std::initializer_list<ta::Vertex> vs) {
            ta::Strip s{};
            s.list = ta::kOpaque, s.pcw = gouraud, s.isp = isp_ge;
            s.first = uint32_t(diag.vertices.size()), s.count = uint32_t(vs.size());
            diag.vertices.insert(diag.vertices.end(), vs);
            diag.strips(s.list).push_back(s);
        };
        strip({vertex(0, 0, 0.1f, 1, 0, 0), vertex(64, 0, 0.1f, 1, 0, 0), vertex(0, 48, 0.1f, 1, 0, 0), vertex(64, 48, 0.1f, 1, 0, 0)});
        strip({vertex(0, 0, 0.5f, 0, 1, 0), vertex(64, 0, 0.5f, 0, 1, 0), vertex(0, 48, 0.5f, 0, 1, 0)});
        dreamcast::renderer::Source dsrc = src;
        dsrc.scene = &diag;
        dsrc.frame_buffer = 0x180000;  // a frame buffer of its own (the others' are 0, 0x200000, 0x300000 and from 0x400000)
        const auto mixed = [&] {
            r.draw(dsrc);
            const std::vector<uint8_t> d = r.read_back();
            int n = 0;
            for (size_t i = 0; i < d.size(); i += 4)
                if ((d[i] != 0 && d[i] != 255) || (d[i + 1] != 0 && d[i + 1] != 255)) ++n;
            return n;
        };
        const int smooth = mixed();
        r.set_msaa(1);
        expect(r.msaa() == 1, "renderer: multisampling off");
        const int hard = mixed();
        expect(hard == 0, "renderer: without multisampling every pixel is one colour or the other");
        if (display.gpu().max_samples > 1) expect(smooth > 0, "renderer: multisampled, the diagonal edge's pixels are mixed");
        expect(r.read_back() != px, "renderer: the other framebuffer has a different image");
        expect(r.read_back(r.picture(src.frame_buffer)) == px, "renderer: read back the selected framebuffer after drawing to another");
        expect(r.read_back(r.picture(0x123456)).empty(), "renderer: no readback for an unknown framebuffer");
        r.draw(src);
        expect(r.read_back() == px, "renderer: the first picture again, multisampling off");
        // No graphics memory (pretended) for a larger picture, or for the multisampled one: drawn
        // without, the player told once, and the same picture as before.
        (void)r.take_refusal();
        qilin::host::Image::refuse_for_test(0, 1);
        r.set_scale(2);
        const auto lowered = r.draw(src);
        expect(lowered.scale == 1 && r.read_back() == px && !r.take_refusal().empty() && r.take_refusal().empty(),
               "renderer: without the memory for 2x it draws at 1x, and says so once");
        r.set_scale(2);
        expect(r.draw(src).scale == 1 && r.take_refusal().empty(), "renderer: and doesn't try again at each picture");
        r.set_scale(1);
        r.draw(src);
        if (display.gpu().max_samples > 1) {
            qilin::host::Image::refuse_for_test(0, 1);  // (the depth buffer, made anew for the samples)
            // The fewest samples the device has (not every one has 2): below them there is only none.
            const auto& gpu = display.gpu();
            r.set_msaa(gpu.samples_up_to(2) > 1 ? 2 : gpu.samples_up_to(4) > 1 ? 4 : 8);
            r.draw(src);
            expect(r.msaa() == 1 && r.read_back() == px && !r.take_refusal().empty(), "renderer: nor for MSAA: without it");
        }
        qilin::host::Image::refuse_for_test(0, 0);
        r.set_msaa(1);
        r.draw(src);
        expect(r.read_back() == px, "renderer: the first picture once more");
    }

    {
        auto picture_settings = display.picture();
        picture_settings.smaa = true;
        display.set_picture(picture_settings);
        const auto present = [&](const dreamcast::renderer::Picture& p, bool new_picture) {
            return display.present_image(p.image, p.view, p.width, p.height, 4.0f / 3.0f, p.height, new_picture, p.revision);
        };
        const auto original = r.picture(src.frame_buffer);
        expect(present(original, true) && display.take_present_stats().smaa_passes == 3,
               "renderer: first presentation of a revision runs SMAA");
        expect(present(original, false) && display.take_present_stats().smaa_passes == 0,
               "renderer: paused presentation reuses SMAA for the same revision");
        const auto redrawn = r.draw(src);
        expect(redrawn.view == original.view && redrawn.revision != original.revision &&
                   present(redrawn, true) && display.take_present_stats().smaa_passes == 3,
               "renderer: redrawing a target refreshes the effects even when the view is unchanged");
        picture_settings.smaa = false;
        display.set_picture(picture_settings);
    }

    // The next draw may replace a target just submitted for presentation.
    // The old image must remain alive until the queue has finished using it.
    {
        auto separate = src;
        separate.frame_buffer = 0x1A0000;
        separate.width = 80;
        const auto before = r.draw(separate);
        expect(display.present_image(before.image, before.view, before.width, before.height, 4.0f / 3.0f, before.height),
               "renderer: the old target can be submitted for presentation");
        separate.width = 96;
        const auto after = r.draw(separate);
        expect(after.image != before.image && after.width == 96, "renderer: an in-use target can be replaced");
        r.draw(src);  // allow the renderer to collect the retired target
        expect(r.read_back(src.frame_buffer) == px, "renderer: the main framebuffer retains its pixels");
        expect(r.read_back(separate.frame_buffer).size() == size_t{96} * separate.height * 4,
               "renderer: addressed readback returns the resized framebuffer, not the last draw");
    }

    // A frame in two renders (Toy Racer's races): the second's clip is the
    // bottom half, where it draws a white quad over everything. Only its clip
    // changes; the top half is the first render's, with and without
    // multisampling (the render area is the clip: nothing else is cleared,
    // stored or resolved).
    for (const unsigned samples : {1u, 4u}) {
        r.set_msaa(samples);
        dreamcast::renderer::Source first = src;
        first.frame_buffer = 0x1C0000 + samples * 4;
        r.draw(first);
        const std::vector<uint8_t> whole = r.read_back();
        ta::Scene white;
        {
            ta::Strip s{};
            s.list = ta::kOpaque, s.pcw = gouraud, s.isp = isp_ge, s.count = 4;
            white.vertices = {vertex(0, 0, 0.9f, 1, 1, 1), vertex(64, 0, 0.9f, 1, 1, 1), vertex(0, 48, 0.9f, 1, 1, 1), vertex(64, 48, 0.9f, 1, 1, 1)};
            white.strips(s.list).push_back(s);
        }
        dreamcast::renderer::Source second = first;
        second.scene = &white;
        second.clip_y0 = 24;
        r.draw(second);
        const std::vector<uint8_t> parts = r.read_back();
        const size_t half = size_t(64) * 24 * 4;
        expect(std::equal(parts.begin(), parts.begin() + std::ptrdiff_t(half), whole.begin()),
               samples == 1 ? "renderer: a second render leaves the picture outside its clip as it was"
                            : "renderer: multisampled, a second render leaves the picture outside its clip as it was");
        bool all_white = true;
        for (size_t i = half; i < parts.size(); i += 4) all_white = all_white && parts[i] == 255 && parts[i + 1] == 255 && parts[i + 2] == 255;
        expect(all_white, samples == 1 ? "renderer: and draws its clip" : "renderer: multisampled, and draws its clip");

        second.height = 56;
        second.clip_y1 = 47;
        const auto grown = r.draw(second);
        const auto expanded = r.read_back();
        expect(grown.height == 56 && expanded.size() == size_t{64} * 56 * 4 &&
                   std::equal(parts.begin(), parts.end(), expanded.begin()),
               "renderer: a taller clipped render retains the previous frame outside its clip");
        const size_t tail = size_t{64} * 48 * 4;
        expect(expanded.size() > tail + 3 && expanded[tail] == 0 && expanded[tail + 1] == 0 &&
                   expanded[tail + 2] == 0 && expanded[tail + 3] == 255,
               "renderer: new rows outside the clip start black");
    }
    r.set_msaa(1);

    // Native HUD anchors reach the GPU through tile clips in narrow and wide
    // viewports. Native placement at 4:3 preserves the original pixels exactly.
    {
        ta::Scene ui;
        const auto panel = [&](float x, float y, float w, float h, float red, float green, float blue) {
            ta::Strip s{};
            s.list = ta::kTranslucent, s.pcw = gouraud | (2u << 16), s.isp = isp_ge;
            s.tsp[0] = 1u << 29 | 2u << 22;
            s.first = uint32_t(ui.vertices.size()), s.count = 4;
            s.clip[2] = s.clip[3] = 1;
            ui.vertices.push_back(vertex(x, y, 0.9f, red, green, blue));
            ui.vertices.push_back(vertex(x + w, y, 0.9f, red, green, blue));
            ui.vertices.push_back(vertex(x, y + h, 0.9f, red, green, blue));
            ui.vertices.push_back(vertex(x + w, y + h, 0.9f, red, green, blue));
            ui.strips(s.list).push_back(s);
        };
        panel(4, 4, 10, 6, 1, 0, 0);
        panel(50, 36, 10, 8, 0, 1, 0);
        panel(30, 22, 4, 4, 0, 0, 1);
        dreamcast::renderer::Source u = src;
        u.scene = &ui, u.frame_buffer = 0x1E0000, u.widen = 1;
        r.draw(u);
        const auto original = r.read_back();
        u.hud_viewports.count = 1, u.hud_viewports.player[0] = {0, 0, 64, 48};
        u.hud_viewports.safe[0] = {4, 4, 56, 40};
        r.draw(u);
        expect(r.read_back() == original, "native HUD: 4:3 pixels unchanged");
        for (float wide : {0.375f, 0.75f, 1.0f, 4.0f / 3, 2.0f, 8.0f / 3, 4.0f, 8.0f}) {
            u.widen = wide;
            const auto picture = r.draw(u);
            const auto pixels = r.read_back();
            const float ui_scale = std::min(wide, 1.0f), pixels_per_x = float(picture.width) / (64 * wide);
            const auto pixel = [&](float x, float y, unsigned channel) {
                const auto ix = std::min(unsigned(x * pixels_per_x), picture.width - 1);
                const auto iy = std::min(unsigned(y), picture.height - 1);
                return pixels[size_t(iy * picture.width + ix) * 4 + channel];
            };
            expect(pixel(4 * wide + 3 * ui_scale, 4 + 3 * ui_scale, 0) == 255, "native HUD: top-left anchor and tile clip at every tested ratio");
            expect(pixel(60 * wide - 3 * ui_scale, 44 - 3 * ui_scale, 1) == 255, "native HUD: bottom-right anchor and tile clip at every tested ratio");
            expect(pixel(32 * wide, 24, 2) == 255, "native HUD: crosshair stays centred at every tested ratio");
        }
    }

    // A split-screen fill must stretch with its player, while each player's
    // corner HUD and crosshair use that player's anchors rather than the
    // whole frame's centre.
    {
        ta::Scene ui;
        const auto panel = [&](float x, float y, float w, float h, float red, float green, float blue, bool fill = false) {
            ta::Strip strip{};
            strip.list = fill ? ta::kOpaque : ta::kTranslucent, strip.pcw = gouraud, strip.isp = isp_ge;
            strip.tsp[0] = 1u << 29 | 2u << 22;
            strip.first = uint32_t(ui.vertices.size()), strip.count = 4;
            const float z = fill ? 0.8f : 0.9f;
            ui.vertices.push_back(vertex(x, y, z, red, green, blue));
            ui.vertices.push_back(vertex(x + w, y, z, red, green, blue));
            ui.vertices.push_back(vertex(x, y + h, z, red, green, blue));
            ui.vertices.push_back(vertex(x + w, y + h, z, red, green, blue));
            ui.strips(strip.list).push_back(strip);
        };
        panel(0, 0, 32, 48, 0.1f, 0.1f, 0.1f, true);
        panel(32, 0, 32, 48, 0.1f, 0.1f, 0.1f, true);
        panel(2, 4, 4, 4, 1, 0, 0);
        panel(34, 4, 4, 4, 0, 1, 0);
        panel(14, 22, 4, 4, 0, 0, 1);
        panel(46, 22, 4, 4, 0, 0, 1);
        dreamcast::renderer::Source split = src;
        split.scene = &ui, split.frame_buffer = 0x1F0000, split.hud_viewports.count = 2;
        split.hud_viewports.player[0] = {0, 0, 32, 48}, split.hud_viewports.player[1] = {32, 0, 32, 48};
        split.hud_viewports.safe[0] = {2, 4, 28, 40}, split.hud_viewports.safe[1] = {34, 4, 28, 40};
        for (float wide : {0.375f, 2.0f, 4.0f}) {
            split.widen = wide;
            const auto picture = r.draw(split);
            const auto image = r.read_back();
            const auto value = [&](float x, unsigned y, unsigned channel) {
                const auto column = std::min(uint32_t(x * wide), picture.width - 1);
                return image[size_t(y * picture.width + column) * 4 + channel];
            };
            expect(value(0, 20, 0) > 0 && value(63, 20, 0) > 0, "split aspect: player fills cover the full viewport");
            const float inside = std::min(wide, 1.0f) / wide;
            expect(value(2 + inside, 4, 0) == 255 && value(34 + inside, 4, 1) == 255, "split aspect: both corner HUDs reach their own native border");
            expect(value(16, 24, 2) == 255 && value(48, 24, 2) == 255, "split aspect: crosshairs stay centred in their own viewports");
        }
    }

    // The reporter's displaced blue ammo-number shadow: both depth layers
    // move with the icon, and its old location must be empty.
    {
        ta::Scene ammo;
        const auto piece = [&](float x, float y, float w, float h, float z, float red, float green, float blue) {
            ta::Strip strip{};
            strip.list = ta::kTranslucent, strip.isp = 7u << 29, strip.pcw = gouraud;
            strip.tsp[0] = 1u << 29 | 2u << 22;
            strip.first = uint32_t(ammo.vertices.size()), strip.count = 4;
            ammo.vertices.push_back(vertex(x, y, z, red, green, blue));
            ammo.vertices.push_back(vertex(x + w, y, z, red, green, blue));
            ammo.vertices.push_back(vertex(x, y + h, z, red, green, blue));
            ammo.vertices.push_back(vertex(x + w, y + h, z, red, green, blue));
            ammo.strips(strip.list).push_back(strip);
        };
        piece(4, 34, 8, 8, 0.8998f, 1, 0, 0);
        piece(4, 44, 4, 4, 0.8898f, 0, 0, 1);
        piece(6, 42, 4, 4, 0.8998f, 1, 1, 0);
        dreamcast::renderer::Source label = src;
        label.scene = &ammo, label.frame_buffer = 0x1F8000, label.hud_viewports.count = 1;
        label.hud_viewports.player[0] = {0, 0, 64, 48}, label.hud_viewports.safe[0] = {4, 4, 56, 40};
        for (unsigned wide : {2u, 4u}) {
            label.widen = float(wide);
            const auto picture = r.draw(label);
            const auto image = r.read_back();
            const auto value = [&](unsigned x, unsigned y, unsigned channel) { return image[size_t(y * picture.width + x) * 4 + channel]; };
            expect(value(4 * wide + 3, 43, 0) == 255 && value(4 * wide + 3, 43, 1) == 255,
                   "ammo foreground follows native border");
            expect(value(4 * wide + 1, 47, 2) == 255 && value(4 * wide + 1, 47, 0) == 0,
                   "blue ammo shadow follows foreground and icon");
            expect(value(5 + 32 * (wide - 1), 47, 2) == 0, "no orphaned blue counter remains at the old position");
        }
    }

    // Portrait menu widgets can be real 3D models. They must scale/centre
    // with the labels rather than keeping their old Y positions or stretching.
    {
        ta::Scene menu;
        const auto panel = [&](float x, float y, float w, float h, float red, float green, float blue, bool model) {
            ta::Strip strip{};
            strip.list = ta::kOpaque, strip.pcw = gouraud, strip.isp = isp_ge;
            strip.tsp[0] = 1u << 29 | 2u << 22;
            strip.first = uint32_t(menu.vertices.size()), strip.count = 4;
            for (unsigned k = 0; k < 4; ++k)
                menu.vertices.push_back(vertex(x + (k & 1 ? w : 0), y + (k & 2 ? h : 0),
                                               model ? 0.1f + float(k) * 0.01f : 0.05f, red, green, blue));
            menu.strips(strip.list).push_back(strip);
        };
        panel(0, 0, 63, 48, 0, 0, 1, false); // full-width background stays full-frame
        panel(4, 4, 8, 8, 1, 0, 0, true); // 3D selector, varying depth
        panel(20, 4, 8, 8, 0, 1, 0, false); // label/arrow in the same menu row
        dreamcast::renderer::Source m = src;
        m.scene = &menu, m.frame_buffer = 0x1FC000, m.widen = 0.375f, m.ui_scene = true;
        const auto picture = r.draw(m);
        const auto image = r.read_back();
        const auto value = [&](unsigned x, unsigned y, unsigned channel) { return image[size_t(y * picture.width + x) * 4 + channel]; };
        expect(value(3, 18, 0) == 255 && value(9, 18, 1) == 255, "portrait menu: 3D selector and label fit on the same row");
        expect(value(3, 8, 0) == 0 && value(3, 8, 2) == 255, "portrait menu: background fills the screen and old selector position is cleared");
    }

    // Zero left/right insets make the preview's horizontal border span the
    // full source width. It is still a UI frame, not a background fill.
    {
        ta::Scene frame;
        const auto line = [&](float x, float y, float w, float h) {
            ta::Strip strip{};
            strip.list = ta::kTranslucent, strip.pcw = gouraud, strip.isp = 7u << 29;
            strip.tsp[0] = 1u << 29 | 2u << 22;
            strip.first = uint32_t(frame.vertices.size()), strip.count = 4;
            frame.vertices.push_back(vertex(x, y, 0.9f, 1, 0, 1));
            frame.vertices.push_back(vertex(x + w, y, 0.9f, 1, 0, 1));
            frame.vertices.push_back(vertex(x, y + h, 0.9f, 1, 0, 1));
            frame.vertices.push_back(vertex(x + w, y + h, 0.9f, 1, 0, 1));
            frame.strips(strip.list).push_back(strip);
        };
        line(-1, 1, 2, 46), line(62, 1, 2, 46), line(0, 0, 63, 2), line(0, 46, 63, 2);
        dreamcast::renderer::Source f = src;
        f.scene = &frame, f.frame_buffer = 0x1FE000, f.ui_scene = true;
        f.hud_viewports.count = 1, f.hud_viewports.preview = true;
        f.hud_viewports.player[0] = {0, 0, 64, 48}, f.hud_viewports.safe[0] = {0, 1, 63, 46};
        for (float wide : {0.375f, 4.0f}) {
            f.widen = wide;
            const auto picture = r.draw(f);
            const auto image = r.read_back();
            const auto column = uint32_t(40 * wide);
            expect(image[size_t(picture.width + column) * 4] == 255,
                   "zero-border preview: horizontal line spans the viewport once at every aspect");
        }
    }

    // The mip-map D adjust: one texel a pixel, 1 (4 quarters) or none takes the largest level (white),
    // 2 (8 quarters) the next one (black). Metal's samplers have no bias of their own.
    for (const uint32_t d_adjust : {0u, 4u, 8u}) {
        ta::Scene mips;
        ta::Strip s{};
        s.list = ta::kOpaque, s.pcw = gouraud | 0x08u, s.isp = isp_ge, s.textured = true;
        s.tsp[0] = 1u << 6 | d_adjust << 8;  // modulate; the nearest texel and level; 8x8
        s.tcw[0] = tcw(tex::kRgb565, true, 0x180000) | 1u << 31;
        s.count = 4;
        for (int k = 0; k < 4; ++k) mips.vertices.push_back(vertex(k & 1 ? 48.0f : 0.0f, k & 2 ? 48.0f : 0.0f, 0.5f, 1, 1, 1, k & 1 ? 6.0f : 0.0f, k & 2 ? 6.0f : 0.0f));
        mips.strips(s.list).push_back(s);
        auto source = src;
        source.scene = &mips;
        source.read = [](uint32_t offset, uint8_t* out, uint32_t bytes) {  // (the 8x8 level after 6 + (1 + 4 + 16) * 2 bytes)
            for (uint32_t k = 0; k < bytes; ++k) out[k] = offset + k >= 0x180000 + 48 ? 0xFF : 0;
        };
        r.draw(source);
        const auto image = r.read_back();
        const int got = image[(20 * 64 + 20) * 4];
        if (got != (d_adjust == 8 ? 0 : 255)) std::printf("render_test: D adjust %u drew %d\n", d_adjust, got);
        expect(got == (d_adjust == 8 ? 0 : 255), "renderer: the mip-map D adjust picks the level");
    }

    // Toy Racer's low-depth nine-slice border must fill the actual preview,
    // with no seams, including portrait and very wide render targets.
    {
        ta::Scene panel;
        const float xs[] = {1, 5, 58, 62}, ys[] = {1, 5, 42, 46};
        for (unsigned j = 0; j < 3; ++j) for (unsigned i = 0; i < 3; ++i) {
            ta::Strip strip{};
            strip.list = ta::kOpaque, strip.pcw = gouraud | 8u, strip.isp = isp_ge;
            strip.textured = i != 1 || j != 1, strip.tsp[0] = 1u << 6, strip.tcw[0] = tcw(tex::kRgb565, true);
            strip.first = uint32_t(panel.vertices.size()), strip.count = 4;
            panel.vertices.push_back(vertex(xs[i], ys[j], 0.00101f, 1, 1, 1, 0, 0));
            panel.vertices.push_back(vertex(xs[i + 1], ys[j], 0.00101f, 1, 1, 1, 1, 0));
            panel.vertices.push_back(vertex(xs[i], ys[j + 1], 0.00101f, 1, 1, 1, 0, 1));
            panel.vertices.push_back(vertex(xs[i + 1], ys[j + 1], 0.00101f, 1, 1, 1, 1, 1));
            panel.strips(strip.list).push_back(strip);
        }
        dreamcast::renderer::Source f = src;
        f.scene = &panel, f.frame_buffer = 0x1FF000, f.ui_scene = true;
        f.hud_viewports.count = 1, f.hud_viewports.preview = true, f.hud_viewports.frame_tile = 4;
        f.hud_viewports.player[0] = {0, 0, 64, 48}, f.hud_viewports.safe[0] = {1, 1, 61, 45};
        for (float wide : {0.375f, 1.0f, 4.0f}) {
            f.widen = wide;
            const auto picture = r.draw(f);
            const auto pixels = r.read_back();
            bool complete = true;
            for (unsigned y = 2; y < 46; ++y)
                for (unsigned x = unsigned(std::ceil(2 * wide)); x < unsigned(61 * wide); ++x)
                    complete &= pixels[size_t(y * picture.width + x) * 4 + 2] == 255;
            expect(complete, "textured native border fills every preview pixel without gaps at all shapes");
        }
    }

    // Cheap shadows: an opaque red quad over everything and a translucent
    // green one over the left quarter, both taking shadows (PCW bit 7); one
    // volume, a box from x 8 to 24 enclosing both surfaces, sent to the
    // opaque and the translucent modifier lists; SHADOW_SCALE 0x180 (a half).
    ta::Scene shadow;
    auto shadow_quad = [&](ta::List list, float x0, float x1, float z, float r_, float g_, float b_) {
        ta::Strip s{};
        s.list = list;
        s.pcw = gouraud | 0x80u;
        s.isp = isp_ge;  // world surfaces, including the translucent one
        s.tsp[0] = 1u << 29 | 2u << 22;  // one, zero: the colour as it is; no fog
        s.first = uint32_t(shadow.vertices.size()), s.count = 4;
        shadow.vertices.push_back(vertex(x0, 0, z, r_, g_, b_));
        shadow.vertices.push_back(vertex(x1, 0, z, r_, g_, b_));
        shadow.vertices.push_back(vertex(x0, 48, z, r_, g_, b_));
        shadow.vertices.push_back(vertex(x1, 48, z, r_, g_, b_));
        shadow.strips(s.list).push_back(s);
    };
    shadow_quad(ta::kOpaque, 0, 64, 0.1f, 1, 0, 0);
    shadow_quad(ta::kTranslucent, 0, 16, 0.4f, 0, 1, 0);
    // The box's faces seen from the front: one nearer than both surfaces (z
    // 0.9), one farther (z 0.05); its sides are edge-on.
    const float faces[4][9] = {{8, 8, 0.9f, 24, 8, 0.9f, 8, 40, 0.9f},   {24, 8, 0.9f, 24, 40, 0.9f, 8, 40, 0.9f},
                               {8, 8, 0.05f, 24, 8, 0.05f, 8, 40, 0.05f}, {24, 8, 0.05f, 24, 40, 0.05f, 8, 40, 0.05f}};
    for (const ta::List list : {ta::kOpaqueModifier, ta::kTranslucentModifier}) {
        const uint32_t first = uint32_t(shadow.modifier_triangles.size() / 9);
        for (const auto& f : faces) shadow.modifier_triangles.insert(shadow.modifier_triangles.end(), std::begin(f), std::end(f));
        shadow.modifiers(list).push_back({list, 0x80000000u | uint32_t(list) << 24, 0, first, 3});
        shadow.modifiers(list).push_back({list, 0x80000000u | uint32_t(list) << 24, 1u << 29, first + 3, 1});  // the last: "inside"
    }
    dreamcast::renderer::Source ssrc;
    ssrc.scene = &shadow, ssrc.width = 64, ssrc.height = 48, ssrc.frame_buffer = 0x200000;
    ssrc.read = read_vram, ssrc.generation = generation;
    ssrc.shadow_scale = 0x180;
    r.draw(ssrc);
    const std::vector<uint8_t> sp = r.read_back();
    auto near = [&](int x, int y, int red, int green, int blue) {
        const uint8_t* p = &sp[size_t(y * 64 + x) * 4];
        return std::abs(p[0] - red) <= 2 && std::abs(p[1] - green) <= 2 && std::abs(p[2] - blue) <= 2;
    };
    expect(near(40, 20, 255, 0, 0), "shadows: the opaque surface outside the volume");
    expect(near(20, 20, 128, 0, 0), "shadows: the opaque surface inside the volume, halved");
    expect(near(4, 20, 0, 255, 0), "shadows: the translucent surface outside the volume");
    expect(near(12, 20, 0, 128, 0), "shadows: the translucent surface inside the volume, halved");
    expect(near(12, 44, 0, 255, 0), "shadows: the translucent surface below the volume");
    // More translucent modifier volumes than pvr.frag holds (64): the rest are left out, and the
    // render goes on with the first ones (it used to stop the game).
    {
        ta::Scene busy = shadow;
        for (int k = 0; k < 70; ++k) {
            const uint32_t first = uint32_t(busy.modifier_triangles.size() / 9);
            const float x = 60.0f, y = float(k % 40);
            const float tri[9] = {x, y, 0.9f, x + 1, y, 0.9f, x, y + 1, 0.9f};
            busy.modifier_triangles.insert(busy.modifier_triangles.end(), std::begin(tri), std::end(tri));
            busy.modifiers(ta::kTranslucentModifier).push_back({ta::kTranslucentModifier, 0x80000000u | uint32_t(ta::kTranslucentModifier) << 24,
                                                                1u << 29, first, 1});
        }
        dreamcast::renderer::Source bsrc = ssrc;
        bsrc.scene = &busy;
        bool drew = true;
        try {
            r.draw(bsrc);
        } catch (const qilin::rt::Stop&) {
            drew = false;
        }
        const std::vector<uint8_t> bp = drew ? r.read_back() : std::vector<uint8_t>{};
        expect(drew && bp.size() == sp.size() && bp[size_t(20 * 64 + 12) * 4 + 1] == sp[size_t(20 * 64 + 12) * 4 + 1],
               "shadows: past 64 translucent modifier volumes the render goes on, the first ones still drawn");
    }
    // The same volume as an exclusion volume (its last polygon "outside", instruction 2): the
    // shadow is everywhere but inside it, in both lists.
    {
        ta::Scene outside = shadow;
        for (const ta::List list : {ta::kOpaqueModifier, ta::kTranslucentModifier})
            outside.modifiers(list).back().isp = 2u << 29;
        dreamcast::renderer::Source osrc = ssrc;
        osrc.scene = &outside;
        r.draw(osrc);
        const std::vector<uint8_t> op = r.read_back();
        auto near_o = [&](int x, int y, int red, int green, int blue) {
            const uint8_t* q = &op[size_t(y * 64 + x) * 4];
            return std::abs(q[0] - red) <= 2 && std::abs(q[1] - green) <= 2 && std::abs(q[2] - blue) <= 2;
        };
        expect(near_o(40, 20, 128, 0, 0) && near_o(20, 20, 255, 0, 0),
               "shadows: an opaque exclusion volume shades outside it, not inside");
        expect(near_o(4, 20, 0, 128, 0) && near_o(12, 20, 0, 255, 0) && near_o(12, 44, 0, 128, 0),
               "shadows: a translucent exclusion volume shades outside it, not inside");
    }
    // Culling mode 1, "cull if small": a triangle under FPU_CULL_VAL is dropped, a larger one kept.
    {
        ta::Scene small;
        auto tri = [&](float x0, float y0, float size) {
            ta::Strip s{};
            s.list = ta::kOpaque;
            s.pcw = gouraud;
            s.isp = 7u << 29 | 1u << 27;  // always; cull if small
            s.tsp[0] = 2u << 22;
            s.first = uint32_t(small.vertices.size()), s.count = 3;
            small.vertices.push_back(vertex(x0, y0, 0.5f, 1, 1, 1));
            small.vertices.push_back(vertex(x0 + size, y0, 0.5f, 1, 1, 1));
            small.vertices.push_back(vertex(x0, y0 + size, 0.5f, 1, 1, 1));
            small.strips(ta::kOpaque).push_back(s);
        };
        tri(2, 2, 3);    // determinant 9
        tri(20, 2, 12);  // determinant 144
        // Sprites (a strip A, B, D, C): culled when small as well.
        const auto sprite = [&](float x0, float y0, float size) {
            ta::Strip s{};
            s.list = ta::kOpaque;
            s.sprite = true;
            s.isp = 7u << 29 | 1u << 27;
            s.tsp[0] = 2u << 22;
            s.first = uint32_t(small.vertices.size()), s.count = 4;
            small.vertices.push_back(vertex(x0, y0, 0.5f, 1, 1, 1));
            small.vertices.push_back(vertex(x0 + size, y0, 0.5f, 1, 1, 1));
            small.vertices.push_back(vertex(x0, y0 + size, 0.5f, 1, 1, 1));
            small.vertices.push_back(vertex(x0 + size, y0 + size, 0.5f, 1, 1, 1));
            small.strips(ta::kOpaque).push_back(s);
        };
        sprite(40, 30, 3);  // two triangles of determinant 9
        sprite(40, 2, 12);
        dreamcast::renderer::Source csrc;
        csrc.scene = &small, csrc.width = 64, csrc.height = 48, csrc.frame_buffer = 0x2A0000;
        csrc.read = read_vram, csrc.generation = generation;
        csrc.cull_value = 16.0f;
        r.draw(csrc);
        const auto cp = r.read_back();
        expect(cp[size_t(2 * 64 + 2) * 4] == 0 && cp[size_t(3 * 64 + 21) * 4] == 255,
               "culling: mode 1 drops a triangle smaller than FPU_CULL_VAL and keeps a larger one");
        expect(cp[size_t(31 * 64 + 41) * 4] == 0 && cp[size_t(8 * 64 + 46) * 4] == 255 && r.stats().culled == 3,
               "culling: mode 1 drops a sprite smaller than FPU_CULL_VAL and keeps a larger one");
    }

    // Pixel-scale X and Y differ once a very wide target reaches the GPU's
    // image limit. Modifier volumes and their clips must still cover the same
    // world coordinates, including after a portrait resize.
    for (float wide : {0.375f, 8.0f, 512.0f}) {
        ssrc.widen = wide;
        const auto picture = r.draw(ssrc);
        const auto image = r.read_back();
        const auto shadow_pixel = [&](float x, unsigned channel) {
            const auto column = std::min(uint32_t(x / 64.0f * float(picture.width)), picture.width - 1);
            return image[size_t(20 * picture.width + column) * 4 + channel];
        };
        expect(std::abs(shadow_pixel(20, 0) - 128) <= 2 && shadow_pixel(40, 0) == 255,
               "aspect resize: opaque shadow follows source coordinates");
        expect(std::abs(shadow_pixel(12, 1) - 128) <= 2 && shadow_pixel(4, 1) == 255,
               "aspect resize: translucent shadow follows source coordinates at bounded GPU extents");
    }
    expect(display.resize_headless(48, 96) && std::abs(display.screen_aspect() - 0.5f) < 0.00001f,
           "headless display resize changes the measured viewport aspect");
    ssrc.widen = 0.375f;
    const auto resized = r.draw(ssrc);
    display.present_image(resized.image, resized.view, resized.width, resized.height, 0.5f, 48);
    expect(display.read_back().size() == 48u * 96u * 4u, "headless display resize presents and reads the new target");
    expect(display.resize_headless(64, 48), "headless display can return to the original viewport");

    // Table fog: black opaque quads side by side, 8 pixels wide, each at its
    // own depth, with white fog from an irregular table; each pixel should be
    // the table's value at that depth (renderer::table_fog, the definition
    // the emulator's pictures gave, tools/dcref --fog), to within rounding.
    ta::Scene fog;
    const float depths[8] = {0.3f, 1.0f, 1.19f, 1.5f, 2.7f, 9.3f, 40.0f, 300.0f};
    for (int k = 0; k < 8; ++k) {
        ta::Strip s{};
        s.list = ta::kOpaque;
        s.isp = 7u << 29;              // always
        s.tsp[0] = 1u << 29 | 0u << 22;  // one, zero; table fog
        s.first = uint32_t(fog.vertices.size()), s.count = 4;
        const float x0 = float(8 * k), x1 = x0 + 8, z = depths[k];
        fog.vertices.push_back(vertex(x0, 0, z, 0, 0, 0)), fog.vertices.push_back(vertex(x1, 0, z, 0, 0, 0));
        fog.vertices.push_back(vertex(x0, 48, z, 0, 0, 0)), fog.vertices.push_back(vertex(x1, 48, z, 0, 0, 0));
        fog.strips(s.list).push_back(s);
    }
    dreamcast::renderer::Source fsrc;
    fsrc.scene = &fog, fsrc.width = 64, fsrc.height = 48, fsrc.frame_buffer = 0x300000;
    fsrc.read = read_vram, fsrc.generation = generation;
    fsrc.fog_colour = 0x00FFFFFFu, fsrc.fog_density = 0x9F00u;  // 1.24
    for (uint32_t i = 0; i < 128; ++i) fsrc.fog_table[i] = ((i * 37u + 11u) & 0xFFu) << 8 | ((i * 91u + 5u) & 0xFFu);
    r.draw(fsrc);
    const std::vector<uint8_t> fp = r.read_back();
    const float density = dreamcast::renderer::fog_density(fsrc.fog_density);
    expect(std::fabs(density - 1.2421875f) < 1e-6f, "fog: FOG_DENSITY 0x9F00 is 159/128");
    bool all = true;
    for (int k = 0; k < 8; ++k) {
        const float want = dreamcast::renderer::table_fog(density, fsrc.fog_table, depths[k]);
        const uint8_t* p = &fp[size_t(24 * 64 + 8 * k + 4) * 4];
        if (std::fabs(float(p[1]) - want) > 1.5f) all = false, std::printf("render_test: fog at z %g: %u, wanted %.1f\n", double(depths[k]), p[1], double(want));
    }
    expect(all, "fog: each depth's pixel is the table's value there");

    // Each scene below: a 64x48 picture, its pixels read back and compared.
    uint32_t next_buffer = 0x400000;
    auto draw = [&](const ta::Scene& sc, auto&& set) {
        dreamcast::renderer::Source s;
        s.scene = &sc, s.width = 64, s.height = 48, s.frame_buffer = next_buffer, next_buffer += 0x100000;
        s.read = read_vram, s.generation = generation;
        set(s);
        r.draw(s);
        return r.read_back();
    };
    auto pixel_is = [](const std::vector<uint8_t>& pic, int x, int y, int red, int green, int blue) {
        const uint8_t* q = &pic[size_t(y * 64 + x) * 4];
        const bool ok = std::abs(q[0] - red) <= 2 && std::abs(q[1] - green) <= 2 && std::abs(q[2] - blue) <= 2;
        if (!ok) std::printf("render_test: (%d, %d) is %u %u %u, wanted %d %d %d\n", x, y, q[0], q[1], q[2], red, green, blue);
        return ok;
    };
    // A quad as a strip of four, one colour, in a list, with its words.
    auto add_quad = [](ta::Scene& sc, ta::List list, uint32_t pcw, uint32_t isp, uint32_t tsp, float x0, float y0, float x1, float y1,
                       float z, const float (&rgba)[4]) {
        ta::Strip s{};
        s.list = list, s.pcw = pcw, s.isp = isp, s.tsp[0] = tsp, s.textured = pcw & 0x08u;
        s.tcw[0] = tcw(tex::kRgb565, true);  // the blue texture
        s.first = uint32_t(sc.vertices.size()), s.count = 4;
        const float xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
        for (int k = 0; k < 4; ++k) {
            ta::Vertex v = vertex(xs[k], ys[k], z, rgba[0], rgba[1], rgba[2], k & 1 ? 1.0f : 0.0f, k & 2 ? 1.0f : 0.0f);
            v.base[0][3] = rgba[3];
            sc.vertices.push_back(v);
        }
        sc.strips(s.list).push_back(s);
        return sc.strips(list).size() - 1;
    };
    const uint32_t always = 7u << 29, one_zero = 1u << 29, no_fog = 2u << 22;

    {
        ta::Scene sc;
        const uint32_t tsp = one_zero | no_fog | 1u << 6;
        add_quad(sc, ta::kOpaque, 0x08u, always, tsp, 0, 0, 32, 48, 0.5f, {1, 1, 1, 1});
        add_quad(sc, ta::kOpaque, 0x08u, always, tsp, 32, 0, 64, 48, 0.5f, {1, 1, 1, 1});
        add_quad(sc, ta::kOpaque, 0x08u, always | 3u << 27, tsp, 0, 0, 64, 48, 1.0f, {1, 1, 1, 1});
        sc.strips(ta::kOpaque)[0].tcw[0] |= 0x100u;
        sc.strips(ta::kOpaque)[1].tcw[0] |= 0x200u;
        sc.strips(ta::kOpaque)[2].tcw[0] |= 0x300u;
        static uint64_t revision = 1;
        const auto source = [](dreamcast::renderer::Source& s) {
            s.generation = [](uint32_t, uint32_t) { return revision; };
            s.read = [](uint32_t offset, uint8_t* out, uint32_t n) {
                const uint16_t colour = (offset == 0x800u) == (revision == 1) ? 0xF800u : 0x07E0u;
                for (uint32_t k = 0; k < n; k += 2) {
                    out[k] = uint8_t(colour);
                    out[k + 1] = uint8_t(colour >> 8);
                }
            };
        };
        revision = 1;
        const auto first = draw(sc, source);
        expect(r.stats().uploads == 2 && pixel_is(first, 16, 24, 255, 0, 0) && pixel_is(first, 48, 24, 0, 255, 0),
               "renderer: two new textures upload with distinct colours in one frame");
        expect(r.stats().culled == 2, "renderer: a fully culled strip does not upload its texture");
        ++revision;
        const auto updated = draw(sc, source);
        expect(r.stats().uploads == 2 && pixel_is(updated, 16, 24, 0, 255, 0) && pixel_is(updated, 48, 24, 255, 0, 0),
               "renderer: two existing textures update in place in one frame");
    }

    {
        ta::Scene sc;
        const uint32_t tsp = one_zero | no_fog | 1u << 6;
        add_quad(sc, ta::kOpaque, 0x08u, always, tsp, 0, 0, 32, 48, 0.5f, {1, 1, 1, 1});
        add_quad(sc, ta::kOpaque, 0x08u, always, tsp, 32, 0, 64, 48, 0.5f, {1, 1, 1, 1});
        sc.strips(ta::kOpaque)[0].tcw[0] = tcw(tex::kPalette8, true, 0x1800);
        sc.strips(ta::kOpaque)[1].tcw[0] = tcw(tex::kPalette8, true, 0x2800);
        uint32_t palette[1024]{};
        palette[1] = 0xFFFF0000u;
        const auto source = [&](dreamcast::renderer::Source& s) {
            s.palette = palette, s.palette_format = 3;
            s.read = [](uint32_t, uint8_t* out, uint32_t n) { std::memset(out, 1, n); };
        };
        const auto initial = draw(sc, source);
        expect(pixel_is(initial, 16, 24, 255, 0, 0) && pixel_is(initial, 48, 24, 255, 0, 0),
               "renderer: two textures share an 8-bit palette bank");
        palette[256] = 0xFFFFFFFFu;
        draw(sc, source);
        expect(r.stats().uploads == 0, "renderer: a write in a different palette bank does not reload the textures");
        palette[1] = 0xFF00FF00u;
        const auto changed = draw(sc, source);
        expect(r.stats().uploads == 2 && pixel_is(changed, 16, 24, 0, 255, 0) && pixel_is(changed, 48, 24, 0, 255, 0),
               "renderer: a palette-only change updates both textures sharing the bank");
    }

    {
        ta::Scene sc;
        add_quad(sc, ta::kTranslucent, 0, always, one_zero | no_fog, 40, 0, 64, 48, 0.5f, {0, 1, 0, 1});
        add_quad(sc, ta::kPunchThrough, 0, always, one_zero | no_fog, 16, 0, 56, 48, 0.5f, {0, 0, 1, 1});
        add_quad(sc, ta::kOpaque, 0, always, one_zero | no_fog, 0, 0, 64, 48, 0.5f, {1, 0, 0, 1});
        const auto pic = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = true; });
        expect(pixel_is(pic, 8, 24, 255, 0, 0) && pixel_is(pic, 28, 24, 0, 0, 255) && pixel_is(pic, 48, 24, 0, 255, 0),
               "renderer: draws each hardware list in its render order regardless of arrival order");
    }
    {
        ta::Scene sc;
        sc.vertices = {vertex(0, 0, 0.5f, 1, 0, 0), vertex(32, 0, 0.5f, 1, 0, 0), vertex(0, 32, 0.5f, 1, 0, 0),
                       vertex(std::numeric_limits<float>::quiet_NaN(), 0, 0.5f, 1, 1, 1),
                       vertex(32, 0, 0.5f, 0, 1, 0), vertex(64, 0, 0.5f, 0, 1, 0), vertex(32, 32, 0.5f, 0, 1, 0)};
        ta::Strip strip{};
        strip.list = ta::kOpaque, strip.pcw = gouraud, strip.isp = always;
        strip.tsp[0] = one_zero | no_fog, strip.count = uint32_t(sc.vertices.size());
        sc.strips(strip.list).push_back(strip);
        const auto pic = draw(sc, [](dreamcast::renderer::Source&) {});
        expect(r.stats().triangles == 2 && r.stats().dropped == 3 &&
                   pixel_is(pic, 8, 8, 255, 0, 0) && pixel_is(pic, 40, 8, 0, 255, 0),
               "renderer: triangle strips resume with the correct indices after rejected vertices");
    }

    // Vertex fog (fog mode 1): a black textured quad (blue texels modulated by
    // black) whose offset colour's alpha is a half; FOG_COL_VERT white.
    {
        ta::Scene sc;
        const size_t q = add_quad(sc, ta::kOpaque, 0x08u | 0x04u, always, one_zero | 1u << 22 | 1u << 6, 0, 0, 64, 48, 0.5f, {0, 0, 0, 1});
        for (uint32_t k = 0; k < 4; ++k) sc.vertices[sc.strips(ta::kOpaque)[q].first + k].offset[0][3] = 0.5f;
        const auto pic = draw(sc, [](dreamcast::renderer::Source& s) { s.fog_vertex_colour = 0x00FFFFFFu, s.fog_colour = 0x00FF0000u; });
        expect(pixel_is(pic, 20, 20, 128, 128, 128), "vertex fog: half way to FOG_COL_VERT by the offset colour's alpha");
    }
    // The fog table's second mode (fog mode 3): a red translucent quad,
    // blended by its source alpha over black, becomes FOG_COL_RAM (white)
    // with the table's value (entry 0's high byte, 0x80, at a coefficient
    // below 1) as its alpha.
    {
        ta::Scene sc;
        add_quad(sc, ta::kTranslucent, 0, always, 4u << 29 | 5u << 26 | 3u << 22 | 1u << 20, 0, 0, 64, 48, 0.5f, {1, 0, 0, 1});
        const auto pic = draw(sc, [](dreamcast::renderer::Source& s) {
            s.fog_colour = 0x00FFFFFFu, s.fog_density = 0x8000u;  // 1
            s.fog_table[0] = 0x8040u;
        });
        expect(pixel_is(pic, 20, 20, 128, 128, 128), "fog table's second mode: the fog colour, the table's value as alpha");
    }
    // The colour clamp (TSP bit 21): (1, 0.2, 0.9) between FOG_CLAMP_MIN
    // (green at least 0x40) and FOG_CLAMP_MAX (red and blue at most 0x80).
    {
        ta::Scene sc;
        add_quad(sc, ta::kOpaque, 0, always, one_zero | no_fog | 1u << 21, 0, 0, 64, 48, 0.5f, {1, 0.2f, 0.9f, 1});
        const auto pic = draw(sc, [](dreamcast::renderer::Source& s) { s.clamp_max = 0xFF80FF80u, s.clamp_min = 0x00004000u; });
        expect(pixel_is(pic, 20, 20, 128, 64, 128), "colour clamp: between FOG_CLAMP_MIN and FOG_CLAMP_MAX");
    }
    // The user tile clip: a far red quad over everything; a near green one
    // drawn only inside tile (1, 0); a blue one between them drawn only
    // outside tile (0, 1).
    {
        ta::Scene sc;
        const uint32_t ge = 6u << 29;
        add_quad(sc, ta::kOpaque, 0, ge, one_zero | no_fog, 0, 0, 64, 48, 0.1f, {1, 0, 0, 1});
        const size_t g_ = add_quad(sc, ta::kOpaque, 2u << 16, ge, one_zero | no_fog, 0, 0, 64, 48, 0.5f, {0, 1, 0, 1});
        const size_t b_ = add_quad(sc, ta::kOpaque, 3u << 16, ge, one_zero | no_fog, 0, 0, 64, 48, 0.3f, {0, 0, 1, 1});
        const uint8_t inside[4] = {1, 0, 1, 0}, outside[4] = {0, 1, 0, 1};
        std::memcpy(sc.strips(ta::kOpaque)[g_].clip, inside, 4), std::memcpy(sc.strips(ta::kOpaque)[b_].clip, outside, 4);
        const auto pic = draw(sc, [](dreamcast::renderer::Source&) {});
        expect(pixel_is(pic, 40, 10, 0, 255, 0), "user tile clip: drawn inside its tile");
        expect(pixel_is(pic, 10, 10, 0, 0, 255), "user tile clip: not drawn outside its tile; the other drawn outside its own");
        expect(pixel_is(pic, 10, 40, 255, 0, 0), "user tile clip: not drawn inside the tile it excludes");
        expect(pixel_is(pic, 40, 40, 0, 0, 255), "user tile clip: drawn outside the tile it excludes");
    }
    // The two-volume mode (SHADOW_SCALE's bit 8 clear): an opaque quad over
    // everything, red in its first volume and blue in its second, and a
    // translucent one over the left quarter, green and white; the volume is
    // the box of the shadows' test (x 8 to 24, y 8 to 40), in both modifier
    // lists. Inside it each polygon shows its second volume.
    {
        ta::Scene sc;
        const uint32_t two = 0x80u | 0x40u | gouraud;
        const size_t oq = add_quad(sc, ta::kOpaque, two, 6u << 29, one_zero | no_fog, 0, 0, 64, 48, 0.1f, {1, 0, 0, 1});
        const size_t t = add_quad(sc, ta::kTranslucent, two, always, one_zero | no_fog, 0, 0, 16, 48, 0.5f, {0, 1, 0, 1});
        const float second[2][4] = {{0, 0, 1, 1}, {1, 1, 1, 1}};
        for (int k = 0; k < 2; ++k) {
            ta::Strip& s = k == 0 ? sc.strips(ta::kOpaque)[oq] : sc.strips(ta::kTranslucent)[t];
            s.two_volumes = true, s.tsp[1] = s.tsp[0];
            for (uint32_t i = 0; i < 4; ++i) std::memcpy(sc.vertices[s.first + i].base[1], second[k], sizeof second[k]);
        }
        sc.modifier_triangles = shadow.modifier_triangles;
        for (const ta::List list : {ta::kOpaqueModifier, ta::kTranslucentModifier})
            sc.modifiers(list) = shadow.modifiers(list);
        const auto pic = draw(sc, [](dreamcast::renderer::Source&) {});
        expect(pixel_is(pic, 40, 20, 255, 0, 0), "two volumes: the opaque polygon's first volume outside");
        expect(pixel_is(pic, 20, 20, 0, 0, 255), "two volumes: the opaque polygon's second volume inside");
        expect(pixel_is(pic, 4, 20, 0, 255, 0), "two volumes: the translucent polygon's first volume outside");
        expect(pixel_is(pic, 12, 20, 255, 255, 255), "two volumes: the translucent polygon's second volume inside");
        expect(pixel_is(pic, 12, 44, 0, 255, 0), "two volumes: the translucent polygon below the volume");
    }
    // The translucent list in auto-sort mode (ISP_FEED_CFG's bit 0 clear),
    // sorted for each pixel: a red quad, half transparent, at z 0.5 over the
    // whole picture, then a green one through it, its z from 0.25 at the left
    // to 0.75 at the right (behind the red on the left, in front on the
    // right), over black; an opaque blue strip on the right, nearer than both,
    // keeps them out. Blended from the farthest at each pixel: (127, 64, 0) on
    // the left, (64, 127, 0) on the right. A sort by triangle gets one side
    // wrong.
    {
        ta::Scene sc;
        const uint32_t ge = 6u << 29, no_write = 1u << 26, alpha_blend = 4u << 29 | 5u << 26 | 1u << 20 | no_fog;
        add_quad(sc, ta::kOpaque, 0, ge, one_zero | no_fog, 0, 0, 64, 48, 0.01f, {0, 0, 0, 1});
        add_quad(sc, ta::kOpaque, 0, ge, one_zero | no_fog, 56, 0, 64, 48, 0.9f, {0, 0, 1, 1});
        add_quad(sc, ta::kTranslucent, 0, ge | no_write, alpha_blend, 0, 0, 64, 48, 0.5f, {1, 0, 0, 0.5f});
        const size_t g_ = add_quad(sc, ta::kTranslucent, 0, ge | no_write, alpha_blend, 0, 0, 64, 48, 0.5f, {0, 1, 0, 0.5f});
        for (uint32_t k = 0; k < 4; ++k) {  // the strip's corners: left, right, left, right
            ta::Vertex& v = sc.vertices[sc.strips(ta::kTranslucent)[g_].first + k];
            v.z = k % 2 == 0 ? 0.25f : 0.75f;
        }
        // Drawn twice: the first frame sizes the lists (one node a pixel at first, two wanted here).
        const uint32_t same = next_buffer;
        draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
        const auto pic = draw(sc, [same](dreamcast::renderer::Source& s) { s.presort = false, s.frame_buffer = same; });
        // Each point across the diagonal that splits the green quad into two triangles from its own
        // triangle's mean depth, which says the other way.
        expect(pixel_is(pic, 6, 44, 127, 64, 0), "auto-sort: on the left the green, farther, blended first");
        expect(pixel_is(pic, 44, 4, 64, 127, 0), "auto-sort: on the right the red, farther, blended first");
        expect(pixel_is(pic, 60, 24, 0, 0, 255), "auto-sort: nothing behind an opaque surface");
        const auto sent = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = true; });
        expect(pixel_is(sent, 6, 44, 64, 127, 0) && pixel_is(sent, 44, 4, 64, 127, 0), "presort: in the order sent everywhere");
        // The fallback, triangle by triangle by mean depth: the green quad's
        // lower-right triangle (mean 0.58) is nearer than the red, its upper-
        // left one (0.42) farther, so each point is blended the other way
        // from the per-pixel order.
        r.set_per_pixel_sort(false);
        const auto by_triangle = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
        r.set_per_pixel_sort(true);
        expect(pixel_is(by_triangle, 6, 44, 64, 127, 0), "triangle sort: the lower-right triangle, nearer, blended last");
        expect(pixel_is(by_triangle, 44, 4, 127, 64, 0), "triangle sort: the upper-left triangle, farther, blended first");
        expect(pixel_is(by_triangle, 60, 24, 0, 0, 255), "triangle sort: nothing behind an opaque surface");

        const auto cropped = [&](dreamcast::renderer::Source& s) {
            s.presort = false;
            s.clip_x0 = 9, s.clip_x1 = 28;
            s.clip_y0 = 9, s.clip_y1 = 26;
        };
        const uint32_t cropped_buffer = next_buffer;
        draw(sc, cropped);
        const auto clipped = draw(sc, [&](dreamcast::renderer::Source& s) {
            cropped(s);
            s.frame_buffer = cropped_buffer;
        });
        expect(r.stats().sorted_pixels == 20 * 18, "auto-sort: head storage covers only the active clip");
        expect(pixel_is(clipped, 14, 20, 127, 64, 0) && pixel_is(clipped, 8, 20, 0, 0, 0),
               "auto-sort: a nonzero clip origin resolves the right pixels");
    }
    std::printf("render_test: post-depth coverage %s\n", display.gpu().post_depth_coverage ? "available" : "unavailable (MSAA fallback)");
    // A uniformly translucent ribbon must not reveal its internal triangle
    // edges with MSAA. Issue #4's wing trails exposed this as a spider web.
    for (unsigned samples : {1u, 2u, 4u, 8u}) {
        if (!display.gpu().takes_samples(samples)) continue;  // lavapipe: 1 and 4, not 2
        r.set_msaa(samples);
        ta::Scene ribbon;
        const uint32_t ge = 6u << 29, no_write = 1u << 26;
        const uint32_t alpha_blend = 4u << 29 | 5u << 26 | 1u << 20 | no_fog;
        add_quad(ribbon, ta::kOpaque, 0, ge, one_zero | no_fog, 0, 0, 64, 48, 0.1f, {0, 0, 0, 1});
        add_quad(ribbon, ta::kTranslucent, 0, ge | no_write, alpha_blend, 8, 8, 56, 40, 0.5f, {1, 1, 1, 0.4f});
        draw(ribbon, [](dreamcast::renderer::Source& s) { s.presort = false; });
        const auto sorted = draw(ribbon, [](dreamcast::renderer::Source& s) { s.presort = false; });
        const auto reference = draw(ribbon, [](dreamcast::renderer::Source& s) { s.presort = true; });
        int worst = 0;
        for (size_t i = 0; i < sorted.size(); i += 4)
            for (unsigned c = 0; c < 4; ++c) worst = std::max(worst, std::abs(int(sorted[i + c]) - int(reference[i + c])));
        if (worst > 2) std::printf("render_test: ribbon at %ux MSAA differs by %d\n", samples, worst);
        expect(worst <= 2, "auto-sort MSAA: a translucent ribbon has no seams or incorrect edge coverage");
        if (samples == 4) {
            r.set_anisotropy(16);
            const auto filtered = draw(ribbon, [](dreamcast::renderer::Source& s) { s.presort = false; });
            expect(filtered == sorted, "auto-sort MSAA: changing texture filtering keeps the background descriptor valid");
            r.set_anisotropy(1);
        }
        // An opaque diagonal hides only some samples of boundary pixels.
        // The transparent pass must preserve their individual background colours.
        const size_t occluder = add_quad(ribbon, ta::kOpaque, 0, ge, one_zero | no_fog, 0, 0, 64, 48, 0.9f, {1, 0, 0, 1});
        ribbon.strips(ta::kOpaque)[occluder].count = 3;
        const auto occluded = draw(ribbon, [](dreamcast::renderer::Source& s) { s.presort = false; });
        const auto expected = draw(ribbon, [](dreamcast::renderer::Source& s) { s.presort = true; });
        worst = 0;
        for (size_t i = 0; i < occluded.size(); i += 4)
            for (unsigned c = 0; c < 4; ++c) worst = std::max(worst, std::abs(int(occluded[i + c]) - int(expected[i + c])));
        if (worst > 2) std::printf("render_test: occluded ribbon at %ux MSAA differs by %d\n", samples, worst);
        expect(worst <= 2, "auto-sort MSAA: opaque edges occlude the right samples of the ribbon");
    }
    r.set_msaa(1);

    // Model a GPU without the optional post-depth coverage extension. It
    // must still render with MSAA, using the established triangle sorter.
    {
        const bool post_depth = display.gpu().post_depth_coverage;
        display.gpu().post_depth_coverage = false;
        dreamcast::renderer::Renderer fallback(display.gpu(), 1);
        display.gpu().post_depth_coverage = post_depth;
        ta::Scene ribbon;
        const uint32_t ge = 6u << 29, alpha_blend = 4u << 29 | 5u << 26 | 1u << 20 | no_fog;
        add_quad(ribbon, ta::kOpaque, 0, ge, one_zero | no_fog, 0, 0, 64, 48, 0.1f, {0, 0, 0, 1});
        add_quad(ribbon, ta::kTranslucent, 0, ge | 1u << 26, alpha_blend, 8, 8, 56, 40, 0.5f, {1, 1, 1, 0.4f});
        dreamcast::renderer::Source s;
        s.scene = &ribbon, s.width = 64, s.height = 48, s.read = read_vram, s.generation = generation;
        fallback.set_msaa(4);
        s.presort = false;
        fallback.draw(s);
        const auto sorted = fallback.read_back();
        s.presort = true;
        fallback.draw(s);
        expect(fallback.read_back() == sorted, "auto-sort MSAA: a GPU without post-depth coverage uses the seam-free fallback");
    }
    // A translucent quad that writes depth, sent first and nearest (Metropolis
    // Street Racer's tail-light glare, its issue 6: additive, black where it
    // doesn't glow, at z 0.5 over the left half), then a farther one sent after
    // it (half-transparent red at z 0.25 over everything), over black. Sorted,
    // the farther is blended first and still shows through the near one's
    // rectangle; in the order sent the near one's depth keeps it out.
    {
        ta::Scene sc;
        const uint32_t ge = 6u << 29, no_write = 1u << 26;
        const uint32_t additive = 1u << 29 | 1u << 26 | no_fog, alpha_blend = 4u << 29 | 5u << 26 | 1u << 20 | no_fog;
        add_quad(sc, ta::kOpaque, 0, ge, one_zero | no_fog, 0, 0, 64, 48, 0.01f, {0, 0, 0, 1});
        add_quad(sc, ta::kTranslucent, 0, ge, additive, 0, 0, 32, 48, 0.5f, {0, 0, 0, 1});  // depth written
        add_quad(sc, ta::kTranslucent, 0, ge | no_write, alpha_blend, 0, 0, 64, 48, 0.25f, {1, 0, 0, 0.5f});
        const uint32_t same = next_buffer;
        draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
        const auto pic = draw(sc, [same](dreamcast::renderer::Source& s) { s.presort = false, s.frame_buffer = same; });
        expect(pixel_is(pic, 16, 24, 127, 0, 0) && pixel_is(pic, 48, 24, 127, 0, 0),
               "auto-sort: a near translucent quad's depth write hides nothing farther");
        r.set_per_pixel_sort(false);
        const auto by_triangle = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
        r.set_per_pixel_sort(true);
        expect(pixel_is(by_triangle, 16, 24, 127, 0, 0), "triangle sort: a near translucent quad's depth write hides nothing farther");
        const auto sent = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = true; });
        expect(pixel_is(sent, 16, 24, 0, 0, 0) && pixel_is(sent, 48, 24, 127, 0, 0), "presort: the near quad's depth write kept");
    }
    // Widening (Source::widen): a picture of 2D polygons only (a menu) stays the game's 4:3; in one
    // with a world, a 2D overlay is centred and kept to the game's own screen, so what it puts past
    // the edge stays out of sight.
    {
        const uint32_t ge = 6u << 29;
        ta::Scene flat;
        add_quad(flat, ta::kOpaque, 0, always, one_zero | no_fog, 8, 8, 40, 40, 0.5f, {1, 0, 0, 1});
        const auto menu = draw(flat, [](dreamcast::renderer::Source& s) { s.widen = 1.5f; });
        expect(menu.size() == size_t{64} * 48 * 4, "widening: a picture of 2D polygons only stays 4:3");
        ta::Scene world;
        const size_t ground = add_quad(world, ta::kOpaque, 0, ge, one_zero | no_fog, 0, 0, 64, 48, 0.1f, {0, 1, 0, 1});
        world.vertices[world.strips(ta::kOpaque)[ground].first + 1].z = 0.12f;  // not flat: a world
        add_quad(world, ta::kOpaque, 0, always, one_zero | no_fog, 48, 8, 96, 40, 0.6f, {1, 0, 0, 1});
        const auto wide = draw(world, [](dreamcast::renderer::Source& s) { s.widen = 1.5f; });
        const auto wide_at = [&wide](int x, int y) { return &wide[size_t(y * 96 + x) * 4]; };
        expect(wide.size() == size_t{96} * 48 * 4, "widening: a picture with a world is drawn wider");
        expect(wide.size() == size_t{96} * 48 * 4 && wide_at(70, 24)[0] > 200 && wide_at(70, 24)[1] < 50,
               "widening: the overlay is centred (the game's x 54 at 70)");
        expect(wide.size() == size_t{96} * 48 * 4 && wide_at(88, 24)[0] < 50 && wide_at(88, 24)[1] > 200,
               "widening: the overlay stops at the game's screen edge, the world showing past it");
        // A textured 2D panel against the screen's left edge, its full height, over a world (18
        // Wheeler's stage map): the picture was composed for 4:3, so it stays 4:3.
        const uint32_t textured = one_zero | no_fog | 1u << 6;
        ta::Scene panel = world;
        add_quad(panel, ta::kOpaque, 0x08u, always, textured, 0, 0, 16, 48, 0.7f, {1, 1, 1, 1});
        const auto panelled = draw(panel, [](dreamcast::renderer::Source& s) { s.widen = 1.5f; });
        expect(panelled.size() == size_t{64} * 48 * 4, "widening: a full-height panel against the screen's edge keeps the picture 4:3");
        // A textured sprite twice the screen's width over all of it (18 Wheeler's fade between
        // scenes) is a fill: spread with the scene, it covers the wider picture to its edges.
        ta::Scene faded = world;
        add_quad(faded, ta::kOpaque, 0x08u, always, textured, 0, 0, 128, 48, 0.7f, {1, 1, 1, 1});
        const auto fill = draw(faded, [](dreamcast::renderer::Source& s) { s.widen = 1.5f; });
        const auto fill_at = [&fill](int x, int y) { return &fill[size_t(y * 96 + x) * 4]; };
        expect(fill.size() == size_t{96} * 48 * 4 && fill_at(4, 24)[2] > 200 && fill_at(4, 24)[1] < 50 &&
                   fill_at(92, 24)[2] > 200 && fill_at(92, 24)[1] < 50,
               "widening: a fill wider than the screen covers the wider picture to both edges");
        // A view that keeps its place (18 Wheeler's mirror), and the world drawn everywhere but there: what
        // the world leaves out is the view's place on the wide screen, with no bar beside it.
        ta::Scene around;
        const size_t outside = add_quad(around, ta::kOpaque, 3u << 16, ge, one_zero | no_fog, 0, 0, 64, 48, 0.1f, {0, 1, 0, 1});
        ta::Strip& cut = around.strips(ta::kOpaque)[outside];
        around.vertices[cut.first + 1].z = 0.12f;
        cut.clip[0] = cut.clip[1] = cut.clip[2] = cut.clip[3] = 0;
        const auto round = draw(around, [](dreamcast::renderer::Source& s) {
            s.widen = 1.5f;
            s.hud_viewports.count = 1, s.hud_viewports.player[0] = s.hud_viewports.safe[0] = {0, 0, 64, 48};
            s.hud_viewports.views[0] = {0, 0, 32, 32};
        });
        const auto round_at = [&round](int x, int y) { return &round[size_t(y * 96 + x) * 4]; };
        expect(round.size() == size_t{96} * 48 * 4 && round_at(8, 16)[1] > 200 && round_at(24, 16)[1] < 50 && round_at(56, 16)[1] > 200 && round_at(24, 40)[1] > 200,
               "widening: the world reaches the view that keeps its place");
    }

    // A picture drawn in two parts of different sizes, as Toy Racer's races are, with forty
    // see-through layers over the larger (its explosions): the lists grow for it although no two
    // renders in a row have one size. The layers are sent farthest first, so the order sent gives
    // the same picture.
    {
        dreamcast::renderer::Renderer parts(display.gpu(), 1);
        ta::Scene smoke;
        const uint32_t no_write = 1u << 26, alpha_blend = 4u << 29 | 5u << 26 | 1u << 20 | no_fog;
        add_quad(smoke, ta::kOpaque, 0, 6u << 29, one_zero | no_fog, 0, 0, 64, 48, 0.01f, {0, 0, 1, 1});
        for (int k = 0; k < 40; ++k)
            add_quad(smoke, ta::kTranslucent, 0, 6u << 29 | no_write, alpha_blend, 0, 0, 64, 40, 0.1f + 0.01f * float(k),
                     {k % 2 ? 1.0f : 0.5f, k % 3 ? 1.0f : 0.25f, 0, 0.1f});
        add_quad(smoke, ta::kTranslucent, 0, 6u << 29 | no_write, alpha_blend, 0, 40, 64, 48, 0.5f, {0, 1, 0, 0.5f});
        dreamcast::renderer::Source source = src;
        source.scene = &smoke;
        const auto both_by = [&](dreamcast::renderer::Renderer& by, bool presort) {
            source.presort = presort;
            source.clip_y0 = 0, source.clip_y1 = 39;
            by.draw(source);
            source.clip_y0 = 40, source.clip_y1 = 47;
            by.draw(source);
            return by.read_back();
        };
        const auto both = [&](bool presort) { return both_by(parts, presort); };
        const auto reference = both(true);
        for (int k = 0; k < 3; ++k) both(false);
        const auto sorted = both(false);
        int worst = 0;
        for (size_t k = 0; k < sorted.size(); ++k) worst = std::max(worst, std::abs(int(sorted[k]) - int(reference[k])));
        if (worst > 12) std::printf("render_test: a picture in two parts differs by %d\n", worst);
        expect(sorted.size() == reference.size() && worst <= 12, "auto-sort: the lists grow for a picture drawn in parts of different sizes");
        // A renderer made after a lost device: whole from its first picture with the room of the one before.
        dreamcast::renderer::Renderer next(display.gpu(), 1);
        next.expect_sort_room(parts.sort_room());
        expect(both_by(next, false) == sorted, "auto-sort: a renderer in another's place has its lists' room from the first picture");
    }

    // More fragments a pixel than the lists hold (one a pixel at first):
    // five additive layers of a tenth of red. The renderer reads the count
    // back and makes the lists longer, so the same scene drawn again is
    // whole: half red.
    {
        ta::Scene sc;
        const uint32_t additive = 1u << 29 | 1u << 26 | 1u << 20 | no_fog;
        add_quad(sc, ta::kOpaque, 0, 6u << 29, one_zero | no_fog, 0, 0, 64, 48, 0.01f, {0, 0, 0, 1});
        for (int k = 0; k < 5; ++k) add_quad(sc, ta::kTranslucent, 0, 6u << 29 | 1u << 26, additive, 0, 0, 32, 48, 0.2f + 0.1f * float(k), {0.1f, 0, 0, 1});
        add_quad(sc, ta::kTranslucent, 0, 6u << 29 | 1u << 26, one_zero | no_fog, 32, 0, 64, 48, 0.3f, {0, 1, 0, 1});
        const uint32_t again_at = next_buffer;
        draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
        const auto regrown = draw(sc, [again_at](dreamcast::renderer::Source& s) { s.presort = false, s.frame_buffer = again_at; });
        expect(pixel_is(regrown, 30, 24, 128, 0, 0), "auto-sort: lists made longer when a frame wanted more");

        const uint32_t range = display.gpu().properties.limits.maxStorageBufferRange;
        display.gpu().properties.limits.maxStorageBufferRange = 64u << 10;
        dreamcast::renderer::Renderer limited(display.gpu(), 1);
        display.gpu().properties.limits.maxStorageBufferRange = range;
        dreamcast::renderer::Source source = src;
        source.scene = &sc;
        source.presort = false;
        limited.draw(source);
        expect(limited.stats().sorted_pixels == 64 * 48, "auto-sort: a small list fits the simulated limit");
        expect(pixel_is(limited.read_back(), 48, 24, 0, 255, 0), "auto-sort: heavy overlap cannot starve a different pixel's first fragment");
        limited.draw(source);
        expect(limited.stats().sorted_pixels == 0, "auto-sort: measured overflow switches to triangle sorting");
        const auto fallback = limited.read_back();
        source.presort = true;
        limited.draw(source);
        expect(fallback == limited.read_back(), "auto-sort: fallback matches fixed-function blending of all five layers");
    }
    {
        ta::Scene sc;
        add_quad(sc, ta::kOpaque, 0, always, one_zero | no_fog, 0, 0, 64, 48, 0.01f, {0, 0, 0, 1});
        // Far-to-near order matters even when all strips share one Vulkan draw.
        for (int k = 0; k < 24; ++k) {
            const int depth = (k * 7) % 24;
            add_quad(sc, ta::kTranslucent, 0, always | 1u << 26, one_zero | no_fog, 24, 16, 40, 32,
                     0.1f + 0.02f * float(depth), {depth == 23 ? 1.0f : 0.0f, 0, depth == 23 ? 0.0f : 1.0f, 1});
        }
        const auto deep = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
        expect(pixel_is(deep, 30, 24, 255, 0, 0), "auto-sort: the nearest of 24 unsorted layers is blended last");
    }

    {
        r.set_per_pixel_sort(false);
        // The large list grows both mapped geometry buffers and exercises
        // the CPU sort across the geometry retained during each growth.
        for (const uint32_t count : {8u, 4096u}) {
            ta::Scene sc;
            add_quad(sc, ta::kOpaque, 0, always, one_zero | no_fog, 0, 0, 64, 48, 0.01f, {0, 0, 0, 1});
            add_quad(sc, ta::kTranslucent, 0, always | 1u << 26, one_zero | no_fog, 0, 0, 64, 48, 0.9f, {0, 1, 0, 1});
            for (uint32_t k = 0; k < count; ++k) {
                const float z = 0.1f + float(k * 13u % count) / float(count * 2);
                add_quad(sc, ta::kTranslucent, 0, always | 1u << 26, one_zero | no_fog,
                         68, 0, 72, 48, z, {1, 0, 0, 1});
            }
            add_quad(sc, ta::kTranslucent, 0, always | 1u << 26, one_zero | no_fog, 0, 0, 64, 48, 0.4f, {1, 0, 0, 1});
            add_quad(sc, ta::kTranslucent, 0, always | 1u << 26, one_zero | no_fog, 32, 0, 64, 48, 0.9f, {0, 0, 1, 1});
            const auto fallback = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
            auto& translucent = sc.strips(ta::kTranslucent);
            std::stable_sort(translucent.begin(), translucent.end(), [&](const ta::Strip& a, const ta::Strip& b) {
                return sc.vertices[a.first].z < sc.vertices[b.first].z;
            });
            const auto reference = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = true; });
            const auto ordered = draw(sc, [](dreamcast::renderer::Source& s) { s.presort = false; });
            expect(fallback == reference && ordered == reference &&
                       pixel_is(fallback, 16, 24, 0, 255, 0) && pixel_is(fallback, 48, 24, 0, 0, 255),
                   "triangle sort: short, large and already ordered lists preserve equal-depth submission order");
        }
        r.set_per_pixel_sort(true);
    }

    // A modifier volume's user tile clip: the shadows' scene again, its
    // volumes drawn only inside tile (0, 0) (x and y below 32): the box's
    // part below y 32 darkens nothing, the opaque surface's nor the
    // translucent one's.
    {
        ta::Scene sc = shadow;
        for (const ta::List list : {ta::kOpaqueModifier, ta::kTranslucentModifier}) {
            for (ta::Modifier& m : sc.modifiers(list)) {
                m.pcw |= 2u << 16;
                const uint8_t tile[4] = {0, 0, 0, 0};
                std::memcpy(m.clip, tile, 4);
            }
        }
        const auto pic = draw(sc, [](dreamcast::renderer::Source& s) { s.shadow_scale = 0x180; });
        expect(pixel_is(pic, 20, 20, 128, 0, 0), "volume clip: the opaque surface inside the volume and the clip, halved");
        expect(pixel_is(pic, 20, 36, 255, 0, 0), "volume clip: the opaque surface inside the volume, outside the clip");
        expect(pixel_is(pic, 12, 20, 0, 128, 0), "volume clip: the translucent surface inside the volume and the clip, halved");
        expect(pixel_is(pic, 12, 36, 0, 255, 0), "volume clip: the translucent surface inside the volume, outside the clip");
    }

    // The texture cache lets go of what no render has used for a while (1,200
    // renders): the first scene's texture, after that many renders of a scene
    // without it, is gone, and drawing the first scene again decodes it anew
    // into the same picture.
    {
        r.draw(src);
        const uint32_t decoded = r.stats().textures, evicted = r.stats().evicted;
        expect(r.stats().cached >= 1, "texture cache: the scene's texture is held");
        dreamcast::renderer::Source plain = src;
        plain.scene = &shadow;  // untextured
        for (int k = 0; k < 1300; ++k) r.draw(plain);
        expect(r.stats().evicted > evicted, "texture cache: a texture unused for 1,200 renders is let go");
        expect(r.stats().cached == 0, "texture cache: nothing unused is held (the scene since has no texture)");
        r.draw(src);
        expect(r.stats().textures == decoded + 1, "texture cache: drawn again, it's decoded anew");
        expect(r.read_back() == px, "texture cache: into the same picture");
        // The system short of memory: what the last picture used stays, the rest goes at once.
        expect(r.release_unused() == 0 && r.stats().cached >= 1, "memory asked for back: the last picture's textures stay");
        r.draw(plain);
        expect(r.release_unused() >= 1 && r.stats().cached == 0, "memory asked for back: a texture it didn't use goes");
        r.draw(src);
        expect(r.read_back() == px, "memory asked for back: decoded anew into the same picture");
    }

    // Texture packs: the scene's texture dumped once, named by its size and
    // hash, as decoded; a replacement of another size (16x16 yellow) under
    // that name, in a folder in the load folder, drawn in its place; without
    // packs, the original again.
    {
        namespace fs = std::filesystem;
        const fs::path root = (fs::temp_directory_path() / "qilin_render_test_packs").concat("-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        fs::remove_all(root, ec);
        r.set_texture_packs({}, root / "dump");
        // A write error must leave the texture eligible to dump next time it decodes.
        expect(fs::remove(root / "dump", ec), "texture packs: remove the empty dump folder after setup");
        r.draw(src);
        r.wait_texture_packs();  // (written on a thread of their own)
        expect(r.stats().dumped == 0, "texture packs: a failed dump is not counted");
        fs::create_directories(root / "dump", ec);
        auto redrawn = src;
        redrawn.generation = [](uint32_t, uint32_t) -> uint64_t { return 2; };
        r.draw(redrawn);
        r.wait_texture_packs();
        std::vector<fs::path> dumped;
        for (const auto& e : fs::directory_iterator(root / "dump", ec)) dumped.push_back(e.path());
        expect(dumped.size() == 1 && r.stats().dumped == 1, "texture packs: the scene's one texture dumped");
        uint64_t hash = 0;
        const std::string name = dumped.empty() ? std::string() : dumped[0].filename().string();
        expect(dreamcast::renderer::pack_hash(name, hash) && name == dreamcast::renderer::pack_name(8, 8, hash),
               "texture packs: named by its size and hash");
        uint32_t w = 0, h = 0;
        std::vector<uint32_t> rgba;
        std::string error;
        expect(!dumped.empty() && qilin::host::load_png(dumped[0], w, h, rgba, error) && w == 8 && h == 8 &&
                   std::ranges::all_of(rgba, [](uint32_t v) { return v == 0xFFFF0000u; }),
               "texture packs: dumped as decoded (opaque blue)");
        r.draw(redrawn);
        r.wait_texture_packs();
        expect(r.stats().dumped == 1, "texture packs: dumped once a run");
        fs::create_directories(root / "load" / "folder", ec);
        const std::vector<uint32_t> yellow(16 * 16, 0xFF00FFFFu);
        expect(qilin::host::save_png(root / "load" / "folder" / name, 16, 16, yellow.data(), error), "texture packs: a replacement written");
        r.set_texture_packs(root / "load", {});
        expect(r.stats().pack_files == 1, "texture packs: the replacement found, in a folder in the load folder");
        r.draw(src);
        expect(r.read_back() == px, "texture packs: the original drawn while its replacement is read");
        r.wait_texture_packs();
        r.draw(src);
        const std::vector<uint8_t> packed = r.read_back();
        const auto packed_is = [&](int x, int y, uint8_t red, uint8_t green, uint8_t blue) {
            const uint8_t* q = &packed[size_t(y * 64 + x) * 4];
            return q[0] == red && q[1] == green && q[2] == blue;
        };
        expect(packed_is(56, 8, 255, 255, 0), "texture packs: the replacement drawn in the texture's place");
        expect(packed_is(10, 10, 0, 255, 0) && r.stats().replaced >= 1, "texture packs: the rest as before");
        // No graphics memory (pretended) for the replacement: the game's own stays, said once, until the
        // packs are read again.
        (void)r.take_refusal();
        r.reload_texture_packs();
        r.draw(src);
        r.wait_texture_packs();
        qilin::host::Image::refuse_for_test(0, 2);  // (the second: what isn't needed was let go first)
        r.draw(src);
        qilin::host::Image::refuse_for_test(0, 0);
        expect(r.read_back() == px && !r.take_refusal().empty(), "texture packs: a replacement there is no memory for is left out, and said");
        r.draw(redrawn);
        expect(r.read_back() == px && r.take_refusal().empty(), "texture packs: and isn't tried again at each change of the texture");
        r.reload_texture_packs();
        r.draw(src);
        r.wait_texture_packs();
        r.draw(src);
        expect(r.read_back() == packed, "texture packs: read again, the replacement is drawn");
        // Nor for the game's own texture, beside the replacement it now has: drawn half as large.
        r.set_texture_packs({}, {});
        qilin::host::Image::refuse_for_test(0, 2);
        r.draw(src);
        qilin::host::Image::refuse_for_test(0, 0);
        expect(r.read_back() == px && !r.take_refusal().empty(), "renderer: a texture without the memory for it is drawn smaller, not the game's end");
        r.set_texture_packs(root / "load", {});
        // A malformed replacement stays optional, even when rediscovered on reload.
        {
            std::ofstream corrupt(root / "load" / "folder" / name, std::ios::binary | std::ios::trunc);
            corrupt << "invalid PNG";
        }
        r.reload_texture_packs();
        r.draw(src);
        r.wait_texture_packs();
        r.draw(src);
        expect(r.read_back() == px, "texture packs: a corrupt replacement leaves the original visible");

        // Reloaded after the file is gone: the original again.
        fs::remove(root / "load" / "folder" / name, ec);
        r.reload_texture_packs();
        expect(r.stats().pack_files == 0, "texture packs: reloaded, the removed file isn't found");
        r.draw(src);
        expect(r.read_back() == px, "texture packs: reloaded without the replacement, the original again");
        r.set_texture_packs({}, {});
        r.draw(src);
        expect(r.read_back() == px, "texture packs: without them, the original again");
        fs::remove_all(root, ec);
    }

    // One name for one picture (issue #16): a mip-mapped 4-bit texture, its leftover first texels, its
    // palette's bank and that bank's other entries all changed between two draws, is dumped once; a
    // pack that still has the name from before (every byte and entry in it) is drawn all the same.
    {
        namespace fs = std::filesystem;
        const fs::path root = (fs::temp_directory_path() / "qilin_render_test_names").concat("-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        fs::remove_all(root, ec);
        static uint64_t changes = 1000;
        std::vector<uint32_t> pal(1024, 0x11111111u);
        for (const uint32_t bank : {1u, 3u}) pal[bank * 16 + 2] = 0xFFFF0000u;  // red, the one entry named
        for (uint32_t k = 0; k < 44; ++k) g_vram[128 + k] = 0x22;               // 8x8: 12 bytes of small levels, 32 of the largest
        ta::Scene paletted = scene;
        auto& strip = paletted.strips(ta::kOpaque).back();
        dreamcast::renderer::Source psrc = src;
        psrc.scene = &paletted, psrc.palette = pal.data(), psrc.palette_format = 3;
        psrc.generation = [](uint32_t, uint32_t) -> uint64_t { return changes; };
        const auto draw_with = [&](uint32_t bank, uint8_t leftover) {
            ++changes;
            strip.tcw[0] = tcw(tex::kPalette4, true, 128) | 1u << 31 | bank << 21;
            g_vram[128] = leftover, g_vram[129] = uint8_t(0x20 | (leftover & 15u));
            r.draw(psrc);
            r.wait_texture_packs();
        };
        const auto fnv = [](uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001B3ull; };
        const auto old_name = [&](uint32_t bank) {
            uint64_t colours = 0xCBF29CE484222325ull ^ 3u, h = 0xCBF29CE484222325ull;
            for (uint32_t k = 0; k < 16; ++k) colours = fnv(colours, pal[bank * 16 + k]);
            for (uint32_t k = 0; k < 44; ++k) h = fnv(h, g_vram[128 + k]);
            for (const uint32_t w : {strip.tcw[0] >> 21, strip.tsp[0] & 0x3Fu, 0u, uint32_t(colours), uint32_t(colours >> 32)}) h = fnv(h, w);
            return dreamcast::renderer::pack_name(8, 8, h);
        };
        r.set_texture_packs({}, root / "dump");
        const uint32_t before = r.stats().dumped;
        draw_with(1, 0x5A);
        pal[16] = 0x77777777u, pal[48 + 9] = 0x12345678u;
        draw_with(3, 0xC3);
        expect(r.stats().dumped == before + 1, "texture names: leftovers, the palette's place and its other entries make no second name");
        pal[48 + 2] = 0xFF00FF00u;
        draw_with(3, 0xC3);
        expect(r.stats().dumped == before + 2, "texture names: a colour the texture shows does");
        fs::create_directories(root / "load", ec);
        const std::vector<uint32_t> yellow(16 * 16, 0xFF00FFFFu);
        std::string error;
        expect(qilin::host::save_png(root / "load" / old_name(3), 16, 16, yellow.data(), error), "texture names: a replacement under an old name written");
        r.set_texture_packs(root / "load", {});
        draw_with(3, 0xC3);
        draw_with(3, 0xC3);
        const std::vector<uint8_t> picture = r.read_back();
        const uint8_t* q = &picture[size_t(8 * 64 + 56) * 4];
        expect(q[0] == 255 && q[1] == 255 && q[2] == 0, "texture names: a pack with the old name is still drawn");
        r.set_texture_packs({}, {});
        fs::remove_all(root, ec);
    }

    // A mip-mapped texture is square: its V size is ignored, the U size taken for it.
    {
        ta::Scene square = scene;
        auto& strip = square.strips(ta::kOpaque).back();
        for (uint32_t k = 0; k < 88; ++k) g_vram[192 + k * 2] = uint8_t(k * 5), g_vram[192 + k * 2 + 1] = uint8_t(k * 3);
        strip.tcw[0] = tcw(tex::kRgb565, true, 192) | 1u << 31;
        dreamcast::renderer::Source psrc = src;
        psrc.scene = &square;
        psrc.generation = [](uint32_t, uint32_t) -> uint64_t { return 77; };
        const auto draw_with = [&](uint32_t v_size) {
            strip.tsp[0] = (strip.tsp[0] & ~0x3Fu) | v_size;
            r.draw(psrc);
            return r.read_back();
        };
        const auto same = draw_with(0);
        bool drawn = true;
        for (const uint32_t v_size : {1u, 7u}) {
            try {
                drawn = drawn && draw_with(v_size) == same;
            } catch (const qilin::rt::Stop&) {
                drawn = false;
            }
        }
        expect(drawn, "renderer: a mip-mapped texture is drawn square, whatever its V size says");
    }

    // The pipelines kept between runs: written by the saver thread when it is
    // asked to (not in the middle of play), given back to a renderer on the same device
    // and driver, not when damaged.
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path root = (fs::temp_directory_path() / "qilin_render_test_pipelines").concat("-" + std::to_string(std::random_device{}()));
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
        const fs::path file = root / "pipelines.bin";
        {
            const fs::path directory = root / "not-a-cache";
            fs::create_directory(directory, ec);
            dreamcast::renderer::Renderer nonfile(display.gpu(), 1);
            expect(nonfile.keep_pipelines(directory) == 0, "pipelines: ignore a directory in place of cache data");
            nonfile.draw(src);
            expect(nonfile.keep_pipelines({}) == 0 && nonfile.read_back() == px,
                   "pipelines: disabling persistence keeps the renderer working");
        }
        {
            dreamcast::renderer::Renderer first(display.gpu(), 1);
            expect(first.keep_pipelines(file) == 0, "pipelines: nothing to give back on the first run");
            first.draw(src);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            expect(!fs::exists(file), "pipelines: nothing written while the game is played");
            first.save_pipelines_soon();
            for (int i = 0; i < 100 && !fs::exists(file); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            expect(fs::exists(file), "pipelines: written by the saver thread, the drawing thread not waiting");
            qilin::host::Image::refuse_for_test(0, 1);
            expect(first.read_back().empty(), "read back: no memory for the copy: no picture, and the game goes on");
            qilin::host::Image::refuse_for_test(0, 0);
            expect(first.read_back() == px, "pipelines: the picture as before");
        }
        const uintmax_t size = fs::file_size(file, ec);
        expect(size > 56, "pipelines: the file has the driver's cache behind its header");
        {
            dreamcast::renderer::Renderer second(display.gpu(), 1);
            expect(second.keep_pipelines(file) == size - 56, "pipelines: the driver's cache given back on the same device and driver");
            second.draw(src);
            expect(second.read_back() == px, "pipelines: the same picture from the cache's pipelines");
            second.save_pipelines();
        }
        // Damaged (a byte of the driver's data, then of the header's device): not given back.
        for (const uintmax_t spot : {size - 1, uintmax_t{12}}) {
            {
                std::fstream f(file, std::ios::in | std::ios::out | std::ios::binary);
                f.seekg(static_cast<std::streamoff>(spot));
                const int c = f.get();
                f.seekp(static_cast<std::streamoff>(spot));
                f.put(static_cast<char>(c ^ 0x40));
            }
            dreamcast::renderer::Renderer third(display.gpu(), 1);
            expect(third.keep_pipelines(file) == 0, spot == 12 ? "pipelines: another device's cache refused" : "pipelines: a damaged cache refused");
            third.draw(src);
            expect(third.read_back() == px, "pipelines: drawn as before without the cache");
        }
        fs::remove_all(root, ec);
    }

    // The graphics device lost: at each of a renderer's checked calls in turn, from its first picture (its
    // pipelines, its uploads, the picture half recorded, the submission) to the picture read back. Each time
    // the renderer goes without waiting for what never ran, and one made after it draws the same.
    {
        using dreamcast::renderer::Renderer;
        const auto lost_at = [&](int after) {
            Renderer going(display.gpu(), 1);
            const bool before = qilin::host::throw_lost(true);
            bool lost = false;
            qilin::host::lose_device_for_test(after);
            try {
                going.draw(src);
                (void)going.read_back();
            } catch (const qilin::host::DeviceLost&) {
                lost = true;
            }
            qilin::host::lose_device_for_test(-1);
            qilin::host::throw_lost(before);
            return lost;
        };
        int calls = 0;
        bool same = true;
        while (calls < 500 && lost_at(calls)) {
            if (calls++ % 8 == 0) {
                Renderer next(display.gpu(), 1);
                next.draw(src);
                same &= next.read_back() == px;
            }
        }
        expect(calls >= 10 && calls < 500, "lost device: met at every call of a picture");
        expect(same, "lost device: the renderer after it draws the same picture");
        expect(qilin::host::device_lost(), "lost device: known until another device is made");
        qilin::host::Display another(o);
        expect(!qilin::host::device_lost(), "lost device: over with the next device");
        Renderer next(another.gpu(), 1);
        const auto picture = next.draw(src);
        expect(next.read_back() == px, "lost device: the same picture on the next device");
        expect(another.present_image(picture.image, picture.view, picture.width, picture.height, 4.0f / 3.0f, 48, true, picture.revision),
               "lost device: and it is shown");
    }
    return 0;
}

}  // namespace

int main() {
    tile_accelerator_control();
    tile_accelerator_object_list_set();
    tile_accelerator_odd_input();
    yuv_converter();
    graphics_dma();
    tile_accelerator_reusing_buffers();
    tile_accelerator();
    tile_accelerator_sprites_and_volumes();
    vram_generations();
    decoder();
    const int r = renderer();
    std::printf("render_test: %s\n", g_failures ? "FAILED" : r == 77 ? "decoder passed (renderer skipped)" : "passed");
    if (g_failures) return 1;
    return r;
}
