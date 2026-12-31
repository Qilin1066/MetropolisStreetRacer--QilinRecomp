// One thread, kept, that does the disc image's reads one after another while the thread that needs them waits: a read
// can hang in the system instead of failing (a drive waking up, a network folder out of reach: up to a minute), and
// what waits for it must be able to do something else then. (The first idea is Tokyo Bus Guide's.) Handing a read over
// costs some millionths of a second. Runtime code: no std::format.
#pragma once

#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

#include "qilin/host/short_memory.hpp"

namespace dreamcast {

class DiscHand {
public:
    // `first`: what the thread does before anything else (its priority).
    explicit DiscHand(std::function<void()> first = [] {})
        : thread_(qilin::host::needed_thread([this, first] {
              first();
              run();
          })) {}
    DiscHand(const DiscHand&) = delete;
    DiscHand& operator=(const DiscHand&) = delete;
    ~DiscHand() {
        {
            const std::lock_guard held(mutex_);
            stopping_ = true;
        }
        begun_.notify_one();
        thread_.join();
    }

    // Begins `read` (kept by the caller until it is over, as the one before it must be).
    void begin(const std::function<bool()>& read) {
        {
            const std::lock_guard held(mutex_);
            read_ = &read;
        }
        begun_.notify_one();
    }
    // Whether it is over, waited for that long at most; and then what it said (false too for one that threw).
    bool over(std::chrono::milliseconds patience) {
        std::unique_lock held(mutex_);
        return over_.wait_for(held, patience, [&] { return !read_; });
    }
    bool ok() {
        const std::lock_guard held(mutex_);
        return ok_;
    }

private:
    std::mutex mutex_;
    std::condition_variable begun_, over_;
    const std::function<bool()>* read_ = nullptr;
    bool ok_ = false, stopping_ = false;
    std::thread thread_;  // (last: it uses the rest)

    void run() {
        std::unique_lock held(mutex_);
        for (;;) {
            begun_.wait(held, [&] { return stopping_ || read_; });
            if (!read_) return;
            const auto& read = *read_;
            held.unlock();
            bool ok = false;
            try {
                ok = read();
            } catch (const std::exception&) {  // (out of memory: a read that failed, tried again as one)
            }
            held.lock();
            ok_ = ok, read_ = nullptr;
            over_.notify_all();
        }
    }
};

}  // namespace dreamcast
