// The sound chip's output (sound.hpp).
//
// The channel registers, as the chip has them (32-bit words, the low 16
// bits used; channel n's at n * 0x80): word 0 KYONEX (bit 15), KYONB (14),
// LPCTL (9: loop), PCMS (8-7: 16-bit PCM, 8-bit PCM, 4-bit ADPCM, long
// ADPCM: the same 4-bit ADPCM, whose decoder carries on through the loop
// instead of going back to its state at the loop's start, for a stream
// refilled in a ring) and the start address's bits 22-16 (6-0); word 1 its bits 15-0;
// word 2 LSA and word 3 LEA, the loop's start and end in samples; word 6
// OCT (14-11, signed) and FNS (9-0), the rate 44.1 kHz * 2^OCT *
// (1 + FNS / 1024); word 9 DISDL (11-8) and DIPAN (4-0); word 10 TL (15-8).
// Levels: DISDL 15 is 0 dB and each step below 3 dB less, 0 silent; TL
// 0.375 dB a step; DIPAN's low four bits attenuate one side 3 dB a step (15:
// silent), the right with bit 4 set, the left without. The master volume
// (0x2800, bits 3-0; bit 15 MONO: every pan ignored, both sides alike) and the external inputs' EFSDL and EFPAN (0x2040 and
// 0x2044, as DISDL and DIPAN) go the same way. Yamaha's documents for the
// chip and for its ADPCM (the YMZ280B's data sheet), cited by title.
//
// The amplitude envelope: word 4 D2R (15-11), D1R (10-6), AR (4-0); word 5
// LPSLNK (14), KRS (13-10), DL (9-5), RR (4-0). A key on attacks from silence
// to full level, then decays at D1R down to DL (5 bits, 3 dB a step), then at
// D2R towards silence; a key off releases at RR from wherever it is, and the
// channel is off once silent. A rate R (0 never moves) counts as 2R plus the
// key-rate scaling OCT + 2 KRS + FNS's top bit (KRS 15: none), 0-63, each four
// steps halving the time; the attenuation is 10 bits over 96 dB, linear in
// decibels. LPSLNK holds the decay until the sample reaches its loop start.
// The monitor reads the stage (SGC) and the attenuation (EG, 13 bits).
//
// The filter: a two-pole resonant low-pass on each channel before its levels
// and sends, off with LPOFF (word 10 bit 5); Q (word 10, 4-0) its resonance,
// -3 dB to 20.25 dB in 0.75 dB steps. Its cutoff is a 13-bit value (0x1FF8
// open, 0 a fraction of a hertz) moved by the filter envelope: from FLV0
// (word 11) at key on towards FLV1 (12) at FAR (word 16, 12-8), FLV2 (13) at
// FD1R (16, 4-0), FLV3 (14) at FD2R (word 17, 12-8), and at key off towards
// FLV4 (15) at FRR (17, 4-0); its rates are the amplitude envelope's decay
// rates with the same key-rate scaling, a whole sweep of the 13 bits taking a
// whole decay's time.
// The value's frequency is Yamaha's own chart of the two (the AICA manual's
// FEG section, "roughly as below"): exponential, about an octave per 0x200,
// 1 Hz near 0x600, 30 Hz at 0x1000, 400 Hz at 0x1800, 7.7 kHz at 0x1E00,
// held at 16 kHz above 0x1E80; read off the chart at every 0x100. (The open
// emulators' filters double their cutoff per 0x200 too and agree with it to
// about 1 kHz.) Q is the gain at the cutoff, as the manual's figure defines
// it; the filter a state-variable one (trapezoidal), which stays exact down
// to the chart's fraction of a hertz in floats, where a biquad's don't.
//
// The effects DSP (0x3000-0x45C7): COEF (128 13-bit coefficients, step n
// multiplying by COEF n), MADRS (64 addresses), MPRO (128 steps of 64 bits,
// four 16-bit words: TRA 14-9, TWT 8, TWA 7-1; XSEL 15, YSEL 14-13, IRA 12-7,
// IWT 6, IWA 5-1; TABLE 15, MWT 14, MRD 13, EWT 12, EWA 11-8, ADRL 7, FRCL 6,
// SHIFT 5-4, YRL 3, NEGB 2, ZERO 1, BSEL 0; NOFL 15, MASA 14-9, ADREB 8,
// NXADR 7; bit 0 of the first two words unused), run once a sample over its inputs:
// MIXS, the channels' sends (word 8: IMXL 7-4, a level as DISDL; ISEL 3-0,
// the bus), EXTS (the CD inputs) and MEMS (its reads of a ring buffer in sound
// RAM, RBP and RBL at 0x2804), with TEMP its own 128-word delay ring. Its 16
// outputs (EFREG) are mixed by 0x2000 + 4 n's EFSDL and EFPAN, as DISDL and
// DIPAN.
#include "sound.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <numbers>
#include <future>
#include <initializer_list>
#include <memory>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "cd_audio.hpp"
#include "clock.hpp"
#include "path.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/crash_stack.hpp"
#include "qilin/host/short_memory.hpp"
#include "system.hpp"

