// The sound chip's channels as sound.cpp mixes them, by guest time this test
// sets: 16- and 8-bit PCM at the chip's pitch, a sound without a loop ending,
// Yamaha ADPCM against the data sheet's decoder, a loop going back to the
// decoder's state at its start, long-stream ADPCM carrying on through it, the
// MONO bit, pan and levels, and the monitor's loop flag; the amplitude
// envelope (attack, decays, release, key-rate scaling, LPSLNK, the monitor's
// stage and level), the filter and its envelope, the LFO's level and the effects DSP (sends, coefficients, TEMP's ring,
// the memory ring's float words, the effect mixer's level and pan); ADPCM's 15-bit difference and the output's DC blocking;
// a thread's access time (sync_to); CD audio from a drive that is asleep for 3 seconds: at a track's
// start, in its middle, at its loop, at a change of track, at the disc's end, and stopped during a read.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cd_audio.hpp"
#include "cd_stream.hpp"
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
    uint32_t envelope = 0x1F, release = 0x1F;  // words 4 and 5: AR 31 (at once), RR 31
    uint32_t sends = 0;                        // word 8: IMXL, ISEL
    uint32_t filter = 0x20;                    // word 10's low byte: LPOFF (the filter off), Q
    std::array<uint32_t, 5> flv{};             // words 11-15: the filter's values
    uint32_t filter_rates[2]{};                // words 16 and 17: FAR, FD1R; FD2R, FRR
};
void set_up(unsigned channel, const Voice& v) {
    for (unsigned w = 0; w < 32; ++w) channel_word(channel, w, 0);
    channel_word(channel, 0, (v.loop ? 0x200u : 0u) | v.format << 7 | ((v.address >> 16) & 0x7Fu));
    channel_word(channel, 1, v.address & 0xFFFFu);
    channel_word(channel, 2, v.lsa);
    channel_word(channel, 3, v.lea);
    channel_word(channel, 4, v.envelope);
    channel_word(channel, 5, v.release);
    channel_word(channel, 6, (v.octave & 15u) << 11 | (v.fns & 0x3FFu));
    channel_word(channel, 8, v.sends);
    channel_word(channel, 9, v.disdl << 8 | v.dipan);
    channel_word(channel, 10, v.tl << 8 | v.filter);
    for (unsigned k = 0; k < 5; ++k) channel_word(channel, 11 + k, v.flv[k]);
    channel_word(channel, 16, v.filter_rates[0]);
    channel_word(channel, 17, v.filter_rates[1]);
}
void key(unsigned channel, bool on);
// Key off and let the release (RR 31: under 4 ms) end, so the next test hears only its own channel.
void stop(unsigned channel) {
    key(channel, false);
    play(400);
    key(channel, false);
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

// A disc of two audio tracks whose samples say where they are from, in a drive that can fall asleep: a
// read then takes until it is woken, or 3 seconds.
constexpr uint32_t kFirstTrack = 1000, kSecondTrack = 1600, kDiscEnd = 2200, kDamaged = 1500;  // 8 seconds each
struct Drive {
    std::mutex mutex;
    std::condition_variable woken;
    bool asleep = false;
    bool gone = false;   // unplugged: every read fails at once
    unsigned reads = 0;  // begun
    void sleep() {
        const std::lock_guard held(mutex);
        asleep = true;
    }
    void wake() {
        {
            const std::lock_guard held(mutex);
            asleep = false;
        }
        woken.notify_all();
    }
    void unplug(bool out) {
        const std::lock_guard held(mutex);
        gone = out;
    }
    unsigned begun() {
        const std::lock_guard held(mutex);
        return reads;
    }
    // Until it has nothing more to read.
    void settle() {
        for (unsigned before = ~0u;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            const std::lock_guard held(mutex);
            if (reads == before) return;
            before = reads;
        }
    }
} g_drive;
int16_t disc_left(uint32_t sector) { return static_cast<int16_t>(sector * 3); }
int16_t disc_right(uint32_t frame) { return static_cast<int16_t>(frame + 1); }
struct Disc final : dreamcast::CdAudio {
    struct Reader final : dreamcast::CdAudioReader {
        std::expected<void, std::string> read(uint32_t sector, uint32_t count, std::vector<int16_t>& out) override {
            std::unique_lock held(g_drive.mutex);
            ++g_drive.reads;
            g_drive.woken.wait_for(held, std::chrono::seconds(3), [] { return !g_drive.asleep; });
            if (g_drive.gone) return std::unexpected("no such drive");
            if (sector < kFirstTrack || sector + count > kDiscEnd) return std::unexpected("outside the disc");
            if (sector <= kDamaged && kDamaged < sector + count) return std::unexpected("a damaged sector");
            out.clear();
            for (uint32_t s = sector; s < sector + count; ++s)
                for (uint32_t k = 0; k < 588; ++k) out.push_back(disc_left(s)), out.push_back(disc_right(k));
            return {};
        }
    };
    std::vector<dreamcast::CdTrack> tracks() const override {
        return {{1, false, 0, 500}, {2, true, kFirstTrack, kSecondTrack}, {3, true, kSecondTrack, kDiscEnd}};
    }
    std::unique_ptr<dreamcast::CdAudioReader> reader() const override { return std::make_unique<Reader>(); }
};

// What comes out over some seconds, against what the play from sector `start` (up to `end`, then again from
// the start) should give there, with an effect of one level on both sides all the time.
struct Heard {
    uint64_t music = 0, silent = 0, wrong = 0;
    uint64_t first_silent = UINT64_MAX;  // frames into this listening
    bool place = true;                   // the guest's view of the play, at every step
    double longest = 0;                  // seconds a step held the caller
};
struct Listener {
    uint32_t start, end;
    bool repeats;
    int effect;
    uint64_t played = 0;  // frames since the play began
    Heard listen(double seconds) {
        Heard h;
        const uint64_t length = uint64_t{end - start} * 588;
        for (uint64_t left = static_cast<uint64_t>(seconds * dreamcast::sound::kRate), done = 0; left;) {
            const uint64_t step = std::min<uint64_t>(left, 441);
            const auto began = std::chrono::steady_clock::now();
            const std::vector<int16_t> out = play(step);
            h.longest = std::max(h.longest, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
            for (uint64_t k = 0; k < step; ++k, ++played, ++done) {
                const bool on = repeats || played < length;
                const auto sector = static_cast<uint32_t>(start + played % length / 588), frame = static_cast<uint32_t>(played % length % 588);
                const int l = out[2 * k] - effect, r = out[2 * k + 1] - effect;
                if (on && sector != kDamaged && l == disc_left(sector) && r == disc_right(frame)) ++h.music;
                else if (l == 0 && r == 0) {
                    if (on) ++h.silent, h.first_silent = std::min(h.first_silent, done);
                } else ++h.wrong;
            }
            const auto held = dreamcast::sound::lock();
            const auto state = dreamcast::sound::cd_state();
            const bool on = repeats || played < length;
            h.place = h.place && state.playing == on && state.completed == !on &&
                      state.at == 150 + (on ? static_cast<uint32_t>(start + played % length / 588) : end);
            left -= step;
        }
        return h;
    }
};

// Two short tracks played as one, then the first alone: the block over their border ends with the play.
bool cd_end_test() {
    struct Short final : dreamcast::CdAudio {
        std::vector<dreamcast::CdTrack> tracks() const override { return {{2, true, 1000, 1020}, {3, true, 1020, 1100}}; }
        std::unique_ptr<dreamcast::CdAudioReader> reader() const override { return std::make_unique<Disc::Reader>(); }
    };
    static const Short disc;
    dreamcast::CdStream stream(disc, [](uint32_t, const char*) {});
    uint32_t sectors = 0;
    bool passed = expect(stream.wait({1000, 1100, 0, 1016}, sectors) != nullptr && sectors == 16, "a play of two tracks: a block over their border");
    const int16_t* const alone = stream.wait({1000, 1020, 0, 1016}, sectors);
    passed &= expect(alone && *alone == disc_left(1016) && sectors == 4, "the first track alone: nothing of the next");
    return passed;
}

// The drive lost while a track loops, and back: the music is there again within the second, the track's
// beginning with it at the next repeat, without a new play. What is really damaged stays silent, by itself.
bool cd_lost_test() {
    static const Disc disc;
    constexpr dreamcast::CdStream::Play kLoop{kFirstTrack, kSecondTrack, 15, 0};
    const auto place = [&](uint32_t at) { auto p = kLoop; p.at = at; return p; };
    g_drive.unplug(true);
    dreamcast::CdStream stream(disc, [](uint32_t, const char*) {});
    uint32_t sectors = 0;
    stream.begin(place(kFirstTrack));
    const auto music = [&](uint32_t at) {
        const int16_t* const samples = stream.find(place(at), sectors);
        return samples && *samples == disc_left(at);
    };
    bool passed = expect(!stream.wait(place(kFirstTrack), sectors)[0] && !stream.wait(place(kFirstTrack + 64), sectors)[0], "the drive gone: silence");
    g_drive.settle();
    // Nobody plays: a drive that is gone isn't asked without end.
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    const unsigned still = g_drive.begun();
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    passed &= expect(g_drive.begun() == still, "no play: the drive is left alone");
    // It plays on: a little asking only.
    for (int k = 0; k < 12; ++k) (void)music(kFirstTrack + 64), std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const unsigned asked = g_drive.begun() - still;
    passed &= expect(asked >= 1 && asked <= 6, "the drive gone, a play on: it is asked now and then");
    g_drive.unplug(false);
    const auto back = std::chrono::steady_clock::now();
    bool heard = false;
    while (!heard && std::chrono::steady_clock::now() - back < std::chrono::seconds(3)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        heard = music(kFirstTrack + 64);
    }
    passed &= expect(heard, "the drive back: the music too, in the same play");
    g_drive.settle();
    bool all = true;
    for (uint32_t at = kFirstTrack; at < kFirstTrack + 6 * 16; at += 16) all = all && music(at);
    passed &= expect(all, "the drive back: the track's beginning is there for the next repeat");
    const int16_t* const beside = stream.wait(place(kDamaged - 1), sectors);
    passed &= expect(beside[0] == disc_left(kDamaged - 1) && beside[2 * 588] == 0 && beside[4 * 588] == disc_left(kDamaged + 1), "a damaged sector is silent by itself");
    return passed;
}

bool cd_test() {
    namespace sound = dreamcast::sound;
    bool passed = true;
    static const Disc disc;
    {
        auto held = sound::lock();
        sound::attach(g_regs, g_ram, &disc);
    }
    word(0x2040, 0xF1F), word(0x2044, 0xF0F);  // the disc's left to the left, its right to the right, at full level
    // An effect that goes on through it all: a loop of one level.
    constexpr int kEffect = 1500;
    for (unsigned k = 0; k < 8; ++k) {
        const int16_t level = kEffect;
        std::memcpy(g_ram + 0xA000 + 2 * k, &level, 2);
    }
    set_up(30, [] { Voice v; v.address = 0xA000; v.loop = true; v.lea = 8; return v; }());
    key(30, true);
    play(100);

    const auto start = [&](unsigned track, uint32_t repeats) {
        auto held = sound::lock();
        sound::cd_play(track, track, repeats);
        return Listener{track == 2 ? kFirstTrack : kSecondTrack, track == 2 ? kSecondTrack : kDiscEnd, repeats != 0, kEffect};
    };
    const auto frames = [](double seconds) { return static_cast<uint64_t>(seconds * sound::kRate); };
    const auto sound_goes_on = [&](const Heard& h, const char* where) {
        const std::string at = where;
        passed &= expect(h.wrong == 0, (at + ": the music is its own samples at their place, or silence, and the effect goes on").c_str());
        passed &= expect(h.place, (at + ": the guest sees the play where the console has it").c_str());
        passed &= expect(h.longest < 0.5, (at + ": the mixer never waits for the drive").c_str());
    };

    // The drive is asleep when a track starts: its first second is there already, then the music is silent
    // until the drive has woken, and goes on at its place.
    g_drive.settle();
    g_drive.sleep();
    Listener music = start(2, 15);
    Heard h = music.listen(3);
    sound_goes_on(h, "asleep at a track's start");
    passed &= expect(h.first_silent >= frames(1.2) && h.silent > frames(1), "asleep at a track's start: over a second of it plays all the same");
    g_drive.wake();
    g_drive.settle();
    h = music.listen(0.5);
    passed &= expect(h.silent == 0 && h.wrong == 0, "the drive awake: the music goes on at the right place");

    // In the middle: 3 seconds are bridged (but for the one sector that can't be read).
    g_drive.settle();
    g_drive.sleep();
    h = music.listen(3);
    sound_goes_on(h, "asleep in the middle");
    passed &= expect(h.silent == 0, "asleep in the middle: 3 seconds are bridged");
    g_drive.wake();
    g_drive.settle();
    h = music.listen(0.6);
    passed &= expect(h.silent == 588 && h.wrong == 0, "a sector that can't be read is silent, and nothing beside it");

    // At the loop.
    g_drive.settle();
    g_drive.sleep();
    h = music.listen(3);
    sound_goes_on(h, "asleep at the loop");
    passed &= expect(h.silent == 0 && music.played > uint64_t{600} * 588, "asleep at the loop: 3 seconds over it are bridged");

    // A change of track, the drive still asleep, then the disc's end.
    music = start(3, 0);
    h = music.listen(1.2);
    sound_goes_on(h, "asleep at a change of track");
    passed &= expect(h.silent == 0, "asleep at a change of track: the new one starts at once");
    g_drive.wake();
    g_drive.settle();
    h = music.listen(4.5);  // (played faster than a drive is ever asked for it: only the place counts here)
    passed &= expect(h.wrong == 0 && h.place, "the track plays on");
    g_drive.settle();
    g_drive.sleep();
    h = music.listen(3);
    sound_goes_on(h, "asleep at the end of the disc");
    passed &= expect(h.silent == 0 && music.played > uint64_t{600} * 588, "asleep at the end of the disc: the last seconds are bridged, and it ends in time");

    // Stopped during a read, and on again.
    music = start(2, 0);
    h = music.listen(2);
    {
        const auto began = std::chrono::steady_clock::now();
        auto held = sound::lock();
        sound::cd_pause();
        const auto state = sound::cd_state();
        passed &= expect(!state.playing && !state.completed && state.at == 150 + kFirstTrack + 150, "stopped during a read: the place stays");
        passed &= expect(std::chrono::steady_clock::now() - began < std::chrono::milliseconds(500), "a stop doesn't wait for the read");
    }
    {
        const auto out = play(2000);
        passed &= expect(std::ranges::all_of(out, [](int16_t s) { return s == kEffect; }), "stopped: the effect alone");
    }
    g_drive.wake();
    g_drive.settle();
    {
        auto held = sound::lock();
        sound::cd_resume();
    }
    h = music.listen(1);
    passed &= expect(h.silent == 0 && h.wrong == 0 && h.place, "on again: from where it was stopped");
    {
        auto held = sound::lock();
        sound::cd_pause();
        sound::attach(g_regs, g_ram, nullptr);
    }
    stop(30);
    word(0x2040, 0), word(0x2044, 0);
    return passed;
}

}  // namespace

// The guest's clock, as this test sets it.
namespace dreamcast {
uint64_t guest_ns() { return g_now_ns; }
bool exact_time() { return false; }
bool guest_clock_paused() { return false; }
void add_exact_step(void (*)()) {}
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
void AudioOut::set_shape(const AudioShape&) {}
void AudioOut::set_paused(bool) {}
void AudioOut::choose_device(const std::string&) {}
std::string AudioOut::keep_playing() { return {}; }
AudioOut::Stats AudioOut::take_stats() { return {}; }
bool set_audio_thread_priority(AudioThread) { return true; }
void sleep_precisely_until(std::chrono::steady_clock::time_point when) { std::this_thread::sleep_until(when); }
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
    stop(0);

    // 8-bit PCM is the high byte of a 16-bit sample.
    const int8_t pcm8[4] = {10, -20, 30, -40};
    std::memcpy(g_ram + 0x2000, pcm8, sizeof pcm8);
    set_up(1, [] { Voice v; v.address = 0x2000; v.format = 1; v.lea = 4; return v; }());
    key(1, true);
    {
        const auto out = play(4);
        passed &= expect(out[0] == 10 * 256 && out[2 * 2] == -20 * 256 && out[2 * 3] == 30 * 256, "8-bit PCM plays as the high byte");
    }
    stop(1);

    // Pan and levels: DIPAN 0x1F leaves the right side out, 0x0F the left; DISDL 0 is silent.
    set_up(2, [] { Voice v; v.lea = 8; v.dipan = 0x1F; return v; }());
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(out[2] == pcm[0] && out[3] == 0, "DIPAN with bit 4 and 15 sends the sound to the left only");
    }
    stop(2);
    set_up(2, [] { Voice v; v.lea = 8; v.dipan = 0x0F; return v; }());
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(out[2] == 0 && out[3] == pcm[0], "DIPAN 15 without bit 4 sends the sound to the right only");
    }
    stop(2);
    // MONO (0x2800 bit 15): the pan is left out, both sides alike.
    word(0x2800, 0x800Fu);
    set_up(2, [] { Voice v; v.lea = 8; v.dipan = 0x1F; return v; }());
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(out[2] == pcm[0] && out[3] == pcm[0], "MONO plays a panned channel on both sides");
    }
    stop(2);
    // DAC18B (0x2800 bit 8) picks the digital output's format for an 18-bit DAC: the level stays.
    word(0x2800, 0x10Fu);
    set_up(2, [] { Voice v; v.lea = 8; return v; }());
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(out[2] == pcm[0] && out[3] == pcm[0], "DAC18B leaves the output's level as it is");
    }
    stop(2);
    word(0x2800, 0xFu);
    set_up(2, [] { Voice v; v.lea = 8; v.disdl = 0; return v; }());
    key(2, true);
    {
        const auto out = play(4);
        passed &= expect(std::all_of(out.begin(), out.end(), [](int16_t s) { return s == 0; }), "DISDL 0 is silent");
        passed &= expect(sound::position(2) == 4, "a silent channel still plays on (its position advances)");
    }
    stop(2);
    set_up(2, [] { Voice v; v.lea = 8; v.tl = 0x20; return v; }());  // 32 steps of 0.375 dB: 12 dB down
    key(2, true);
    {
        const auto out = play(2);
        passed &= expect(std::abs(out[2] - 251) <= 1, "TL attenuates 0.375 dB a step");
    }
    stop(2);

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
    stop(3);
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
    stop(3);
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
    stop(3);

    // ---- the amplitude envelope, on a steady sample (a loop of 8000s).
    constexpr uint32_t kSteady = 0x8000;
    for (unsigned k = 0; k < 16; ++k) {
        const int16_t s = 8000;
        std::memcpy(g_ram + kSteady + 2 * k, &s, 2);
    }
    const auto steady = [](uint32_t envelope, uint32_t release, unsigned octave = 0) {
        Voice v;
        v.address = kSteady, v.loop = true, v.lsa = 0, v.lea = 16, v.envelope = envelope, v.release = release, v.octave = octave;
        return v;
    };
    const auto status = [](unsigned channel) {
        auto held = dreamcast::sound::lock();
        word(0x280C, channel << 8);
        return dreamcast::sound::monitor(0x2810, 2) & 0x7FFFu;  // (without the loop flag)
    };
    // AR 20 with KRS 15 (no scaling) is rate 40: an attack of about 11.7 ms (516 samples), linear in dB.
    set_up(4, steady(20, 15u << 10 | 0x1F));
    key(4, true);
    {
        passed &= expect((status(4) >> 13) == 0 && (status(4) & 0x1FFFu) > 0x1F00u, "a key on starts the attack from silence");
        const auto out = play(700);
        passed &= expect(out[2 * 10] < 100, "an attack starts silent");
        passed &= expect(out[2 * 300] > out[2 * 200] && out[2 * 200] > out[2 * 100], "an attack rises");
        passed &= expect(out[2 * 400] < 4000 && out[2 * 400] > 100, "an attack rises in decibels, not in amplitude");
        passed &= expect(out[2 * 650] == 8000, "an attack of 11.7 ms is at full level after 650 samples");
        passed &= expect((status(4) >> 13) != 0, "the monitor's stage leaves the attack at full level");
    }
    // The key off releases at RR: RR 20 (rate 40, 171 ms for 96 dB) fades over thousands of samples, then the channel is off.
    channel_word(4, 5, 15u << 10 | 20u);
    key(4, false);
    {
        passed &= expect((status(4) >> 13) == 3 && !sound::finished(4), "a key off releases, still sounding");
        const auto out = play(2000);
        passed &= expect(out[2 * 100] > 4000 && out[2 * 1000] < out[2 * 100] && out[2 * 1000] > 0, "a release fades");
        play(8000);
        passed &= expect(sound::finished(4) && status(4) == 0x7FFFu, "a release that reached silence leaves the channel off");
    }
    key(4, false);
    // A key on during a release starts over; a release from full with RR 31 (3.6 ms) is short but not a click.
    set_up(4, steady(0x1F, 15u << 10 | 0x1F));
    key(4, true);
    play(100);
    key(4, false);
    {
        const auto out = play(400);
        passed &= expect(out[2 * 10] > 1000 && out[2 * 300] == 0 && sound::finished(4), "RR 31 releases in about 4 ms");
    }
    key(4, true);
    {
        const auto out = play(4);
        passed &= expect(out[2 * 2] == 8000 && !sound::finished(4), "a released channel keys on again");
    }
    key(4, false);
    play(1000);
    key(4, false);
    // D1R down to DL, then D2R: DL 4 is 12 dB (8000 to about 2010); D2R 0 holds there.
    set_up(4, steady(0x1Fu | 28u << 6, 15u << 10 | 4u << 5 | 0x1F));
    key(4, true);
    {
        const auto out = play(4000);
        passed &= expect(std::abs(out[2 * 3990] - 2010) < 40, "the first decay stops at DL");
        passed &= expect((status(4) >> 13) == 2, "after DL the second decay");
    }
    key(4, false);
    play(1000);
    key(4, false);
    // Key-rate scaling: KRS 0 at octave 2 adds 2 to the rate; the same AR attacks faster than at octave 0.
    set_up(4, steady(20, 0u << 10 | 0x1F, 0));
    set_up(5, steady(20, 0u << 10 | 0x1F, 2));
    key(4, true);
    key(5, true);
    {
        play(300);
        passed &= expect((status(5) & 0x1FFFu) < (status(4) & 0x1FFFu), "key-rate scaling: a higher octave attacks faster");
    }
    key(4, false), key(5, false);
    play(1000);
    key(4, false), key(5, false);
    // LPSLNK: the decay waits for the loop start (here sample 12 of a 16-sample loop at a slow pitch).
    set_up(4, [&] { Voice v = steady(0x1Fu | 31u << 6, 15u << 10 | 0x4000u | 0x1F); v.lsa = 12, v.octave = 15u; return v; }());
    key(4, true);
    {
        play(16);  // octave -1: 8 samples in
        passed &= expect((status(4) >> 13) == 0 && (status(4) & 0x1FFFu) == 0, "LPSLNK holds the envelope before the loop start");
        play(32);
        passed &= expect((status(4) >> 13) != 0, "LPSLNK lets the decay start at the loop start");
    }
    key(4, false);
    play(1000);
    key(4, false);

    // The LFO's level: a square at 172.3 Hz (LFOF 31: 256 samples a cycle), 24 dB deep (ALFOS 7).
    set_up(4, steady(0x1F, 15u << 10 | 0x1F));
    channel_word(4, 7, 31u << 10 | 1u << 3 | 7u);
    key(4, true);
    {
        const auto out = play(512);
        passed &= expect(out[2 * 60] == 8000 && std::abs(out[2 * 200] - 505) < 20 && out[2 * 316] == 8000,
                         "the LFO's square takes the level 24 dB down half its cycle");
    }
    stop(4);

    // ---- the output is rounded to the nearest: cut towards zero, quiet sound had four times the rounding noise.
    {
        unsigned tried = 0, near = 0;
        for (uint32_t tl = 1; tl < 120; tl += 3) {
            const double exact = 8000 * std::pow(10.0, -0.375 * tl / 20), part = exact - std::floor(exact);
            if (std::abs(part - 0.5) < 0.02) continue;  // (a float's own rounding decides)
            Voice v = steady(0x1F, 15u << 10 | 0x1F);
            v.tl = tl;
            set_up(4, v);
            key(4, true);
            ++tried, near += play(64)[2 * 60] == std::lround(exact);
            stop(4);
        }
        passed &= expect(tried > 30 && near == tried, "the output is rounded to the nearest");
    }

    // ---- the filter (LPOFF clear), on the steady sample and on a square of +-8000 four samples a cycle (11 kHz).
    constexpr uint32_t kAlternating = 0x9000;
    for (unsigned k = 0; k < 16; ++k) {
        const int16_t s = (k & 2) ? -8000 : 8000;
        std::memcpy(g_ram + kAlternating + 2 * k, &s, 2);
    }
    const auto filtered = [&](uint32_t address, unsigned q, std::array<uint32_t, 5> flv, uint32_t rates0 = 0, uint32_t rates1 = 0) {
        Voice v = steady(0x1F, 15u << 10);  // (RR 0: a key off leaves the level as it is)
        v.address = address, v.filter = q, v.flv = flv, v.filter_rates[0] = rates0, v.filter_rates[1] = rates1;
        return v;
    };
    const auto peak = [](const std::vector<int16_t>& out, size_t from, size_t to) {
        int most = 0;
        for (size_t k = from; k < to; ++k) most = std::max(most, std::abs(int{out[2 * k]}));
        return most;
    };
    const auto off = [&](unsigned channel) {  // (RR 0 never ends: back to RR 31 to stop)
        channel_word(channel, 5, 15u << 10 | 0x1F);
        stop(channel);
    };
    constexpr uint32_t kOpen = 0x1FF8;
    set_up(4, filtered(kAlternating, 4, {kOpen, kOpen, kOpen, kOpen, kOpen}));
    key(4, true);
    {
        const auto out = play(64);
        bool same = true;
        for (unsigned k = 1; k < 64; ++k) same = same && out[2 * k] == ((k - 1) & 2 ? -8000 : 8000);
        passed &= expect(same, "an open filter (FLV 0x1FF8) passes the samples unchanged");
    }
    off(4);
    set_up(4, filtered(kSteady, 4, {}));
    key(4, true);
    {
        const auto out = play(400);
        passed &= expect(peak(out, 0, 400) <= 2, "FLV 0 (a fraction of a hertz) lets almost nothing through");
    }
    off(4);
    // The cutoff follows Yamaha's chart: FLV 0x1A00 about 1 kHz, 0x1C00 about 2.6 kHz, 0x1E80 16 kHz.
    const auto square_through = [&](uint32_t flv) {
        set_up(4, filtered(kAlternating, 4, {flv, flv, flv, flv, flv}));
        key(4, true);
        const int most = peak(play(400), 200, 400);
        off(4);
        return most;
    };
    passed &= expect(square_through(0x1A00) < 300 && square_through(0x1C00) < 1500, "a cutoff of a few kHz stops an 11 kHz square");
    passed &= expect(square_through(0x1E80) > 6000, "FLV 0x1E80 (16 kHz) passes an 11 kHz square");
    set_up(4, filtered(kSteady, 4, {0x1A00, 0x1A00, 0x1A00, 0x1A00, 0x1A00}));
    key(4, true);
    {
        const auto out = play(400);
        passed &= expect(std::abs(out[2 * 390] - 8000) < 40, "a low cutoff passes what is below it at its level");
    }
    off(4);
    // FLV 0x1000 (about 30 Hz) has risen less than a quarter of a step in 100 samples, 0x1800 (about 400 Hz) all of it.
    int risen[2] = {};
    for (unsigned k = 0; k < 2; ++k) {
        const uint32_t flv = k ? 0x1800 : 0x1000;
        set_up(4, filtered(kSteady, 4, {flv, flv, flv, flv, flv}));
        key(4, true);
        risen[k] = play(100)[2 * 99];
        off(4);
    }
    passed &= expect(risen[0] < 2000 && risen[1] > 7000, "FLV 0x1000 is tens of hertz, 0x1800 hundreds");
    // Q: the gain at the cutoff. Its step response overshoots far more at Q 31 (20.25 dB) than at Q 0 (-3 dB).
    int overshoot[2] = {};
    for (unsigned k = 0; k < 2; ++k) {
        set_up(4, filtered(kSteady, k ? 31 : 0, {0x1800, 0x1800, 0x1800, 0x1800, 0x1800}));
        key(4, true);
        overshoot[k] = peak(play(2000), 0, 2000);
        off(4);
    }
    passed &= expect(overshoot[0] < 8600 && overshoot[1] > 12000, "Q raises the filter's resonance");
    // The envelope: FLV0 0, FAR 24 (rate 48: about 1800 samples for the whole range) up to open, held at
    // FLV3; a key off goes down to FLV4 (0) at FRR 24 while the level holds (RR 0).
    set_up(4, filtered(kAlternating, 4, {0, kOpen, kOpen, kOpen, 0}, 24u << 8, 24u));
    key(4, true);
    {
        const auto out = play(2400);
        passed &= expect(peak(out, 0, 16) == 0, "the filter envelope starts at FLV0");
        passed &= expect(peak(out, 1700, 1750) > 2 * peak(out, 1300, 1350) + 1000 && peak(out, 2300, 2400) == 8000,
                         "the filter envelope's attack opens it at FAR to FLV1");
    }
    key(4, false);
    {
        const auto out = play(2400);
        passed &= expect(peak(out, 0, 100) > 7000 && peak(out, 2300, 2400) < 200, "a key off moves the filter to FLV4 at FRR");
    }
    off(4);

    // ---- the effects DSP: channel 6 sends only to MIXS 0 (IMXL 15, DISDL 0); EFSDL 15 hears EFREG 0.
    // The AICA's step layout: TRA 14-9, TWT 8, TWA 7-1 (word 0); MASA 14-9 (word 3); step n's coefficient is COEF n.
    const auto dsp_step = [](unsigned step, uint32_t i0, uint32_t i1, uint32_t i2, uint32_t i3) {
        word(0x3400 + 16 * step, i0), word(0x3404 + 16 * step, i1), word(0x3408 + 16 * step, i2), word(0x340C + 16 * step, i3);
    };
    const auto clear_dsp = [] {
        for (uint32_t a = 0x3000; a < 0x3C00; a += 4) word(a, 0);
        for (uint32_t a = 0x2000; a < 0x2040; a += 4) word(a, 0);
    };
    constexpr uint32_t kInput = 0xB000;                // XSEL, YSEL 1 (COEF), IRA 0x20 (MIXS 0)
    constexpr uint32_t kZero = 0x2, kOut = 0x1000;     // ZERO (B = 0); EWT to EFREG 0
    word(0x2804, 0x100);                               // the ring buffer at 0x80000, 8K words
    word(0x3000, 0x7FF8);                              // COEF 0: 4095/4096
    word(0x3004, 0x4000);                              // COEF 1: one half
    const int16_t ramp[8] = {1000, 2000, 3000, 4000, 5000, 6000, 7000, 8000};
    std::memcpy(g_ram + 0x9000, ramp, sizeof ramp);
    const auto send_only = [] {
        Voice v;
        v.address = 0x9000, v.loop = true, v.lsa = 0, v.lea = 8, v.disdl = 0, v.sends = 0xF0;
        return v;
    };
    dsp_step(0, 0, kInput, kZero, 0);
    dsp_step(1, 0, 0, kZero | kOut, 0);
    word(0x2000, 0xF00);
    set_up(6, send_only());
    key(6, true);
    {
        const auto out = play(16);
        bool through = true;
        for (unsigned k = 1; k < 16; ++k) through = through && std::abs(out[2 * k] - ramp[(k - 1) % 8]) <= 3 && out[2 * k] == out[2 * k + 1];
        passed &= expect(through, "a send through MIXS, a coefficient and EFREG reaches the output");
    }
    word(0x2000, 0xF1F);  // EFPAN: left only
    {
        const auto out = play(4);
        passed &= expect(out[2] != 0 && out[3] == 0, "EFPAN pans the DSP's output");
    }
    word(0x2000, 0);
    {
        const auto out = play(4);
        passed &= expect(out[2] == 0 && out[3] == 0, "EFSDL 0 leaves the DSP's output out");
    }
    // Step 0's coefficient of one half, through TEMP a sample later (TWA 5, then TRA 6: the ring moves by one each
    // sample). COEF 1 and 3 hold a decoy, should a step take another's coefficient.
    clear_dsp();
    word(0x3000, 0x4000), word(0x3004, 0x2000), word(0x300C, 0x2000);
    dsp_step(0, 0, kInput, kZero, 1u << 9);  // (bit 9 of word 3 is MASA's, nothing here)
    dsp_step(1, 1u << 8 | 5u << 1, 0, kZero, 0);  // TWT to TEMP 5
    word(0x3008, 0x7FF8);
    dsp_step(2, 6u << 9, 0x2000, kZero, 0);  // X = TEMP[6], YSEL 1: COEF 2
    dsp_step(3, 0, 0, kZero | kOut, 0);
    word(0x2000, 0xF00);
    {
        const auto out = play(17);
        bool delayed = true;
        for (unsigned k = 3; k < 17; ++k) delayed = delayed && std::abs(out[2 * k] - ramp[(k + 14) % 8] / 2) <= 3;
        passed &= expect(delayed, "TEMP's ring delays by a sample per step of its address");
    }
    // The memory ring: written as a float word (MWT, NOFL 0) and read back a sample later (MRD, then IWT into MEMS 0).
    clear_dsp();
    word(0x2804, 0x100);
    word(0x3000, 0x7FF8), word(0x3018, 0x7FF8);  // COEF 0 and 6
    word(0x3200, 0), word(0x3200 + 4 * 33, 1);   // MADRS 0 and 33 (MASA is six bits)
    dsp_step(0, 0, kInput, kZero, 0);            // ACC = MIXS 0
    dsp_step(1, 0, 0, kZero | 0x4000, 0);        // MWT at MADRS 0 + DEC
    dsp_step(3, 0, 0, kZero | 0x2000, 33u << 9); // MRD at MADRS 33 + DEC: last sample's word
    dsp_step(5, 0, 0x40, kZero, 0);              // IWT: MEMS 0
    dsp_step(6, 0, 0xA000, kZero, 0);            // X = MEMS 0 (IRA 0), Y = COEF 6
    dsp_step(7, 0, 0, kZero | kOut, 0);
    word(0x2000, 0xF00);
    {
        const auto out = play(17);
        bool delayed = true;
        for (unsigned k = 3; k < 17; ++k) delayed = delayed && std::abs(out[2 * k] - ramp[(k + 7) % 8]) <= 8;
        passed &= expect(delayed, "the memory ring keeps a float word a sample");
    }
    // A quiet signal (a 24-bit value under 4096, the float word's largest exponent) keeps its 11 low bits
    // (they were cut to 11 bits below the top one, 3000 read back as 952).
    {
        const int16_t quiet[8] = {9, 10, 11, 12, 13, 14, 15, 9};
        std::memcpy(g_ram + 0x9000, quiet, sizeof quiet);
        const auto out = play(17);
        bool kept = true;
        for (unsigned k = 3; k < 17; ++k) kept = kept && std::abs(out[2 * k] - quiet[k % 8]) <= 1;  // (17 samples on)
        passed &= expect(kept, "the memory ring's float word keeps a quiet signal");
        std::memcpy(g_ram + 0x9000, ramp, sizeof ramp);
    }
    clear_dsp();
    key(6, false);
    play(1000);
    key(6, false);

    // ADPCM's difference is held to 15 bits: after a run of 7s has taken the step to its
    // largest (24576) and the signal to its top, an F brings it down by 32767, to 0, not by
    // 46080 (to -13313, which a sound then keeps as a DC offset to its end).
    constexpr uint32_t kAdpcmLimit = 0x7000;
    std::memset(g_ram + kAdpcmLimit, 0x77, 12);
    g_ram[kAdpcmLimit + 12] = 0xFF, g_ram[kAdpcmLimit + 13] = 0x00;
    set_up(20, [] { Voice v; v.address = kAdpcmLimit; v.format = 2; v.lea = 28; return v; }());
    key(20, true);
    {
        const auto out = play(27);  // (one behind: frame k is sample k - 1)
        passed &= expect(out[2 * 24] > 24576, "a run of ADPCM 7s reaches the top");
        passed &= expect(out[2 * 25] == 0, "ADPCM's difference is held to 15 bits (an F at the largest step from the top gives 0)");
        passed &= expect(out[2 * 26] < -24576, "the next F at the largest step takes it on down by the same");
    }
    stop(20);

    // A thread's access time (a lifted sound CPU's own clock, sync_to): a key on stamped 40 samples
    // into 100 not yet rendered starts the sound at sample 40, not at the present; one stamped at a
    // sample already rendered lands at the first one not yet; a stamp past the present renders only
    // up to the present.
    const int16_t stamped[4] = {9000, -9000, 7000, -7000};
    std::memcpy(g_ram + 0x9000, stamped, sizeof stamped);
    set_up(22, [] { Voice v; v.address = 0x9000; v.lea = 4; return v; }());
    play(0);
    {
        const uint64_t from = g_samples;
        advance(100);
        sound::set_access_time(from + 40);
        key(22, true);
        sound::set_access_time(sound::kNow);
        const auto out = play(0);
        passed &= expect(out.size() == 200, "the samples up to the present are all rendered after a stamped access");
        bool silent = true;
        for (unsigned k = 0; k < 40 && out.size() == 200; ++k) silent = silent && out[2 * k] == 0 && out[2 * k + 1] == 0;
        passed &= expect(silent && out.size() == 200 && out[2 * 40] == stamped[0] && out[2 * 42] == stamped[1],
                         "a key on stamped 40 samples back starts the sound at that sample");
    }
    stop(22);
    play(10);
    {
        sound::set_access_time(g_samples - 5);
        key(22, true);
        sound::set_access_time(sound::kNow);
        const auto out = play(4);
        passed &= expect(out.size() == 8 && out[0] == stamped[0] && out[2 * 2] == stamped[1],
                         "a key on stamped at a sample already rendered starts at the first one not yet");
    }
    stop(22);
    {
        advance(30);
        std::vector<int16_t> out;
        auto held = sound::lock();
        sound::sync_to(g_samples + 1000);
        sound::take_samples(out);
        passed &= expect(out.size() == 60, "sync_to a sample past the present renders only up to the present");
    }

    // The output's DC blocking (start() turns it on): a sound sitting 8000 off zero with an
    // 11 kHz square of 4000 on it comes out as the square alone, at its level, within half a second.
    const int16_t offset[4] = {12000, 12000, 4000, 4000};
    std::memcpy(g_ram + 0x8000, offset, sizeof offset);
    {
        auto held = sound::lock();
        sound::block_dc(true);
    }
    set_up(21, [] { Voice v; v.address = 0x8000; v.loop = true; v.lea = 4; return v; }());
    key(21, true);
    {
        const auto first = play(64);
        passed &= expect(first[2] > 10000, "the DC blocking lets a step through at first");
        for (unsigned k = 0; k < 6; ++k) play(4000);  // (in steps the mixer renders whole, under its 150 ms)
        const auto settled = play(400);
        double mean = 0;
        int high = -32768, low = 32767;
        for (size_t k = 0; k < settled.size(); k += 2) mean += settled[k], high = std::max<int>(high, settled[k]), low = std::min<int>(low, settled[k]);
        mean /= double(settled.size() / 2);
        passed &= expect(std::abs(mean) < 50, "the DC blocking takes a sound's offset out within half a second");
        passed &= expect(std::abs(high - 4000) < 120 && std::abs(low + 4000) < 120, "the DC blocking leaves an 11 kHz square at its level");
    }
    stop(21);
    {
        auto held = sound::lock();
        sound::block_dc(false);
    }

    // ---- the output is rounded to the nearest: cut towards zero, quiet sound had four times the rounding noise.
    {
        unsigned tried = 0, near = 0;
        for (uint32_t tl = 1; tl < 120; tl += 3) {
            const double exact = 8000 * std::pow(10.0, -0.375 * tl / 20), part = exact - std::floor(exact);
            if (std::abs(part - 0.5) < 0.02) continue;  // (a float's own rounding decides)
            Voice v = steady(0x1F, 15u << 10 | 0x1F);
            v.tl = tl;
            set_up(4, v);
            key(4, true);
            ++tried, near += play(64)[2 * 60] == std::lround(exact);
            stop(4);
        }
        passed &= expect(tried > 30 && near == tried, "the output is rounded to the nearest");
    }

    // The music's volume apart from the rest: a loop written anew as it plays is a stream, one left alone isn't,
    // and a stream that starts again where one was is known from its first sample.
    {
        constexpr uint32_t kLoop = 8192;
        const auto fill = [](uint32_t address, int16_t value) {
            for (uint32_t k = 0; k < kLoop; ++k) std::memcpy(g_ram + address + 2 * k, &value, 2);
        };
        const auto loudest = [](const std::vector<int16_t>& s) {
            int most = 0;
            for (const int16_t v : s) most = std::max(most, std::abs(int(v)));
            return most;
        };
        const auto loop_at = [](uint32_t address) { Voice v; v.address = address; v.loop = true; v.lea = kLoop; return v; };
        fill(0x20000, 8000), fill(0x30000, 8000);
        sound::set_parts(0, 100);
        set_up(22, loop_at(0x20000));
        key(22, true);
        for (int16_t k = 1; k <= 4; ++k) fill(0x20000, int16_t(8000 + k)), play(1500);
        passed &= expect(loudest(play(400)) == 0, "the music turned down is silent");
        stop(22);
        key(22, true);
        passed &= expect(loudest(play(400)) == 0, "a stream starting again is turned down from its first sample");
        stop(22);
        set_up(23, loop_at(0x30000));
        key(23, true);
        for (int k = 0; k < 4; ++k) play(1500);
        passed &= expect(loudest(play(400)) >= 7900, "an effect's loop keeps its level with the music turned down");
        sound::set_parts(100, 50);
        play(600);
        const int half = loudest(play(400));
        passed &= expect(half > 3900 && half < 4100, "the effects at half their level");
        stop(23);
        key(22, true);
        fill(0x20000, 8100), play(1500);
        passed &= expect(loudest(play(400)) >= 8000, "the music at its own level with the effects turned down");
        stop(22);
        sound::set_parts(100, 100);
    }

    passed &= cd_test();
    passed &= cd_lost_test();
    passed &= cd_end_test();
    return passed ? 0 : 1;
}
