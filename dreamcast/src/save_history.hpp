// The saves' history (from Punch-Out's, its v0.22.0): before a save file in
// the data folder changes, a flushed copy of it is kept in save-backups/
// beside it, the five latest of each and the last of the seven days before. The settings menu lists them; one
// picked is restored at the next start (restore-save.txt names it), before
// the game reads anything, the present save backed up first so a restore can
// itself be undone. The files are the memory card (memory_card_a1.bin) and
// the console's flash memory (flash.bin); nothing else can be named.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <chrono>

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace dreamcast {

struct SaveBackup {
    std::filesystem::path file;  // the copy, in save-backups/
    std::string label;           // "Memory card / 2026-11-22 10:41:07" (the computer's own time)
};

// A flushed copy of `folder`/`name` into the history (nothing if the save
// doesn't exist yet or matches the latest snapshot), the oldest beyond five
// removed. False, with `error`
// saying why, if the copy couldn't be made.
bool backup_save(const std::filesystem::path& folder, const std::string& name, std::string& error);
// Every copy, the newest first.
std::vector<SaveBackup> save_backups(const std::filesystem::path& folder);
// Flush outstanding saves, then ask for a copy to be restored at the next start.
// An unfinished restore must be canceled before choosing another backup.
bool request_save_restore(const std::filesystem::path& folder, const std::filesystem::path& backup, std::string& error);
// At start-up, before the saves are read: the restore asked for, if any.
// False, with `error`, if one was asked for and couldn't be done (the request
// is kept, for the next start and for a look at it).
bool apply_save_restore(const std::filesystem::path& folder, std::string& error);
// Query or cancel a request before the next game start.
bool save_restore_pending(const std::filesystem::path& folder);
bool cancel_save_restore(const std::filesystem::path& folder, std::string& error);

// Write a whole file safely: into a temporary file beside it, flushed to
// the disk, then renamed over it, so a failure or a crash leaves the old one.
bool write_file_safely(const std::filesystem::path& file, const uint8_t* data, size_t n, std::string& error);

enum class SaveNews { none, waits, written };

// A save file written off the game's thread. Each write replaces the whole
// file safely (write_file_safely: a temporary file flushed to the disk, then
// renamed), about 10 ms on an SSD and far more on a slow card, and a save is
// many writes (the memory card's blocks, the flash's 64-byte writes): done
// on the game's thread they held its picture for that long each time. Here
// post() keeps a copy of the new contents and returns at once; a thread of
// the writer's own writes the latest copy (writes that come while one is
// being done are taken together), the first of a save (after two seconds
// without one) after keeping the file as it was in the saves' history.
class SaveWriter {
public:
    // `what`: for the log ("the memory card"). Its thread runs until the
    // process ends: make it once and never destroy it (`*new SaveWriter`).
    // `retry`: how long after a write that failed the same contents are tried again.
    explicit SaveWriter(const char* what, std::chrono::milliseconds retry = std::chrono::seconds(5)) : what_(what), retry_(retry) {}
    SaveWriter(const SaveWriter&) = delete;
    SaveWriter& operator=(const SaveWriter&) = delete;
    // Set before the first post. Changing files waits for writes to the old one.
    void set_file(const std::filesystem::path& file);
    // The file's new contents, written soon.
    void post(const uint8_t* data, size_t n);
    // Whether the last write failed (logged). Its contents are kept and tried again every few
    // seconds, and at the next post with that one's, until they are written.
    bool failed() const;
    // What to tell the player since the last call: a save that couldn't be written now (again at
    // the next post that can't), or that one that had to wait is written.
    SaveNews take_news();
    // Wait for posted writes. When requested, retry the latest failed image
    // once so shutdown can recover even if the game never posts again.
    void finish(bool retry_failed = false);

private:
    void run();
    const char* what_;
    const std::chrono::milliseconds retry_;
    SaveNews news_ = SaveNews::none;
    std::filesystem::path file_;
    mutable std::mutex m_;
    std::condition_variable wake_, idle_;
    std::vector<uint8_t> next_;
    std::optional<std::chrono::steady_clock::time_point> last_post_;
    bool backup_pending_ = false;
    bool pending_ = false, busy_ = false, failed_ = false, started_ = false;
    bool again_ = false;  // what is pending is a failed write's contents, and nothing newer
};
// Drain every writer and retry any final failed image once before quit or restart.
bool finish_saves();
// Every writer's news together (SaveWriter::take_news): a save that waits before one that was
// written, and `written` only once none waits. Cheap: asked at every picture.
SaveNews take_save_news();

// Start this program again with its command line (the menu's "Restore and
// restart"); main records the command line first.
void set_command_line(int argc, char** argv);
// Returns with a message if automatic restart fails. The request stays queued.
void restart_program(std::string& error);

}  // namespace dreamcast
