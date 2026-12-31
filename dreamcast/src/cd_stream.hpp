// CD audio's samples ahead of the play (sound.cpp), read by a thread of their own.
//
// The mixer renders by guest time with the sound lock held, so it never waits for the disc: it asks for
// the sectors it is at, and what the drive hasn't given yet is silence for the music alone. The play's
// place comes from the guest's clock, not from here, so the music goes on at the right place once the
// drive answers (one that was asleep takes 3 seconds and more).
//
// Read in blocks of 16 sectors (213 ms): first what plays next, over the end into the play's repeats, up
// to 4.3 s ahead; then the first 1.3 s of every audio track, kept, so a track the game starts is there at
// once, whatever the drive does. What couldn't be read is silence and, while a play is on, is tried again
// twice a second: a drive that was lost and is back gives the music back at once.
// Runtime code: no std::format.
#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cd_audio.hpp"
#include "qilin/host/short_memory.hpp"

namespace dreamcast {

class CdStream {
public:
    static constexpr uint32_t kSamplesPerSector = 2 * 588;
    static constexpr uint32_t kBlock = 16, kAhead = 20, kHead = 6, kMostHeads = 32;  // sectors, and blocks, and tracks

    // The play as it stands: disc sectors, `end` after the last, `repeats` left (15: for ever).
    struct Play {
        uint32_t start = 0, end = 0, repeats = 0, at = 0;
    };
    // `failed`: called on the reading thread for a sector that can't be read (it is silence).
    using Failed = void (*)(uint32_t sector, const char* why);