namespace dreamcast::sound {

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kRamMask = (2u << 20) - 1;
constexpr uint32_t kPhaseUnits = 1u << 18;  // exact pitch fraction at octave -8
constexpr size_t kMaxPendingFrames = kRate * 150 / 1000;

std::mutex g_mutex;
std::atomic<unsigned> g_lock_waiters{0};  // threads blocked in lock()
const uint8_t* g_regs = nullptr;
uint8_t* g_ram = nullptr;  // (the DSP writes its ring buffer)
const CdAudio* g_disc = nullptr;

uint32_t reg(uint32_t off) {
    uint32_t v;
    std::memcpy(&v, g_regs + off, 4);
    return v & 0xFFFFu;
}

// 3 dB steps: 10^(-3 n / 20).
float total_level(unsigned steps) {
    static const auto gains = [] {
        std::array<float, 256> table{};
        for (size_t i = 0; i < table.size(); ++i) table[i] = static_cast<float>(std::pow(10.0, -0.375 * double(i) / 20.0));
        return table;
    }();
    return gains[steps];
}
float attenuation(unsigned steps) { return total_level(steps * 8); }
float send_level(unsigned level) { return level == 0 ? 0.0f : attenuation(15 - level); }
// The two sides' gains for a pan value.
void pan(unsigned p, float& left, float& right) {
    const float a = (p & 15u) == 15u ? 0.0f : attenuation(p & 15u);
    left = right = 1.0f;
    (p & 0x10u ? right : left) = a;
}

// The ADPCM's step multipliers (in 256ths) by a nibble's magnitude, and its
// step's bounds.
constexpr int kStepScale[8] = {230, 230, 230, 230, 307, 409, 512, 614};
constexpr int kStepMin = 127, kStepMax = 24576;

// The envelope's attenuation in 65536ths of its 10-bit steps: kSilent is
// 0x3FF, about 96 dB down, counted silent.
constexpr uint32_t kEnvShift = 16, kSilent = 0x3FFu << kEnvShift;
enum Stage : uint8_t { kAttack, kDecay1, kDecay2, kRelease };

// The attenuation a rate (0-63) moves in one sample: a whole decay (silence
// from full) takes 118.2 s at rate 2 and an attack 8.1 s, four rates halving
// the time (the four in between at 6/7, 3/4 and 3/5 of it; the chip's table).
// Rates 0 and 1 never move; an attack at 62 or 63 is at once.
uint32_t envelope_step(unsigned rate, bool attack) {
    static const auto steps = [] {
        constexpr double decay_ms[4] = {118200.0, 101300.0, 88600.0, 70900.0};
        constexpr double attack_ms[4] = {8100.0, 6900.0, 6000.0, 4800.0};
        std::array<std::array<uint32_t, 64>, 2> table{};
        for (unsigned kind = 0; kind < 2; ++kind)
            for (unsigned r = 2; r < 64; ++r) {
                const double ms = (kind ? attack_ms : decay_ms)[(r - 2) & 3] / double(1u << ((r - 2) >> 2));
                const double per_sample = double(kSilent) / (ms * kRate / 1000.0);
                table[kind][r] = static_cast<uint32_t>(std::clamp(per_sample, 1.0, double(kSilent)));
            }
        table[1][62] = table[1][63] = kSilent;
        return table;
    }();
    return steps[attack ? 1 : 0][rate & 63u];
}

// A channel's envelope as its registers set it (words 4, 5 and the pitch, 6).
struct Envelope {
    uint32_t attack = 0, decay1 = 0, decay2 = 0, release = 0;  // per sample
    uint32_t level = 0;  // where the first decay ends (DL)
    bool link = false;   // LPSLNK
};
// The key-rate scaling a channel's rates get (word 5's KRS, the pitch's octave and FNS's top bit).
int key_scale(uint32_t w5, uint32_t pitch) {
    int oct = static_cast<int>((pitch >> 11) & 15u);
    if (oct >= 8) oct -= 16;
    const unsigned krs = (w5 >> 10) & 15u;
    return krs == 15 ? 0 : oct + 2 * static_cast<int>(krs) + static_cast<int>((pitch >> 9) & 1u);
}
Envelope envelope(uint32_t w4, uint32_t w5, uint32_t pitch) {
    const int scale = key_scale(w5, pitch);
    const auto rate = [&](unsigned r, bool attack) {
        return r == 0 ? 0u : envelope_step(static_cast<unsigned>(std::clamp(2 * static_cast<int>(r) + scale, 0, 63)), attack);
    };
    Envelope e;
    e.attack = rate(w4 & 31u, true);
    e.decay1 = rate((w4 >> 6) & 31u, false);
    e.decay2 = rate((w4 >> 11) & 31u, false);
    e.release = rate(w5 & 31u, false);
    e.level = ((w5 >> 5) & 31u) << (5 + kEnvShift);
    e.link = (w5 & 0x4000u) != 0;
    return e;
}

// The filter's registers (words 10-17) and its envelope's rates, per sample, in 65536ths of the 13-bit value.
constexpr uint32_t kFilterOpen = 0x1FF8u;
struct FilterEnvelope {
    bool on = false;  // LPOFF clear
    float q = 0;      // the resonance: the gain at the cutoff
    uint32_t level[5]{};
    uint32_t attack = 0, decay1 = 0, decay2 = 0, release = 0;
};
FilterEnvelope filter_envelope(uint32_t channel_base, uint32_t w5, uint32_t pitch) {
    FilterEnvelope f;
    const uint32_t w10 = reg(channel_base + 0x28);
    f.on = (w10 & 0x20u) == 0;
    f.q = static_cast<float>(std::pow(10.0, (0.75 * double(w10 & 31u) - 3.0) / 20.0));
    for (unsigned k = 0; k < 5; ++k) f.level[k] = (reg(channel_base + 0x2C + 4 * k) & 0x1FFFu) << kEnvShift;
    const int scale = key_scale(w5, pitch);
    // A decay rate's step on the 10-bit attenuation, times 8 for the 13-bit value.
    const auto rate = [&](unsigned r) {
        return r == 0 ? 0u : 8u * envelope_step(static_cast<unsigned>(std::clamp(2 * static_cast<int>(r) + scale, 0, 63)), false);
    };
    const uint32_t w16 = reg(channel_base + 0x40), w17 = reg(channel_base + 0x44);
    f.attack = rate((w16 >> 8) & 31u), f.decay1 = rate(w16 & 31u);
    f.decay2 = rate((w17 >> 8) & 31u), f.release = rate(w17 & 31u);
    return f;
}

// The cutoff in hertz of a filter value (13 bits, in 65536ths): log2 of the
// frequency at 0x600, 0x700 ... 0x1E00, from Yamaha's chart; an octave per
// 0x200 below it, up to 16 kHz at 0x1E80 above it.
double filter_hz(uint32_t value) {
    static constexpr double kLog2Hz[] = {0.24,  0.78,  1.24,  1.69,  2.06,  2.46,  2.84,  3.27,  3.80,  4.42,  4.93,  5.40, 5.97,
                                         6.42,  6.83,  7.29,  7.74,  8.21,  8.70,  9.33,  10.05, 10.75, 11.35, 11.98, 12.91};
    constexpr double kTop = 13.966;  // log2(16000)
    const double v = double(value) / double(1u << kEnvShift) / 256.0 - 6.0;  // in 0x100s from 0x600
    double l;
    if (v <= 0) l = kLog2Hz[0] + v / 2.0;
    else if (v >= 24.5) l = kTop;
    else if (v >= 24) l = kLog2Hz[24] + (v - 24) * 2.0 * (kTop - kLog2Hz[24]);
    else {
        const auto k = static_cast<size_t>(v);
        l = kLog2Hz[k] + (v - double(k)) * (kLog2Hz[k + 1] - kLog2Hz[k]);
    }
    return std::exp2(l);
}

// The low-pass's coefficients for a cutoff value and resonance (a trapezoidal
// state-variable filter: g the prewarped cutoff, 1 / q its damping).
struct LowPass {
    bool through = true;  // open: the samples pass unchanged
    float a1 = 0, a2 = 0, a3 = 0;
};
LowPass low_pass(uint32_t value, float q) {
    if ((value >> kEnvShift) >= kFilterOpen) return {};
    const double g = std::tan(std::numbers::pi * filter_hz(value) / double(kRate)), a1 = 1.0 / (1.0 + g * (g + 1.0 / double(q)));
    return {false, static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1)};
}

// The gain of an attenuation: 96 dB over the 10 bits, the last silent.
float envelope_gain(uint32_t attenuation) {
    static const auto gains = [] {
        std::array<float, 1024> table{};
        for (size_t i = 0; i + 1 < table.size(); ++i) table[i] = static_cast<float>(std::pow(10.0, -96.0 * double(i) / 1024.0 / 20.0));
        return table;
    }();
    return gains[std::min(attenuation, kSilent) >> kEnvShift];
}

struct Channel {
    bool on = false, ended = false;
    Stage stage = kAttack;
    uint32_t attenuation = kSilent;
    bool looped = false;  // LP: passed its loop end since 0x2810 was last read
    uint32_t start = 0;   // the start address, latched at key on
    unsigned format = 0;
    uint32_t index = 0;  // the sample `now` is (CA)
    uint32_t phase = 0;  // fraction from before to now in kPhaseUnits
    float before = 0, now = 0;
    // ADPCM: the decoder's state after `index`, and after the loop's start
    // the first time it was passed (a loop goes back to it).
    int signal = 0, step = kStepMin;
    bool saved = false;
    int saved_signal = 0, saved_step = kStepMin;
    float saved_sample = 0;
    // The LFO: where it is in its cycle (0-1), and its noise.
    float lfo = 0, noise = 0;
    uint32_t noise_state = 1;
    // The filter: its envelope's stage and value (13 bits, in 65536ths), and its two integrators.
    Stage filter_stage = kAttack;
    uint32_t cutoff = 0;
    float ic1 = 0, ic2 = 0;
};
Channel g_ch[64];

// The LFO (word 7): LFORE (15) holds it at its start; LFOF (14-10) its
// frequency; PLFOWS (9-8) and PLFOS (7-5) the pitch's wave and depth,
// ALFOWS (4-3) and ALFOS (2-0) the level's. A wave is a saw, a square, a
// triangle or noise; the depths (the chip's tables) are cents either way and
// decibels down.
struct Lfo {
    float rate = 0;  // cycles a sample
    float pitch_cents = 0, level_db = 0;
    unsigned pitch_wave = 0, level_wave = 0;
    bool held = false;
    bool active() const { return pitch_cents != 0.0f || level_db != 0.0f; }
};
Lfo lfo(uint32_t w7) {
    static constexpr float kHz[32] = {0.17f, 0.19f, 0.23f, 0.27f, 0.34f, 0.39f, 0.45f, 0.55f, 0.68f, 0.78f, 0.92f,
                                      1.10f, 1.39f, 1.60f, 1.87f, 2.27f, 2.87f, 3.31f, 3.92f, 4.79f, 6.15f, 7.18f,
                                      8.60f, 10.8f, 14.4f, 17.2f, 21.5f, 28.7f, 43.1f, 57.4f, 86.1f, 172.3f};
    static constexpr float kCents[8] = {0.0f, 7.0f, 13.5f, 27.0f, 55.0f, 112.0f, 230.0f, 494.0f};
    static constexpr float kDb[8] = {0.0f, 0.4f, 0.8f, 1.5f, 3.0f, 6.0f, 12.0f, 24.0f};
    Lfo l;
    l.held = (w7 & 0x8000u) != 0;
    l.rate = kHz[(w7 >> 10) & 31u] / static_cast<float>(kRate);
    l.pitch_wave = (w7 >> 8) & 3u, l.pitch_cents = kCents[(w7 >> 5) & 7u];
    l.level_wave = (w7 >> 3) & 3u, l.level_db = kDb[w7 & 7u];
    return l;
}
// A wave at `at` (0-1) from 0 to 1 (`bipolar`: -1 to 1); noise is the channel's.
float lfo_wave(unsigned wave, float at, float noise, bool bipolar) {
    float v;
    switch (wave) {
    case 0: v = at; break;                               // saw
    case 1: v = at < 0.5f ? 0.0f : 1.0f; break;          // square
    case 2: v = 1.0f - std::abs(2.0f * at - 1.0f); break;  // triangle
    default: v = noise; break;
    }
    return bipolar ? 2.0f * v - 1.0f : v;
}
// The LFO `frames` on.
void advance_lfo(Channel& c, const Lfo& l, size_t frames) {
    if (l.held) {
        c.lfo = 0;
        return;
    }
    const float at = c.lfo + l.rate * static_cast<float>(frames);
    const auto cycles = static_cast<uint32_t>(at);
    c.lfo = at - static_cast<float>(cycles);
    // Noise: a new value each time the LFO passes its start, from a 32-bit shift register.
    if (cycles) {
        c.noise_state ^= c.noise_state << 13, c.noise_state ^= c.noise_state >> 17, c.noise_state ^= c.noise_state << 5;
        c.noise = static_cast<float>(c.noise_state >> 8) / 16777216.0f;
    }
}

