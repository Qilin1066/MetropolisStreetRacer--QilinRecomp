// The saves' history and the restart (save_history.hpp; from Punch-Out's).
#include "save_history.hpp"
#include "file_time.hpp"
#include "path.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <limits>
#include <map>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX  // MinGW defines it already
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#endif

#include "system.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/short_memory.hpp"
#include "qilin/host/writes_under_way.hpp"
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif

namespace dreamcast {
namespace fs = std::filesystem;

namespace {

constexpr size_t kKeep = 5;  // the latest
constexpr size_t kDays = 7;  // and of the days before those, the last copy of each
constexpr uintmax_t kSaveBytes = 0x20000u;
constexpr const char* kHistory = "save-backups";
constexpr const char* kRequest = "restore-save.txt";
constexpr const char* kApplying = "restore-save.applying.txt";
constexpr const char* kRestoreStage = ".qilin-restore";
std::mutex history_mutex;
std::mutex restore_request_mutex;
fs::path preparing_restore;  // protected by history_mutex

// The files that can be saved and restored, and what the menu calls them.
constexpr struct {
    const char* name;
    const char* label;
} kSaves[] = {{"memory_card_a1.bin", "Memory card"}, {"flash.bin", "Console flash memory"}};

const char* label_of(const std::string& name) {
    for (const auto& s : kSaves)
        if (name == s.name) return s.label;
    return nullptr;
}

bool fail(std::string& error, const std::string& text, const std::error_code& ec = {}) {
    error = text + (ec ? ": " + ec.message() : "");
    return false;
}

// A copy in the history: save-backups/<save>.history/<time>-<sequence>.bak,
// nothing else (no other folder, no link). Its save's name in `name`.
bool backup_path(const fs::path& folder, const fs::path& backup, std::string& name, std::string& error, int64_t* saved_at = nullptr, unsigned* saved_sequence = nullptr, bool require_file = true) {
    const fs::path history = folder / kHistory;
    const fs::path relative = backup.lexically_relative(history);
    std::vector<fs::path> parts(relative.begin(), relative.end());
    if (parts.size() != 2 || backup.extension() != ".bak") return fail(error, "not a copy in the saves' history");
    const std::string stamp = qilin::utf8_path(backup.stem());
    constexpr size_t time_width = 20;
    constexpr size_t sequence_width = 6;
    if (stamp.size() != time_width + 1 + sequence_width || stamp[time_width] != '-' || stamp.front() < '0' || stamp.front() > '9')
        return fail(error, "invalid snapshot name");
    const char* time_end = stamp.data() + time_width;
    const char* end = stamp.data() + stamp.size();
    int64_t ticks = 0;
    unsigned sequence = 0;
    const auto time_result = std::from_chars(stamp.data(), time_end, ticks);
    const auto sequence_result = std::from_chars(time_end + 1, end, sequence);
    if (ticks < 0 || time_result.ec != std::errc{} || time_result.ptr != time_end ||
        sequence_result.ec != std::errc{} || sequence_result.ptr != end)
        return fail(error, "invalid snapshot name");
    std::string dir = qilin::utf8_path(parts[0]);
    constexpr std::string_view kSuffix = ".history";
    if (!dir.ends_with(kSuffix)) return fail(error, "not a copy in the saves' history");
    dir.resize(dir.size() - kSuffix.size());
    if (!label_of(dir)) return fail(error, "not a save this program keeps");
    if (!require_file) {
        name = dir;
        return true;
    }
    std::error_code ec;
    for (const fs::path& p : {history, history / parts[0], backup}) {
        const auto status = fs::symlink_status(p, ec);
        if (ec) return fail(error, "cannot inspect a path in the saves' history", ec);
        if (fs::is_symlink(status)) return fail(error, "a link in the saves' history");
    }
    if (!fs::is_regular_file(backup, ec)) return fail(error, "the copy is missing", ec);
    const auto size = fs::file_size(backup, ec);
    if (ec || size != kSaveBytes) return fail(error, "the backup is not a complete 128 KB save image", ec);
    name = dir;
    if (saved_at) *saved_at = ticks;
    if (saved_sequence) *saved_sequence = sequence;
    return true;
}

}  // namespace

bool write_file_safely(const fs::path& file, const uint8_t* data, size_t n, std::string& error) {
    if (!qilin::host::atomic_write(file, {reinterpret_cast<const char*>(data), n})) return fail(error, "cannot replace the file safely");
    error.clear();
    return true;
}

namespace {

std::mutex g_writers_m;
std::vector<SaveWriter*> g_writers;  // (static writers: never removed)
std::atomic<bool> g_news{false};     // a writer has news_ (take_save_news)

}  // namespace

void SaveWriter::set_file(const fs::path& file) {
    std::unique_lock lock(m_);
    if (file_ == file) return;
    idle_.wait(lock, [&] { return !pending_ && !busy_; });
    file_ = file;
    next_.clear();
    failed_ = false;
    news_ = SaveNews::none;
    last_post_.reset();
    backup_pending_ = false;
}

void SaveWriter::post(const uint8_t* data, size_t n) {
    {
        const std::lock_guard lock(m_);
        next_.assign(data, data + n);
        if (!started_) {
            const std::lock_guard all(g_writers_m);
            g_writers.push_back(this);
            try {
                qilin::host::needed_thread([this] { run(); }).detach();  // runs until the process ends
            } catch (...) {
                // No worker can drain a registered writer if thread creation fails.
                g_writers.pop_back();
                throw;
            }
            started_ = true;
        }
        const auto posted = std::chrono::steady_clock::now();
        if (!last_post_ || posted - *last_post_ > std::chrono::seconds(2)) backup_pending_ = true;
        last_post_ = posted;
        if (!pending_) qilin::host::write_posted();  // (a crash waits for it: settle_writes)
        pending_ = true, again_ = false;
    }
    wake_.notify_one();
}

bool SaveWriter::failed() const {
    const std::lock_guard lock(m_);
    return failed_;
}

SaveNews SaveWriter::take_news() {
    const std::lock_guard lock(m_);
    return std::exchange(news_, SaveNews::none);
}

void SaveWriter::finish(bool retry_failed) {
    std::unique_lock lock(m_);
    const auto idle = [&] { return !pending_ && !busy_; };
    idle_.wait(lock, idle);
    if (!retry_failed || !failed_) return;
    qilin::host::write_posted();
    pending_ = again_ = true;
    wake_.notify_one();
    idle_.wait(lock, idle);
}

void SaveWriter::run() {
    std::vector<uint8_t> bytes;
    std::unique_lock lock(m_);
    for (;;) {
        const auto posted = [&] { return pending_; };
        if (!failed_) {
            wake_.wait(lock, posted);
        } else if (!wake_.wait_for(lock, retry_, posted)) {
            // A failed save's last block was tried again only by the next save or on quitting: the
            // game believed it saved, and a program ended from outside lost it.
            if (!failed_ || next_.empty()) continue;  // (another file by now)
            qilin::host::write_posted();
            pending_ = again_ = true;
        }
        bytes.swap(next_);
        const bool again = std::exchange(again_, false);  // (said and logged the first time)
        const bool backup = std::exchange(backup_pending_, false);
        pending_ = false, busy_ = true;
        // set_file waits for busy_ to clear, so the destination stays valid.
        const fs::path& file = file_;
        lock.unlock();
        bool ok = false;
        try {
            const qilin::host::WriteRunning running;
            std::string error;
            // A history copy that can't be made (the save a link into a synced folder, the
            // history folder not writable) is said, and the save is written all the same: the
            // game's save matters more than its history, and refusing it failed every save after.
            if (backup && !backup_save(file.parent_path(), qilin::utf8_path(file.filename()), error)) {
                if (!again) qilin::rt::log("saves: no history copy of %s before this save: %s (saved all the same)", what_, error.c_str());
                error.clear();
            }
            ok = write_file_safely(file, bytes.data(), bytes.size(), error);
            if (!ok && !again) {
                qilin::rt::log("saves: cannot save %s to %s: %s", what_, qilin::utf8_path(file).c_str(), error.c_str());
            }
        } catch (const std::exception& error) {
            qilin::rt::log("saves: %s: %s", what_, error.what());
        } catch (...) {
            qilin::rt::log("saves: unexpected error saving %s", what_);
        }
        lock.lock();
        // Keep the failed image available for shutdown, unless the game
        // posted a newer complete image while this write was running.
        if (!ok) {
            if (!pending_) bytes.swap(next_);
            if (backup) backup_pending_ = true;
        }
        if (ok && failed_) {
            qilin::rt::log("saves: %s is written now, after a write that failed", what_);
            news_ = SaveNews::written, g_news = true;
        } else if (!ok && !again) {
            news_ = SaveNews::waits, g_news = true;
        }
        failed_ = !ok;
        busy_ = false;
        if (!pending_) idle_.notify_all();
    }
}

SaveNews take_save_news() {
    if (!g_news.exchange(false)) return SaveNews::none;
    std::vector<SaveWriter*> writers;
    {
        const std::lock_guard all(g_writers_m);
        writers = g_writers;
    }
    SaveNews news = SaveNews::none;
    bool waiting = false;
    for (SaveWriter* writer : writers) {
        const SaveNews one = writer->take_news();
        if (one == SaveNews::waits || news == SaveNews::none) news = one;
        waiting |= writer->failed();
    }
    return news == SaveNews::written && waiting ? SaveNews::none : news;
}

bool finish_saves() {
    std::vector<SaveWriter*> writers;
    {
        const std::lock_guard all(g_writers_m);
        writers = g_writers;
    }
    bool saved = true;
    for (SaveWriter* writer : writers) {
        writer->finish(true);
        if (writer->failed()) saved = false;
    }
    // The files written in play (the settings, F9's capture: qilin/host/file_writer.hpp), on every way out
    // that finishes the saves (quitting, the game's own exit, a fatal stop's hook, std::terminate).
    if (!qilin::host::wait_for_file_writes())
        std::fprintf(stderr, "settings or a capture: still being written at the exit\n");
    return saved;
}

namespace {

struct Snapshot {
    fs::path directory;
    fs::path created;
};

bool snapshot_save(const fs::path& folder, const std::string& name, Snapshot& snapshot, std::string& error,
                   bool skip_unchanged = false) {
    if (!label_of(name)) return fail(error, "not a save this program keeps");
    const fs::path file = folder / name;
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (ec == std::errc::no_such_file_or_directory || (!ec && status.type() == fs::file_type::not_found)) return error.clear(), true;
    if (ec) return fail(error, "cannot inspect the existing save", ec);
    if (!fs::is_regular_file(status)) return fail(error, qilin::utf8_path(file) + " isn't a plain file");
    const auto size = fs::file_size(file, ec);
    if (ec) return fail(error, "cannot read the existing save size", ec);
    // An incomplete image cannot be restored. Let the next valid write replace it.
    if (size != kSaveBytes) return error.clear(), true;
    std::string image;
    if (!qilin::host::read_file(file, image, nullptr, kSaveBytes))
        return fail(error, "cannot read the existing save");
    // If the save shrank during the read, there is no complete image to keep.
    if (image.size() != kSaveBytes) return error.clear(), true;
    const fs::path history = folder / kHistory, dir = history / (name + ".history");
    for (const fs::path& p : {history, dir}) {
        const auto entry = fs::symlink_status(p, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) return fail(error, "cannot inspect the saves' history", ec);
        if (!ec && fs::is_symlink(entry)) return fail(error, "a link in the saves' history");
    }
    fs::create_directories(dir, ec);
    if (ec) return fail(error, "cannot make the saves' history", ec);
    auto ticks = std::max<int64_t>(0, std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    int64_t newest = -1;
    unsigned newest_sequence = 0;
    fs::path newest_file;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string save, why;
        int64_t stamp = 0;
        unsigned sequence = 0;
        if (backup_path(folder, it->path(), save, why, &stamp, &sequence) &&
            std::pair{stamp, sequence} > std::pair{newest, newest_sequence}) {
            newest = stamp;
            newest_sequence = sequence;
            newest_file = it->path();
        }
    }
    if (ec) return fail(error, "cannot list snapshots", ec);
    snapshot.directory = dir;
    if (skip_unchanged && !newest_file.empty()) {
        std::string previous;
        if (qilin::host::read_file(newest_file, previous, nullptr, kSaveBytes) && previous == image) {
            error.clear();
            return true;
        }
    }
    // Keep a new snapshot newer than the existing ones even after a clock correction.
    constexpr unsigned kLastSequence = 999999;
    unsigned first_sequence = 0;
    if (newest >= ticks) {
        if (newest == std::numeric_limits<int64_t>::max()) {
            if (newest_sequence >= kLastSequence) return fail(error, "no free snapshot name");
            ticks = newest;
            first_sequence = newest_sequence + 1;
        } else {
            ticks = newest + 1;
        }
    }
    for (unsigned sequence = first_sequence;; ++sequence) {
        if (sequence > kLastSequence) return fail(error, "no free snapshot name");
        char n[32];
        std::snprintf(n, sizeof n, "%020lld-%06u.bak", static_cast<long long>(ticks), sequence);
        const fs::path destination = dir / n;
        const auto entry = fs::symlink_status(destination, ec);
        if (!ec && fs::exists(entry)) continue;
        if (ec && ec != std::errc::no_such_file_or_directory)
            return fail(error, "cannot inspect a snapshot name", ec);
        if (qilin::host::atomic_create(destination, [&](std::FILE* out) {
                return std::fwrite(image.data(), 1, image.size(), out) == image.size();
            })) {
            snapshot.created = destination;
            error.clear();
            return true;
        }
        // Another process may have published the same name while we wrote.
        const auto current = fs::symlink_status(destination, ec);
        if (!ec && fs::exists(current)) continue;
        return fail(error, "cannot keep the save's copy");
    }
}

struct RestorePreparation {
    bool prepared = false;
    bool had_save = false;
    bool has_expected = false;
};

bool read_restore_selection(const fs::path& folder, const fs::path& request, fs::path& backup,
                            std::string& relative, bool& missing, std::string& error,
                            RestorePreparation* preparation = nullptr) {
    std::error_code ec;
    const auto status = fs::symlink_status(request, ec);
    missing = status.type() == fs::file_type::not_found;
    if (missing) return true;
    if (ec) return fail(error, "cannot inspect the restore request", ec);
    if (!fs::is_regular_file(status)) return fail(error, "the restore request is not a regular file");
    const bool applying = request.filename() == kApplying;
    if (!qilin::host::read_file(request, relative, nullptr, applying ? 1056 : 1024))
        return fail(error, "cannot read the restore request");
    if (relative.starts_with("\xEF\xBB\xBF")) relative.erase(0, 3);
    if (relative.ends_with('\n')) relative.pop_back();
    if (relative.ends_with('\r')) relative.pop_back();
    if (const auto delimiter = relative.find('\n'); delimiter != std::string::npos) {
        auto record = std::string_view(relative).substr(delimiter + 1);
        constexpr std::string_view image_record = " image";
        const bool has_expected = record.ends_with(image_record);
        if (has_expected) record.remove_suffix(image_record.size());
        if (!applying || (record != "prepared 0" && record != "prepared 1"))
            return fail(error, "invalid prepared restore request");
        if (preparation) *preparation = {true, record.back() == '1', has_expected};
        relative.resize(delimiter);
    }
    if (relative.empty() || relative.size() > 1024 || relative.find('\r') != std::string::npos ||
        relative.find('\0') != std::string::npos)
        return fail(error, "invalid restore request");
    try {
        // (The request has "/", which separates nothing in a folder given as \\?\C:\...)
        backup = (folder / kHistory / qilin::native_path(relative)).make_preferred();
    } catch (const std::system_error& e) {
        return fail(error, "cannot decode the restore request path", e.code());
    } catch (const std::runtime_error&) {  // (libc++, which the downloads have, throws this)
        return fail(error, "cannot decode the restore request path");
    }
    return true;
}

bool clear_restore_stage(const fs::path& folder, std::string& error) {
    const auto stage = folder / kRestoreStage;
    std::error_code ec;
    const auto status = fs::symlink_status(stage, ec);
    if (status.type() == fs::file_type::not_found) return true;
    if (ec || !fs::is_directory(status)) return fail(error, "invalid restore staging directory", ec);
    for (const char* name : {"save", "before", "before-info", "expected"}) {
        fs::remove(stage / name, ec);
        if (ec) return fail(error, "cannot clear the restore staging file", ec);
    }
    fs::remove(stage, ec);
    return !ec || fail(error, "cannot clear the restore staging directory", ec);
}

bool retain_backups(const fs::path& folder, const fs::path& dir, std::string& error) {
    std::error_code ec;
    std::vector<fs::path> copies;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string backup_name, why;
        if (backup_path(folder, it->path(), backup_name, why)) copies.push_back(it->path());
    }
    if (ec) return fail(error, "cannot list snapshots for retention", ec);
    std::sort(copies.begin(), copies.end());
    std::error_code first_error;
    // A final save during shutdown can rotate the history after the player
    // has selected a restore point. Keep that selection until it is consumed.
    fs::path selected, applying;
    std::string relative, ignored;
    bool missing = false;
    if (!read_restore_selection(folder, folder / kRequest, selected, relative, missing, ignored)) selected.clear();
    if (!read_restore_selection(folder, folder / kApplying, applying, relative, missing, ignored)) applying.clear();
    selected = selected.lexically_normal();
    applying = applying.lexically_normal();
    // (Five copies alone are an evening of races: a save gone wrong the day before was past getting back.)
    const auto day_of = [](const fs::path& copy) {
        int64_t ticks = 0;
        const std::string stamp = qilin::utf8_path(copy.stem());
        std::from_chars(stamp.data(), stamp.data() + stamp.size(), ticks);
        return ticks / 86'400'000'000;
    };
    std::vector<bool> last_of_day(copies.size());
    size_t days = 0;
    for (size_t i = copies.size() > kKeep ? copies.size() - kKeep : 0; i > 0 && days < kDays; --i)
        if (day_of(copies[i - 1]) != day_of(copies[i])) last_of_day[i - 1] = true, ++days;
    for (size_t i = 0; i + kKeep < copies.size(); ++i) {
        const auto copy = copies[i].lexically_normal();
        if (last_of_day[i]) continue;
        if (copy == selected || copy == applying || copy == preparing_restore) continue;
        fs::remove(copies[i], ec);
        if (ec && !first_error) first_error = ec;
    }
    if (first_error) return fail(error, "cannot remove an expired snapshot", first_error);
    error.clear();
    return true;
}

}  // namespace

