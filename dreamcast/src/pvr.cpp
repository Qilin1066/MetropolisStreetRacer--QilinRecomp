// The PowerVR2's and the system bus's registers, 0x005F6800-0x005F9FFF
// (physical). For now a register file: what is written is kept and read
// back, but for the registers that identify the hardware. Registers with
// behaviour (starting a render, the list initialisation, the display, the
// interrupt status, DMA) get it as the bring-up reaches them.
#include "pvr.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "aica.hpp"
#include "bus.hpp"
#include "guest.hpp"
#include "interrupts.hpp"
#include "maple.hpp"
#include "sh4.hpp"
#include "system.hpp"
#include "ta.hpp"
#include "video.hpp"
#include "vram_layout.hpp"

namespace dreamcast {

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kLo = 0x005F6800u, kHi = 0x005FA000u;
uint32_t g_regs[(kHi - kLo) / 4];

constexpr uint32_t kId = 0x005F8000u;        // PVR: ID, the retail chip's
constexpr uint32_t kRevision = 0x005F8004u;  // PVR: revision, the retail chip's (17)
// SB_SBREV: HOLLY 2.42, matching the PVR revision below. Shinobi's Maple
// initialization (0x8C0BF7A0 in Toy Commander) disables port D on the early <=1 revisions.
// Sega, Dreamcast/Dev.Box System Architecture, section 1.4 (page 15).
constexpr uint32_t kBusRevision = 0x005F689Cu, kG2BusRevision = 0x005F7880u;

uint32_t& reg(uint32_t a) { return g_regs[(a - kLo) / 4]; }

// Normal events and errors latch until the guest writes ones. External
// interrupts follow their devices' lines and are acknowledged at the source.
constexpr uint32_t kStatusNormal = 0x005F6900u, kStatusExternal = 0x005F6904u, kStatusError = 0x005F6908u;

// The sound chip can change its line from the mixer thread.
std::atomic<uint32_t> g_external_status{0};

uint32_t read(uint32_t a, unsigned n) {
    if (n != 4 || (a & 3u)) throw rt::Stop{rt::Stop::Unsupported, 0, a};
    switch (a) {
    case kId: return 0x17FD11DBu;
    case kRevision: return 0x11u;
    case kBusRevision: return 0x0Bu;
    case kG2BusRevision: return 0x12u;
    case kStatusNormal:
        return reg(a) | (g_external_status.load(std::memory_order_acquire) ? 1u << 30 : 0u) |
               (reg(kStatusError) ? 1u << 31 : 0u);
    case kStatusExternal: return g_external_status.load(std::memory_order_acquire);
    case 0x005F6C88u: return 0;  // Maple hard trigger clear is write-only
    default: return reg(a);
    }
}

void vram_block(uint32_t a, const uint8_t* data, unsigned n);
void vram_read_block(uint32_t a, uint8_t* data, unsigned n);
uint32_t vram_read(uint32_t a, unsigned n);
void vram_write(uint32_t a, uint32_t v, unsigned n);

bool main_dma_span(uint32_t address, uint32_t bytes) {
    const uint32_t physical = address & 0x1FFFFFFFu;
    return (physical & 3u) == 0 && physical >= 0x0C000000u && physical < 0x10000000u
        && bytes <= 0x10000000u - physical;
}

uint32_t ram_dma_run(uint32_t address, uint32_t remaining) {
    constexpr uint32_t ram_size = 16u << 20;
    return std::min(remaining, ram_size - (address & (ram_size - 1)));
}

uint8_t* dma_ram_destination(uint32_t address, uint32_t bytes) {
#if defined(QILIN_WATCH) && !defined(QILIN_CHECKED_MEMORY)
    if (rt::g_watch_hi) return nullptr;  // keep watch_store on the word path
#endif
    return rt::ram_range(address, bytes);
}

// LMMODE0 selects the view for the 0x11000000 texture port and LMMODE1
// selects it for 0x13000000. Both ports mirror the same 8 MB of VRAM.
uint32_t texture_view(uint32_t port) {
    const uint32_t mode = reg((port & 0x02000000u) ? 0x005F6888u : 0x005F6884u) & 1u;
    return mode ? 0x05000000u : 0x04000000u;
}

constexpr uint32_t kTextureOffset = vram_layout::total_bytes - 1;

void texture_dma(uint32_t view, uint32_t address, const uint8_t* data, uint32_t bytes) {
    while (bytes) {
        const uint32_t offset = address & kTextureOffset;
        const uint32_t run = std::min(bytes, vram_layout::total_bytes - offset);
        vram_block(view | offset, data, run);
        address += run;
        data += run;
        bytes -= run;
    }
}

// TA_LIST_INIT (0x005F8144): bit 31 starts a new scene's lists, in the
// parameter buffer at TA_ISP_BASE (0x005F8128).
// STARTRENDER (0x005F8014): renders the scene built in the buffer at
// PARAM_BASE (0x005F8020), which may not be the one being built. For now the
// renderer (video.cpp) draws the scene and the render ends at once: the
// ISP's, the TSP's and the video's ends (normal events 1, 2 and 0) are raised.
constexpr uint32_t kTaListInit = 0x005F8144u, kTaListContinue = 0x005F8160u, kTaIspBase = 0x005F8128u;
constexpr uint32_t kSoftReset = 0x005F8008u, kStartRender = 0x005F8014u;
void start_render() {
    video::render();
    raise_event(0), raise_event(1), raise_event(2);
}

// The YUV converter: macroblocks of 16x16 pixels become YUV422 texels (U Y,
// then V Y, a pair) at TA_YUV_TEX_BASE in video memory's 64-bit view: one
// raster texture of TA_YUV_TEX_CTRL's size (bits 5-0 and 13-8: macroblocks
// across and down, less one), the macroblocks in rows, or with bit 24 a
// texture of 16x16 for each. A macroblock in YUV420 (bit 16 clear) is 384
// bytes: U and V at 8x8 each (a value for each 2x2 pixels), then the four
// 8x8 blocks of Y, left to right and top to bottom; in YUV422 (bit 16 set)
// 512: U and V at 8x16 each (a value for each pair of pixels on every line),
// then the same four blocks of Y. Writing the base or the control word
// starts again; TA_YUV_TEX_CNT counts the macroblocks done, and the last one
// raises normal event 6.
constexpr uint32_t kYuvBase = 0x005F8148u, kYuvCtrl = 0x005F814Cu, kYuvCount = 0x005F8150u;
constexpr uint32_t kYuv420Block = 384, kYuv422Block = 512;
struct YuvConverter {
    uint8_t block[kYuv422Block];
    uint32_t have = 0, done = 0;
} g_yuv;
bool yuv422_input() { return (reg(kYuvCtrl) & 0x00010000u) != 0; }
uint32_t yuv_block_bytes() { return yuv422_input() ? kYuv422Block : kYuv420Block; }
void yuv_reset() {
    g_yuv.have = 0, g_yuv.done = 0;
    reg(kYuvCount) = 0;
}
void yuv_macroblock() {
    const uint32_t ctrl = reg(kYuvCtrl);
    const bool full_chroma = yuv422_input();
    const uint32_t across = (ctrl & 0x3Fu) + 1u, down = ((ctrl >> 8) & 0x3Fu) + 1u;
    const bool separate = (ctrl & 0x01000000u) != 0;
    const uint32_t n = g_yuv.done, mx = n % across, my = n / across;
    const uint32_t base = reg(kYuvBase) & 0x00FFFFF8u;
    const uint32_t pitch = separate ? 32u : across * 32u;  // bytes a line
    const uint32_t first = separate ? base + n * 512u : base + my * 16u * pitch + mx * 32u;
    const uint32_t chroma = full_chroma ? 128u : 64u;
    const uint8_t *u = g_yuv.block, *v = g_yuv.block + chroma, *y = g_yuv.block + 2 * chroma;
    for (uint32_t row = 0; row < 16; ++row) {
        uint8_t line[32];
        for (uint32_t col = 0; col < 16; col += 2) {
            const uint32_t c = (full_chroma ? row : row / 2) * 8 + col / 2;
            const uint32_t at = ((row / 8) * 2 + col / 8) * 64 + (row % 8) * 8 + col % 8;
            line[2 * col] = u[c], line[2 * col + 1] = y[at];
            line[2 * col + 2] = v[c], line[2 * col + 3] = y[at + 1];
        }
        texture_dma(0x04000000u, first + row * pitch, line, sizeof line);
    }
    g_yuv.done = n + 1 == across * down ? 0 : n + 1;
    reg(kYuvCount) = n + 1;
    if (n + 1 == across * down) raise_event(6);
}

// Channel 2's DMA, from RAM to the graphics chip: C2DSTAT (0x005F6800) is
// where to, C2DLEN (0x005F6804) how many bytes, and writing 1 to C2DST
// (0x005F6808) starts it, with the SH-4's channel 2 programmed for 32-byte
// blocks from SAR2 (DMAOR's DME set). The transfer is done
// at once; then C2DST reads 0, channel 2 shows it ended, and the normal
// event 19 (channel 2's DMA end) is raised.
constexpr uint32_t kC2Dstat = 0x005F6800u, kC2Dlen = 0x005F6804u, kC2Dst = 0x005F6808u;
void dma_to_chip() {
    const Dma2 ch = dma_channel2();
    const uint32_t to = reg(kC2Dstat), bytes = reg(kC2Dlen);
    // SAR can remain fixed, advance, or go backwards by one 32-byte burst.
    // Ignore the source mode and the bus arbitration mode when checking CHCR2.
    const auto source_mode = ch.source_mode();
    if ((ch.chcr & ~0x3080u) != 0x0241u || source_mode == Dma2::reserved || !(ch.dmaor & 1u) ||
        bytes == 0 || bytes % 32 || bytes > (16u << 20) || ch.dmatcr != bytes / 32)
        throw rt::Stop{rt::Stop::Unsupported, 0, ch.chcr};
    const uint32_t first = source_mode == Dma2::decrement ? ch.source_at(bytes - 32) : ch.sar;
    if (!main_dma_span(first, source_mode == Dma2::fixed ? 32u : bytes))
        throw rt::Stop{rt::Stop::Unsupported, 0, ch.sar};
    // Parameter FIFOs repeat at 0x10000000 and 0x12000000. The second half
    // of each FIFO window addresses the separate YUV converter.
    const bool to_texture = (to & 0x01000000u) != 0, to_yuv = !to_texture && (to & 0x00800000u);
    const uint32_t view = texture_view(to);
    for (uint32_t done = 0; done < bytes;) {
        const uint32_t address = 0xA0000000u | (ch.source_at(done) & 0x1FFFFFFFu);
        uint32_t run = source_mode == Dma2::increment ? ram_dma_run(address, bytes - done) & ~31u : 32u;
        const uint8_t* from = rt::ram_range(address, run);
        uint8_t burst[32];
        if (!from) {
            // A burst straddles two RAM mirrors, or checked memory needs
            // to see its constituent loads.
            for (uint32_t i = 0; i < sizeof burst; i += 4) {
                const uint32_t word = rt::ld32(address + i);
                std::memcpy(burst + i, &word, sizeof word);
            }
            from = burst;
            run = sizeof burst;
        }
        if (to_texture) texture_dma(view, to + done, from, run);
        else if (to_yuv) yuv_input(from, run);
        else ta::feed(from, run);
        done += run;
    }
    end_dma_channel2(bytes);
    if (to_texture) reg(kC2Dstat) = to + bytes;
    reg(kC2Dlen) = 0;
    reg(kC2Dst) = 0;
    raise_event(19);
}

// PVR DMA copies between main RAM and PVR memory. The PVR side can be
// either VRAM or the palette table. Completion raises normal event 11.
constexpr uint32_t kPdstap = 0x005F7C00u, kPdstar = 0x005F7C04u, kPdlen = 0x005F7C08u, kPddir = 0x005F7C0Cu,
                   kPdtsel = 0x005F7C10u, kPden = 0x005F7C14u, kPdst = 0x005F7C18u;
void pvr_dma() {
    constexpr uint32_t palette_start = 0x005F9000u;
    const uint32_t pvr = reg(kPdstap) & 0x1FFFFFFFu, ram = reg(kPdstar), bytes = reg(kPdlen);
    const bool from_pvr = (reg(kPddir) & 1u) != 0;
    const bool in_palette = pvr >= palette_start && pvr < kHi;
    const bool in_vram = pvr >= 0x04000000u && pvr < 0x08000000u;
    if ((reg(kPdtsel) & 1u) || bytes == 0 || bytes % 32)
        throw rt::Stop{rt::Stop::Unsupported, 0, pvr};
    const auto fault = [](unsigned bit) {
        reg(kPdst) = 0;
        reg(kStatusError) |= 1u << bit;
        interrupt_pending();
    };
    if (!(in_palette || in_vram) || (pvr & 3u) || !main_dma_span(ram, 4) ||
        bytes > (in_palette ? kHi : 0x08000000u) - pvr) {
        fault(6);  // illegal PVR or main RAM address
        return;
    }
    if (!main_dma_span(ram, bytes)) {
        fault(7);  // main RAM overrun
        return;
    }
    const uint32_t address = 0xA0000000u | (ram & 0x1FFFFFFFu);
    for (uint32_t done = 0; done < bytes;) {
        const uint32_t ram_at = address + done, pvr_at = pvr + done;
        const uint32_t run = ram_dma_run(ram_at, bytes - done);
        uint8_t* mem = from_pvr ? dma_ram_destination(ram_at, run) : rt::ram_range(ram_at, run);
        if (in_palette && mem) {
            uint32_t* table = &reg(pvr_at);
            if (from_pvr) std::memcpy(mem, table, run);
            else std::memcpy(table, mem, run);
        } else if (in_palette) {
            for (uint32_t k = 0; k < run; k += 4) {
                if (from_pvr) rt::st32(ram_at + k, reg(pvr_at + k));
                else reg(pvr_at + k) = rt::ld32(ram_at + k);
            }
        } else if (mem) {
            if (from_pvr) vram_read_block(pvr_at, mem, run);
            else vram_block(pvr_at, mem, run);
        } else {
            for (uint32_t k = 0; k < run; k += 4) {
                if (from_pvr) rt::st32(ram_at + k, vram_read(pvr_at + k, 4));
                else vram_write(pvr_at + k, rt::ld32(ram_at + k), 4);
            }
        }
        done += run;
    }
    reg(kPdst) = 0;
    raise_event(11);
}

// G2 DMA, channels 0-3 at 0x005F7800 + 0x20 n: STAG (+0x00) the G2 bus
// address (the sound chip's memory and registers), STAR (+0x04) the RAM
// address, LEN (+0x08) bytes (bit 31: enable cleared at the end), DIR (+0x0C)
// 0 from RAM and 1 to it, TSEL (+0x10) the starts allowed besides ST (Kamui's
// sound library writes 5), EN (+0x14), ST (+0x18) starts it. Only a start by
// ST is done: the hardware starts TSEL allows never come in the port. Sound
// RAM transfers use one lock; register accesses retain their bus semantics.
// Then ST reads 0 and normal event 15 + n (its end) is raised.
constexpr uint32_t kG2Lo = 0x005F7800u, kG2Hi = 0x005F7880u;
bool g2_sound_ram(uint32_t chip, uint32_t address, uint32_t bytes, bool to_ram) {
    // Sound RAM is smaller than a main RAM mirror, so at most two spans
    // are needed. Validate both before touching either end of the DMA.
    const uint32_t first_size = ram_dma_run(address, bytes);
    const uint32_t second_size = bytes - first_size;
    const auto span_at = [to_ram](uint32_t at, uint32_t size) {
        uint8_t* data = to_ram ? dma_ram_destination(at, size) : rt::ram_range(at, size);
        return data ? std::span<uint8_t>{data, size} : std::span<uint8_t>{};
    };
    const auto first = span_at(address, first_size), second = span_at(address + first_size, second_size);
    if (first.size() != first_size || second.size() != second_size) return false;
    if (to_ram) return read_sound_ram_dma(chip, first, second);
    write_sound_ram_dma(chip, first, second);
    return true;
}

void g2_dma(uint32_t base) {
    const uint32_t g2 = reg(base), ram = reg(base + 4), len = reg(base + 8);
    const uint32_t bytes = len & 0x7FFFFFFFu;
    const bool to_ram = reg(base + 0x0C) & 1u;
    const uint32_t chip = g2 & 0x1FFFFFFFu;
    const bool in_registers = chip >= 0x00700000u && chip < 0x00710000u && bytes <= 0x00710000u - chip;
    const bool in_sound_ram = chip >= 0x00800000u && chip < 0x00A00000u && bytes <= 0x00A00000u - chip;
    if (bytes == 0 || bytes % 32 || (chip & 3u) || (!in_registers && !in_sound_ram)) {
        rt::log("G2 DMA %u: STAG %08X STAR %08X LEN %08X DIR %u TSEL %u EN %u: a transfer the port doesn't do",
                (base - kG2Lo) / 0x20u, g2, ram, len, reg(base + 0x0C), reg(base + 0x10), reg(base + 0x14));
        throw rt::Stop{rt::Stop::Unsupported, 0, g2};
    }
    if (!main_dma_span(ram, bytes)) throw rt::Stop{rt::Stop::Unsupported, 0, ram};
    const uint32_t ram_address = 0xA0000000u | (ram & 0x1FFFFFFFu);
    if (!in_sound_ram || !g2_sound_ram(chip, ram_address, bytes, to_ram)) {
        const uint32_t chip_address = 0xA0000000u | chip;
        const uint32_t from = to_ram ? chip_address : ram_address;
        const uint32_t dest = to_ram ? ram_address : chip_address;
        for (uint32_t k = 0; k < bytes; k += 4) rt::st32(dest + k, rt::ld32(from + k));
    }
    if (len & 0x80000000u) reg(base + 0x14) = 0;
    reg(base) = g2 + bytes;
    reg(base + 4) = ram + bytes;
    reg(base + 8) = 0;
    reg(base + 0x18) = 0;
    raise_event(15 + (base - kG2Lo) / 0x20u);
}

void write(uint32_t a, uint32_t v, unsigned n) {
    if (n != 4 || (a & 3u)) throw rt::Stop{rt::Stop::Unsupported, 0, a};
    if (a >= kG2Lo && a < kG2Hi && (a & 0x1Fu) == 0x18u) {  // a G2 channel's ST
        reg(a) = v & reg(a - 4) & 1u;  // channel EN is the preceding register
        if (reg(a)) g2_dma(a - 0x18u);
        return;
    }
    switch (a) {
    case kBusRevision:
    case kG2BusRevision: return;  // read-only
    case 0x005F6884u: case 0x005F6888u:  // LMMODE0, LMMODE1
        reg(a) = v & 1u;
        return;
    case kSoftReset:
        if (v & 1u) ta::reset_input();
        return;
    case kTaListContinue:
        reg(a) = v;
        ta::reset_input();
        return;
    case kPdst:
        reg(a) = v & reg(kPden) & 1u;
        if (reg(a)) pvr_dma();
        return;
    case kC2Dst:
        reg(a) = v & 1u;
        if (v & 1u) dma_to_chip();
        return;
    case kTaListInit:
        reg(a) = v & 0x7FFFFFFFu;  // reads back without the start bit
        if (v & 0x80000000u) ta::list_init(reg(kTaIspBase) & 0x00FFFFFCu);
        return;
    case 0x005F6C04u: reg(a) = v & 0x1FFFFFE0u; return;  // MDSTAR
    case 0x005F6C10u: case 0x005F6C14u: case 0x005F6CE8u: reg(a) = v & 1u; return;  // MDTSEL, MDEN, MMSEL
    case 0x005F6C80u: reg(a) = v & 0xFFFF130Fu; return;  // MSYS
    case 0x005F6C88u:
        if (v & 1u) maple::clear_hardware_trigger();
        return;
    case 0x005F6C18u:  // MDST: the Maple bus's DMA (maple.cpp)
        reg(a) = v & reg(0x005F6C14u) & 1u;  // MDEN
        if (reg(a)) maple::start();
        return;
    case kStartRender:
        reg(a) = v;
        start_render();
        return;
    case kYuvBase: case kYuvCtrl:
        reg(a) = a == kYuvBase ? v & 0x00FFFFF8u : v & 0x01013F3Fu;
        yuv_reset();
        return;
    case kYuvCount: return;  // read-only
    case kStatusExternal: return;  // read-only, each device clears its own line
    case kStatusNormal:
    case kStatusError: reg(a) &= ~v; return;
    case 0x005F6910u: case 0x005F6920u: case 0x005F6930u:
        v &= 0x3FFFFFFFu;  // external and error summaries do not have normal interrupt mask bits
        [[fallthrough]];
    case 0x005F6914u: case 0x005F6918u: case 0x005F6924u: case 0x005F6928u:
    case 0x005F6934u: case 0x005F6938u:
        if (reg(a) != v) {
            reg(a) = v;
            interrupt_pending();  // an already latched event may now be enabled
        }
        return;
    default: reg(a) = v; return;
    }
}

// Video memory: 8 MB as two 4 MB banks. The 32-bit view (0x05000000, and
// 0x07000000) has the banks one after the other; the 64-bit view
// (0x04000000, and 0x06000000), which the texture hardware reads, has them
// interleaved every 4 bytes. Kept in the 32-bit view's order.
uint8_t g_vram[vram_layout::total_bytes];
uint32_t vram_offset(uint32_t a, unsigned n) {
    const uint32_t off = a & 0x007FFFFFu;
    uint32_t linear;
    if (a & 0x01000000u) linear = off;  // the 32-bit view
    else linear = vram_layout::linear_offset(off);
    if ((linear & 0x3FFFFFu) + n > 0x400000u && !(a & 0x01000000u)) throw rt::Stop{rt::Stop::Unsupported, 0, a};
    if (linear + n > sizeof g_vram) throw rt::Stop{rt::Stop::Unsupported, 0, a};
    return linear;
}
uint32_t vram_read(uint32_t a, unsigned n) {
    uint32_t v = 0;
    std::memcpy(&v, g_vram + vram_offset(a, n), n);
    return v;
}
void vram_read_block(uint32_t a, uint8_t* data, unsigned n) {
    while (n) {
        const uint32_t offset = a & (vram_layout::total_bytes - 1);
        const uint32_t run = std::min(n, vram_layout::total_bytes - offset);
        if (a & 0x01000000u) std::memcpy(data, g_vram + offset, run);
        else vram_layout::read(g_vram, offset, data, run);
        a += run;
        data += run;
        n -= run;
    }
}
vram_layout::WriteGenerations g_vram_generations;
uint64_t g_writes = 0;

void vram_write(uint32_t a, uint32_t v, unsigned n) {
    const uint32_t at = vram_offset(a, n);
    std::memcpy(g_vram + at, &v, n);
    ++g_writes;
    g_vram_generations.mark(at, n, g_writes);
}

void vram_block(uint32_t a, const uint8_t* data, unsigned n) {
    if ((a & 3u) || (n & 3u)) throw rt::Stop{rt::Stop::Unsupported, 0, a};
    ++g_writes;
    for (unsigned k = 0; k < n;) {
        const uint32_t address = a + k;
        const uint32_t at = vram_offset(address, 4);
        if ((address & 0x01000007u) == 0 && n - k >= 8) {
            const uint32_t offset = address & (vram_layout::total_bytes - 1);
            const uint32_t pairs = std::min(n - k, vram_layout::total_bytes - offset) / 8;
            const uint32_t other = at + vram_layout::bank_bytes;
            vram_layout::scatter_pairs(data + k, g_vram + at, g_vram + other, pairs);
            g_vram_generations.mark(at, pairs * 4, g_writes);
            g_vram_generations.mark(other, pairs * 4, g_writes);
            k += pairs * 8;
        } else {
            const uint32_t run = (address & 0x01000000u)
                ? std::min(n - k, vram_layout::total_bytes - at) : 4u;
            std::memcpy(g_vram + at, data + k, run);
            g_vram_generations.mark(at, run, g_writes);
            k += run;
        }
    }
}

// The tile accelerator's texture ports are write-only.
uint32_t texture_read(uint32_t a, unsigned) { throw rt::Stop{rt::Stop::Unsupported, 0, a}; }
void texture_write(uint32_t a, uint32_t v, unsigned n) { vram_write(texture_view(a) | (a & kTextureOffset), v, n); }
void texture_block(uint32_t a, const uint8_t* data, unsigned n) { texture_dma(texture_view(a), a, data, n); }

}  // namespace