int16_t pcm16(uint32_t a) { return static_cast<int16_t>(g_ram[a & kRamMask] | g_ram[(a + 1) & kRamMask] << 8); }

constexpr unsigned kDynamicFormat = 4;

// Sample i of channel c, decoding forward for ADPCM (i is index + 1).
// Mixing picks the hardware format outside the per-sample loop.
template <unsigned Format = kDynamicFormat>
float decode_next(Channel& c, uint32_t i) {
    if constexpr (Format == 0) {
        return pcm16(c.start + 2 * i);
    } else if constexpr (Format == 1) {
        return static_cast<float>(static_cast<int8_t>(g_ram[(c.start + i) & kRamMask])) * 256.0f;
    } else if constexpr (Format == 2 || Format == 3) {
        const uint8_t byte = g_ram[(c.start + i / 2) & kRamMask];
        const int n = (i & 1u) ? byte >> 4 : byte & 15;
        // (The difference is held to 15 bits before its sign: at the largest steps a 7 is
        // 46080, which without the limit took the signal to a rail it then kept as a DC
        // offset, and a sound ending in silence ended at +4300 in 18 Wheeler.)
        const int diff = std::min(((2 * (n & 7) + 1) * c.step) >> 3, 0x7FFF);
        c.signal = std::clamp(c.signal + ((n & 8) ? -diff : diff), -32768, 32767);
        c.step = std::clamp((c.step * kStepScale[n & 7]) >> 8, kStepMin, kStepMax);
        return static_cast<float>(c.signal);
    } else {
        switch (c.format) {
        case 0: return decode_next<0>(c, i);
        case 1: return decode_next<1>(c, i);
        case 2: return decode_next<2>(c, i);
        default: return decode_next<3>(c, i);
        }
    }
}

void key_on(unsigned n) {
    Channel& c = g_ch[n];
    const uint32_t w0 = reg(n * 0x80u);
    c = Channel{};
    c.on = true;
    c.format = (w0 >> 7) & 3u;
    c.start = ((w0 & 0x7Fu) << 16 | reg(n * 0x80u + 4)) & kRamMask;
    c.now = c.before = decode_next(c, 0);
    c.cutoff = (reg(n * 0x80u + 0x2C) & 0x1FFFu) << kEnvShift;  // FLV0
    if (reg(n * 0x80u + 8) == 0) c.saved = true, c.saved_signal = c.signal, c.saved_step = c.step, c.saved_sample = c.now;
    // An attack at once (AR 31 for most pitches) is at full level from the first sample.
    if (envelope(reg(n * 0x80u + 0x10), reg(n * 0x80u + 0x14), reg(n * 0x80u + 0x18)).attack >= kSilent) c.attenuation = 0;
}

// The envelope over `frames` samples; true when a release reached silence
// (the channel is then off). `past_loop_start`: for LPSLNK.
bool advance_envelope(Channel& c, const Envelope& e, uint64_t frames, bool past_loop_start) {
    // Moves the attenuation by `step` a sample towards `target`; true if it got there.
    const auto approach = [&frames, &c](uint32_t step, uint32_t target) {
        const bool up = target >= c.attenuation;
        const uint32_t distance = up ? target - c.attenuation : c.attenuation - target;
        if (distance == 0) return true;
        if (step == 0) return false;
        const uint64_t need = (uint64_t{distance} + step - 1) / step;
        if (need > frames) {
            const auto moved = static_cast<uint32_t>(frames * step);
            c.attenuation = up ? c.attenuation + moved : c.attenuation - moved;
            frames = 0;
            return false;
        }
        c.attenuation = target;
        frames -= need;
        return true;
    };
    while (frames) {
        switch (c.stage) {
        case kAttack:
            if (!approach(e.attack, 0) || (e.link && !past_loop_start)) return false;
            c.stage = kDecay1;
            break;
        case kDecay1:
            if (c.attenuation < e.level && !approach(e.decay1, e.level)) return false;
            c.stage = kDecay2;
            break;
        case kDecay2:
            approach(e.decay2, kSilent);
            return false;  // (silent, it stays keyed on)
        case kRelease:
            return approach(e.release, kSilent);
        }
    }
    return c.stage == kRelease && c.attenuation >= kSilent;
}

// The filter's envelope over `frames` samples: each stage moves the value towards its level.
void advance_filter(Channel& c, const FilterEnvelope& f, uint64_t frames) {
    const auto approach = [&frames, &c](uint32_t step, uint32_t target) {
        const bool up = target >= c.cutoff;
        const uint32_t distance = up ? target - c.cutoff : c.cutoff - target;
        if (distance == 0) return true;
        if (step == 0) return false;
        const uint64_t need = (uint64_t{distance} + step - 1) / step;
        if (need > frames) {
            const auto moved = static_cast<uint32_t>(frames * step);
            c.cutoff = up ? c.cutoff + moved : c.cutoff - moved;
            frames = 0;
            return false;
        }
        c.cutoff = target;
        frames -= need;
        return true;
    };
    while (frames) {
        switch (c.filter_stage) {
        case kAttack:
            if (!approach(f.attack, f.level[1])) return;
            c.filter_stage = kDecay1;
            break;
        case kDecay1:
            if (!approach(f.decay1, f.level[2])) return;
            c.filter_stage = kDecay2;
            break;
        case kDecay2:
            approach(f.decay2, f.level[3]);
            return;  // (it stays at FLV3 until the key off)
        case kRelease:
            approach(f.release, f.level[4]);
            return;
        }
    }
}

// LEA is the first sample outside the loop. Step back to LSA or end the
// channel before reading that sample.
template <unsigned Format = kDynamicFormat>
void advance(Channel& c, uint32_t lsa, uint32_t lea, bool loop) {
    c.before = c.now;
    if (c.index + 1 >= lea) {
        c.looped = true;
        // A loop whose start isn't before its end (the game's loop points, or LSA changed while
        // the channel plays) ends the sound as a sound without a loop: PCM stuck on one sample
        // (a DC offset) and ADPCM, with no decoded loop start to go back to, ended the game.
        const unsigned format = Format == kDynamicFormat ? c.format : Format;
        const bool adpcm = format == 2;  // (long ADPCM, 3, decodes on from where it is: nothing saved to need)
        if (!loop || lsa >= lea || (adpcm && !c.saved)) {
            c.ended = true;
            c.now = 0;
            return;
        }
        c.index = lsa;
        if (adpcm) {
            c.signal = c.saved_signal, c.step = c.saved_step, c.now = c.saved_sample;
        } else {  // PCM reads its sample again; long ADPCM decodes the loop's start from the state it has
            c.now = decode_next<Format>(c, lsa);
        }
        return;
    }
    ++c.index;
    c.now = decode_next<Format>(c, c.index);
    if (c.index == lsa && !c.saved) c.saved = true, c.saved_signal = c.signal, c.saved_step = c.step, c.saved_sample = c.now;
}

// PCM has no decoder history. Keep the exact last two samples and the loop
// status without reading the intervening samples from sound RAM.
template <unsigned Format>
void skip_pcm(Channel& c, uint32_t lsa, uint32_t lea, bool loop, uint64_t steps) {
    const uint32_t until_end = lea > c.index ? lea - c.index : 1;
    if (steps < until_end) {
        c.index += static_cast<uint32_t>(steps);
        c.before = steps == 1 ? c.now : decode_next<Format>(c, c.index - 1);
        c.now = decode_next<Format>(c, c.index);
        return;
    }

    c.index += until_end - 1;
    if (until_end > 1) c.now = decode_next<Format>(c, c.index);
    advance<Format>(c, lsa, lea, loop);
    steps -= until_end;
    if (c.ended || !steps) return;

    const uint32_t length = lea > lsa ? lea - lsa : 1;
    const uint32_t into = static_cast<uint32_t>(steps % length);
    c.index = lsa + into;
    c.before = decode_next<Format>(c, into != 0 ? c.index - 1 : lsa + length - 1);
    c.now = decode_next<Format>(c, c.index);
}

// Advance old audio without mixing it. At a loop wrap, whole turns can
// be omitted because PCM repeats and ADPCM restores its saved decoder state.
void skip_channel(Channel& c, uint32_t lsa, uint32_t lea, bool loop, uint32_t pitch, uint64_t frames) {
    const uint64_t phase = c.phase + (frames % kPhaseUnits) * pitch;
    uint64_t steps = (frames / kPhaseUnits) * pitch + phase / kPhaseUnits;
    c.phase = static_cast<uint32_t>(phase % kPhaseUnits);
    if (!steps || c.ended) return;
    if (c.format == 0) return skip_pcm<0>(c, lsa, lea, loop, steps);
    if (c.format == 1) return skip_pcm<1>(c, lsa, lea, loop, steps);
    while (steps && !c.ended) {
        const bool wraps = c.index + 1 >= lea;
        advance(c, lsa, lea, loop);
        --steps;
        if (wraps && loop) {
            const uint32_t length = lea > lsa ? lea - lsa : 1;
            // Decode one full turn after the wrap to reproduce the last
            // sample before the loop start, even after a live register change.
            if (steps > length) steps = length + steps % length;
        }
    }
}