bool backup_save(const fs::path& folder, const std::string& name, std::string& error) {
    const std::lock_guard lock(history_mutex);
    Snapshot snapshot;
    if (!snapshot_save(folder, name, snapshot, error, true)) return false;
    // The current image is already safe. Retry pruning even if it matched
    // the most recent backup and no new file was needed.
    if (!snapshot.directory.empty() && !retain_backups(folder, snapshot.directory, error))
        qilin::rt::log("saves: %s", error.c_str());
    error.clear();
    return true;
}

std::vector<SaveBackup> save_backups(const fs::path& folder) {
    const std::lock_guard lock(history_mutex);
    std::vector<SaveBackup> out;
    std::error_code ec;
    for (const auto& s : kSaves) {
        const fs::path dir = folder / kHistory / (std::string(s.name) + ".history");
        if (!fs::is_directory(dir, ec)) continue;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::string name, why;
            int64_t ticks = 0;
            if (!backup_path(folder, it->path(), name, why, &ticks)) continue;
            const auto whole_seconds = qilin::kept_at(it->path(), ticks) / 1000000;
            const char* when = "Unknown date";
            char formatted[40]{};
            if (std::in_range<std::time_t>(whole_seconds)) {
                const auto seconds = static_cast<std::time_t>(whole_seconds);
                std::tm calendar{};
#if defined(_WIN32)
                const bool converted = localtime_s(&calendar, &seconds) == 0;
#else
                const bool converted = localtime_r(&seconds, &calendar) != nullptr;
#endif
                if (converted && std::strftime(formatted, sizeof formatted, "%Y-%m-%d %H:%M:%S", &calendar) != 0)
                    when = formatted;
            }
            out.push_back({it->path(), std::string(s.label) + " / " + when});
        }
    }
    std::sort(out.begin(), out.end(), [](const SaveBackup& a, const SaveBackup& b) { return a.file.filename() > b.file.filename(); });
    // Separate choices that have the same local time, including unknown dates.
    struct Position {
        size_t total = 0;
        size_t newest_first = 0;
    };
    std::map<std::string, Position> labels;
    for (const auto& backup : out) ++labels[backup.label].total;
    for (auto& backup : out) {
        auto& position = labels.at(backup.label);
        if (position.total > 1) {
            backup.label += " (" + std::to_string(++position.newest_first) + " of " +
                            std::to_string(position.total) + ")";
        }
    }
    return out;
}

