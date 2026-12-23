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
const uint8_t* g_ram = nullptr;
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

struct Channel {
    bool on = false, ended = false;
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
};
Channel g_ch[64];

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
        const int diff = ((2 * (n & 7) + 1) * c.step) >> 3;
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
    if (reg(n * 0x80u + 8) == 0) c.saved = true, c.saved_signal = c.signal, c.saved_step = c.step, c.saved_sample = c.now;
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
constexpr uint32_t kFrameOffset = 150, kFramesPerSector = 588, kReadAhead = 16;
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
        const uint32_t count = std::min(kReadAhead, end - sector);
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
    float left, right;
};
struct Stereo {
    float left, right;
};

void mix_cd(Stereo* out, size_t frames, const float (&left)[2], const float (&right)[2]) {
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
        }
        skip_cd(count);
        frames -= count;
        out += count;
    }
}

template <unsigned Format>
void mix_voice(const Voice& v, Stereo* out, size_t frames) {
    Channel& c = *v.channel;
    const auto lsa = v.lsa, lea = v.lea, step = v.step;
    const bool loop = v.loop;
    const float gain_l = v.left, gain_r = v.right;
    for (size_t i = 0; i < frames; ++i) {
        const float x = c.before + (c.now - c.before) * (static_cast<float>(c.phase) / kPhaseUnits);
        out[i].left += x * gain_l;
        out[i].right += x * gain_r;
        c.phase += step;
        while (c.phase >= kPhaseUnits) {
            c.phase -= kPhaseUnits;
            advance<Format>(c, lsa, lea, loop);
            if (c.ended) return;
        }
    }
}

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