// CD audio: the drive's play.
struct Cd {
    bool playing = false;
    uint32_t start = 0, end = 0, repeats = 0, at = 0;
    uint32_t frame = 0;  // the sample frame within the sector at `at`
    std::vector<int16_t> buffer;  // sectors from `buffered`
    uint32_t buffered = 0;
    // The disc is read off the sound lock, ahead of the play: the sectors
    // after the buffer's (or the play's start again, at its end with a repeat
    // left) are read into `ahead` by a task while the buffer plays. The
    // reader keeps the track's file open; only that task or, when none is
    // running, the lock's holder uses it.
    std::unique_ptr<CdAudioReader> reader;
    std::vector<int16_t> ahead;
    std::vector<int16_t> recovery; // Reused while retrying smaller reads on demand.
    uint32_t ahead_from = 0, ahead_count = 0;
    bool read_error_reported = false;
    bool read_ahead_unavailable = false;
    // Destroy the future first so the task finishes before its reader and output go away.
    std::future<bool> reading;
} g_cd;
// The read-ahead: 64 sectors, 853 ms of play to read the next in. (16, 213 ms, was too little for a busy
// disk: the mixer then waited for the read under the sound lock and its sound was thrown away as stale.)
constexpr uint32_t kFrameOffset = 150, kFramesPerSector = 588, kReadAhead = 64, kFirstRead = 16;
constexpr size_t kSamplesPerSector = 2 * kFramesPerSector;

std::expected<void, std::string> read_cd_samples(uint32_t sector, uint32_t count, std::vector<int16_t>& samples) {
    try {
        if (!g_cd.reader) g_cd.reader = g_disc->reader();
        if (auto read = g_cd.reader->read(sector, count, samples); !read) return read;
        if (samples.size() != count * kSamplesPerSector)
            return std::unexpected("the disc reader returned an incomplete PCM buffer");
        return {};
    } catch (const std::exception& e) {
        return std::unexpected(e.what());
    }
}

// A read can cross a data track, a gap, or a damaged sector. Retry smaller
// ranges to retain the audio on either side. A failed leaf remains silent.
void recover_cd_range(uint32_t sector, uint32_t count, int16_t* output, bool split = false) {
    if (!split) {
        const auto read = read_cd_samples(sector, count, g_cd.recovery);
        if (read) {
            std::copy(g_cd.recovery.begin(), g_cd.recovery.end(), output);
            return;
        }
        if (count == 1) {
            if (!g_cd.read_error_reported) {
                rt::log("sound: CD audio at sector %u: %s; playing silence for unreadable sectors", sector, read.error().c_str());
                g_cd.read_error_reported = true;
            }
            return;
        }
    }
    const uint32_t half = count / 2;
    recover_cd_range(sector, half, output);
    recover_cd_range(sector + half, count - half, output + half * kSamplesPerSector);
}

// Use completed read-ahead even if playback advanced into the middle of it.
void cd_fill(uint32_t sector) {
    const uint32_t end = g_cd.end - kFrameOffset;
    const bool prefetched = g_cd.reading.valid() && g_cd.reading.get();
    uint32_t next;
    if (prefetched && sector >= g_cd.ahead_from && sector - g_cd.ahead_from < g_cd.ahead_count) {
        g_cd.buffered = g_cd.ahead_from;
        next = std::min(end, g_cd.ahead_from + g_cd.ahead_count);
        g_cd.buffer.swap(g_cd.ahead);
        g_cd.buffer.resize((next - g_cd.buffered) * kSamplesPerSector);
    } else {
        const uint32_t count = std::min(kFirstRead, end - sector);  // (read while the mixer waits: a short one)
        g_cd.buffered = sector;
        next = sector + count;
        if (auto read = read_cd_samples(sector, count, g_cd.buffer); !read) {
            g_cd.buffer.assign(count * kSamplesPerSector, 0);
            if (count > 1) {
                recover_cd_range(sector, count, g_cd.buffer.data(), true);
            } else if (!g_cd.read_error_reported) {
                rt::log("sound: CD audio at sector %u: %s; playing silence for unreadable sectors", sector, read.error().c_str());
                g_cd.read_error_reported = true;
            }
        }
    }
    if (g_cd.read_ahead_unavailable || !g_cd.reader) return;
    // What plays next, as far as the play is known now.
    if (next >= end) {
        if (g_cd.repeats == 0) return;
        next = g_cd.start - kFrameOffset;
    }
    g_cd.ahead_from = next, g_cd.ahead_count = std::min(kReadAhead, end - next);
    try {
        g_cd.reading = std::async(std::launch::async, [from = next, n = g_cd.ahead_count] {
            return read_cd_samples(from, n, g_cd.ahead).has_value();
        });
    } catch (const std::exception& e) {
        g_cd.read_ahead_unavailable = true;
        rt::log("sound: CD audio read-ahead unavailable (%s); reading on demand", e.what());
    }
}

// The play's first sectors, read off the lock from the moment the play starts, so the mixer
// (or the guest's thread, whichever syncs first) waits only for what is left of the read rather
// than making all of it under the sound lock. A read still running for an earlier play is
// waited for by this one's task, in order: both use the one reader and buffer.
void cd_read_first() {
    if (g_cd.read_ahead_unavailable || !g_disc) return;
    const uint32_t from = g_cd.start - kFrameOffset, count = std::min(kFirstRead, g_cd.end - g_cd.start);
    std::future<bool> previous = std::move(g_cd.reading);
    g_cd.ahead_from = from, g_cd.ahead_count = count;
    try {
        g_cd.reading = std::async(std::launch::async, [earlier = std::move(previous), from, count]() mutable {
            if (earlier.valid()) earlier.wait();
            return read_cd_samples(from, count, g_cd.ahead).has_value();
        });
    } catch (const std::exception& e) {
        g_cd.read_ahead_unavailable = true;
        g_cd.ahead_count = 0;
        rt::log("sound: CD audio read-ahead unavailable (%s); reading on demand", e.what());
    }
}

void skip_cd(uint64_t frames) {
    if (!g_cd.playing) return;
    const uint64_t remaining = uint64_t{g_cd.end - g_cd.at} * kFramesPerSector - g_cd.frame;
    if (frames >= remaining) {
        frames -= remaining;
        const uint64_t length = uint64_t{g_cd.end - g_cd.start} * kFramesPerSector;
        const uint64_t wraps = frames / length + 1;
        if (g_cd.repeats < 15 && wraps > g_cd.repeats) {
            g_cd.playing = false;
            g_cd.at = g_cd.end;
            g_cd.frame = g_cd.repeats = 0;
            return;
        }
        if (g_cd.repeats < 15) g_cd.repeats -= static_cast<uint32_t>(wraps);
        g_cd.at = g_cd.start;
        g_cd.frame = 0;
        frames %= length;
    }
    frames += g_cd.frame;
    g_cd.at += static_cast<uint32_t>(frames / kFramesPerSector);
    g_cd.frame = static_cast<uint32_t>(frames % kFramesPerSector);
}

void (*g_tick)() = nullptr;
uint64_t g_rendered = 0;     // the guest sample clock processed through this point
uint64_t g_discarded = 0;   // stale frames dropped before device submission
std::vector<int16_t> g_out;  // rendered, not yet taken by the mixer thread

struct Voice {
    Channel* channel;
    uint32_t lsa, lea;
    bool loop;
    uint32_t step;
    float left, right;  // the direct send's gains, before the envelope
    float send;         // the effects send's gain (IMXL), before the envelope; 0 none
    unsigned bus;       // its MIXS (ISEL)
    Envelope envelope;
    Lfo lfo;
    FilterEnvelope filter;
    LowPass lp;  // the filter's coefficients for the samples being mixed
};
struct Stereo {
    float left, right;
};

// `raw`, if not null: the disc's own samples, for the DSP's inputs (EXTS).
void mix_cd(Stereo* out, size_t frames, const float (&left)[2], const float (&right)[2], Stereo* raw) {
    while (frames && g_cd.playing) {
        const uint32_t sector = g_cd.at - kFrameOffset;
        const size_t buffered_sectors = g_cd.buffer.size() / kSamplesPerSector;
        if (sector < g_cd.buffered || sector - g_cd.buffered >= buffered_sectors) cd_fill(sector);

        const size_t first = size_t{sector - g_cd.buffered} * kFramesPerSector + g_cd.frame;
        const size_t count = std::min(frames, g_cd.buffer.size() / 2 - first);
        const int16_t* pcm = g_cd.buffer.data() + 2 * first;
        for (size_t i = 0; i < count; ++i) {
            const float l = pcm[2 * i], r = pcm[2 * i + 1];
            out[i].left += l * left[0] + r * left[1];
            out[i].right += l * right[0] + r * right[1];
            if (raw) raw[i] = {l, r};
        }
        skip_cd(count);
        frames -= count;
        out += count;
        if (raw) raw += count;
    }
}