bool request_save_restore(const fs::path& folder, const fs::path& backup, std::string& error) {
    const std::lock_guard request_lock(restore_request_mutex);
    std::string name;
    {
        const std::lock_guard lock(history_mutex);
        std::error_code ec;
        const auto applying = fs::symlink_status(folder / kApplying, ec);
        if (applying.type() != fs::file_type::not_found) {
            if (ec) return fail(error, "Cannot inspect the previous restore request", ec);
            return fail(error, "Cancel the unfinished restore before choosing another backup.");
        }
        if (!backup_path(folder, backup, name, error)) return false;
        preparing_restore = backup.lexically_normal();
    }
    // Draining writes can rotate the history. Keep the selection in memory
    // until it is either queued on disk or abandoned.
    const struct ClearSelection {
        ~ClearSelection() {
            const std::lock_guard lock(history_mutex);
            preparing_restore.clear();
        }
    } clear_selection;
    if (!finish_saves())
        return fail(error, "The last save could not be written. The restore was not scheduled.");
    const std::lock_guard lock(history_mutex);
    if (!backup_path(folder, backup, name, error)) return false;
    const auto selection = backup.lexically_relative(folder / kHistory).generic_u8string();
    const std::string line = std::string(selection.begin(), selection.end()) + "\n";
    return write_file_safely(folder / kRequest, reinterpret_cast<const uint8_t*>(line.data()), line.size(), error);
}

