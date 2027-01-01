// The saves' history (dreamcast/src/save_history.cpp): copies kept before a
// save, five of each, listed; a restore asked for is done at the next start,
// the present save kept first; what isn't a copy in the history is refused.
// (From Punch-Out's.)
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <string>
#include <future>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "save_history.hpp"
#include "system.hpp"

// The runtime's messages (no runtime here).
namespace qilin::rt {
void fatal(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
    std::exit(70);
}
void log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}
}  // namespace qilin::rt

namespace {

namespace fs = std::filesystem;
int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

struct GroupedDigits : std::numpunct<char> {
    char do_thousands_sep() const override { return ','; }
    std::string do_grouping() const override { return "\3"; }
};

std::string image(std::string text) { text.resize(0x20000, '\0'); return text; }

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
bool write(const fs::path& p, const std::string& text) {
    std::string error;
    const auto bytes = p.filename() == "memory_card_a1.bin" || p.filename() == "flash.bin" ? image(text) : text;
    return dreamcast::write_file_safely(p, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), error);
}

// A data folder so deep in others that its files lie past Windows' 260 characters, given as
// \\?\C:\... as such a folder must be: saves, their history and a restore work there too.
void check_deep_folder(const fs::path& dir) {
    fs::path top = dir / "deep";
#if defined(_WIN32)
    top = fs::path(L"\\\\?\\" + fs::absolute(top).make_preferred().native());
#endif
    const fs::path folder = top / std::string(120, 'a') / std::string(120, 'b') / std::string(60, 'c');
    fs::create_directories(folder);
    const fs::path card = folder / "memory_card_a1.bin";
    std::string error;
    for (int k = 0; k < 7; ++k) {
        check(write(card, image("deep " + std::to_string(k))), "a save written in a very deep folder");
        check(dreamcast::backup_save(folder, "memory_card_a1.bin", error), "and copied into the history");
    }
    const auto kept = dreamcast::save_backups(folder);
    check(kept.size() == 5 && read(kept.back().file) == image("deep 2"), "five copies kept there");
    if (kept.size() != 5) return;
    check(dreamcast::request_save_restore(folder, kept.back().file, error), "a restore asked for there");
    check(dreamcast::save_restore_pending(folder), "and waiting");
    const bool restored = dreamcast::apply_save_restore(folder, error);
    if (!restored) std::printf("     %s\n", error.c_str());
    check(restored && read(card) == image("deep 2") && !dreamcast::save_restore_pending(folder), "a restore done in a very deep folder");
    std::error_code ec;
    fs::remove_all(top, ec);
}

}  // namespace

