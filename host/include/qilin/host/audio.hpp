// Sound out: interleaved 16-bit stereo through an SDL audio stream on the
// default playback device. push() may be called from any thread.
//
// The sound waits in a queue of our own (AudioQueue), which the device's
// thread empties as it plays (SDL asks for what it needs: the stream itself
// holds next to nothing), so what is queued is known exactly, and it stays
// bounded whatever happens on either side:
// - The guest makes sound by the host's clock and the sound card plays it by
//   its own crystal; the two differ by up to a few hundred parts per million,
//   so a plain queue slowly fills (latency creeps up) or drains (gaps).
//   push() keeps it near the target by playing up to 0.5% faster or slower (a
//   pitch change far below hearing), steered by the queue's smoothed length.
// - Whenever one side stops for a moment (the game for a long disc read, the
//   sound device for a dropout under load) the queue is left longer by that
//   much once both run again, and at 0.5% that takes minutes to play off: heard
//   as sound that lags the picture. Past the cap, the oldest sound is dropped
//   down to the target: the time is already lost, and the lag isn't kept.
// - Run dry, it plays nothing until the target's worth has gathered again,
//   one gap rather than many small ones.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

struct SDL_AudioStream;

namespace qilin::host {

// The queue's rules, on their own (no device): frames are left/right pairs.
class AudioQueue {
public:
    AudioQueue(size_t target_frames, size_t cap_frames) { set_limits(target_frames, cap_frames); }

    size_t size() const { return queued_; }
    bool playing() const { return playing_; }
    void set_limits(size_t target_frames, size_t cap_frames) { target_ = std::max(size_t{1}, target_frames), cap_ = std::max(cap_frames, target_); }

    // Add sound. Over the cap, the oldest goes, down to the target.
    size_t push(const int16_t* lr, size_t frames) {
        if (!frames) return 0;
        size_t dropped = 0;
        if (frames > cap_ || queued_ > cap_ - frames) {
            dropped = queued_ + frames - target_;
            if (frames >= target_) {
                lr += (frames - target_) * 2;
                frames = target_;
                head_ = queued_ = 0;
            } else {
                advance(dropped);
            }
        }
        const size_t needed = queued_ + frames;
        if (needed > capacity()) {
            std::vector<int16_t> larger(std::min(cap_, std::max(needed, capacity() * 2)) * 2);
            size_t offset = 0;
            segments(queued_, [&](const int16_t* src, size_t n) {
                std::memcpy(larger.data() + offset * 2, src, n * 2 * sizeof(int16_t));
                offset += n;
            });
            data_.swap(larger);
            head_ = 0;
        }
        const size_t tail = wrap(head_ + queued_);
        const size_t first = std::min(frames, capacity() - tail);
        std::memcpy(data_.data() + tail * 2, lr, first * 2 * sizeof(int16_t));
        if (first < frames) std::memcpy(data_.data(), lr + first * 2, (frames - first) * 2 * sizeof(int16_t));
        queued_ = needed;
        return dropped;
    }

    // Deliver up to two contiguous spans, oldest first. The sink consumes
    // the samples by return, without retaining pointers into the queue.
    template <class Sink>
    size_t drain(size_t frames, bool& ran_dry, Sink&& sink) {
        ran_dry = false;
        if (!frames) return 0;
        if (!playing_) {
            // An oversized callback can exceed the queue's capacity after
            // a device change. Start with available audio in that case.
            const size_t minimum = frames <= cap_ ? std::max(target_, frames) : target_;
            if (queued_ < minimum) return 0;
            playing_ = true;
        }
        const size_t count = std::min(frames, queued_);
        segments(count, sink);
        advance(count);
        if (count < frames) playing_ = false, ran_dry = true;
        return count;
    }

    size_t pull(int16_t* out, size_t frames, bool& ran_dry) {
        return drain(frames, ran_dry, [&](const int16_t* src, size_t n) {
            std::memcpy(out, src, n * 2 * sizeof(int16_t));
            out += n * 2;
        });
    }

    void clear() { head_ = queued_ = 0, playing_ = false; }

private:
    std::vector<int16_t> data_;
    size_t head_ = 0, queued_ = 0;  // in stereo frames
    size_t target_, cap_;
    bool playing_ = false;

    size_t capacity() const { return data_.size() / 2; }
    size_t wrap(size_t at) const { return at < capacity() ? at : at - capacity(); }

    void advance(size_t frames) {
        queued_ -= frames;
        head_ = queued_ ? wrap(head_ + frames) : 0;
    }