void render(size_t samples, uint64_t skipped) {
    Voice live[64];
    unsigned count = 0;
    const uint32_t output = reg(0x2800);
    // MONO: the chip leaves out every pan (the channels' and the external inputs'), both sides alike.
    const bool mono = (output & 0x8000u) != 0;
    for (unsigned n = 0; n < 64; ++n) {
        Channel& c = g_ch[n];
        if (!c.on || c.ended) continue;
        const uint32_t base = n * 0x80u, pitch = reg(base + 0x18), levels = reg(base + 0x24);
        int oct = static_cast<int>((pitch >> 11) & 15u);
        if (oct >= 8) oct -= 16;
        float l, r;
        pan(mono ? 0u : levels & 0x1Fu, l, r);
        const float g = send_level((levels >> 8) & 15u) *
                        total_level((reg(base + 0x28) >> 8) & 0xFFu);
        const Voice voice{&c, reg(base + 8), reg(base + 12), (reg(base) & 0x200u) != 0,
                          (1024u + (pitch & 0x3FFu)) << (oct + 8), l * g, r * g};
        // A silent voice (ADPCM too: its skip decodes as the mix would, whole loop turns left out) isn't mixed.
        if (voice.left == 0.0f && voice.right == 0.0f) {
            skip_channel(c, voice.lsa, voice.lea, voice.loop, voice.step, skipped + samples);
            continue;
        }
        live[count++] = voice;
    }
    if (skipped) {
        for (unsigned k = 0; k < count; ++k) {
            const Voice& v = live[k];
            skip_channel(*v.channel, v.lsa, v.lea, v.loop, v.step, skipped);
        }
        skip_cd(skipped);
    }
    const size_t at = g_out.size();
    g_out.resize(at + samples * 2);
    if (!count && !g_cd.playing) return;

    float cd_l[2]{}, cd_r[2]{};
    bool mix_disc = false;
    if (g_cd.playing) {
        const uint32_t cd_levels[] = {reg(0x2040u), reg(0x2044u)};
        mix_disc = ((cd_levels[0] | cd_levels[1]) & 0xF00u) != 0;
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
    // DAC18B (bit 8) leaves two extra bits of mixer headroom: the sum is
    // scaled to the host's 16-bit range before the output limiter.
    const float master = send_level(output & 15u) * ((output & 0x100u) ? 0.25f : 1.0f);
    // Mix a block one voice at a time so its sample stream and decoder
    // state stay hot. Each sample still sums voices in channel order.
    constexpr size_t kBlockFrames = 128;
    Stereo mix[kBlockFrames];
    for (size_t first = 0; first < samples;) {
        const size_t frames = std::min(samples - first, kBlockFrames);
        std::fill_n(mix, frames, Stereo{});
        for (unsigned k = 0; k < count; ++k) {
            const Voice& voice = live[k];
            if (voice.channel->ended) continue;
            switch (voice.channel->format) {
            case 0: mix_voice<0>(voice, mix, frames); break;
            case 1: mix_voice<1>(voice, mix, frames); break;
            case 2: mix_voice<2>(voice, mix, frames); break;
            default: mix_voice<3>(voice, mix, frames); break;
            }
        }
        if (mix_disc && g_cd.playing) mix_cd(mix, frames, cd_l, cd_r);
        int16_t* out = g_out.data() + at + first * 2;
        for (size_t i = 0; i < frames; ++i) {
            float left = mix[i].left * master, right = mix[i].right * master;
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
    std::fpos_t end;
    if (std::fgetpos(g_wav, &end) != 0) rt::fatal("QILIN_WAV: cannot record the stream position");
    wav_header();
    if (std::fsetpos(g_wav, &end) != 0 || std::fflush(g_wav) != 0)
        rt::fatal("QILIN_WAV: cannot flush the capture");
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

void attach(const uint8_t* registers, const uint8_t* ram, const CdAudio* disc) {
    if (disc != g_disc) {
        if (g_cd.reading.valid()) g_cd.reading.wait();
        g_cd = Cd{};
    }
    g_regs = registers, g_ram = ram, g_disc = disc;
}

void set_tick(void (*tick)()) { g_tick = tick; }

void sync() {
    if (!g_regs) return;
    const uint64_t target = samples_at(guest_ns(), kRate);
    if (target <= g_rendered) return;
    const uint64_t elapsed = target - g_rendered;
    const auto frames = static_cast<size_t>(std::min<uint64_t>(elapsed, kMaxPendingFrames));
    const size_t queued = g_out.size() / 2;
    const size_t discard = queued > kMaxPendingFrames - frames ? queued - (kMaxPendingFrames - frames) : 0;
    if (discard) g_out.erase(g_out.begin(), g_out.begin() + static_cast<std::ptrdiff_t>(discard * 2));
    const uint64_t skipped = elapsed - frames;
    g_discarded += discard + skipped;
    render(frames, skipped);
    g_rendered = target;
}

void key_execute() {
    for (unsigned n = 0; n < 64; ++n) {
        const bool kyonb = reg(n * 0x80u) & 0x4000u;
        // A channel that played to its end is off for the chip (released), so a key on starts it
        // again; before, only a key off first let it play once more.
        if (kyonb && (!g_ch[n].on || g_ch[n].ended)) key_on(n);
        else if (!kyonb && g_ch[n].on) g_ch[n] = Channel{};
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
        // A sounding channel is at full level. A silent one is released.
        v = c.on && !c.ended ? 0u : (3u << 13 | 0x1FFFu);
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
    const int result = std::fclose(g_wav);
    g_wav = nullptr;
    if (result != 0) rt::fatal("QILIN_WAV: cannot close the capture");
}

void start() {
    // The sound starts now, not at guest time 0: the time before (MSR's intro
    // movie, played first) had no sound of the chip's, and rendering it all
    // at once held the mixer for a moment, only to cut it as too far ahead.
    {
        auto held = lock();
        g_rendered = samples_at(guest_ns(), kRate);
    }
    const char* headless = std::getenv("QILIN_HEADLESS");
    if (!(headless && *headless && *headless != '0')) g_device = std::make_unique<qilin::host::AudioOut>(g_device_name, kRate);
    if (const std::string path = qilin::env_utf8("QILIN_WAV"); !path.empty()) {  // (any characters, on Windows too)
        g_wav = qilin::open_utf8(path, "wb");
        if (!g_wav) rt::fatal("QILIN_WAV: cannot write %s", path.c_str());
        wav_header();
        if (std::fflush(g_wav) != 0) rt::fatal("QILIN_WAV: cannot flush the WAV header");
    }
    std::thread([capture = g_wav != nullptr] {
        qilin::host::keep_crash_stack();  // (a crash here is reported, a used-up stack too)
        std::vector<int16_t> block;
        const char* stats_env = std::getenv("QILIN_SOUND_STATS");
        const bool stats_always = stats_env && *stats_env && *stats_env != '0';
        auto next_stats = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        uint64_t discarded = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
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
                    sync();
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