    // The disc must outlive the stream.
    CdStream(const CdAudio& disc, Failed failed) : disc_(disc), failed_(failed) {
        for (const CdTrack& t : disc.tracks()) {
            if (!t.audio || t.end <= t.start || heads_.size() >= size_t{kMostHeads} * kHead) continue;
            for (uint32_t k = 0, from = t.start; k < kHead && from < t.end; ++k, from += kBlock) heads_.push_back({from, std::min(kBlock, t.end - from)});
        }
        thread_ = qilin::host::needed_thread([this] { run(); });
    }
    CdStream(const CdStream&) = delete;
    CdStream& operator=(const CdStream&) = delete;
    // (Waits for a read under way.)
    ~CdStream() {
        {
            const std::lock_guard held(mutex_);
            stop_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }

    // The next functions are for one thread at a time (the sound lock's holder), and only `wait` waits.

    // The samples from `play.at`'s sector on, and how many sectors of them follow each other; null: not read
    // yet. They stay until the next call.
    const int16_t* find(const Play& play, uint32_t& sectors) {
        // (A damaged one is asked for anew each time: it may have been read since.)
        if (const Block* b = current_; b && !b->damaged && b->from <= play.at && play.at - b->from < b->count && same(play)) return within(*b, play, sectors);
        bool due = false;
        {
            const std::lock_guard held(mutex_);
            play_ = play;
            asked_ = Clock::now();
            plan();
            current_ = nullptr;
            for (const auto& b : blocks_)
                if (b->ready && b->from <= play.at && play.at - b->from < b->count) {
                    current_ = b.get();
                    break;
                }
            due = missing() || damaged();
        }
        if (due) changed_.notify_all();
        return current_ ? within(*current_, play, sectors) : nullptr;
    }
    // A play begins: its first sectors are read before anything else, and what couldn't be read is tried again.
    void begin(const Play& play) {
        {
            const std::lock_guard held(mutex_);
            play_ = play;
            asked_ = Clock::now();
            plan();
            current_ = nullptr;
            let_go_damaged();
        }
        changed_.notify_all();
    }
    // Until the sector at `play.at` is there, however long the drive takes: a capture leaves nothing out.
    const int16_t* wait(const Play& play, uint32_t& sectors) {
        for (;;) {
            if (const int16_t* const samples = find(play, sectors)) return samples;
            std::unique_lock held(mutex_);
            read_.wait(held, [&] {
                return std::ranges::any_of(blocks_, [&](const auto& b) { return b->ready && b->from <= play.at && play.at - b->from < b->count; });
            });
        }
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds kAgain{500};  // between two tries of what couldn't be read
    static constexpr std::chrono::seconds kPlaying{1};       // a play asks at every block (213 ms); past this it stands

    struct Range {
        uint32_t from = 0, count = 0;
    };
    struct Block {
        uint32_t from = 0, count = 0;
        bool ready = false;    // false: free, or the reading thread's
        bool damaged = false;  // some of it couldn't be read
        uint32_t tries = 0;    // since then
        std::vector<int16_t> samples;
    };

    // (A block read for a play of several tracks can go on past this one's end.)
    static const int16_t* within(const Block& b, const Play& play, uint32_t& sectors) {
        const uint32_t into = play.at - b.from;
        sectors = std::min(b.count - into, play.end - play.at);
        return b.samples.data() + size_t{into} * kSamplesPerSector;
    }
    bool same(const Play& play) const { return play.start == play_.start && play.end == play_.end && play.repeats == play_.repeats; }

    // The blocks the play needs next, in its order.
    void plan() {
        wanted_.clear();
        if (play_.at < play_.start || play_.at >= play_.end) return;
        uint32_t from = play_.start + (play_.at - play_.start) / kBlock * kBlock, repeats = play_.repeats;
        while (wanted_.size() < kAhead + 1) {
            const Range next{from, std::min(kBlock, play_.end - from)};
            if (std::ranges::any_of(wanted_, [&](const Range& r) { return r.from == next.from; })) break;  // (a short loop, all of it)
            wanted_.push_back(next);
            if ((from += next.count) < play_.end) continue;
            if (!repeats) break;
            if (repeats < 15) --repeats;
            from = play_.start;
        }
    }
    static bool in(const std::vector<Range>& ranges, const Block& b) {
        return std::ranges::any_of(ranges, [&](const Range& r) { return r.from == b.from && r.count == b.count; });
    }
    const Range* missing() const {
        const auto absent = [&](const Range& r) {
            return std::ranges::none_of(blocks_, [&](const auto& b) { return b->ready && b->from == r.from && b->count == r.count; });
        };
        if (const auto r = std::ranges::find_if(wanted_, absent); r != wanted_.end()) return &*r;
        if (const auto r = std::ranges::find_if(heads_, absent); r != heads_.end()) return &*r;
        return nullptr;
    }

    // Of what the play needs and couldn't be read, the one tried least, the play's next first; null: nothing.
    Block* damaged() const {
        Block* least = nullptr;
        for (const auto* ranges : {&wanted_, &heads_})
            for (const Range& r : *ranges)
                for (const auto& b : blocks_)
                    if (b->ready && b->damaged && b->from == r.from && b->count == r.count && (!least || b->tries < least->tries)) least = b.get();
        return least;
    }
    // (They are missing then, and read afresh.)
    void let_go_damaged() {
        for (const auto& b : blocks_)
            if (b->ready && b->damaged) b->ready = false;
    }

    // Until something is to be read: what is missing, or, while a play is on, what couldn't be read and is due
    // again. False: the end.
    bool wait_for_work(std::unique_lock<std::mutex>& held) {
        for (;;) {
            if (stop_) return false;
            if (missing()) return true;
            const auto now = Clock::now();
            if (!damaged() || now - asked_ >= kPlaying) changed_.wait(held);
            else if (now >= again_) return true;
            else changed_.wait_until(held, again_);
        }
    }

    void run() {
        std::unique_lock held(mutex_);
        while (wait_for_work(held)) {
            const Range* const absent = missing();
            Block* const old = absent ? nullptr : damaged();
            const Range next = absent ? *absent : Range{old->from, old->count};
            // A block the play is past and no track's beginning, or a new one.
            auto free = std::ranges::find_if(blocks_, [&](const auto& b) { return b.get() != current_ && (!b->ready || (!in(wanted_, *b) && !in(heads_, *b))); });
            try {
                if (free == blocks_.end()) {
                    blocks_.push_back(std::make_unique<Block>());
                    free = blocks_.end() - 1;
                }
                Block& b = **free;
                b.ready = false;
                b.from = next.from, b.count = next.count;
                held.unlock();
                b.samples.resize(size_t{next.count} * kSamplesPerSector);
                const auto began = Clock::now();
                // (Tried again: whole or not at all, in one read. A drive that is gone, or a bad place, isn't kept busy with it.)
                const bool whole = old ? read_whole(next.from, next.count, b.samples.data()).empty() : read(next.from, next.count, b.samples.data());
                held.lock();
                if (const auto now = Clock::now(); !whole) again_ = now + (old ? std::max<Clock::duration>(kAgain, now - began) : kAgain);
                if (old && !whole) {
                    ++old->tries;
                    continue;
                }
                if (old) let_go_damaged();  // the disc is back: the others are read afresh too, whatever of them can be
                b.damaged = !whole;
                b.tries = 0;
                b.ready = true;
                read_.notify_all();
            } catch (const std::exception&) {  // out of memory: again in a moment, the music silent till then
                if (!held.owns_lock()) held.lock();
                changed_.wait_for(held, std::chrono::seconds(1), [&] { return stop_; });
            }
        }
    }

    // In one read; why it failed, else empty.
    std::string read_whole(uint32_t sector, uint32_t count, int16_t* out) {
        std::string why;
        try {
            if (!reader_) reader_ = disc_.reader();
            if (const auto done = reader_->read(sector, count, one_); !done) why = done.error();
            else if (one_.size() != size_t{count} * kSamplesPerSector) why = "the disc reader returned an incomplete PCM buffer";
        } catch (const std::exception& e) {
            why = e.what();
        }
        if (why.empty()) std::ranges::copy(one_, out);
        return why;
    }
    // A read can cross a data track, a gap, or a damaged sector: smaller ones keep the sound on either side,
    // and a sector that can't be read is silence.
    bool read(uint32_t sector, uint32_t count, int16_t* out) {
        const std::string why = read_whole(sector, count, out);
        if (why.empty()) return true;
        if (count == 1) {
            std::fill_n(out, kSamplesPerSector, int16_t{0});
            failed_(sector, why.c_str());
            return false;
        }
        const bool first = read(sector, count / 2, out);
        const bool second = read(sector + count / 2, count - count / 2, out + size_t{count / 2} * kSamplesPerSector);
        return first && second;
    }

    const CdAudio& disc_;
    const Failed failed_;
    // The reading thread's own.
    std::unique_ptr<CdAudioReader> reader_;
    std::vector<int16_t> one_;
    // The caller's: the block it plays from.
    const Block* current_ = nullptr;

    std::mutex mutex_;  // never held over a read; the rest is under it (current_ is read by the thread under it too)
    std::condition_variable changed_, read_;
    Play play_;
    std::vector<Range> wanted_, heads_;
    std::vector<std::unique_ptr<Block>> blocks_;
    Clock::time_point asked_{}, again_{};  // the play's last asking; the next try of what couldn't be read
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace dreamcast
