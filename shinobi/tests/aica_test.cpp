#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <array>

#include "aica.hpp"
#include "arm_guest.hpp"
#include "bus.hpp"
#include "clock.hpp"
#include "game.hpp"
#include "disc_audio.hpp"
#include "gdrom.hpp"
#include "guest.hpp"
#include "memory.hpp"
#include "pvr.hpp"
#include "sh4.hpp"
#include "sound.hpp"
#include "sound_cpu.hpp"
#include "sound_wait.hpp"
#include "system.hpp"

namespace {
std::atomic<uint64_t> guest_time{0};  // read by the sound CPU's thread too
unsigned interrupts = 0;
unsigned tmu_interrupts = 0;
std::atomic<unsigned> arm_starts{0};
std::atomic<bool> resume_old_driver{false};
std::atomic<unsigned> handler_fiqs{0};  // the timer driver's (below)
std::atomic<uint64_t> scan_turns{0};    // the scanning driver's (below)
constexpr uint32_t kResetReg = 0x00702C00u, kResetRam = 0x00800200u;
constexpr uint32_t kStatus = 0x00702810, kPosition = 0x00702814;
constexpr uint32_t kSlot = 0x00700080;  // channel 1
constexpr uint32_t kStreamHalf = 4096, kStreamStart = 0x308, kRefills = 64;

void play_to_sample(uint64_t sample) {
    // Round up to the first guest nanosecond at this sample.
    guest_time = (sample * 1'000'000'000 + dreamcast::sound::kRate - 1) / dreamcast::sound::kRate;
}

void expect_read(uint32_t address, unsigned size, uint32_t expected) {
    const uint32_t actual = qilin::rt::bus_read(address, size);
    if (actual != expected) {
        std::fprintf(stderr, "AICA read at %08X (%u bytes): expected %X, got %X\n", address, size, expected, actual);
        std::exit(1);
    }
}

void expect(bool ok, const char* reason) {
    if (ok) return;
    std::fprintf(stderr, "%s\n", reason);
    std::exit(1);
}

void streamed_refills() {
    using namespace qilin::rt;
    namespace arm = qilin::arm_rt;
    constexpr uint32_t kRam = 0x00800000;
    constexpr uint32_t kArmSlot = arm::kRegBase + 0x80;
    constexpr uint32_t kArmStatus = arm::kRegBase + 0x2810;
    constexpr uint32_t kSampleBytes = 2;
    const auto refill = [&](unsigned half, int16_t value) {
        std::array<int16_t, kStreamHalf> pcm;
        pcm.fill(value);
        bus_write_block(kRam + half * kStreamHalf * kSampleBytes,
                        reinterpret_cast<const uint8_t*>(pcm.data()), sizeof(pcm));
    };
    bus_write(kSlot, 0x8000, 2);      // stop the earlier monitor test's slot
    bus_write(kSlot + 8, 0, 4);
    bus_write(kSlot + 12, kStreamHalf * 2, 4);
    bus_write(kSlot + 0x24, 0xF00, 4); // full channel send
    bus_write(0x00702800, 0xF, 4);     // full master gain
    refill(0, 1000);
    refill(1, 1100);
    expect(arm::ld(0, 2) == 1000, "the ARM did not see the SH-4's sample DMA");
    arm::strb(kArmSlot + 1, 0xC2);    // start looping PCM through the ARM's register hook
    expect_read(kSlot + 1, 1, 0x42);  // the key-execute strobe clears

    std::vector<int16_t> block;
    {
        auto held = dreamcast::sound::lock();
        dreamcast::sound::take_samples(block);
    }
    for (unsigned step = 0; step < kRefills; ++step) {
        play_to_sample(kStreamStart + (step + 1) * kStreamHalf);
        expect_read(kPosition, 2, step % 2 == 0 ? kStreamHalf : 0);
        expect(arm::ldrb(kArmStatus) == 0, "unexpected envelope status during streamed playback");
        expect(arm::ldrb(kArmStatus + 1) == (step % 2 == 0 ? 0x40u : 0xC0u), "the ARM missed the music ring wrap");
        refill(step % 2, static_cast<int16_t>(1200 + step * 100));
        auto held = dreamcast::sound::lock();
        dreamcast::sound::take_samples(block);
        expect(block.size() == kStreamHalf * 2, "streamed audio has a gap or extra frames");
        const auto expected = static_cast<int16_t>(1000 + step * 100);
        const auto boundary = static_cast<int16_t>(step ? expected - 100 : expected);
        expect(block[0] == boundary && block[1] == boundary, "streamed audio lost its boundary sample");
        for (size_t i = 2; i < block.size(); ++i)
            expect(block[i] == expected, "streamed audio repeated stale PCM");
    }

    // A DMA arriving between mixer ticks must not replace samples elapsed
    // before the write, even if the last monitor read was at the previous tick.
    play_to_sample(kStreamStart + (kRefills + 1) * kStreamHalf);
    refill(0, 20);
    auto held = dreamcast::sound::lock();
    dreamcast::sound::take_samples(block);
    expect(block.size() == kStreamHalf * 2 && block[16] == 7400, "DMA changed previously elapsed sound");
}

void mixer_catch_up() {
    using namespace qilin::rt;
    namespace sound = dreamcast::sound;
    constexpr uint64_t kFrames = 48'000;
    constexpr size_t kRetained = sound::kRate * 150 / 1000;
    uint64_t start = dreamcast::samples_at(guest_time, sound::kRate) + 1;
    constexpr std::array<uint8_t, 8> samples{0x12, 0x93, 0x28, 0x04, 0xA1, 0x58, 0x36, 0x27};
    bus_write_block(0x00800000u, samples.data(), static_cast<unsigned>(samples.size()));
    bus_write(kSlot + 8, 3, 2);
    bus_write(kSlot + 12, 13, 2);
    bus_write(kSlot + 0x18, 0x7A00, 2); // octave -1, FNS 512: three quarters speed

    std::vector<int16_t> pcm;
    const auto take = [&] {
        auto held = sound::lock();
        sound::sync();
        sound::take_samples(pcm);
    };
    for (const uint32_t format : {0x80u, 0x100u}) { // PCM8 and ADPCM
        const auto key_on = [&](uint64_t sample) {
            play_to_sample(sample);
            bus_write(kSlot, 0x8000, 2);
            bus_write(kSlot, 0xC200 | format, 2);
            take();
        };

        key_on(start);
        std::vector<int16_t> stepped;
        for (uint64_t offset = 4000; offset <= kFrames; offset += 4000) {
            play_to_sample(start + offset);
            take();
            stepped.insert(stepped.end(), pcm.begin(), pcm.end());
        }
        const uint32_t expected_position = bus_read(kPosition, 2);
        expect_read(kStatus + 1, 1, 0xC0);
        expect(stepped.size() == kFrames * 2, "normal mixer batches lost frames");

        start += kFrames + 1;
        key_on(start);
        play_to_sample(start + kFrames);
        take();
        expect(pcm.size() == kRetained * 2, "the mixer retained old frames after a stall");
        expect(std::equal(pcm.begin(), pcm.end(), stepped.end() - static_cast<std::ptrdiff_t>(pcm.size())),
               "catch-up changed the pitch phase, loop history, or retained samples");
        expect_read(kPosition, 2, expected_position);
        expect_read(kStatus + 1, 1, 0xC0);
        start += kFrames + 1;
    }
}

void mixer_blocks() {
    using namespace qilin::rt;
    namespace sound = dreamcast::sound;
    constexpr uint32_t frames = 779;
    constexpr uint32_t ram_offset = 0x2000;
    std::array<uint8_t, 256> samples;
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<uint8_t>(i * 47);
    uint64_t start = dreamcast::samples_at(guest_time, sound::kRate) + 1;
    bus_write_block(0x00800000u + ram_offset, samples.data(), static_cast<unsigned>(samples.size()));
    for (uint32_t voice = 0; voice < 3; ++voice) {
        const uint32_t channel = kSlot + voice * 0x80;
        bus_write(channel + 4, ram_offset + voice * 64, 2);
        bus_write(channel + 8, 3, 2);
        bus_write(channel + 12, 29, 2);
        bus_write(channel + 0x18, voice == 2 ? 0x7A00 : voice == 1 ? 0x800 : 0, 2);
        bus_write(channel + 0x24, 0xF00 | voice * 3, 2);
        bus_write(channel + 0x28, 0x1020, 2);  // TL 16, LPOFF: unfiltered
    }

    std::vector<int16_t> result;
    const auto take = [&] {
        auto held = sound::lock();
        sound::sync();
        sound::take_samples(result);
    };
    const auto play = [&] {
        play_to_sample(start);
        for (uint32_t voice = 0; voice < 3; ++voice) bus_write(kSlot + voice * 0x80, 0, 2);
        bus_write(kSlot, 0x8000, 2);
        for (uint32_t voice = 0; voice < 3; ++voice) {
            const uint32_t control = voice == 0 ? 0x4000 : 0x4200u | (voice << 7);
            bus_write(kSlot + voice * 0x80, control | (voice == 2 ? 0x8000u : 0), 2);
        }
        take();
    };

    play();
    play_to_sample(start + frames);
    take();
    const auto whole = result;
    expect(whole.size() == frames * 2 && std::any_of(whole.begin(), whole.end(), [](int16_t sample) { return sample != 0; }),
           "mixed PCM and ADPCM voices should produce the complete block");
    {
        auto held = sound::lock();
        expect(sound::finished(1) && !sound::finished(2) && !sound::finished(3),
               "the one-shot PCM voice should end while both looping voices continue");
    }

    start += frames + 1;
    play();
    std::vector<int16_t> split;
    uint32_t elapsed = 0;
    for (uint32_t count : {1u, 127u, 128u, 129u, 394u}) {
        elapsed += count;
        play_to_sample(start + elapsed);
        take();
        split.insert(split.end(), result.begin(), result.end());
    }
    expect(split == whole, "uneven mixing batches changed the combined PCM and ADPCM output");

    start += frames + 1;
    play();
    constexpr uint32_t kMuteFrames = 233;
    bus_write(kSlot + 0x80 + 0x24, 0, 2);  // mute the looping PCM8 voice
    play_to_sample(start + kMuteFrames);
    bus_write(kSlot + 0x80 + 0x24, 0xF03, 2);
    take();
    play_to_sample(start + frames);
    take();
    expect(result.size() == (frames - kMuteFrames) * 2 &&
           std::equal(result.begin(), result.end(), whole.begin() + 2 * kMuteFrames),
           "unmuted PCM did not resume with the same pitch phase and sample history");
}

constexpr uint32_t kSectors = 17, kFrames = kSectors * 588;
int16_t disc_sample(uint32_t frame) { return static_cast<int16_t>(static_cast<int>(frame % 1003) - 501); }

// Two audio tracks in one file. (Before the chip is given the disc: it makes the CD's reader then.)
std::filesystem::path make_disc(qilin::GdRom& disc) {
    namespace fs = std::filesystem;
    constexpr uint32_t kSectorBytes = 2352;
    const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = fs::temp_directory_path() / ("qilin_aica_cdda_" + std::to_string(id) + ".bin");
    {
        std::ofstream file(path, std::ios::binary);
        for (uint32_t i = 0; i < kFrames; ++i) {
            const auto l = static_cast<uint16_t>(disc_sample(i)), r = static_cast<uint16_t>(-disc_sample(i));
            const char frame[]{static_cast<char>(l), static_cast<char>(l >> 8), static_cast<char>(r), static_cast<char>(r >> 8)};
            file.write(frame, sizeof(frame));
        }
        file.close();
        expect(bool(file), "could not write CD audio fixture");
    }
    disc.tracks = {{1, false, false, 0, 8, kSectorBytes, 0, path},
                   {2, false, false, 8, 9, kSectorBytes, 8 * kSectorBytes, path}};
    return path;
}

void disc_audio() {
    using qilin::rt::bus_write;
    namespace sound = dreamcast::sound;
    for (uint32_t voice = 0; voice < 3; ++voice) bus_write(kSlot + voice * 0x80, 0, 2);
    bus_write(kSlot, 0x8000, 2);
    {
        // Let the keyed-off voices' release (RR 31: under 4 ms) end, so only the CD is heard.
        play_to_sample(dreamcast::samples_at(guest_time, sound::kRate) + 400);
        std::vector<int16_t> tail;
        auto held = sound::lock();
        sound::sync();
        sound::take_samples(tail);
    }
    bus_write(0x00702040, 0xF1F, 2);  // external left input to left output
    bus_write(0x00702044, 0xF0F, 2);  // external right input to right output
    bus_write(0x00702800, 15, 2);
    // The samples come from a thread that reads ahead, and what it hasn't read yet is silence, the play going on. This
    // plays far faster than by ear: until a play had them all in time. (Once read they stay: the disc is that short.)
    bool whole = false;
    for (int attempt = 0; attempt < 100 && !whole; ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const uint64_t start = dreamcast::samples_at(guest_time, sound::kRate);
        std::vector<int16_t> pcm;
        {
            auto held = sound::lock();
            sound::cd_play(1, 2, 1);
            sound::take_samples(pcm);
        }
        whole = true;
        constexpr uint32_t kTotal = 2 * kFrames + 17;
        for (uint32_t at = 0; at < kTotal;) {
            const uint32_t count = std::min(kTotal - at, 4093u);
            play_to_sample(start + at + count);
            auto held = sound::lock();
            sound::sync();
            sound::take_samples(pcm);
            expect(pcm.size() == 2 * count, "CD audio mixer returned the wrong frame count");
            for (uint32_t i = 0; i < count; ++i) {
                const int16_t want = at + i < 2 * kFrames ? disc_sample((at + i) % kFrames) : 0;
                const bool heard = pcm[2 * i] == want && pcm[2 * i + 1] == -want;
                expect(heard || (pcm[2 * i] == 0 && pcm[2 * i + 1] == 0), "CD audio changed at a track, buffer or repeat boundary");
                whole &= heard;
            }
            at += count;
        }
        auto held = sound::lock();
        const auto state = sound::cd_state();
        expect(!state.playing && state.at == 150 + kSectors, "CD audio did not stop at the end after its repeat");
    }
    expect(whole, "CD audio never came whole from its reader");
}

void sound_timers() {
    using qilin::rt::bus_write;
    constexpr uint32_t timer = 0x00702890, sci = 0x007028A0, mci = 0x007028B8;
    bus_write(timer, 0x01FE, 2);
    bus_write(timer + 1, 2, 1);
    expect_read(timer, 1, 0xFE);
    expect_read(timer + 1, 1, 2);
    expect_read(timer + 2, 2, 0);
    bus_write(timer, 0xFF, 1);
    expect_read(timer, 2, 0x2FF);
    play_to_sample(kStreamStart + (kRefills + 1) * kStreamHalf + 4);
    expect_read(sci, 2, 0x5C0);  // the timers' wraps and bit 10, the one-sample interval
    expect_read(mci, 2, 0x5C0);
    expect(interrupts == 0, "a masked AICA timer interrupted the main CPU");
    bus_write(mci - 4, 0x40, 1);
    expect(interrupts == 1, "enabling an already pending AICA interrupt did not deliver it");
    expect(dreamcast::pvr_register(0x005F6904u) == 2u, "an enabled AICA pending bit asserts Holly's line");
    bus_write(mci - 4, 0, 1);
    expect(dreamcast::pvr_register(0x005F6904u) == 0u, "masking the AICA timer drops the line");
    expect_read(mci, 2, 0x5C0);
    bus_write(mci - 4, 0x40, 1);
    expect(dreamcast::pvr_register(0x005F6904u) == 2u, "reenabling the pending timer asserts the line again");
    bus_write(mci + 4, 0x40, 1);
    expect(dreamcast::pvr_register(0x005F6904u) == 0u, "MCIRE acknowledges the external interrupt at its source");
    expect_read(mci, 2, 0x580);

    // Bit 10 is set again at each sample, on both sides, and interrupts the SH-4 when enabled.
    bus_write(mci + 4, 0x400, 2);
    bus_write(sci + 4, 0x400, 2);
    expect_read(sci, 2, 0x1C0);
    expect_read(mci, 2, 0x180);
    bus_write(mci - 4, 0x400, 2);
    expect(dreamcast::pvr_register(0x005F6904u) == 0u, "the sample interval interrupted before a sample passed");
    play_to_sample(dreamcast::samples_at(guest_time, dreamcast::sound::kRate) + 1);
    expect_read(sci, 2, 0x5C0);
    expect(dreamcast::pvr_register(0x005F6904u) == 2u, "the next sample's interval interrupt did not reach the SH-4");
    expect_read(mci, 2, 0x580);
    bus_write(mci + 4, 0x400, 2);
    expect(dreamcast::pvr_register(0x005F6904u) == 0u, "MCIRE did not acknowledge the sample interval");
    bus_write(mci - 4, 0, 2);
}

void sound_dma() {
    using qilin::rt::bus_write;
    using qilin::rt::bus_write_block;
    namespace dc = dreamcast;
    namespace rt = qilin::rt;
    namespace sound = dreamcast::sound;
    rt::GuestMemory memory;
    expect(memory.ok(), "G2 DMA: guest RAM is available");
    uint8_t* const previous = rt::g_mem;
    rt::g_mem = memory.base();
    dc::map_pvr();
    constexpr uint32_t chip = 0x00808000u, ram = 0x8CFFFFF0u, g2 = 0x005F7800u;
    constexpr uint32_t bytes = 64;
    uint8_t* const ram_end = memory.ram() + rt::GuestMemory::kRamSize - 16;

    for (unsigned voice = 0; voice < 3; ++voice) bus_write(kSlot + voice * 0x80, 0, 2);
    bus_write(kSlot, 0x8000, 2);
    std::array<int16_t, bytes / 2> signal;
    signal.fill(1000);
    bus_write_block(chip, reinterpret_cast<const uint8_t*>(signal.data()), bytes);
    bus_write(kSlot + 4, 0x8000u, 2);
    bus_write(kSlot + 8, 0, 2);
    bus_write(kSlot + 12, bytes / 2, 2);
    bus_write(kSlot + 0x18, 0, 2);
    bus_write(kSlot + 0x24, 0xF00, 2);
    bus_write(kSlot + 0x28, 0x20, 2);  // TL 0, LPOFF: unfiltered

    const auto transfer = [&](bool from_aica) {
        bus_write(g2, chip, 4);
        bus_write(g2 + 4, ram, 4);
        bus_write(g2 + 8, 0x80000000u | bytes, 4);
        bus_write(g2 + 0xC, from_aica ? 1u : 0u, 4);
        bus_write(g2 + 0x14, 1, 4);
        bus_write(g2 + 0x18, 1, 4);
        expect_read(g2 + 0x14, 4, 0);
        expect_read(g2 + 0x18, 4, 0);
        expect((dc::pvr_register(0x005F6900u) & (1u << 15)) != 0, "G2 DMA: interrupt on completion");
        bus_write(0x005F6900u, 1u << 15, 4);
    };
    std::vector<int16_t> audio;
    const auto take = [&] {
        auto held = sound::lock();
        sound::sync();
        sound::take_samples(audio);
    };
    const uint64_t start = dc::samples_at(guest_time, sound::kRate) + 1;
    play_to_sample(start);
    bus_write(kSlot, 0xC200, 2);
    take();

    signal.fill(2000);
    const auto* input = reinterpret_cast<const uint8_t*>(signal.data());
    std::memcpy(ram_end, input, 16);
    std::memcpy(memory.ram(), input + 16, bytes - 16);
    play_to_sample(start + 12);
    transfer(false);
    take();
    expect(audio.size() == 24 && std::all_of(audio.begin(), audio.end(), [](int16_t s) { return s == 1000; }),
           "G2 DMA: a refill across a RAM mirror must preserve the previous twelve frames");
    play_to_sample(start + 20);
    take();
    expect(audio.size() == 16 && audio[14] == 2000 && audio[15] == 2000,
           "G2 DMA: playback uses the new samples after the refill");

    std::memset(ram_end, 0, 16);
    std::memset(memory.ram(), 0, bytes - 16);
    transfer(true);
    expect(std::memcmp(ram_end, input, 16) == 0 && std::memcmp(memory.ram(), input + 16, bytes - 16) == 0,
           "G2 DMA: sound RAM readback across the mirror matches the uploaded bytes");
    rt::g_mem = previous;
}

// 30 s bounds a hang: the sound CPU's thread may get no core for seconds while other builds load the computer
// (2 s wasn't always enough then).
template <class Ready>
void wait_for(Ready ready, const char* message) {
    using namespace std::chrono_literals;
    const auto until = std::chrono::steady_clock::now() + 30s;
    while (!ready()) {
        expect(std::chrono::steady_clock::now() < until, message);
        std::this_thread::sleep_for(1ms);
    }
}

void restart_sound_cpu() {
    using namespace qilin::rt;
    expect_read(kResetReg, 1, 1);
    bus_write(kResetReg, 0, 1);
    wait_for([] { return arm_starts.load() == 1; }, "the sound CPU did not leave reset");
    bus_write(kResetReg, 1, 1);
    bus_write(kResetRam, 17, 4);
    bus_write(kResetReg, 0, 1);
    resume_old_driver.store(true);
    wait_for([] { return bus_read(kResetRam, 4) == 18; }, "the old sound CPU touched RAM after reset or the new CPU did not start");
    expect(arm_starts.load() == 2, "the sound CPU was started more than once for one reset release");
    bus_write(kResetReg, 1, 1);
}

// The third start runs a driver whose FIQ handler reloads timer A (0xD4, a wrap every 44
// samples) and acknowledges it: serviced late, its tick must keep the chip's period.
void timer_reload_from_handler() {
    using qilin::rt::bus_write;
    using namespace std::chrono_literals;
    constexpr uint32_t timer = 0x00702890, scieb = 0x0070289C, scire = 0x007028A4, scilv0 = 0x007028A8;
    const uint64_t base = dreamcast::samples_at(guest_time, dreamcast::sound::kRate) + 1;
    play_to_sample(base);
    bus_write(scire, 0x7FF, 2);
    bus_write(scilv0, 0x40, 1);  // timer A at level 1
    bus_write(timer, 0xD4, 2);
    bus_write(scieb, 0x40, 2);
    bus_write(kResetReg, 0, 1);
    wait_for([] { return arm_starts.load() == 3; }, "the timer driver did not start");
    play_to_sample(base + 44 + 30);  // its first wrap, taken 30 samples late
    wait_for([] { return handler_fiqs.load() == 1; }, "the timer driver's interrupt was not taken");
    expect_read(timer, 1, 0xD4 + 30);  // reloaded at the wrap: the 30 samples since have counted
    play_to_sample(base + 88 + 100);  // the wraps at +88, +132 and +176, all found at +188
    wait_for([] { return handler_fiqs.load() == 4; }, "a late handler's reload lost the timer's wraps since");
    std::this_thread::sleep_for(20ms);
    expect(handler_fiqs.load() == 4, "the timer interrupted more often than it wrapped");
    expect_read(timer, 1, 0xD4 + 12);
    bus_write(kResetReg, 1, 1);
}

// The fourth start runs a driver that goes round as fast as it can, 512 cycles a turn: one turn
// a sample at the chip's 22.5792 MHz. With the chip's time stopped it goes no further than its
// budget lets it (the 20 ms it may catch up and the 1 ms it may run ahead, and the host's
// lateness), and goes on at a turn a sample as the time moves on. It starts from the chip's time,
// not with the lead the earlier drivers' polls-free loops built up.
void cycle_budget() {
    using qilin::rt::bus_write;
    using namespace std::chrono_literals;
    constexpr uint32_t scieb = 0x0070289C;
    bus_write(scieb, 0, 2);  // no timer interrupts: only the budget decides
    play_to_sample(dreamcast::samples_at(guest_time, dreamcast::sound::kRate) + 2000);
    bus_write(kResetReg, 0, 1);
    wait_for([] { return arm_starts.load() == 4; }, "the scanning driver did not start");
    // A start is at the chip's time: the 44 turns it may run ahead, not the 2000 samples since
    // the last driver's time.
    wait_for([] { return scan_turns.load() >= 40; }, "the cycle budget held the new driver back");
    std::this_thread::sleep_for(30ms);
    const uint64_t first = scan_turns.load();
    expect(first <= 44 + 2, "a new driver ran past the chip's time");
    // Held for longer than 256 of the budget's rounds: they don't count as the driver idling (an
    // idle wait's end gave the ARM's lead away, and the scan went on 44 turns each time).
    std::this_thread::sleep_for(400ms);
    expect(scan_turns.load() <= first + 2, "the scan went on with the chip's time stopped");
    play_to_sample(dreamcast::samples_at(guest_time, dreamcast::sound::kRate) + 441);  // 10 ms
    wait_for([&] { return scan_turns.load() >= first + 441 - 300; }, "the scan didn't go on as the chip's time did");
    std::this_thread::sleep_for(30ms);
    const uint64_t second = scan_turns.load();
    expect(second <= first + 441 + 300, "the scan ran ahead of the chip's time");
    // Fallen 2000 samples behind (a preempted thread), the ARM catches up 882 of them (20 ms),
    // and the 44 it may run ahead.
    play_to_sample(dreamcast::samples_at(guest_time, dreamcast::sound::kRate) + 2000);
    wait_for([&] { return scan_turns.load() >= second + 900; }, "the cycle budget held the scan below the chip's pace");
    std::this_thread::sleep_for(30ms);
    expect(scan_turns.load() <= second + 926 + 300, "the scan caught up more than 20 ms");
    bus_write(kResetReg, 1, 1);
}

// The sound CPU's waits (sound_wait.hpp), on whichever OS this runs: a sleep that times out, one a
// signal from another thread ends, one a signal of the other kind doesn't, and the early wake.
void sound_waits() {
    namespace sw = shinobi::sound_wait;
    using namespace std::chrono_literals;
    using host_clock = std::chrono::steady_clock;
    const auto since = [](host_clock::time_point from) { return host_clock::now() - from; };

    // The early wake is bounded: however late the host is, an idle wait for an interrupt a
    // millisecond away is still a sleep (a lateness above about 0.65 ms once left none).
    sw::Lateness late;
    for (int i = 0; i < 2000; ++i) late.taken(100'000, 100'000 + 3'000'000);
    expect(late.early() == sw::Lateness::kMaxEarly, "the early wake isn't bounded");
    expect(sw::sleep_before(1'000'000, late.early()) >= sw::kMinSleep, "a wait a millisecond long wasn't slept");
    expect(sw::sleep_before(5'000'000, 0) == sw::kMaxSleep && sw::sleep_before(sw::kMinSleep - 1, 0) == 0,
           "a sleep isn't held between kMinSleep and kMaxSleep");
    // It follows the wakes' 90th percentile: a host whose wakes come on a 0.5 ms grid (Windows'),
    // and one that's always 60 us late.
    sw::Lateness grid, steady;
    for (int i = 0; i < 4000; ++i) grid.taken(0, 10'000 + (i * 7919) % 500'000), steady.taken(0, 60'000);
    expect(grid.estimate() > 400'000 && grid.estimate() < 500'000, "the lateness estimate missed a 0.5 ms grid's 90th percentile");
    expect(steady.estimate() > 50'000 && steady.estimate() < 80'000, "the lateness estimate missed a steady host's");
    for (int i = 0; i < 4000; ++i) grid.taken(0, 0);
    expect(grid.estimate() == 0, "the lateness estimate didn't come down");

    sw::Waits waits;
    auto start = host_clock::now();
    expect(waits.sleep_for(20'000'000, 0, std::nullopt) && since(start) >= 19ms, "a sleep with no signal didn't last");
    // A signal before the sleep (after its count was read), or one while not asleep, doesn't end a
    // later sleep, but one since the count was read does.
    waits.signal(sw::Waits::kRegisters);
    start = host_clock::now();
    expect(!waits.sleep_for(10'000'000'000, 0, std::nullopt) && since(start) < 5s, "a signal already given didn't end the sleep");
    start = host_clock::now();
    expect(waits.sleep_for(20'000'000, waits.count(sw::Waits::kRegisters), std::nullopt) && since(start) >= 19ms,
           "a signal from before the count was read ended the sleep");
    // Signals from another thread while asleep: a register store wakes both kinds of sleep; a
    // sound RAM store only the one that waits for it.
    for (const bool ram : {false, true}) {
        const uint64_t seen = waits.count(sw::Waits::kRegisters), seen_ram = waits.count(sw::Waits::kRam);
        std::thread other([&] {
            std::this_thread::sleep_for(20ms);
            waits.signal(ram ? sw::Waits::kRam : sw::Waits::kRegisters);
        });
        start = host_clock::now();
        const bool timed_out = waits.sleep_for(10'000'000'000, seen, seen_ram);
        other.join();
        expect(!timed_out && since(start) < 5s, "a signal from another thread didn't wake the sleep");
    }
    const uint64_t seen = waits.count(sw::Waits::kRegisters);
    std::thread other([&] {
        std::this_thread::sleep_for(5ms);
        waits.signal(sw::Waits::kRam);
    });
    start = host_clock::now();
    const bool timed_out = waits.sleep_for(60'000'000, seen, std::nullopt);
    other.join();
    expect(timed_out && since(start) >= 59ms, "a sound RAM store woke a sleep for register stores only");
}

void sh4_timers() {
    using qilin::rt::bus_write;
    constexpr uint32_t tstr = 0xFFD80004, tcor = tstr + 4, tcnt = tcor + 4, tcr = tcnt + 4;
    dreamcast::map_sh4_peripherals();
    bus_write(tcr, 4, 2);  // divide the 50 MHz peripheral clock by 1024
    bus_write(tcnt, 100000, 4);
    bus_write(tstr, 1, 1);
    guest_time += 1'024'000'000;  // exactly 50,000 ticks
    expect_read(tcnt, 4, 50000);
    guest_time += 10240;  // half a timer tick
    bus_write(tstr, 3, 1);        // start timer 1 without shifting timer 0
    guest_time += 10240;
    expect_read(tcnt, 4, 49999);

    bus_write(tcnt, 2, 4);
    bus_write(tcor, 9, 4);
    guest_time += 4 * 20480;
    bus_write(tcor, 19, 4);
    expect_read(tcnt, 4, 8);      // the new reload value applies to the next wrap
    expect_read(tcr, 2, 0x104);
    bus_write(tcr, 4, 2);
    bus_write(tcnt, 0, 4);
    guest_time += 20480;
    bus_write(tcnt, 30, 4);
    expect_read(tcr, 2, 0x104);  // writing the counter doesn't acknowledge an interrupt

    constexpr uint32_t ipra = 0xFFD00004u;
    qilin::rt::map({ipra, ipra + 2, "test timer priority", [](uint32_t, unsigned) { return 0x5000u; }, nullptr});
    bus_write(tcnt, 3, 4);
    bus_write(tcr, 0x24, 2);  // enable and acknowledge
    expect_read(tcr, 2, 0x24);
    qilin::rt::Context context;
    context.sr = 0xF0;
    uint64_t next = UINT64_MAX;
    expect(!dreamcast::timer_interrupts(context, next) && next == guest_time + 4 * 20480,
           "TMU underflow deadline must use the remaining prescaled ticks");
    guest_time = next;
    next = UINT64_MAX;
    expect(dreamcast::timer_interrupts(context, next) && next == UINT64_MAX && !tmu_interrupts,
           "a masked underflow stays pending without waking the scheduler again");
    context.sr = 0;
    expect(!dreamcast::timer_interrupts(context, next) && next == guest_time + 20 * 20480 && tmu_interrupts == 1,
           "an acknowledged interrupt must schedule the next wrap");
    expect_read(tcr, 2, 0x24);
    ++guest_time;
    next = UINT64_MAX;
    expect(!dreamcast::timer_interrupts(context, next) && tmu_interrupts == 1,
           "the same timer underflow must not reassert after acknowledgement");
    guest_time = next;
    bus_write(tstr, 0, 1);
    next = UINT64_MAX;
    expect(!dreamcast::timer_interrupts(context, next) && tmu_interrupts == 2 && next == UINT64_MAX,
           "stopping a timer must preserve a latched interrupt without scheduling more wraps");
}
}  // namespace

namespace dreamcast {
uint64_t guest_ns() { return guest_time; }
bool guest_clock_paused() { return false; }
bool exact_time() { return false; }
void add_exact_step(void (*)()) {}
void interrupt_pending() { ++interrupts; }
}

namespace dreamcast::maple {
void start() { std::abort(); }
void clear_hardware_trigger() { std::abort(); }
}
namespace dreamcast::video { void render() { std::abort(); } }

namespace dreamcast::game {
void timer_interrupt(qilin::rt::Context&, uint32_t event) {
    expect(event == 0x400, "unexpected TMU interrupt");
    ++tmu_interrupts;
    qilin::rt::bus_write(0xFFD80010u, 0x24, 2);
}
}

namespace qilin::arm_rt {
// The SHA-256 of the zero-length driver the Session below checks at each reset release.
extern const char g_driver_sha256[] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
}

namespace qilin::armgen {
void arm_000000(arm_rt::Context& c) {
    expect(c.control == (arm_rt::kSvc | arm_rt::kFiqDisable | arm_rt::kIrqDisable) && c.r[0] == 0,
           "the restarted ARM core did not begin with a fresh context");
    c.r[0] = 1;
    const unsigned start = arm_starts.fetch_add(1);
    if (start == 0) {
        while (!resume_old_driver.load()) std::this_thread::yield();
        arm_rt::st(0x200, 0, 4);
    } else if (start == 1) {
        arm_rt::st(0x200, arm_rt::ld(0x200, 4) + 1, 4);
    } else if (start == 2) {
        // The timer driver: FIQ on, and a main loop that only waits.
        c.control &= ~arm_rt::kFiqDisable;
        for (;;) QILIN_ARM_POLL();
    } else {
        // The scanning driver: FIQ on, and a main loop that goes round without waiting, a
        // sample's worth of the chip's cycles a turn (127 instructions and a store: 512).
        c.control &= ~arm_rt::kFiqDisable;
        for (uint32_t turn = 1;; ++turn) {
            QILIN_ARM_POLL();
            QILIN_ARM_CYCLES(127);
            arm_rt::st(0x300, turn, 4);  // a store that changes something: it isn't waiting
            scan_turns.fetch_add(1);
        }
    }
    for (;;) (void)arm_rt::ld(0x200, 4);
}
// The timer driver's FIQ handler: timer A reloaded first, as 18 Wheeler's does, then acknowledged.
void arm_00001c(arm_rt::Context& c) {
    expect(arm_rt::ld(0x802D00u, 4) == 1, "the timer's interrupt came at the wrong level");
    arm_rt::st(0x802890u, 0xD4, 4);
    arm_rt::st(0x8028A4u, 0x40, 4);
    arm_rt::st(0x802D04u, 1, 4);
    ++handler_fiqs;
    c.ret = c.r[14] - 4;
    arm_rt::restore_cpsr(c, 0x1Cu);
}
}

namespace qilin::rt {
// No lifted SH-4 functions are needed by this bus test.
extern const FnEntry g_functions[] = {{0, nullptr, false, false}};
extern const size_t g_function_count = 0;
extern const JumpSiteEntry g_jump_sites[] = {{0, nullptr}};
extern const size_t g_jump_site_count = 0;
}

int main() {
    using qilin::rt::bus_write;
    qilin::GdRom disc;
    const auto disc_file = make_disc(disc);
    const shinobi::DiscAudio cd_audio(disc);
    dreamcast::map_aica(&cd_audio);
    const shinobi::sound_cpu::Session sound_cpu(0);  // no driver bytes (the empty one's hash): the stand-in below runs
    // Channels 1-3's envelope: AR 31 (full level at once), D1R/D2R 0 and DL 0 (it holds in the second decay), RR 31.
    // Words 4 and 5 left 0 would be an attack that never rises: silent.
    // Word 10 sets LPOFF (bit 5): with it clear and FLV0 0 the filter is closed, silent too.
    for (uint32_t voice = 0; voice < 3; ++voice) {
        bus_write(kSlot + voice * 0x80 + 0x10, 0x1F, 4);
        bus_write(kSlot + voice * 0x80 + 0x14, 0x1F, 4);
        bus_write(kSlot + voice * 0x80 + 0x28, 0x20, 4);
    }
    bus_write(kSlot + 8, 2, 4);      // LSA
    bus_write(kSlot + 12, 0x104, 4); // LEA (exclusive)
    bus_write(kSlot, 0xC200, 4);     // KYONEX, KYONB, looping PCM16
    bus_write(0x0070280C, 0x100, 4); // monitor channel 1

    play_to_sample(0x103);
    expect_read(kPosition, 1, 3);
    expect_read(kPosition + 1, 1, 1);
    expect_read(kPosition, 2, 0x103);
    expect_read(kStatus, 4, 0x4000);  // SGC: the second decay, at full level

    play_to_sample(0x104);
    expect_read(kPosition, 4, 2);
    expect_read(kStatus, 1, 0);
    expect_read(kStatus + 1, 1, 0xC0);
    expect_read(kStatus + 1, 1, 0x40);

    play_to_sample(0x206);
    expect_read(kStatus, 2, 0xC000);
    expect_read(kStatus, 4, 0x4000);
    play_to_sample(0x308);
    expect_read(kStatus, 4, 0xC000);
    expect_read(kStatus, 2, 0x4000);
    streamed_refills();
    sound_timers();
    sh4_timers();
    mixer_catch_up();
    mixer_blocks();
    disc_audio();
    std::error_code held_open;  // (Windows, by the reader: it stays in the temporary folder)
    std::filesystem::remove(disc_file, held_open);
    sound_dma();
    restart_sound_cpu();
    timer_reload_from_handler();
    cycle_budget();
    sound_waits();
    qilin::rt::end(0);  // process-lifetime sound worker, as in the game
}