// One voice over a block, its envelope's gain going from `from` to `to`
// across it; with `Send`, also into its effects bus; with `Filtered`, through its low-pass first.
template <unsigned Format, bool Send, bool Filtered>
void mix_voice_as(const Voice& v, Stereo* out, float* bus, size_t frames, float from, float to) {
    Channel& c = *v.channel;
    const auto lsa = v.lsa, lea = v.lea, step = v.step;
    const bool loop = v.loop;
    const float gain_l = v.left, gain_r = v.right, gain_send = v.send;
    const float slope = (to - from) / static_cast<float>(frames);
    const LowPass lp = v.lp;
    for (size_t i = 0; i < frames; ++i) {
        float sample = c.before + (c.now - c.before) * (static_cast<float>(c.phase) / kPhaseUnits);
        if constexpr (Filtered) {
            if (lp.through) {
                c.ic1 = 0, c.ic2 = sample;  // (settled on the sample, should the filter close again)
            } else {
                const float v3 = sample - c.ic2, v1 = lp.a1 * c.ic1 + lp.a2 * v3, v2 = c.ic2 + lp.a2 * c.ic1 + lp.a3 * v3;
                c.ic1 = 2.0f * v1 - c.ic1, c.ic2 = 2.0f * v2 - c.ic2;
                sample = v2;
            }
        }
        const float x = sample * (from + slope * static_cast<float>(i));
        out[i].left += x * gain_l;
        out[i].right += x * gain_r;
        if constexpr (Send) bus[i] += x * gain_send;
        c.phase += step;
        while (c.phase >= kPhaseUnits) {
            c.phase -= kPhaseUnits;
            advance<Format>(c, lsa, lea, loop);
            if (c.ended) return;
        }
    }
}

template <unsigned Format>
void mix_voice(const Voice& v, Stereo* out, float* bus, size_t frames, float from, float to) {
    if (v.filter.on) {
        if (v.send != 0.0f) mix_voice_as<Format, true, true>(v, out, bus, frames, from, to);
        else mix_voice_as<Format, false, true>(v, out, bus, frames, from, to);
    } else {
        if (v.send != 0.0f) mix_voice_as<Format, true, false>(v, out, bus, frames, from, to);
        else mix_voice_as<Format, false, false>(v, out, bus, frames, from, to);
    }
}

// ---- the effects DSP
int32_t sign_extend(int64_t v, unsigned bits) {
    const unsigned shift = 64 - bits;
    return static_cast<int32_t>(static_cast<int64_t>(static_cast<uint64_t>(v) << shift) >> shift);
}
int32_t saturate24(int64_t v) { return static_cast<int32_t>(std::clamp<int64_t>(v, -0x800000, 0x7FFFFF)); }

// The DSP's 16-bit memory words with NOFL clear: a sign, a 4-bit exponent
// (the copies of the sign dropped from the top, at most 12) and 11 bits of
// mantissa. Below 12 the mantissa follows the first bit that differs from
// the sign, which is left out; at 12 (values within 11 bits) it is the value's
// low 11 bits as they are.
uint16_t dsp_pack(int32_t value) {
    const uint32_t v = static_cast<uint32_t>(value) & 0xFFFFFFu, sign = v >> 23;
    unsigned exponent = 0;
    while (exponent < 12 && ((v >> (22 - exponent)) & 1u) == sign) ++exponent;
    const uint32_t mantissa = exponent < 12 ? ((v << exponent) >> 11) & 0x7FFu : v & 0x7FFu;
    return static_cast<uint16_t>(sign << 15 | exponent << 11 | mantissa);
}
int32_t dsp_unpack(uint16_t word) {
    const uint32_t sign = word >> 15, mantissa = word & 0x7FFu, field = (word >> 11) & 15u;
    const unsigned exponent = std::min<unsigned>(field, 11);
    uint32_t v = sign << 23 | mantissa << 11;
    v |= (field < 12 ? sign ^ 1u : sign) << 22;
    return sign_extend(v, 24) >> exponent;
}

struct DspStep {
    uint8_t tra, twa, ira, iwa, ysel, masa, ewa, shift;
    bool twt, xsel, iwt, table, mwt, mrd, ewt, adrl, frcl, yrl, negb, zero, bsel, nofl, adreb, nxadr;
};
struct Dsp {
    DspStep steps[128];
    int32_t coef[128];
    uint16_t madrs[64];
    int32_t temp[128]{}, mems[32]{}, mixs[16]{}, exts[2]{}, efreg[16]{};
    int64_t acc = 0;
    int32_t memory = 0;   // the last memory read, for MEMS
    int32_t frc = 0, y = 0, adrs = 0;
    uint32_t dec = 0;     // counts down a sample
    uint32_t ring_base = 0, ring_mask = 0;  // in words
} g_dsp;

// The program as the registers hold it now; false if it does nothing heard
// (no step set, or every EFSDL 0).
bool load_dsp() {
    bool heard = false;
    for (unsigned n = 0; n < 16 && !heard; ++n) heard = (reg(0x2000u + 4 * n) & 0xF00u) != 0;
    if (!heard) return false;
    bool any = false;
    for (unsigned s = 0; s < 128; ++s) {
        const uint32_t base = 0x3400u + 16 * s;
        const uint32_t i0 = reg(base), i1 = reg(base + 4), i2 = reg(base + 8), i3 = reg(base + 12);
        any = any || (i0 | i1 | i2 | i3) != 0;
        DspStep& d = g_dsp.steps[s];
        // (Not the Saturn's SCSP layout: TEMP's addresses sit a bit higher, and MADRS's
        // is six bits there; the coefficient is the step's own.)
        d.tra = (i0 >> 9) & 0x7Fu, d.twt = (i0 >> 8) & 1u, d.twa = (i0 >> 1) & 0x7Fu;
        d.xsel = (i1 >> 15) & 1u, d.ysel = (i1 >> 13) & 3u, d.ira = (i1 >> 7) & 0x3Fu, d.iwt = (i1 >> 6) & 1u,
        d.iwa = (i1 >> 1) & 0x1Fu;
        d.table = (i2 >> 15) & 1u, d.mwt = (i2 >> 14) & 1u, d.mrd = (i2 >> 13) & 1u, d.ewt = (i2 >> 12) & 1u,
        d.ewa = (i2 >> 8) & 15u, d.adrl = (i2 >> 7) & 1u, d.frcl = (i2 >> 6) & 1u, d.shift = (i2 >> 4) & 3u,
        d.yrl = (i2 >> 3) & 1u, d.negb = (i2 >> 2) & 1u, d.zero = (i2 >> 1) & 1u, d.bsel = i2 & 1u;
        d.nofl = (i3 >> 15) & 1u, d.masa = (i3 >> 9) & 0x3Fu, d.adreb = (i3 >> 8) & 1u, d.nxadr = (i3 >> 7) & 1u;
    }
    if (!any) return false;
    for (unsigned k = 0; k < 128; ++k) g_dsp.coef[k] = sign_extend(reg(0x3000u + 4 * k) >> 3, 13);
    for (unsigned k = 0; k < 64; ++k) g_dsp.madrs[k] = static_cast<uint16_t>(reg(0x3200u + 4 * k));
    const uint32_t ring = reg(0x2804u);
    g_dsp.ring_base = (ring & 0xFFFu) << 10;
    g_dsp.ring_mask = (0x2000u << ((ring >> 13) & 3u)) - 1;
    return true;
}

