// The sound chip's output (the AICA's 64 channels and its two external
// inputs, which carry the GD-ROM drive's CD audio), mixed natively.
//
// The channels play from the registers the driver stand-in writes
// (aica.cpp): the start address, the loop's start and end, the format
// (16- and 8-bit PCM, 4-bit ADPCM and its long-stream form), loop on or off, octave and FNS, the
// direct send level and pan, the total level, the amplitude envelope, the
// effects sends and the effects DSP; a channel starts and is released
// when KYONEX is written, each by its own KYONB, as on the chip. CD audio
// is the drive's: frame addresses advance 75 a second while it plays, and
// its samples come from the dump's audio tracks.
//
// Everything runs by guest time (clock.hpp): the guest's reads see where a
// channel or the disc is at that moment, and the mixer thread renders up to
// the present every few milliseconds, to the host's sound output
// (QILIN_HEADLESS: none) and to QILIN_WAV=<file> if set. One lock guards it
// all: the sound chip's device functions hold it. A long stall advances the
// chip to guest time and retains only the most recent 150 ms of pending PCM.
#pragma once

#include <string>
#include <cstdint>
#include <mutex>
#include <vector>

namespace dreamcast {
class CdAudio;
}

namespace dreamcast::sound {

constexpr unsigned kRate = 44100;  // the chip's output rate

// The lock, and the chip's state under it. `registers` is the sound chip's
// register file (64 KB, aica.cpp), `ram` its 2 MB of sound RAM (the DSP
// writes its ring buffer there).
std::unique_lock<std::mutex> lock();
// Another thread waits in lock(). A holder that keeps the lock from one access to the next (a
// lifted sound CPU's thread) lets it in when it lets go, rather than taking the lock straight back.
bool lock_wanted();
// `disc`: CD audio's tracks and samples (cd_audio.hpp); null where there is none.
void attach(const uint8_t* registers, uint8_t* ram, const CdAudio* disc);

// With the lock held:
void sync();          // render up to the present guest time (or the calling thread's access time, below)
// Render up to `sample` (at kRate from guest time 0), or to the present if that comes first. Nothing
// is rendered again: a change made at a sample already rendered lands at the first one not yet.
void sync_to(uint64_t sample);
// The calling thread's accesses to the chip as of `sample`: sync() on this thread is then
// sync_to(sample) until it is set back to kNow. A lifted sound CPU sets its own clock here, so a
// timer interrupt's handler taken late keys a channel on at the timer's wrap, not when the host
// woke its thread. (No lock needed: the time is the calling thread's.)
constexpr uint64_t kNow = UINT64_MAX;
void set_access_time(uint64_t sample);
// The mixer thread renders only up to `samples` before the present (0, as it starts: up to the
// present), which leaves that much room for a sound CPU's accesses stamped in the past to land at
// their own sample. At most 100 ms. Another thread's sync() still renders to the present.
void hold_back(uint32_t samples);
void take_samples(std::vector<int16_t>& block);  // move out the rendered stereo frames
void key_execute();   // KYONEX written: each channel keyed on or off by its KYONB
// As of the last sync (the driver's per-frame work syncs once, then reads
// every channel at that one moment):
uint32_t position(unsigned channel);  // the sample a channel plays (its CA)
bool finished(unsigned channel);      // a channel without a loop has played to its loop end, or a release ended
// The chip's monitor: 0x2810 (LP bit 15, cleared by reading the high byte; SGC bits 14-13;
// EG bits 12-0) and 0x2814 (CA) of the channel 0x280C's MSLC (bits 13-8) selects.
uint32_t monitor(uint32_t offset, unsigned size);

// CD audio, with the lock held. Play tracks `first` to `last` (from the
// first's index 1 to the last's end), `repeats` more times (15: for ever).
// The state's frame addresses are the sector + 150.
void cd_play(unsigned first, unsigned last, uint32_t repeats);
void cd_pause();
void cd_resume();
struct CdState {
    bool playing = false;
    uint32_t at = 0;  // the frame playing, or where play stopped; 0 before any play
    bool completed = false;  // the last requested repeat reached its end
};
CdState cd_state();

// Called by the mixer thread with the lock held after each render: the
// driver stand-in's per-frame work (aica.cpp).
void set_tick(void (*tick)());

// The output's DC blocking (a high-pass at 4 Hz, as an AC-coupled line output), with the lock
// held: start() turns it on; until then, as in the tests, the mix's levels are exact.
void block_dc(bool on);

// The playback device by name (the settings; empty: the system's default). Asked with every picture: a
// change is taken up by the mixer's thread, which opens the device while the old one plays on.
void set_device(const std::string& name);
// A short chime, left then right then both, over what plays: to hear a device while the game stands still.
void play_test();
// The mixer thread and the host's output; after attach.
void start();
// An exact run (clock.hpp): the frames played so far and the hash of their samples.
struct Heard {
    uint64_t frames = 0, hash = 0xCBF29CE484222325u;
};
Heard exact_heard();
// Close a development WAV after the last complete block.
void finish_capture();
// The output's volume, 0 to 100, or muted (the settings).
void set_volume(unsigned percent, bool muted);
// The music's volume and everything else's, 0 to 100 each (the settings). Music: the disc's audio tracks, and what
// the game streams through sound RAM, a loop it writes anew while it plays.
void set_parts(unsigned music, unsigned effects);
// Both ears alike, the sides' balance (-100 left to 100 right) and night mode (the settings).
void set_shape(bool mono, int balance, bool night);
// The output stopped (the app in the background, iPadOS) or playing again.
void set_paused(bool paused);

}  // namespace dreamcast::sound