bool save_restore_pending(const fs::path& folder) {
    std::error_code ec;
    return fs::is_regular_file(fs::symlink_status(folder / kApplying, ec)) ||
           fs::is_regular_file(fs::symlink_status(folder / kRequest, ec));
}

bool cancel_save_restore(const fs::path& folder, std::string& error) {
    const std::lock_guard request_lock(restore_request_mutex);
    const std::lock_guard lock(history_mutex);
    std::error_code ec;
    // Remove any second request first so it cannot come back after canceling.
    for (const char* filename : {kRequest, kApplying}) {
        const auto request = folder / filename;
        const auto status = fs::symlink_status(request, ec);
        if (status.type() == fs::file_type::not_found) continue;
        if (ec) return fail(error, "Cannot inspect the restore request", ec);
        if (!fs::is_regular_file(status)) return fail(error, "The restore request is not a regular file.");
        fs::remove(request, ec);
        if (ec) return fail(error, "Cannot cancel the restore request", ec);
        if (filename == kApplying && !clear_restore_stage(folder, error)) return false;
    }
    error.clear();
    return true;
}

bool apply_save_restore(const fs::path& folder, std::string& error) {
    const std::lock_guard request_lock(restore_request_mutex);
    const std::lock_guard lock(history_mutex);
    const fs::path request = folder / kApplying;
    const auto stage = folder / kRestoreStage;
    std::error_code ec;
    fs::path backup;
    std::string relative, name;
    bool missing = false;
    RestorePreparation preparation;
    if (!read_restore_selection(folder, request, backup, relative, missing, error, &preparation)) return false;
    if (missing) {
        const auto queued = folder / kRequest;
        if (!read_restore_selection(folder, queued, backup, relative, missing, error)) return false;
        if (missing) {
            error.clear();
            return clear_restore_stage(folder, error);
        }
        // Validate before claiming so an invalid legacy request remains available for inspection.
        if (!backup_path(folder, backup, name, error)) return false;
        fs::rename(queued, request, ec);
        if (ec) return fail(error, "cannot claim the restore request", ec);
    } else if (!backup_path(folder, backup, name, error, nullptr, nullptr, !preparation.prepared)) {
        return false;
    }
    const auto target = folder / name;
    const auto staged = stage / "save";
    const auto expected_path = stage / "expected";
    const auto before = stage / "before";
    const auto before_info = stage / "before-info";
    const auto invalid_save_identity = [&](std::string& identity) {
        const auto size = fs::file_size(target, ec);
        if (ec) return false;
        const auto last_write = fs::last_write_time(target, ec);
        if (ec) return false;
        identity = std::to_string(size) + ":" + std::to_string(static_cast<long long>(last_write.time_since_epoch().count()));
        return true;
    };
    const auto finish = [&] {
        // Older builds could leave a second request beside the one in progress.
        // Remove it first so a restart cannot apply it after the current restore.
        const auto queued = folder / kRequest;
        const auto status = fs::symlink_status(queued, ec);
        if (status.type() != fs::file_type::not_found) {
            if (ec) return fail(error, "the save was restored, but the older request couldn't be inspected", ec);
            if (!fs::is_regular_file(status)) return fail(error, "the save was restored, but the older request isn't a regular file");
            fs::remove(queued, ec);
            if (ec) return fail(error, "the save was restored, but the older request couldn't be removed", ec);
        }
        fs::remove(request, ec);
        if (ec) return fail(error, "the save was restored, but the request couldn't be removed", ec);
        qilin::rt::log("saves: %s restored from %s", name.c_str(), relative.c_str());
        if (!clear_restore_stage(folder, error)) return false;
        if (fs::is_directory(backup.parent_path(), ec) && !retain_backups(folder, backup.parent_path(), error))
            qilin::rt::log("saves: %s", error.c_str());
        error.clear();
        return true;
    };

    const auto read_complete_image = [&](const fs::path& file, std::string& image) {
        return fs::is_regular_file(fs::symlink_status(file, ec)) &&
               qilin::host::read_file(file, image, nullptr, kSaveBytes) && image.size() == kSaveBytes;
    };
    if (preparation.prepared) {
        if (!fs::is_directory(fs::symlink_status(stage, ec)))
            return fail(error, "the prepared restore directory is missing or invalid", ec);
        std::string expected;
        if (preparation.has_expected && !read_complete_image(expected_path, expected))
            return fail(error, "cannot read the expected restored save");
        const auto status = fs::symlink_status(staged, ec);
        if (status.type() == fs::file_type::not_found || ec == std::errc::no_such_file_or_directory) {
            // An earlier atomic replacement may have consumed the staged file.
            // Verify the live image so a missing file cannot hide a lost restore.
            if (!preparation.has_expected &&
                (!backup_path(folder, backup, name, error) || !read_complete_image(backup, expected)))
                return fail(error, "cannot verify the completed restore against the original backup");
            std::string live;
            if (!read_complete_image(target, live) || live != expected)
                return fail(error, "the staged save is missing and the live save doesn't match the restore");
            return finish();
        }
        if (ec || !fs::is_regular_file(status)) return fail(error, "invalid staged save", ec);
        std::string image;
        if (!qilin::host::read_file(staged, image, nullptr, kSaveBytes) || image.size() != kSaveBytes)
            return fail(error, "cannot read a complete staged save");
        if (preparation.has_expected && image != expected)
            return fail(error, "the staged save no longer matches the selected backup");
    } else {
        std::string image;
        if (!qilin::host::read_file(backup, image, nullptr, kSaveBytes) || image.size() != kSaveBytes)
            return fail(error, "cannot read a complete 128 KB backup image");
        if (!clear_restore_stage(folder, error)) return false;
        const auto status = fs::symlink_status(target, ec);
        preparation.had_save = status.type() != fs::file_type::not_found;
        std::string current, invalid_identity;
        if (preparation.had_save) {
            if (ec || !fs::is_regular_file(status)) return fail(error, "cannot read the present save", ec);
            const auto size = fs::file_size(target, ec);
            if (ec) return fail(error, "cannot inspect the present save size", ec);
            if (size > kSaveBytes) {
                if (!invalid_save_identity(invalid_identity)) return fail(error, "cannot inspect the oversized save", ec);
            } else if (!qilin::host::read_file(target, current, nullptr, kSaveBytes)) {
                return fail(error, "cannot read the present save");
            }
            if (current == image) return finish();
        }
        if (!fs::create_directory(stage, ec)) return fail(error, "cannot prepare a new save restore directory", ec);
        if (!qilin::host::atomic_write(staged, image)) return fail(error, "cannot stage the save restore");
        if (!qilin::host::atomic_write(expected_path, image)) return fail(error, "cannot record the expected restored save");
        if (preparation.had_save) {
            const auto& comparison = invalid_identity.empty() ? before : before_info;
            const auto& contents = invalid_identity.empty() ? current : invalid_identity;
            if (!qilin::host::atomic_write(comparison, contents)) return fail(error, "cannot stage the live save comparison");
        }
        const std::string record = relative + (preparation.had_save ? "\nprepared 1 image\n" : "\nprepared 0 image\n");
        if (!qilin::host::atomic_write(request, record)) return fail(error, "cannot record the prepared save restore");
    }

    const auto target_status = fs::symlink_status(target, ec);
    const bool target_missing = target_status.type() == fs::file_type::not_found;
    if (ec && !target_missing) return fail(error, "cannot inspect the present save", ec);
    if (preparation.had_save) {
        std::string previous, live;
        bool unchanged = false;
        if (fs::is_regular_file(target_status)) {
            if (fs::is_regular_file(fs::symlink_status(before, ec))) {
                unchanged = qilin::host::read_file(before, previous, nullptr, kSaveBytes) &&
                            qilin::host::read_file(target, live, nullptr, kSaveBytes) && live == previous;
            } else if (fs::is_regular_file(fs::symlink_status(before_info, ec))) {
                unchanged = qilin::host::read_file(before_info, previous, nullptr, 128) &&
                            invalid_save_identity(live) && live == previous;
            }
        }
        if (!unchanged)
            return fail(error, "the current save changed before the restore could commit; cancel the restore to keep playing");
    } else if (!target_missing) {
        return fail(error, "a new save appeared before the restore could commit; cancel the restore to keep it");
    }
    Snapshot snapshot;
    if (!snapshot_save(folder, name, snapshot, error, true)) return false;
    if (!qilin::host::atomic_replace_staged(staged, target)) {
        if (!snapshot.created.empty()) fs::remove(snapshot.created, ec);
        return fail(error, "cannot restore " + qilin::utf8_path(target));
    }
    return finish();
}