// One sample of the program: MIXS and EXTS set; EFREG out.
void run_dsp() {
    Dsp& d = g_dsp;
    std::fill(std::begin(d.efreg), std::end(d.efreg), 0);
    for (unsigned s = 0; s < 128; ++s) {
        const DspStep& p = d.steps[s];
        int32_t input = 0;
        if (p.ira < 0x20) input = d.mems[p.ira];
        else if (p.ira < 0x30) input = d.mixs[p.ira - 0x20] * 16;
        else if (p.ira < 0x32) input = d.exts[p.ira - 0x30] * 256;
        input = sign_extend(input, 24);
        if (p.iwt) d.mems[p.iwa] = d.memory;
        const int32_t t = d.temp[(p.tra + d.dec) & 127u];
        int64_t b = 0;
        if (!p.zero) b = p.bsel ? d.acc : t;
        if (p.negb) b = -b;
        const int64_t x = p.xsel ? input : t;
        int32_t y;
        switch (p.ysel) {
        case 0: y = d.frc; break;
        case 1: y = d.coef[s]; break;
        case 2: y = (d.y >> 11) & 0x1FFF; break;
        default: y = (d.y >> 4) & 0x0FFF; break;
        }
        y = sign_extend(y, 13);
        if (p.yrl) d.y = input;
        int32_t shifted;
        switch (p.shift) {
        case 0: shifted = saturate24(d.acc); break;
        case 1: shifted = saturate24(d.acc * 2); break;
        case 2: shifted = sign_extend(d.acc * 2, 24); break;
        default: shifted = sign_extend(d.acc, 24); break;
        }
        d.acc = sign_extend(((x * y) >> 12) + b, 26);
        if (p.twt) d.temp[(p.twa + d.dec) & 127u] = shifted;
        if (p.frcl) d.frc = p.shift == 3 ? shifted & 0xFFF : (shifted >> 11) & 0x1FFF;
        if ((p.mrd || p.mwt) && (s & 1u)) {
            uint32_t address = d.madrs[p.masa];
            if (!p.table) address += d.dec;
            if (p.adreb) address += static_cast<uint32_t>(d.adrs) & 0xFFFu;
            if (p.nxadr) ++address;
            address &= p.table ? 0xFFFFu : d.ring_mask;
            const uint32_t at = ((address + d.ring_base) * 2) & kRamMask;
            if (p.mrd) {
                const auto word = static_cast<uint16_t>(g_ram[at] | g_ram[at + 1] << 8);
                d.memory = p.nofl ? static_cast<int16_t>(word) * 256 : dsp_unpack(word);
            }
            if (p.mwt) {
                const auto word = p.nofl ? static_cast<uint16_t>(shifted >> 8) : dsp_pack(shifted);
                g_ram[at] = static_cast<uint8_t>(word), g_ram[at + 1] = static_cast<uint8_t>(word >> 8);
            }
        }
        if (p.adrl) d.adrs = p.shift == 3 ? (shifted >> 12) & 0xFFF : input >> 16;
        if (p.ewt) d.efreg[p.ewa] += shifted >> 8;
    }
    --d.dec;
    std::fill(std::begin(d.mixs), std::end(d.mixs), 0);
}

// The output's DC blocking: a one-pole high-pass at a few hertz, as a line
// output's coupling capacitor has it. Sounds whose samples sit off zero
// (18 Wheeler's engines, -3,000 on average for seconds, ten of them at once)
// otherwise sum to a DC offset that takes most of the 16-bit range, and the
// limiter then squeezes what is heard. Off until start() (tests read exact levels).
bool g_block_dc = false;
struct DcBlock {
    static constexpr float kPole = 1.0f - 2.0f * std::numbers::pi_v<float> * 4.0f / static_cast<float>(kRate);  // 4 Hz
    float in = 0, out = 0;
    float run(float x) {
        out = x - in + kPole * out;
        in = x;
        return out;
    }
};
DcBlock g_dc_left, g_dc_right;

// The mix's last step (18 Wheeler's): a soft knee that approaches the 16-bit
// ceiling without flattening loud samples, one gain for both channels so the
// stereo balance holds. Below 3/4 of full scale nothing changes.
void limit_output(float& left, float& right) {
    constexpr float ceiling = 32767.0f;
    constexpr float knee = 24576.0f;
    constexpr float headroom = ceiling - knee;
    const float peak = std::max(std::abs(left), std::abs(right));
    if (peak <= knee) return;
    const float excess = peak - knee;
    const float gain = (knee + headroom * (excess / (excess + headroom))) / peak;
    left *= gain;
    right *= gain;
}

// A channel heard neither directly nor by its send, or one its envelope keeps silent for good.
bool inaudible(const Voice& v) {
    const Channel& c = *v.channel;
    if (v.left == 0.0f && v.right == 0.0f && v.send == 0.0f) return true;
    return c.attenuation >= kSilent && !(c.stage == kAttack && v.envelope.attack != 0);
}

// The envelope over `frames`, and the channel off if a release ended.
void run_envelope(const Voice& v, uint64_t frames) {
    Channel& c = *v.channel;
    advance_filter(c, v.filter, frames);
    if (advance_envelope(c, v.envelope, frames, c.index >= v.lsa || c.looped)) c.ended = true, c.now = c.before = 0;
}

void render(size_t samples, uint64_t skipped) {
    Voice live[64];
    unsigned count = 0;
    const uint32_t output = reg(0x2800);
    // MONO: the chip leaves out every pan (the channels', the external inputs' and the DSP's), both sides alike.
    const bool mono = (output & 0x8000u) != 0;
    const bool dsp = load_dsp();
    for (unsigned n = 0; n < 64; ++n) {
        Channel& c = g_ch[n];
        if (!c.on || c.ended) continue;
        const uint32_t base = n * 0x80u, pitch = reg(base + 0x18), levels = reg(base + 0x24), sends = reg(base + 0x20);
        int oct = static_cast<int>((pitch >> 11) & 15u);
        if (oct >= 8) oct -= 16;
        float l, r;
        pan(mono ? 0u : levels & 0x1Fu, l, r);
        const float tl = total_level((reg(base + 0x28) >> 8) & 0xFFu);
        const float g = send_level((levels >> 8) & 15u) * tl;
        const Voice voice{&c, reg(base + 8), reg(base + 12), (reg(base) & 0x200u) != 0,
                          (1024u + (pitch & 0x3FFu)) << (oct + 8), l * g, r * g,
                          dsp ? send_level((sends >> 4) & 15u) * tl : 0.0f, sends & 15u,
                          envelope(reg(base + 0x10), reg(base + 0x14), pitch), lfo(reg(base + 0x1C)),
                          filter_envelope(base, reg(base + 0x14), pitch), LowPass{}};
        // A silent voice (ADPCM too: its skip decodes as the mix would, whole loop turns left out) isn't mixed.
        if (inaudible(voice)) {
            skip_channel(c, voice.lsa, voice.lea, voice.loop, voice.step, skipped + samples);
            if (!c.ended) run_envelope(voice, skipped + samples);
            continue;
        }
        live[count++] = voice;
    }
    if (skipped) {
        for (unsigned k = 0; k < count; ++k) {
            const Voice& v = live[k];
            skip_channel(*v.channel, v.lsa, v.lea, v.loop, v.step, skipped);
            if (!v.channel->ended) run_envelope(v, skipped);
        }
        skip_cd(skipped);
    }
    const size_t at = g_out.size();
    g_out.resize(at + samples * 2);
    if (!count && !g_cd.playing && !dsp) return;

    float cd_l[2]{}, cd_r[2]{};
    bool mix_disc = false;
    if (g_cd.playing) {
        const uint32_t cd_levels[] = {reg(0x2040u), reg(0x2044u)};
        mix_disc = dsp || ((cd_levels[0] | cd_levels[1]) & 0xF00u) != 0;
        if (mix_disc) {
            for (unsigned k = 0; k < 2; ++k) {
                const uint32_t v = cd_levels[k];
                pan(mono ? 0u : v & 0x1Fu, cd_l[k], cd_r[k]);
                cd_l[k] *= send_level((v >> 8) & 15u), cd_r[k] *= send_level((v >> 8) & 15u);
            }
        } else {
            // Keep drive position and repeats current without reading muted PCM.
            skip_cd(samples);
            if (!count) return;
        }
    }
    float fx_l[16]{}, fx_r[16]{};
    if (dsp) {
        for (unsigned k = 0; k < 16; ++k) {
            const uint32_t v = reg(0x2000u + 4 * k);
            pan(mono ? 0u : v & 0x1Fu, fx_l[k], fx_r[k]);
            fx_l[k] *= send_level((v >> 8) & 15u), fx_r[k] *= send_level((v >> 8) & 15u);
        }
    }
    // DAC18B (bit 8) only picks the serial format of the digital output for an
    // 18-bit DAC rather than a 16-bit one (the manual's mixer notes): the same
    // full scale with two more bits below, so the level doesn't change.
    const float master = send_level(output & 15u);
    // Mix a block one voice at a time so its sample stream and decoder
    // state stay hot. Each sample still sums voices in channel order.
    constexpr size_t kBlockFrames = 128;
    Stereo mix[kBlockFrames];
    Stereo disc[kBlockFrames];
    float buses[16][kBlockFrames];
    for (size_t first = 0; first < samples;) {
        const size_t frames = std::min(samples - first, kBlockFrames);
        std::fill_n(mix, frames, Stereo{});
        if (dsp) {
            for (auto& bus : buses) std::fill_n(bus, frames, 0.0f);
            std::fill_n(disc, frames, Stereo{});
        }
        for (unsigned k = 0; k < count; ++k) {
            const Voice& voice = live[k];
            Channel& c = *voice.channel;
            // The envelope moves in steps of 16 samples, the gain ramped across each.
            constexpr size_t kEnvelopeFrames = 16;
            for (size_t done = 0; done < frames && !c.ended;) {
                const size_t n = std::min(frames - done, kEnvelopeFrames);
                float from = envelope_gain(c.attenuation);
                const bool released = advance_envelope(c, voice.envelope, n, c.index >= voice.lsa || c.looped);
                float to = released ? 0.0f : envelope_gain(c.attenuation);
                // The filter at its envelope's value for these samples (the value moves on after them).
                LowPass lp;
                if (voice.filter.on) {
                    lp = low_pass(c.cutoff, voice.filter.q);
                    advance_filter(c, voice.filter, n);
                }
                // The LFO, for these samples: the pitch bent and the level lowered by where it is.
                Voice bent = voice;
                bent.lp = lp;
                if (voice.lfo.active()) {
                    const Lfo& l = voice.lfo;
                    if (l.pitch_cents != 0.0f) {
                        const float cents = l.pitch_cents * lfo_wave(l.pitch_wave, c.lfo, c.noise, true);
                        bent.step = static_cast<uint32_t>(static_cast<double>(voice.step) * std::exp2(cents / 1200.0f));
                    }
                    if (l.level_db != 0.0f) {
                        const float down = std::pow(10.0f, -l.level_db * lfo_wave(l.level_wave, c.lfo, c.noise, false) / 20.0f);
                        from *= down, to *= down;
                    }
                }
                advance_lfo(c, voice.lfo, n);
                Stereo* into = mix + done;
                float* bus = buses[voice.bus] + done;
                switch (c.format) {
                case 0: mix_voice<0>(bent, into, bus, n, from, to); break;
                case 1: mix_voice<1>(bent, into, bus, n, from, to); break;
                case 2: mix_voice<2>(bent, into, bus, n, from, to); break;
                default: mix_voice<3>(bent, into, bus, n, from, to); break;
                }
                if (released) c.ended = true, c.now = c.before = 0;
                // (A decaying output left in the filter mustn't become denormal floats, slow to compute.)
                if (std::abs(c.ic1) < 1e-20f && std::abs(c.ic2) < 1e-20f) c.ic1 = c.ic2 = 0;
                done += n;
            }
        }
        if (mix_disc && g_cd.playing) mix_cd(mix, frames, cd_l, cd_r, dsp ? disc : nullptr);
        if (dsp) {
            for (size_t i = 0; i < frames; ++i) {
                for (unsigned k = 0; k < 16; ++k)
                    g_dsp.mixs[k] = static_cast<int32_t>(std::clamp(buses[k][i] * 16.0f, -524288.0f, 524287.0f));
                g_dsp.exts[0] = static_cast<int32_t>(disc[i].left), g_dsp.exts[1] = static_cast<int32_t>(disc[i].right);
                run_dsp();
                for (unsigned k = 0; k < 16; ++k) {
                    const auto e = static_cast<float>(std::clamp(g_dsp.efreg[k], -32768, 32767));
                    mix[i].left += e * fx_l[k], mix[i].right += e * fx_r[k];
                }
            }
        }
        int16_t* out = g_out.data() + at + first * 2;
        for (size_t i = 0; i < frames; ++i) {
            float left = mix[i].left * master, right = mix[i].right * master;
            if (g_block_dc) left = g_dc_left.run(left), right = g_dc_right.run(right);
            limit_output(left, right);
            out[2 * i] = static_cast<int16_t>(left);
            out[2 * i + 1] = static_cast<int16_t>(right);
        }
        first += frames;
    }
}