void map_pvr() {
    // PT_ALPHA_REF's reset value (the system architecture manual): only fully opaque
    // punch-through texels pass until the game sets its own threshold. A game that never
    // sets it (18 Wheeler) otherwise drew every texel, black rectangles round its trees.
    reg(kPtAlphaRef) = 0xFFu;
    reg(0x005F6CE8u) = 1u;  // The ports start with the BIOS's native Maple word format.
    rt::map({kLo, kHi, "PowerVR2 and system bus registers", read, write});
    // Nothing in the modem slot (the modem is a removable part) or on the G2 expansion port:
    // a probe reads the undriven bus, all ones, and a write goes nowhere (18 Wheeler's).
    const auto absent = [](uint32_t, unsigned size) { return rt::low_bytes(~0u, size); };
    const auto ignore = [](uint32_t, uint32_t, unsigned) {};
    rt::map({0x00600000u, 0x00600800u, "empty G2 modem slot", absent, ignore});
    rt::map({0x01000000u, 0x02000000u, "empty G2 expansion slot", absent, ignore});
    rt::map({0x04000000u, 0x08000000u, "video memory", vram_read, vram_write, vram_block});
    rt::map({0x11000000u, 0x12000000u, "tile accelerator texture path", texture_read, texture_write, texture_block});
    rt::map({0x13000000u, 0x14000000u, "tile accelerator texture path mirror", texture_read, texture_write, texture_block});
}

