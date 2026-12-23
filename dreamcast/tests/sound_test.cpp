// The sound chip's channels as sound.cpp mixes them, by guest time this test
// sets: 16- and 8-bit PCM at the chip's pitch, a sound without a loop ending,
// Yamaha ADPCM against the data sheet's decoder, a loop going back to the
// decoder's state at its start, long-stream ADPCM carrying on through it, the
// MONO bit, pan and levels, and the monitor's loop flag.
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "qilin/host/audio.hpp"
#include "sound.hpp"
#include "system.hpp"

namespace {

uint64_t g_now_ns = 0;
uint64_t g_samples = 0;  // the guest's sample clock, at kRate
uint8_t g_regs[0x10000];
uint8_t g_ram[2u << 20];

bool expect(bool condition, const char* what) {
    if (!condition) std::fprintf(stderr, "sound_test: %s\n", what);
    return condition;
}

void word(uint32_t offset, uint32_t value) { std::memcpy(g_regs + offset, &value, 4); }
void channel_word(unsigned channel, unsigned w, uint32_t value) { word(channel * 0x80u + 4 * w, value); }

// Guest time at `samples` exactly (the first nanosecond of that sample).
void advance(uint64_t frames) {
    g_samples += frames;
    g_now_ns = (g_samples * 1'000'000'000ull + dreamcast::sound::kRate - 1) / dreamcast::sound::kRate;
}

std::vector<int16_t> play(uint64_t frames) {
    std::vector<int16_t> out;
    auto held = dreamcast::sound::lock();
    advance(frames);
    dreamcast::sound::sync();
    dreamcast::sound::take_samples(out);
    return out;
}

// A channel set up: start address, format (PCMS), loop, its points, pitch, and levels.
struct Voice {
    uint32_t address = 0x1000;
    unsigned format = 0;
    bool loop = false;
    uint32_t lsa = 0, lea = 0;
    unsigned octave = 0, fns = 0;
    unsigned disdl = 15, dipan = 0, tl = 0;
};
void set_up(unsigned channel, const Voice& v) {
    for (unsigned w = 0; w < 32; ++w) channel_word(channel, w, 0);
    channel_word(channel, 0, (v.loop ? 0x200u : 0u) | v.format << 7 | ((v.address >> 16) & 0x7Fu));
    channel_word(channel, 1, v.address & 0xFFFFu);
    channel_word(channel, 2, v.lsa);
    channel_word(channel, 3, v.lea);
    channel_word(channel, 6, (v.octave & 15u) << 11 | (v.fns & 0x3FFu));
    channel_word(channel, 9, v.disdl << 8 | v.dipan);
    channel_word(channel, 10, v.tl << 8);
}
void key(unsigned channel, bool on) {
    auto held = dreamcast::sound::lock();
    dreamcast::sound::sync();
    uint32_t w0;
    std::memcpy(&w0, g_regs + channel * 0x80u, 4);
    channel_word(channel, 0, on ? (w0 | 0x4000u) : (w0 & ~0x4000u));
    dreamcast::sound::key_execute();
}

// The ADPCM of Yamaha's YMZ280B data sheet, written out again on its own.
struct Adpcm {
    int signal = 0, step = 127;
    int next(int nibble) {
        static constexpr int scale[8] = {230, 230, 230, 230, 307, 409, 512, 614};
        const int diff = ((2 * (nibble & 7) + 1) * step) / 8;
        signal = std::clamp(signal + ((nibble & 8) ? -diff : diff), -32768, 32767);
        step = std::clamp(step * scale[nibble & 7] / 256, 127, 24576);
        return signal;
    }
};

}  // namespace

// The guest's clock, as this test sets it.
namespace dreamcast {
uint64_t guest_ns() { return g_now_ns; }
}  // namespace dreamcast

// What sound.cpp needs of the runtime and the host. Nothing here opens a device: QILIN_HEADLESS.
namespace qilin::rt {
void log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}
void fatal(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
    std::exit(70);
}
void end(int code) { std::exit(code); }
void report(std::FILE*, const Stop&, const Context*) {}
std::FILE* log_file() { return nullptr; }
}  // namespace qilin::rt