    template <class Sink>
    void segments(size_t count, Sink&& sink) const {
        if (!count) return;
        const size_t first = std::min(count, capacity() - head_);
        sink(data_.data() + head_ * 2, first);
        if (first < count) sink(data_.data(), count - first);
    }
};

class AudioOut {
public:
    // Queued sound aimed for, the latency it adds: 40 ms, or more where the device takes its
    // sound in pieces too large for that (twice a piece and 10 ms). The cap is twice the target.
    static constexpr double kTargetMs = 40.0;

    // On the playback device of that name (empty: the system's default, followed when it changes);
    // one that isn't there is reported and the default used. Playback outages are reported and
    // retried; the game keeps running.
    explicit AudioOut(std::string device = {}, unsigned initial_rate = 32000);
    // The playback devices' names, for choosing one (the settings menu).
    static std::vector<std::string> playback_devices();
    ~AudioOut();
    AudioOut(const AudioOut&) = delete;
    AudioOut& operator=(const AudioOut&) = delete;

    // Queue `frames` left/right pairs at `rate` Hz.
    void push(const int16_t* left_right, size_t frames, unsigned rate);

    void set_volume(unsigned percent, bool muted = false);

    // Now and then from the thread that pushes (it keeps its own count): a
    // device that stopped asking for sound for a second (unplugged, lost) is
    // left for the system's default. Returns what changed, for the log
    // (empty: nothing). With no device at all, push tries again each second.
    std::string keep_playing();
    // Tests: the device stops asking for sound, as an unplugged one does.
    void stop_device_for_test();
    // The device stopped (true) or playing again: for an app sent to the
    // background (iPadOS). A device opened again meanwhile stays as asked.
    void set_paused(bool paused);

    double target_ms() const { const std::lock_guard lock(device_mutex_); return target_ms_; }

    // Since the last call (any thread): how much was queued on average and at
    // most, the playback speed, how often the queue ran dry, and how often and
    // how much of it was dropped for being over the cap.
    struct Stats {
        double average_ms = 0, max_ms = 0, ratio = 1, dropped_ms = 0;
        uint32_t pushes = 0, empty = 0, dropped = 0, callbacks = 0;
        uint32_t open_failures = 0, recoveries = 0;
        double outage_ms = 0;  // submitted sound discarded while no stream was available
    };
    Stats take_stats();

private:
    void feed(SDL_AudioStream* stream, int bytes);
    bool try_open();  // construction or device_mutex_ held; no callback until resume
    void close();     // device_mutex_ held; destroy waits for the callback
    void unavailable(const char* reason);
    void mark_failed(const char* reason);
    mutable std::mutex device_mutex_;  // pointer/lifecycle, then SDL stream lock
    bool audio_initialized_ = false, warned_ = false, paused_ = false;
    std::chrono::steady_clock::time_point retry_at_{};
    std::atomic<bool> failed_{false};
    std::atomic<uint32_t> open_failures_{0}, recoveries_{0};
    std::atomic<uint64_t> outage_us_{0};

    SDL_AudioStream* stream_ = nullptr;
    std::string device_;          // the device asked for by name; empty: the default
    bool device_missing_ = false;  // it wasn't there (reported once)
    bool fallback_ = false;        // the named device stopped: the default for the rest of the run
    std::atomic<uint64_t> feeds_{0};  // the device's callbacks so far
    uint64_t feeds_seen_ = 0, checked_ns_ = 0;  // keep_playing's own
    unsigned silent_ = 0;
    unsigned rate_ = 0;
    double target_ms_ = kTargetMs, device_period_ms_ = 0;
    double smoothed_ms_ = kTargetMs, ratio_ = 1.0;  // the pushing thread's own
    // SDL stream lock protects the queue, format and resampler state, including callbacks.
    float gain_ = 1.0f;
    AudioQueue queue_{0, 0};
    std::atomic<uint64_t> sum_us_{0}, dropped_us_{0};
    std::atomic<uint32_t> max_us_{0}, pushes_{0}, empty_{0}, dropped_{0}, ratio_ppm_{1000000}, callbacks_{0};
};

// The playback speed for a queue of `smoothed_ms` against `target_ms`: up to
// 0.5% faster when over, slower when under; 0.4% per target's worth of error,
// so 40 ms too much drains in about 10 s.
inline double audio_rate_ratio(double smoothed_ms, double target_ms) {
    const double err = (smoothed_ms - target_ms) / target_ms;
    return 1.0 + std::clamp(0.004 * err, -0.005, 0.005);
}

}  // namespace qilin::host