int main() {
    // One folder per process: sibling repos' copies of this test may run at once.
#if defined(_WIN32)
    const unsigned long process = GetCurrentProcessId();
#else
    const unsigned long process = static_cast<unsigned long>(getpid());
#endif
    const fs::path dir = fs::temp_directory_path() /
                         (fs::path(u8"dreamcast_save_history_保_é_") += std::to_string(process));
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path card = dir / "memory_card_a1.bin";
    std::string error;

    check(dreamcast::backup_save(dir, "memory_card_a1.bin", error) && dreamcast::save_backups(dir).empty(),
          "no save yet: nothing to keep, and no error");
    check(!dreamcast::backup_save(dir, "notes.txt", error), "only the saves this program keeps");
    check_deep_folder(dir);
    check(write(card, image("save 0")) && read(card) == image("save 0") && !fs::exists(dir / "memory_card_a1.bin.tmp"),
          "a whole file written through a temporary one");

    // Seven saves: the five latest copies stay, the newest first.
    for (int k = 0; k < 7; ++k) {
        check(dreamcast::backup_save(dir, "memory_card_a1.bin", error), "a copy kept before a save");
        write(card, "save " + std::to_string(k + 1));
    }
    std::vector<dreamcast::SaveBackup> list = dreamcast::save_backups(dir);
    check(list.size() == 5, "five copies kept");
    check(list.size() == 5 && read(list[0].file) == image("save 6") && read(list[4].file) == image("save 2"), "the newest first, the oldest two gone");
    check(!list.empty() && list[0].label.rfind("Memory card / ", 0) == 0 && list[0].label.size() >= sizeof "Memory card / 2026-11-22 10:41:07" - 1 && !list[0].label.ends_with(" UTC"),
          "labelled with the save and the computer's own time");

    {
        const auto folder = dir / "labels";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        constexpr const char* older = "00001700000000000000-000001.bak";
        constexpr const char* newer = "00001700000000000000-000002.bak";
        constexpr const char* unique = "00001700000005000000-000000.bak";
        check(write(history / older, image("older")) && write(history / newer, image("newer")) &&
              write(history / unique, image("unique")), "create same-second backup fixtures");
        const auto choices = dreamcast::save_backups(folder);
        check(choices.size() == 3 && choices[0].file.filename() == unique &&
              choices[0].label.size() == sizeof "Memory card / 2026-11-22 10:41:07" - 1 &&
              choices[1].file.filename() == newer && choices[1].label.ends_with(" (1 of 2)") &&
              choices[2].file.filename() == older && choices[2].label.ends_with(" (2 of 2)"),
              "same-second backup labels distinguish newer and older choices");
    }
    {
        const auto folder = dir / "unchanged";
        fs::create_directories(folder);
        const auto current = folder / "memory_card_a1.bin";
        bool saved = true;
        for (const char* content : {"older progress", "later progress", "current progress"}) {
            saved = write(current, content) && saved;
            saved = dreamcast::backup_save(folder, "memory_card_a1.bin", error) && saved;
        }
        for (int i = 0; i < 7; ++i)
            saved = dreamcast::backup_save(folder, "memory_card_a1.bin", error) && saved;
        const auto kept = dreamcast::save_backups(folder);
        check(saved && kept.size() == 3 && read(kept.front().file) == image("current progress") &&
              read(kept.back().file) == image("older progress"),
              "unchanged saves do not crowd out distinct restore points");
        check(write(current, "older progress") && dreamcast::backup_save(folder, "memory_card_a1.bin", error) &&
              dreamcast::save_backups(folder).size() == 4,
              "returning to an older state creates a new restore point");
    }
    {
        const auto folder = dir / "stale-stage";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        const auto stale = history / "09223372036854775807-000001.bak.tmp";
        fs::create_directories(stale);
        write(stale / "unrelated", "leave this alone");
        write(history / "09223372036854775807-000000.bak", image("earlier save"));
        write(folder / "memory_card_a1.bin", "complete image");
        const bool saved = dreamcast::backup_save(folder, "memory_card_a1.bin", error);
        const auto kept = dreamcast::save_backups(folder);
        check(saved && kept.size() == 2 && read(kept.front().file) == image("complete image") &&
              read(stale / "unrelated") == "leave this alone",
              "snapshot publication does not reuse an old staging path");
    }

    {
        const auto folder = dir / "invalid-sequence";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        const auto invalid = history / "09223372036854775807-1000000.bak";
        fs::create_directories(history);
        write(invalid, image("misnamed snapshot"));
        write(folder / "memory_card_a1.bin", "new save");
        const bool saved = dreamcast::backup_save(folder, "memory_card_a1.bin", error);
        const auto kept = dreamcast::save_backups(folder);
        check(saved && kept.size() == 1 && read(kept.front().file) == image("new save") &&
              read(invalid) == image("misnamed snapshot"),
              "an invalid snapshot sequence cannot exhaust valid snapshot names");
        check(!dreamcast::request_save_restore(folder, invalid, error),
              "a malformed snapshot filename cannot be restored");
    }

    // A restore of the oldest kept: at the next start, the present save kept first.
    check(dreamcast::request_save_restore(dir, list[4].file, error) && fs::exists(dir / "restore-save.txt"), "a restore asked for");
#if defined(_WIN32)
    const HANDLE locked = CreateFileW(card.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(locked != INVALID_HANDLE_VALUE, "restore retry: temporarily deny replacing the current save");
    if (locked != INVALID_HANDLE_VALUE) {
        check(!dreamcast::apply_save_restore(dir, error) && error.starts_with("cannot restore "),
              "restore retry: replacing the current save is refused while it is locked");
        CloseHandle(locked);
    }
    check(dreamcast::save_restore_pending(dir) && read(card) == image("save 7") &&
              read(list[4].file) == image("save 2") && dreamcast::save_backups(dir).size() == 5,
          "restore retry: request, current save and all five snapshots remain");
#endif
    check(dreamcast::apply_save_restore(dir, error) && read(card) == image("save 2"), "the copy restored at the start");
    check(!fs::exists(dir / "restore-save.txt"), "the request done and removed");
    list = dreamcast::save_backups(dir);
    check(list.size() == 5 && read(list[0].file) == image("save 7"), "the save it replaced is kept, so the restore can be undone");
    check(dreamcast::apply_save_restore(dir, error), "no request: nothing to do");

    {
        const auto folder = dir / "two-restore-requests";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        const auto selection = history / "00000000000000000001-000000.bak";
        const auto queued = folder / "restore-save.txt";
        const auto applying = folder / "restore-save.applying.txt";
        const auto stage = folder / ".qilin-restore";
        const std::string request = "memory_card_a1.bin.history/00000000000000000001-000000.bak\n";
        fs::create_directories(stage);
        write(selection, image("selected backup"));
        write(applying, request + "prepared 0\n");
        write(stage / "save", image("selected backup"));
        check(!dreamcast::request_save_restore(folder, selection, error) && !fs::exists(queued) &&
              read(applying) == request + "prepared 0\n",
              "an unfinished restore cannot be bypassed by queueing another backup");

        // Older launchers could leave both requests in the same game folder.
        write(queued, request);
        check(dreamcast::cancel_save_restore(folder, error) && !dreamcast::save_restore_pending(folder) &&
              !fs::exists(queued) && !fs::exists(applying) && !fs::exists(stage) &&
              dreamcast::apply_save_restore(folder, error) &&
              !fs::exists(folder / "memory_card_a1.bin"),
              "cancel clears both restore requests without restoring either one later");
    }
    {
        const auto folder = dir / "stale-queued-restore";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        const auto applying = folder / "restore-save.applying.txt";
        const auto queued = folder / "restore-save.txt";
        const auto target = folder / "memory_card_a1.bin";
        const auto current = history / "00000000000000000002-000000.bak";
        const auto stale = history / "00000000000000000001-000000.bak";
        fs::create_directories(history);
        write(current, image("current restore selection"));
        write(stale, image("older queued restore"));
        write(applying, "memory_card_a1.bin.history/00000000000000000002-000000.bak\n");
        write(queued, "memory_card_a1.bin.history/00000000000000000001-000000.bak\n");
        check(dreamcast::apply_save_restore(folder, error) && read(target) == image("current restore selection"),
              "the in-progress restore takes precedence over an older queued request");
        check(!dreamcast::save_restore_pending(folder), "finishing a restore clears the older queued request");
        check(dreamcast::apply_save_restore(folder, error) && read(target) == image("current restore selection"),
              "the next start cannot apply the older queued restore");
    }
    {
        const auto folder = dir / "missing-staged-image";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        const auto selection = history / "00000000000000000001-000000.bak";
        const auto target = folder / "memory_card_a1.bin";
        const auto applying = folder / "restore-save.applying.txt";
        const auto stage = folder / ".qilin-restore";
        fs::create_directories(stage);
        write(selection, image("selected backup"));
        write(target, "unrelated live progress");
        write(applying, "memory_card_a1.bin.history/00000000000000000001-000000.bak\nprepared 1\n");
        check(!dreamcast::apply_save_restore(folder, error) && fs::exists(applying) &&
              read(target) == image("unrelated live progress"),
              "missing staged image with different live data leaves the restore unresolved");
        write(target, "selected backup");
        check(dreamcast::apply_save_restore(folder, error) && !dreamcast::save_restore_pending(folder) &&
              !fs::exists(stage) && read(target) == image("selected backup"),
              "legacy completed restore is recognized by comparing live data with the backup");
    }
#if defined(_WIN32)
    {
        const auto folder = dir / "verify-staged-image";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        const auto selection = history / "00000000000000000001-000000.bak";
        const auto target = folder / "memory_card_a1.bin";
        const auto stage = folder / ".qilin-restore";
        const auto staged = stage / "save";
        write(selection, image("selected backup"));
        write(target, "live before restore");
        check(dreamcast::request_save_restore(folder, selection, error), "queue restore validation fixture");
        const HANDLE held = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(held != INVALID_HANDLE_VALUE, "hold the live save until the restore is prepared");
        if (held != INVALID_HANDLE_VALUE) {
            const bool prepared = !dreamcast::apply_save_restore(folder, error) && fs::exists(staged);
            CloseHandle(held);
            check(prepared, "the interrupted restore left a complete staged image");
            if (prepared) {
                write(staged, image("different but complete staged data"));
                check(!dreamcast::apply_save_restore(folder, error) && dreamcast::save_restore_pending(folder) &&
                      read(target) == image("live before restore"),
                      "changed staged data cannot replace the live save");

                // Model a completed rename followed by interruption before journal cleanup.
                write(target, "selected backup");
                fs::remove(staged);
                fs::remove(selection);
                check(dreamcast::apply_save_restore(folder, error) && !fs::exists(stage) &&
                      !dreamcast::save_restore_pending(folder) && read(target) == image("selected backup"),
                      "new journal proves a completed restore after its original backup disappears");
            }
        }
    }
#endif

    // What isn't a copy in the history is refused, asked for or written by hand.
    check(!dreamcast::request_save_restore(dir, card, error), "the save itself isn't a copy");
    check(!dreamcast::request_save_restore(dir, dir / "save-backups" / "memory_card_a1.bin.history" / ".." / ".." / "x.bak", error),
          "nor a path out of the history");
    write(dir / "restore-save.txt", "../memory_card_a1.bin\n");
    check(!dreamcast::apply_save_restore(dir, error) && read(card) == image("save 2") && fs::exists(dir / "restore-save.txt"),
          "a request naming something else: refused, the save unchanged, the request kept");
    fs::remove(dir / "restore-save.txt");

    // The flash memory has a history of its own.
    write(dir / "flash.bin", "flash");
    check(dreamcast::backup_save(dir, "flash.bin", error), "the flash memory's copy");
    list = dreamcast::save_backups(dir);
    bool flash = false;
    for (const auto& b : list) flash = flash || b.label.rfind("Console flash memory / ", 0) == 0;
    check(flash && list.size() == 6, "listed beside the memory card's");

    // Requests edited on Windows: UTF-8 BOM and CRLF keep their meaning.
    list = dreamcast::save_backups(dir);
    for (const auto& backup : list) {
        if (backup.label.rfind("Memory card / ", 0) != 0) continue;
        const auto wanted = read(backup.file);
        check(dreamcast::request_save_restore(dir, backup.file, error), "request fixture for CRLF");
        auto request = read(dir / "restore-save.txt");
        request.pop_back();
        write(dir / "restore-save.txt", std::string("\xEF\xBB\xBF") + request + "\r\n");
        check(dreamcast::apply_save_restore(dir, error) && read(card) == wanted, "BOM and CRLF restore request");
        break;
    }
    const auto before = read(card);
    const auto broken = dir / "save-backups" / "memory_card_a1.bin.history" / "99999999999999999999-000000.bak";
    write(broken, "truncated");
    check(dreamcast::backup_save(dir, "memory_card_a1.bin", error), "a backup can be made beside a damaged snapshot");
    size_t good_cards = 0;
    for (const auto& entry : dreamcast::save_backups(dir))
        if (entry.label.starts_with("Memory card / ")) ++good_cards;
    check(good_cards == 5, "a damaged snapshot doesn't use one of the five usable backup slots");
    check(!dreamcast::request_save_restore(dir, broken, error) && read(card) == before,
          "truncated backup cannot replace the working memory card");
    write(dir / "restore-save.txt", "memory_card_a1.bin.history/" + broken.filename().string() + "\n");
    check(!dreamcast::apply_save_restore(dir, error) && read(card) == before,
          "hand-written request cannot restore a truncated backup");
    fs::remove(dir / "restore-save.txt");
    fs::remove(broken);
    const auto notes = broken.parent_path() / "notes.bak";
    write(notes, image("not a snapshot"));
    check(!dreamcast::request_save_restore(dir, notes, error) && dreamcast::backup_save(dir, "memory_card_a1.bin", error),
          "unrelated .bak files are not restorable snapshots");
    good_cards = 0;
    for (const auto& entry : dreamcast::save_backups(dir))
        if (entry.label.starts_with("Memory card / ")) ++good_cards;
    check(good_cards == 5 && read(notes) == image("not a snapshot"), "retention ignores and preserves unrelated .bak files");
#if defined(_WIN32)
    const auto future = broken.parent_path() / "09223372036854775807-000000.bak";
    write(future, image("far future timestamp"));
    list = dreamcast::save_backups(dir);
    check(!list.empty() && list.front().file == future && list.front().label.find("Unknown date") == std::string::npos,
          "a copy named by a time to come is dated by when it was written");
    fs::remove(future);
#endif
    write(dir / "restore-save.txt", std::string(1025, 'x'));
    check(!dreamcast::apply_save_restore(dir, error) && read(card) == before && fs::exists(dir / "restore-save.txt"),
          "oversized restore request refused without changing the save or request");
    fs::remove(dir / "restore-save.txt");

    {
        const auto folder = dir / "clock-backward";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        const auto current = folder / "memory_card_a1.bin";
        write(current, "current");
        for (int i = 0; i < 5; ++i)
            write(history / ("09223372036854775807-00000" + std::to_string(i) + ".bak"), image("old"));
        check(dreamcast::backup_save(folder, "memory_card_a1.bin", error), "backup after the clock moves backward");
        const auto kept = dreamcast::save_backups(folder);
        check(kept.size() == 5 && read(kept.front().file) == image("current") &&
              kept.front().file.filename() == "09223372036854775807-000005.bak",
              "clock rollback cannot prune the newest backup, even at the maximum timestamp");
    }
    {
        const auto folder = dir / "days";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        write(folder / "memory_card_a1.bin", "today");
        // Ten days with two copies each, then five of one day more.
        const auto at = [&](int64_t day, int64_t hour) {
            char name[32];
            std::snprintf(name, sizeof name, "%020lld-000000.bak", static_cast<long long>((day * 24 + hour) * 3'600'000'000));
            return history / name;
        };
        for (int day = 100; day < 110; ++day) write(at(day, 3), image("morning")), write(at(day, 20), image("evening"));
        for (int hour = 1; hour <= 5; ++hour) write(at(110, hour), image("late"));
        check(dreamcast::backup_save(folder, "memory_card_a1.bin", error), "a copy made beside older days' copies");
        const auto kept = dreamcast::save_backups(folder);
        bool evenings = kept.size() == 12;
        for (int day = 103; day < 110; ++day) evenings = evenings && fs::exists(at(day, 20)) && !fs::exists(at(day, 3));
        check(evenings && !fs::exists(at(102, 20)) && !fs::exists(at(110, 1)), "the five latest stay, and the last copy of each of the seven days before");
    }
    {
        const auto folder = dir / "incomplete";
        fs::create_directories(folder);
        std::ofstream(folder / "memory_card_a1.bin", std::ios::binary) << "incomplete";
        check(dreamcast::backup_save(folder, "memory_card_a1.bin", error) && !fs::exists(folder / "save-backups"),
              "an incomplete save does not produce an unusable snapshot");
        check(write(folder / "memory_card_a1.bin", "new save") &&
              dreamcast::backup_save(folder, "memory_card_a1.bin", error) && dreamcast::save_backups(folder).size() == 1,
              "a complete save still produces a usable snapshot");
    }
#ifdef _WIN32
    {
        const auto folder = dir / "prune-locked";
        fs::create_directories(folder);
        const auto current = folder / "memory_card_a1.bin";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        write(current, "before new save");
        for (int i = 0; i < 5; ++i)
            write(history / ("00000000000000000001-00000" + std::to_string(i) + ".bak"), image("old"));
        const auto expired = history / "00000000000000000001-000000.bak";
        const HANDLE held = CreateFileW(expired.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        check(held != INVALID_HANDLE_VALUE, "lock expired snapshot fixture");
        if (held != INVALID_HANDLE_VALUE) {
            dreamcast::SaveWriter& writer = *new dreamcast::SaveWriter("prune lock fixture");
            writer.set_file(current);
            const auto content = image("after new save");
            writer.post(reinterpret_cast<const uint8_t*>(content.data()), content.size());
            writer.finish();
            const auto kept = dreamcast::save_backups(folder);
            check(!writer.failed() && read(current) == content && kept.size() == 6 &&
                  read(kept.front().file) == image("before new save"),
                  "a locked expired snapshot cannot block a complete save with a usable backup");
            check(dreamcast::backup_save(folder, "memory_card_a1.bin", error) &&
                  dreamcast::save_backups(folder).size() == 6,
                  "other expired snapshots are still removed while the oldest is locked");
            CloseHandle(held);
            check(dreamcast::backup_save(folder, "memory_card_a1.bin", error) &&
                  dreamcast::save_backups(folder).size() == 5 && !fs::exists(expired),
                  "pruning retries at the next save once the lock is released");
        }
    }
    {
        const auto folder = dir / "restore-prune-locked";
        const auto current = folder / "memory_card_a1.bin";
        const auto history = folder / "save-backups" / "memory_card_a1.bin.history";
        fs::create_directories(history);
        check(write(current, "live before restore"), "create a live save for restore retention");
        for (int i = 0; i < 5; ++i)
            check(write(history / ("00000000000000000002-00000" + std::to_string(i) + ".bak"), image("restore target")),
                  "create a backup for restore retention");
        const auto expired = history / "00000000000000000002-000000.bak";
        const auto selected = history / "00000000000000000002-000004.bak";
        const HANDLE held = CreateFileW(expired.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        check(held != INVALID_HANDLE_VALUE, "hold an expired backup open during restore");
        if (held != INVALID_HANDLE_VALUE) {
            check(dreamcast::request_save_restore(folder, selected, error), "queue a restore while the expired backup is locked");
            check(dreamcast::apply_save_restore(folder, error) && error.empty(),
                  "a locked expired backup does not report a completed restore as failed");
            const auto restored = dreamcast::save_backups(folder);
            check(read(current) == image("restore target") && !dreamcast::save_restore_pending(folder) &&
                  restored.size() == 6 && read(restored.front().file) == image("live before restore"),
                  "the committed restore retains the prior live image and clears its request");
            CloseHandle(held);
            check(dreamcast::backup_save(folder, "memory_card_a1.bin", error) &&
                  dreamcast::save_backups(folder).size() == 5 && !fs::exists(expired),
                  "backup retention retries when the restore lock clears");
        }
    }
#endif

    // A history through a directory link could be written but not restored
    // under backup_path's policy. Refuse it before claiming a recoverable copy.
    const auto linked = dir / "linked", outside = dir / "outside";
    fs::create_directories(linked); fs::create_directories(outside);
    write(linked / "memory_card_a1.bin", image("unchanged"));
    std::error_code ec;
    fs::create_directory_symlink(outside, linked / "save-backups", ec);
    if (!ec) {
        check(!dreamcast::backup_save(linked, "memory_card_a1.bin", error) && fs::is_empty(outside) &&
              read(linked / "memory_card_a1.bin") == image("unchanged"), "linked history refused before making an unusable backup");
    } else std::printf("directory symlink fixture unavailable: %s\n", ec.message().c_str());

    // A failed final post can be recovered at shutdown without a new guest write.
    {
        const fs::path folder = dir / "shutdown-retry";
        const fs::path file = folder / "memory_card_a1.bin";
        auto& writer = *new dreamcast::SaveWriter("shutdown retry");
        writer.set_file(file);
        const auto pending = image("last accepted save");
        writer.post(reinterpret_cast<const uint8_t*>(pending.data()), pending.size());
        writer.finish();
        check(writer.failed() && !fs::exists(file), "the initial save cannot reach a missing directory");
        fs::create_directories(folder);
        dreamcast::finish_saves();
        check(!writer.failed() && read(file) == pending, "shutdown retries the last failed image");

        const fs::path other = folder / "other";
        writer.set_file(other / "memory_card_a1.bin");
        writer.post(reinterpret_cast<const uint8_t*>(pending.data()), pending.size());
        writer.finish();
        const fs::path new_file = folder / "flash.bin";
        writer.set_file(new_file);
        dreamcast::finish_saves();
        check(!writer.failed() && !fs::exists(new_file), "switching files clears the old destination's failure");
    }

    // The last write of a save fails, and the game writes nothing more: the player is told, and the
    // writer tries again by itself until it is written.
    {
        const fs::path folder = dir / "retry";
        const fs::path file = folder / "memory_card_a1.bin";
        auto& writer = *new dreamcast::SaveWriter("the drive that comes back", std::chrono::milliseconds(20));
        (void)dreamcast::take_save_news();
        writer.set_file(file);
        const auto last = image("the save's last block");
        writer.post(reinterpret_cast<const uint8_t*>(last.data()), last.size());
        writer.finish();
        check(writer.failed() && dreamcast::take_save_news() == dreamcast::SaveNews::waits, "a save that can't be written is news");
        check(!dreamcast::finish_saves() && !dreamcast::finish_saves(), "quitting tries it again, and knows it isn't written");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        check(writer.failed() && dreamcast::take_save_news() == dreamcast::SaveNews::none, "the tries in between are no news");
        fs::create_directories(folder);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (writer.failed() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        check(!writer.failed() && read(file) == last, "written by itself once the drive is back");
        check(dreamcast::take_save_news() == dreamcast::SaveNews::written && dreamcast::take_save_news() == dreamcast::SaveNews::none,
              "that is news too, once");
        check(dreamcast::finish_saves(), "nothing is left to write");
    }

    // Saves written off the caller's thread (SaveWriter): a burst of posts
    // ends with the last one on the disk, the file as it was before the burst
    // kept in the history; a write that fails is reported, and the next post
    // tries again.
    {
        const fs::path folder = dir / "writer";
        fs::create_directories(folder);
        const fs::path file = folder / "memory_card_a1.bin";
        write(file, image("before"));
        dreamcast::SaveWriter& w = *new dreamcast::SaveWriter("the test card");
        w.set_file(file);
        for (int k = 0; k < 20; ++k) {
            const std::string bytes = image("burst " + std::to_string(k));
            w.post(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        }
        dreamcast::finish_saves();
        check(read(file) == image("burst 19") && !w.failed(), "the burst's last post written");
        std::vector<dreamcast::SaveBackup> kept = dreamcast::save_backups(folder);
        check(kept.size() == 1 && read(kept[0].file) == image("before"), "the card before the burst kept in the history, once");
        w.set_file(folder / "missing" / "memory_card_a1.bin");
        const std::string lost = image("lost");
        w.post(reinterpret_cast<const uint8_t*>(lost.data()), lost.size());
        w.finish();
        check(w.failed(), "a write that can't be done is reported");
        w.set_file(file);
        const std::string again = image("again");
        w.post(reinterpret_cast<const uint8_t*>(again.data()), again.size());
        w.finish();
        check(!w.failed() && read(file) == image("again"), "the next post tries again");

        const auto second = dir / "writer-second";
        fs::create_directories(second);
        const auto second_file = second / "memory_card_a1.bin";
        write(second_file, "second original");
        const auto last = image("last for first");
        w.post(reinterpret_cast<const uint8_t*>(last.data()), last.size());
        w.set_file(second_file);
        check(read(file) == last && read(second_file) == image("second original"), "changing destinations drains pending writes to the old file");
        const auto other = image("first for second");
        w.post(reinterpret_cast<const uint8_t*>(other.data()), other.size());
        w.finish();
        const auto other_backups = dreamcast::save_backups(second);
        check(read(second_file) == other && other_backups.size() == 1 && read(other_backups.front().file) == image("second original"),
              "the first write to a new destination backs it up independently");
    }

    {
        const auto folder = dir / "parallel";
        fs::create_directories(folder);
        write(folder / "memory_card_a1.bin", "parallel image");
        const auto previous_locale = std::locale::global(std::locale(std::locale::classic(), new GroupedDigits));
        std::atomic<int> backed_up{0};
        auto worker = [&] {
            for (int i = 0; i < 8; ++i) {
                std::string why;
                if (dreamcast::backup_save(folder, "memory_card_a1.bin", why)) ++backed_up;
            }
        };
        auto first = std::async(std::launch::async, worker);
        worker();
        first.get();
        std::locale::global(previous_locale);
        check(backed_up == 16, "all concurrent snapshot requests succeed");
        const auto kept = dreamcast::save_backups(folder);
        check(kept.size() == 1 && kept.front().file.stem().native().size() == 27,
              "concurrent snapshots of one state use one fixed-width name under a grouped-numeral locale");
        for (const auto& snapshot : kept)
            check(read(snapshot.file) == image("parallel image"), "concurrent snapshot contains a whole save");
    }
    fs::remove_all(dir);
    std::printf("save_history_test: %s\n", g_failures ? "FAILED" : "passed");
    return g_failures ? 1 : 0;
}
