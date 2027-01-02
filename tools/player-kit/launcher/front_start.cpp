// front_start.hpp's parts.
#include "front_start.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "desktop_text.hpp"
#include "disc_image.hpp"
#include "input.hpp"
#include "kit_text.hpp"
#include "platform.hpp"
#include "profile_redaction.hpp"

namespace qilin::launcher {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

bool there(const fs::path& path) {
    std::error_code ec;
    return fs::exists(long_path(path), ec);
}

// (Before any thread is started.)
void set_environment(const std::string& name, const fs::path& value) {
#if defined(_WIN32)
    (void)_wputenv_s(from_utf8(name).c_str(), value.c_str());  // (the system's copy too)
#else
    (void)::setenv(name.c_str(), value.c_str(), 1);
#endif
}

// A frontend's data folder for the window's games.
void use_data_folder(std::vector<Kit>& kits, const fs::path& data) {
    // The game saves there too (build.cpp's game_command names the folder to it where the variable is set).
    set_environment("QILIN_SAVE_DIR", data);
    for (Kit& kit : kits) {
        kit.work = kit.user / "work";  // (as the frontend's setup builds it)
        if (!kit.save_env.empty() && !environment(kit.save_env.c_str()).empty()) set_environment(kit.save_env, kit.user);
    }
}

std::string time_now() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &now) != 0) return {};
#else
    if (!localtime_r(&now, &local)) return {};
#endif
    char text[32]{};
    return std::strftime(text, sizeof text, "%Y-%m-%d %H:%M:%S", &local) ? std::string(text) : std::string();
}

struct StartLog {
    std::mutex mutex;
    fs::path file;
    std::string waiting;  // lines from before the folder was known
};
StartLog& start_log() {
    static StartLog log;
    return log;
}

}  // namespace

fs::path given_data_folder(std::string_view option, std::string_view variable) {
    for (const std::string_view text : {option, variable}) {
        if (text.empty()) continue;
        if (const fs::path folder = from_utf8(text); folder.is_absolute()) return plain_path(folder);
    }
    return {};
}

std::string_view data_option(int argc, const char* const* argv) {
    std::string_view found;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--") break;  // (what follows is the game's)
        if (arg.starts_with("--data=")) found = arg.substr(7);
    }
    return found;
}

bool set_up_in(const fs::path& data) {
    if (data.empty()) return false;
    if (there(data / "launcher-disc.txt")) return true;
    std::error_code ec;
    for (fs::directory_iterator it(long_path(data), ec), end; !ec && it != end; it.increment(ec))
        if (there(data / it->path().filename() / "launcher-disc.txt")) return true;
    return false;
}

fs::path frontend_data_beside(const fs::path& top) {
    const fs::path beside = (top.extension() == ".app" ? top.parent_path() : top) / "recompdata";
    return set_up_in(beside) ? beside : fs::path();
}

std::expected<std::vector<Kit>, std::string> load_window_kits(const fs::path& launcher, const fs::path& given, bool given_first) {
    if (given_first && !given.empty()) {
        auto kits = load_kits(launcher, given);
        if (kits) use_data_folder(*kits, given);
        return kits;
    }
    auto usual = load_kits(launcher);
    const bool used = usual && std::ranges::any_of(*usual, [](const Kit& kit) { return there(kit.disc_file()); });
    fs::path data = given;
    if (data.empty() && usual && !used) data = frontend_data_beside(usual->front().top);
    if (data.empty() || used) return usual;
    auto kits = load_kits(launcher, data);
    if (!kits) return usual ? std::move(usual) : std::move(kits);
    use_data_folder(*kits, data);
    return kits;
}

bool nobody_listens() {
#if defined(_WIN32)
    const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return true;
    const DWORD type = GetFileType(out);
    if (type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE) return false;
    DWORD mode = 0;
    return !GetConsoleMode(out, &mode);  // (a console, or NUL)
#else
    struct stat out{}, null{};
    if (::fstat(STDERR_FILENO, &out) != 0) return true;
    return S_ISCHR(out.st_mode) && ::stat("/dev/null", &null) == 0 && out.st_rdev == null.st_rdev;
#endif
}

bool macos_asks_first(const fs::path& folder, const fs::path& home) {
    const fs::path at = folder.lexically_normal();
    const auto inside = [&](const fs::path& parent) {
        const auto [end, rest] = std::mismatch(parent.begin(), parent.end(), at.begin(), at.end());
        return end == parent.end();
    };
    if (inside("/Volumes")) return true;
    if (home.empty()) return false;
    const fs::path own = home.lexically_normal();
    return inside(own / "Downloads") || inside(own / "Desktop") || inside(own / "Documents");
}