const uint8_t* vram() { return g_vram; }
// The texture hardware's addresses wrap at the end of the 8 MB: a texture
// declared taller than what is used (a 640-wide stride texture 512 lines
// high near the end of video memory, at the title) reads on from the start,
// as on the console.
void vram64_read(uint32_t offset, uint8_t* out, uint32_t n) {
    if (offset >= sizeof g_vram || n > sizeof g_vram) throw rt::Stop{rt::Stop::Unsupported, 0, offset};
    vram_layout::read(g_vram, offset, out, n);
}
uint64_t vram64_generation(uint32_t offset, uint32_t n) {
    if (offset >= sizeof g_vram || n > sizeof g_vram) throw rt::Stop{rt::Stop::Unsupported, 0, offset};
    return g_vram_generations.interleaved(offset, n);
}

uint32_t pvr_register(uint32_t a) { return read(a & 0x1FFFFFFFu, 4); }
const uint32_t* pvr_palette() { return &reg(0x005F9000u); }
void set_pvr_register(uint32_t a, uint32_t v) { write(a & 0x1FFFFFFFu, v, 4); }
void yuv_input(const uint8_t* data, unsigned n) {
    while (n) {
        const uint32_t take = std::min(n, yuv_block_bytes() - g_yuv.have);
        std::memcpy(g_yuv.block + g_yuv.have, data, take);
        g_yuv.have += take, data += take, n -= take;
        if (g_yuv.have >= yuv_block_bytes()) {
            g_yuv.have = 0;
            yuv_macroblock();
        }
    }
}
void raise_event(unsigned bit) {
    reg(kStatusNormal) |= 1u << bit;  // the guest thread's alone
    interrupt_pending();
}
void raise_external_event(unsigned bit) {  // any thread
    const uint32_t mask = 1u << bit;
    if (!(g_external_status.fetch_or(mask, std::memory_order_release) & mask)) interrupt_pending();
}
void clear_external_event(unsigned bit) { g_external_status.fetch_and(~(1u << bit), std::memory_order_release); }

}  // namespace dreamcast