// The output: the host's device, a WAV file, or neither.
std::unique_ptr<qilin::host::AudioOut> g_device;
std::mutex g_wav_mutex;
std::FILE* g_wav = nullptr;
uint32_t g_wav_bytes = 0;
std::chrono::steady_clock::time_point g_wav_header_due{};  // the next time the header is brought up to date
// A capture is on (QILIN_WAV): every sample goes into it, none dropped as stale (sync()).
std::atomic<bool> g_capturing{false};

void wav_header() {
    auto le32 = [](uint8_t* p, uint32_t v) { for (int k = 0; k < 4; ++k) p[k] = static_cast<uint8_t>(v >> (8 * k)); };
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
                     0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
    le32(h + 4, 36 + g_wav_bytes), le32(h + 24, kRate), le32(h + 28, kRate * 4), le32(h + 40, g_wav_bytes);
    if (std::fseek(g_wav, 0, SEEK_SET) != 0 || std::fwrite(h, 1, sizeof h, g_wav) != sizeof h)
        rt::fatal("QILIN_WAV: cannot write the WAV header");
}

// The caller holds g_wav_mutex from before taking this block.
void write_wav(const std::vector<int16_t>& block) {
    if (!g_wav || block.empty()) return;
    constexpr uint32_t max_data_bytes = UINT32_MAX - 36;
    if (block.size() > (max_data_bytes - g_wav_bytes) / sizeof(int16_t))
        rt::fatal("QILIN_WAV: exceeded the RIFF size limit");
    if (std::fwrite(block.data(), sizeof(int16_t), block.size(), g_wav) != block.size())
        rt::fatal("QILIN_WAV: cannot write the PCM samples");
    g_wav_bytes += static_cast<uint32_t>(block.size() * sizeof(int16_t));
    // The header's sizes once a second (and at the end): a file cut short by a crash still plays up to
    // about then. Rewriting and flushing it for every 5 ms block was 200 seeks and flushes a second on
    // the mixer's thread, which a busy disk held long enough for the sound to be thrown away as stale.
    if (const auto now = std::chrono::steady_clock::now(); now >= g_wav_header_due) {
        g_wav_header_due = now + std::chrono::seconds(1);
        std::fpos_t end;
        if (std::fgetpos(g_wav, &end) != 0) rt::fatal("QILIN_WAV: cannot record the stream position");
        wav_header();
        if (std::fsetpos(g_wav, &end) != 0 || std::fflush(g_wav) != 0)
            rt::fatal("QILIN_WAV: cannot flush the capture");
    }
}

}  // namespace

std::unique_lock<std::mutex> lock() {
    std::unique_lock<std::mutex> held(g_mutex, std::try_to_lock);
    if (!held.owns_lock()) {
        g_lock_waiters.fetch_add(1, std::memory_order_relaxed);
        held.lock();
        g_lock_waiters.fetch_sub(1, std::memory_order_relaxed);
    }
    return held;
}

bool lock_wanted() { return g_lock_waiters.load(std::memory_order_relaxed) != 0; }

void attach(const uint8_t* registers, uint8_t* ram, const CdAudio* disc) {
    if (disc != g_disc) {
        if (g_cd.reading.valid()) g_cd.reading.wait();
        g_cd = Cd{};
    }
    g_regs = registers, g_ram = ram, g_disc = disc;
}

void set_tick(void (*tick)()) { g_tick = tick; }

void block_dc(bool on) {
    g_block_dc = on;
    g_dc_left = g_dc_right = DcBlock{};
}

namespace {
// The calling thread's access time (set_access_time), and the mixer's hold (hold_back).
thread_local uint64_t t_access_time = kNow;
std::atomic<uint32_t> g_hold_back{0};
}  // namespace

void set_access_time(uint64_t sample) { t_access_time = sample; }

void hold_back(uint32_t samples) { g_hold_back.store(std::min<uint32_t>(samples, kRate / 10), std::memory_order_relaxed); }

void sync() { sync_to(t_access_time); }

void sync_to(uint64_t sample) {
    if (!g_regs) return;
    const uint64_t target = std::min(sample, samples_at(guest_ns(), kRate));
    if (target <= g_rendered) return;
    const uint64_t elapsed = target - g_rendered;
    // A capture keeps everything: it is the record of what the chip played, and a mixer held up (by a busy
    // disk, say) left gaps in it.
    const bool keep_all = g_capturing.load(std::memory_order_relaxed);
    const auto frames = static_cast<size_t>(keep_all ? elapsed : std::min<uint64_t>(elapsed, kMaxPendingFrames));
    const size_t queued = g_out.size() / 2;
    const size_t discard = keep_all || queued <= kMaxPendingFrames - frames ? 0 : queued - (kMaxPendingFrames - frames);
    if (discard) g_out.erase(g_out.begin(), g_out.begin() + static_cast<std::ptrdiff_t>(discard * 2));
    const uint64_t skipped = elapsed - frames;
    g_discarded += discard + skipped;
    render(frames, skipped);
    g_rendered = target;
}

void key_execute() {
    for (unsigned n = 0; n < 64; ++n) {
        const bool kyonb = reg(n * 0x80u) & 0x4000u;
        // A channel that played to its end is off for the chip, so a key on starts it again; a
        // releasing one starts over too. A key off releases at RR: the channel is off once silent.
        Channel& c = g_ch[n];
        if (kyonb && (!c.on || c.ended || c.stage == kRelease)) key_on(n);
        else if (!kyonb && c.on) {
            if (c.ended) c = Channel{};
            else c.stage = c.filter_stage = kRelease;
        }
    }
}

void take_samples(std::vector<int16_t>& block) {
    block.swap(g_out);
    g_out.clear();
}

uint32_t position(unsigned channel) { return g_ch[channel & 63u].index; }

bool finished(unsigned channel) {
    return g_ch[channel & 63u].on && g_ch[channel & 63u].ended;
}