// ---- the restart

namespace {
std::vector<std::string> g_args;  // argv, argv[0] made absolute if it was a path
}

void set_command_line(int argc, char** argv) {
    g_args.assign(argv, argv + argc);
    // A relative path to the program would break if anything changed folder;
    // a bare name is found on PATH again.
    if (!g_args.empty() && g_args[0].find_first_of("/\\") != std::string::npos) g_args[0] = qilin::utf8_path(fs::absolute(qilin::native_path(g_args[0])));
}

void restart_program(std::string& error) {
    error.clear();
    std::fflush(nullptr);
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
    const auto restart_failed = [&](const std::error_code& reason) {
        error = "The restore is queued. Close and reopen the game to apply it.";
        if (reason) error += " Automatic restart failed (" + reason.message() + ").";
    };
#endif
#if defined(QILIN_IOS)
    // An app can't start itself again: the restore is done when the player
    // opens it again (the request is written already).
    qilin::host::ios::tell(QILIN_APP_TITLE, "The save is restored when the game starts again. It closes now: open it again from the Home Screen.");
    std::fflush(nullptr);
    qilin::rt::log("the program ends here");
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#elif defined(__ANDROID__)
    // Nor can an Android app start its process again: execvp of its arguments failed, and the restore
    // waited for a start by hand. The game's process ends, and the launcher, in its own process, sees
    // this file when it comes back in front and opens the game again. (From Billy Hatcher's.)
    if (const char* files = SDL_GetAndroidInternalStoragePath(); files && *files) {
        const std::string marker = std::string(files) + "/restart-game";
        if (std::FILE* f = std::fopen(marker.c_str(), "w")) {
            std::fputs("a save restore\n", f);
            std::fclose(f);
        }
    }
    std::fflush(nullptr);
    qilin::rt::log("the program ends here");
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#elif defined(_WIN32)
    // The command line exactly as this process got it: arguments with spaces
    // (disc folders often have them) stay quoted as the player quoted them.
    STARTUPINFOW si{};
    si.cb = sizeof si;
    // The same standard output and error (the launcher's run.log and run-errors.log): the game
    // started again wrote its messages nowhere.
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    const bool pass_std = out && out != INVALID_HANDLE_VALUE && err && err != INVALID_HANDLE_VALUE;
    if (pass_std) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = out, si.hStdError = err;
    }
    PROCESS_INFORMATION pi{};
    std::wstring executable(MAX_PATH, L'\0');
    for (;;) {
        const DWORD size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!size) {
            restart_failed({static_cast<int>(GetLastError()), std::system_category()});
            return;
        }
        if (size < executable.size()) {
            executable.resize(size);
            break;
        }
        executable.resize(executable.size() * 2);
    }
    std::wstring line = GetCommandLineW();
    if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, pass_std ? TRUE : FALSE, 0, nullptr, nullptr, &si, &pi)) {
        restart_failed({static_cast<int>(GetLastError()), std::system_category()});
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    qilin::rt::log("the program ends here");
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
#else
    if (g_args.empty()) {
        restart_failed({});
        return;
    }
    std::vector<char*> argv;
    for (std::string& a : g_args) argv.push_back(a.data());
    argv.push_back(nullptr);
    // Only the standard streams go on: the data folder's lock, the disc, the sound's and the
    // graphics' devices stayed open in the program started in this one's place.
    for (int fd = 3; fd < 1024; ++fd)
        if (const int flags = fcntl(fd, F_GETFD); flags >= 0) fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    execvp(argv[0], argv.data());  // returns only on failure
    restart_failed({errno, std::generic_category()});
#endif
}

}  // namespace dreamcast