namespace qilin::host {
AudioOut::AudioOut(std::string, unsigned rate) : paced_rate_(rate), requested_rate_(rate) { std::abort(); }
AudioOut::~AudioOut() = default;
void AudioOut::push(const int16_t*, size_t, unsigned) {}
void AudioOut::set_volume(unsigned, bool) {}
void AudioOut::set_paused(bool) {}
std::string AudioOut::keep_playing() { return {}; }
AudioOut::Stats AudioOut::take_stats() { return {}; }
}  // namespace qilin::host

int main() {
    namespace sound = dreamcast::sound;
    sound::attach(g_regs, g_ram, nullptr);
    word(0x2800, 0xFu);  // the master volume at full
    bool passed = true;

    // 16-bit PCM at 44.1 kHz (octave 0, FNS 0): the samples as they are, one behind (the
    // interpolation's), and nothing once a sound without a loop has passed its end.
    const int16_t pcm[8] = {1000, -2000, 3000, -4000, 5000, -6000, 7000, -8000};
    std::memcpy(g_ram + 0x1000, pcm, sizeof pcm);
    set_up(0, [] { Voice v; v.lea = 8; return v; }());
    key(0, true);
    {
        const auto out = play(16);
        passed &= expect(out.size() == 32, "16 frames are rendered as 16 stereo pairs");
        bool same = out[0] == pcm[0] && out[1] == pcm[0];
        for (unsigned k = 1; k < 8; ++k) same = same && out[2 * k] == pcm[k - 1] && out[2 * k + 1] == pcm[k - 1];
        passed &= expect(same, "16-bit PCM plays its samples unchanged at octave 0, centred, at full level");
        bool silent = true;
        for (unsigned k = 8; k < 16; ++k) silent = silent && out[2 * k] == 0 && out[2 * k + 1] == 0;
        passed &= expect(silent, "a sound without a loop is silent after its end");
        passed &= expect(sound::finished(0), "a sound without a loop has finished at its end");
    }
    key(0, false);
    passed &= expect(!sound::finished(0), "a key off releases the channel");

    // An octave up plays it twice as fast: the end comes in half the frames.
    set_up(0, [] { Voice v; v.lea = 8; v.octave = 1; return v; }());
    key(0, true);
    {
        const auto out = play(8);
        passed &= expect(out[2 * 1] == pcm[1] && out[2 * 2] == pcm[3] && out[2 * 3] == pcm[5], "octave 1 takes every other sample");
        passed &= expect(sound::finished(0) && out[2 * 7] == 0, "octave 1 reaches the end in half the time");
    }
    key(0, false);

    // 8-bit PCM is the high byte of a 16-bit sample.
    const int8_t pcm8[4] = {10, -20, 30, -40};
    std::memcpy(g_ram + 0x2000, pcm8, sizeof pcm8);
    set_up(1, [] { Voice v; v.address = 0x2000; v.format = 1; v.lea = 4; return v; }());
    key(1, true);
    {
        const auto out = play(4);
        passed &= expect(out[0] == 10 * 256 && out[2 * 2] == -20 * 256 && out[2 * 3] == 30 * 256, "8-bit PCM plays as the high byte");
    }
    key(1, false);

    // Pan and levels: DIPAN 0x1F leaves the right side out, 0x0F the left; DISDL 0 is silent.
    set_up(2, [] { Voice v; v.lea = 8; v.dipan = 0x1F; return v; }());
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(out[2] == pcm[0] && out[3] == 0, "DIPAN with bit 4 and 15 sends the sound to the left only");
    }
    key(2, false);
    set_up(2, [] { Voice v; v.lea = 8; v.dipan = 0x0F; return v; }());
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(out[2] == 0 && out[3] == pcm[0], "DIPAN 15 without bit 4 sends the sound to the right only");
    }
    key(2, false);
    // MONO (0x2800 bit 15): the pan is left out, both sides alike.
    word(0x2800, 0x800Fu);
    set_up(2, [] { Voice v; v.lea = 8; v.dipan = 0x1F; return v; }());
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(out[2] == pcm[0] && out[3] == pcm[0], "MONO plays a panned channel on both sides");
    }
    key(2, false);
    word(0x2800, 0xFu);
    set_up(2, [] { Voice v; v.lea = 8; v.disdl = 0; return v; }());
    key(2, true);
    {
        const auto out = play(4);
        passed &= expect(std::all_of(out.begin(), out.end(), [](int16_t s) { return s == 0; }), "DISDL 0 is silent");
        passed &= expect(sound::position(2) == 4, "a silent channel still plays on (its position advances)");
    }
    key(2, false);
    set_up(2, [] { Voice v; v.lea = 8; v.tl = 0x20; return v; }());  // 32 steps of 0.375 dB: 12 dB down
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(std::abs(out[2] - 251) <= 1, "TL attenuates 0.375 dB a step");
    }
    key(2, false);

    // ADPCM: 16 samples alternating +4 and -4, as the data sheet decodes them.
    constexpr uint32_t kAdpcm = 0x3000;
    std::memset(g_ram + kAdpcm, 0xC4, 8);  // low nibble first: 4, then C
    std::vector<int> turn;
    {
        Adpcm d;
        for (unsigned i = 0; i < 16; ++i) turn.push_back(d.next((i & 1) ? 0xC : 0x4));
    }
    set_up(3, [] { Voice v; v.address = kAdpcm; v.format = 2; v.lea = 16; return v; }());
    key(3, true);
    {
        const auto out = play(16);
        bool same = true;
        for (unsigned k = 1; k < 16; ++k) same = same && out[2 * k] == std::clamp(turn[k - 1], -32768, 32767);
        passed &= expect(same, "4-bit ADPCM decodes as Yamaha's data sheet has it");
    }
    key(3, false);
    // Looped from its start: each turn goes back to the decoder's state there, so it repeats.
    set_up(3, [] { Voice v; v.address = kAdpcm; v.format = 2; v.loop = true; v.lsa = 0; v.lea = 16; return v; }());
    key(3, true);
    {
        const auto out = play(48);
        bool repeats = true;
        for (unsigned k = 2; k < 16; ++k) repeats = repeats && out[2 * k] == out[2 * (k + 16)] && out[2 * k] == out[2 * (k + 32)];
        passed &= expect(repeats, "an ADPCM loop starts each turn from the decoder's state at its start");
        passed &= expect(!sound::finished(3), "a loop doesn't end");
    }
    key(3, false);
    // Long-stream ADPCM (PCMS 3): the decoder carries on through the loop, for a ring the
    // driver refills. It stopped the game.
    set_up(3, [] { Voice v; v.address = kAdpcm; v.format = 3; v.loop = true; v.lsa = 0; v.lea = 16; return v; }());
    key(3, true);
    {
        const auto out = play(32);
        Adpcm d;
        bool continues = true;
        for (unsigned k = 1; k < 32; ++k) {
            const int expected = d.next(((k - 1) & 1) ? 0xC : 0x4);
            // (the output's limiter bends samples above 24576; compare below it)
            if (std::abs(expected) < 24000) continues = continues && out[2 * k] == expected;
        }
        passed &= expect(continues, "long-stream ADPCM decodes through the loop without going back");
        passed &= expect(!sound::finished(3), "long-stream ADPCM plays on");
    }

    // The monitor: channel 3's loop flag (0x2810 bit 15) set at a wrap, cleared by reading it.
    {
        auto held = sound::lock();
        word(0x280C, 3u << 8);
        const uint32_t first = sound::monitor(0x2810, 2), second = sound::monitor(0x2810, 2);
        passed &= expect((first & 0x8000u) && !(second & 0x8000u), "the monitor's LP flag is set by a loop and cleared by its read");
        passed &= expect((first & 0x1FFFu) == 0, "a sounding channel's envelope reads as full level");
    }
    key(3, false);

    return passed ? 0 : 1;
}