std::vector<fs::path> discs_nearby(const std::vector<Kit>& kits, const fs::path& home, std::size_t most) {
    std::vector<fs::path> found;
    if (kits.empty()) return found;
    const Kit& first = kits.front();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
    int looked_at = 0;
    const auto readable = [&](const fs::path& file) {
        return std::ranges::any_of(kits, [&](const Kit& kit) {
            return (kit.input != InputKind::Folder && !kit.input_extensions.empty() && input_name_ok(kit, file)) || is_disc_image(kit, file);
        });
    };
    // Not what the launcher, the build and the kit keep for themselves, nor other apps.
    static const std::set<std::string> ours = {"work", "toolchain", "build-cache", "build-cache-ios", "captures", "frameworks", "include", "lib", "licenses"};
    std::error_code ec;
    const fs::path unpacked = first.discs();
    const auto look = [&](auto&& self, const fs::path& folder, int depth) -> void {
        std::vector<fs::path> files, folders;
        bool sheet = false;
        std::error_code stop;
        for (fs::directory_iterator it(long_path(folder), fs::directory_options::skip_permission_denied, stop), end; !stop && it != end; it.increment(stop)) {
            if (++looked_at > 4000 || std::chrono::steady_clock::now() > deadline) break;
            const fs::path path = folder / it->path().filename();
            const std::string name = lower(show(path.filename()));
            if (name.starts_with('.')) continue;
            std::error_code kind;
            if (it->is_directory(kind)) {
                if (depth > 0 && !ours.contains(name) && !name.ends_with(".app") && path != unpacked) folders.push_back(path);
            } else if (readable(path)) {
                files.push_back(path);
                sheet = sheet || name.ends_with(".cue") || name.ends_with(".gdi");
            }
        }
        std::ranges::sort(files);
        for (const fs::path& file : files) {
            // (Beside a track sheet, a .bin is one of its tracks.)
            const std::string ending = lower(show(file.extension()));
            if (sheet && ending != ".cue" && ending != ".gdi" && ending != ".chd") continue;
            if (found.size() < most && !std::ranges::contains(found, file)) found.push_back(file);
        }
        for (const fs::path& next : folders)
            if (found.size() < most) self(self, next, depth - 1);
    };
    const auto start = [&](const fs::path& folder, int depth) {
        if (folder.empty()) return;
#if defined(__APPLE__)
        if (macos_asks_first(folder, home)) return;  // (no question from macOS because this window opened)
#endif
        look(look, folder, depth);
    };
    if (first.top.extension() == ".app") {
        const fs::path beside = first.top.parent_path();
        // (The Applications folder and the home folder are full of other things: only what lies in them itself.)
        const bool shared = beside == "/Applications" || beside == home / "Applications" || beside == home || beside == beside.root_path();
        start(beside, shared ? 0 : 3);
        start(first.top, 4);
    } else {
        start(first.top, first.top == home || first.top == first.top.root_path() ? 0 : 3);
    }
    start(first.shared_user(), 2);
    return found;
}

std::string apple_words_without_window(std::string message) {
    const auto put = [&](std::string_view from, std::string_view to) {
        if (const auto at = message.find(from); at != std::string::npos) message.replace(at, from.size(), to);
    };
    put("Install them with Apple's installer below (a few minutes)", "Open Terminal, run xcode-select --install and agree (a few minutes)");
    put("then click Check again", "then set the game up again");
    return message;
}

void keep_start_log(const fs::path& folder) {
    StartLog& log = start_log();
    std::string waiting;
    {
        const std::lock_guard lock(log.mutex);
        log.file = folder / "launcher.log";
        waiting = std::exchange(log.waiting, {});
        constexpr std::size_t kMost = 64 * 1024;
        std::error_code ec;
        if (const auto size = fs::file_size(long_path(log.file), ec); !ec && size > kMost) {
            std::string text = read_file(log.file).value_or("");
            if (text.size() > kMost / 2) text.erase(0, text.size() - kMost / 2);
            if (const auto line = text.find('\n'); line != std::string::npos) text.erase(0, line + 1);
            (void)write_file(log.file, text);
        }
        if (!waiting.empty()) std::ofstream(long_path(log.file), std::ios::binary | std::ios::app) << waiting;
    }
}

void log_line(std::string text) {
    static const ProfileRedaction own;
    own.redact(text);
    for (char& c : text)
        if (c == '\n' || c == '\r') c = ' ';
    if (text.size() > 2000) text.resize(2000);
    text = time_now() + "  " + text + "\n";
    StartLog& log = start_log();
    const std::lock_guard lock(log.mutex);
    if (log.file.empty()) {
        if (log.waiting.size() < 32 * 1024) log.waiting += text;
        return;
    }
    std::ofstream(long_path(log.file), std::ios::binary | std::ios::app) << text;
}

}  // namespace qilin::launcher