// A driver streaming through a looping channel (MSR's music: CRI ADX into a
// ring in sound RAM) reads how far the channel has played here to know when
// to refill; without it the ring's first part plays over and over.
uint32_t monitor(uint32_t offset, unsigned size) {
    sync();
    Channel& c = g_ch[(reg(0x280C) >> 8) & 63u];
    uint32_t v = c.index & 0xFFFFu;
    if (offset < 0x2814) {
        // A sounding channel's envelope stage and attenuation (13 bits); one that is off, released and silent.
        v = c.on && !c.ended ? uint32_t{c.stage} << 13 | (c.attenuation >> kEnvShift) << 3 : (3u << 13 | 0x1FFFu);
        if (c.looped) v |= 0x8000u;
        // Acknowledge LP only when the read includes the byte carrying bit 15.
        if (size > 1 || (offset & 1u)) c.looped = false;
    }
    if (size == 1) return (v >> ((offset & 1u) * 8)) & 0xFFu;
    return v;
}

void cd_play(unsigned first, unsigned last, uint32_t repeats) {
    sync();
    const CdTrack* from = nullptr;
    const CdTrack* to = nullptr;
    if (!g_disc) rt::fatal("sound: CD audio needs the disc image (this run reads a folder)");
    const std::vector<CdTrack> tracks = g_disc->tracks();
    for (const auto& t : tracks) {
        if (t.number == first) from = &t;
        if (t.number == last) to = &t;
    }
    // A track the image hasn't, or has as data: the dump, not the game (a .cue missing its
    // audio tracks, or a converter that wrote them as data). Said so, with what to do.
    for (const auto& [number, track] : {std::pair{first, from}, std::pair{last, to}})
        if (!track || !track->audio)
            rt::fatal("sound: the game plays CD audio track %u, which the disc image %s: make the image again from the whole disc "
                      "(a .cue or .gdi with all its tracks beside it, or a .chd made from one)",
                      number, track ? "has as a data track" : "hasn't");
    if (last < first || from->start >= to->end || repeats > 15)
        rt::fatal("sound: CD play of tracks %u to %u, %u repeats", first, last, repeats);
    static const bool trace = std::getenv("QILIN_TRACE_SOUND") != nullptr;
    if (trace) std::fprintf(stderr, "sound: CD play of tracks %u to %u, %u repeats\n", first, last, repeats);
    g_cd.playing = true, g_cd.repeats = repeats, g_cd.frame = 0;
    g_cd.start = from->start + kFrameOffset, g_cd.end = to->end + kFrameOffset, g_cd.at = g_cd.start;
    g_cd.buffer.clear();
    g_cd.read_error_reported = false;
    cd_read_first();
}
void cd_pause() {
    sync();
    g_cd.playing = false;
}
void cd_resume() {
    sync();
    // Resumed before any play (as a pause menu's close can at start): nothing to resume, as the
    // drive does nothing then too. It stopped the game.
    if (g_cd.at == 0) {
        static bool said = false;
        if (!std::exchange(said, true)) rt::log("sound: CD audio resumed before any play: nothing to resume");
        return;
    }
    if (g_cd.at < g_cd.end) g_cd.playing = true;
}
CdState cd_state() {
    sync();
    return {g_cd.playing, g_cd.at, g_cd.at != 0 && g_cd.at == g_cd.end};
}

void set_volume(unsigned percent, bool muted) {
    if (g_device) g_device->set_volume(percent, muted);
}

void set_paused(bool paused) {
    if (g_device) g_device->set_paused(paused);
}

std::string g_device_name;  // set_device's
void set_device(std::string name) { g_device_name = std::move(name); }

void finish_capture() {
    const std::lock_guard guard(g_wav_mutex);
    if (!g_wav) return;
    std::vector<int16_t> tail;
    {
        auto held = lock();
        sync();
        take_samples(tail);
    }
    write_wav(tail);
    wav_header();  // (its sizes as they end)
    const int result = std::fclose(g_wav);
    g_wav = nullptr;
    g_capturing.store(false, std::memory_order_relaxed);
    if (result != 0) rt::fatal("QILIN_WAV: cannot close the capture");
}

void start() {
    // The sound starts now, not at guest time 0: the time before (MSR's intro
    // movie, played first) had no sound of the chip's, and rendering it all
    // at once held the mixer for a moment, only to cut it as too far ahead.
    {
        auto held = lock();
        g_rendered = samples_at(guest_ns(), kRate);
        block_dc(true);
    }
    const char* headless = std::getenv("QILIN_HEADLESS");
    if (!(headless && *headless && *headless != '0')) g_device = std::make_unique<qilin::host::AudioOut>(g_device_name, kRate);
    if (const std::string path = qilin::env_utf8("QILIN_WAV"); !path.empty()) {  // (any characters, on Windows too)
        g_wav = qilin::open_utf8(path, "wb");
        if (!g_wav) rt::fatal("QILIN_WAV: cannot write %s", path.c_str());
        wav_header();
        if (std::fflush(g_wav) != 0) rt::fatal("QILIN_WAV: cannot flush the WAV header");
        g_wav_header_due = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        g_capturing.store(true, std::memory_order_relaxed);
    }
    qilin::host::needed_thread([capture = g_wav != nullptr] {
        qilin::host::keep_crash_stack();  // (a crash here is reported, a used-up stack too)
        // The mixer wakes every 5 ms and does little: above the game's threads (on Windows the "Pro Audio"
        // class), so a busy machine doesn't keep it waiting past the 150 ms the chip's output may queue (its
        // sound was thrown away as stale: a gap), and woken by a precise timer, as Windows 11's 15.6 ms
        // sleeps (its timer resolution isn't raised for a minimised or hidden window) made each wake late.
        (void)qilin::host::set_audio_thread_priority(qilin::host::AudioThread::mixer);  // (refused: it runs on as it was)
        std::vector<int16_t> block;
        const char* stats_env = std::getenv("QILIN_SOUND_STATS");
        const bool stats_always = stats_env && *stats_env && *stats_env != '0';
        auto next_stats = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        uint64_t discarded = 0;
        constexpr auto kPeriod = std::chrono::milliseconds(5);
        auto wake = std::chrono::steady_clock::now();
        for (;;) {
            wake += kPeriod;
            // Far behind (the machine asleep, the process stopped): on from now, not a burst of catching up.
            if (const auto now = std::chrono::steady_clock::now(); now - wake > 10 * kPeriod) wake = now;
            qilin::host::sleep_precisely_until(wake);
            // Keep ownership of the capture until this block is written, so
            // shutdown cannot close the stream between mixing and writing.
            std::unique_lock capture_lock(g_wav_mutex, std::defer_lock);
            if (capture) capture_lock.lock();
            {
                auto held = lock();
                // The driver's work (the tick) can stop, as on the game's
                // thread (a message ring out of place): reported here, where
                // nothing above would catch it.
                try {
                    const uint64_t present = samples_at(guest_ns(), kRate), hold = g_hold_back.load(std::memory_order_relaxed);
                    sync_to(present > hold ? present - hold : 0);
                    if (g_tick) g_tick();
                } catch (const rt::Stop& s) {
                    for (std::FILE* out : {stderr, rt::log_file()}) {  // (and into the log file)
                        if (!out) continue;
                        std::fprintf(out, "(in the sound mixer's thread)\n");
                        rt::report(out, s, nullptr);
                    }
                    rt::end(3);
                }
                take_samples(block);
                discarded += std::exchange(g_discarded, uint64_t{0});
            }
            if (capture) {
                write_wav(block);
                capture_lock.unlock();
            }
            // A sound device that stopped asking for sound (unplugged): the system's default instead.
            if (g_device)
                if (const std::string note = g_device->keep_playing(); !note.empty()) rt::log("%s", note.c_str());
            // Every 10 s, in the log when the sound didn't flow evenly (ran dry or
            // was cut for being too far ahead), or always with QILIN_SOUND_STATS.
            if (const auto now = std::chrono::steady_clock::now(); now >= next_stats) {
                next_stats = now + std::chrono::seconds(10);
                if (discarded) {
                    rt::log("sound: discarded %.1f ms of stale mixer audio", double(discarded) * 1000.0 / kRate);
                    discarded = 0;
                }
                if (g_device) {
                    const auto s = g_device->take_stats();
                    if (s.empty || s.dropped || s.open_failures || s.recoveries || s.outage_ms > 0 || stats_always)
                        rt::log("sound: %u pushes, queued %.1f ms on average (most %.1f), speed %.4f; ran dry %u times in %u requests; "
                                "%u cuts (%.1f ms) for being ahead, %u open failures, %u recoveries, %.1f ms lost during outages",
                                s.pushes, s.average_ms, s.max_ms, s.ratio, s.empty, s.callbacks, s.dropped, s.dropped_ms,
                                s.open_failures, s.recoveries, s.outage_ms);
                }
            }
            if (block.empty()) continue;
            if (g_device) g_device->push(block.data(), block.size() / 2, kRate);
        }
    }).detach();
}

}  // namespace dreamcast::sound
