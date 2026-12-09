// Where this port keeps what it writes (paths.hpp).
#include "qilin/host/paths.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>

#include "qilin/host/vulkan.hpp"
#if defined(_WIN32)
#include <fstream>
#include <optional>
#include <sstream>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif

namespace qilin::host {

namespace {
std::filesystem::path user_data_base() {
#if defined(_WIN32)
    if (const wchar_t* p = _wgetenv(L"LOCALAPPDATA"); p && *p) return p;
#elif defined(QILIN_IOS)
    // The app's Documents, which the Files app shows (UIFileSharingEnabled):
    // the player can copy saves and texture packs in and out.
    return ios::documents();
#elif defined(__APPLE__)
    if (const char* p = std::getenv("HOME"); p && *p) return std::filesystem::path(p) / "Library" / "Application Support";
#else
    if (const char* p = std::getenv("XDG_DATA_HOME"); p && *p) return p;
    if (const char* p = std::getenv("HOME"); p && *p) return std::filesystem::path(p) / ".local" / "share";
#endif
    return {};
}

// For messages: UTF-8 everywhere (path::string() is the ANSI code page on
// Windows, which can't spell every user name).
std::string utf8(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

std::filesystem::path per_user_folder() {
    const std::filesystem::path base = user_data_base();
    // (Naming only what this system looks at.)
#if defined(_WIN32)
    constexpr const char* looked_at = "no LOCALAPPDATA";
#elif defined(QILIN_IOS)
    constexpr const char* looked_at = "the app has no Documents folder";
#elif defined(__APPLE__)
    constexpr const char* looked_at = "no HOME";
#else
    constexpr const char* looked_at = "no XDG_DATA_HOME or HOME";
#endif
    if (base.empty()) die("can't find a folder for saves: %s (or set QILIN_SAVE_DIR)", looked_at);
    return base / "qilin" / QILIN_APP;
}

#if defined(_WIN32)
std::filesystem::path executable_folder() {
    std::wstring name(512, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
        if (!n) die("can't find the executable's folder for saves");
        if (n < name.size()) {
            name.resize(n);
            break;
        }
        name.resize(name.size() * 2);
    }
    return std::filesystem::path(name).parent_path();
}

// A key of the launcher's kit files (its ADOPTING.md, "kit/game.txt"):
// name=value lines, spaces around '=' allowed, '#' starting a comment line,
// the last line with the key the one that counts. Nothing if the file or the
// key isn't there.
std::optional<std::string> kit_value(const std::filesystem::path& file, std::string_view key) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return std::nullopt;
    const auto size = std::filesystem::file_size(file, ec);
    if (ec || size > (1u << 20)) die("%s can't be read, or is over 1 MiB", utf8(file).c_str());
    std::ifstream in(file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    if (!in) die("%s can't be read", utf8(file).c_str());
    const auto trim = [](std::string_view s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
        return s;
    };
    std::optional<std::string> value;
    for (std::string line; std::getline(text, line);) {
        const std::string_view l = trim(line);
        const size_t eq = l.find('=');
        if (l.empty() || l.front() == '#' || eq == l.npos || trim(l.substr(0, eq)) != key) continue;
        value = std::string(trim(l.substr(eq + 1)));
    }
    return value;
}

// Windows: the per-user folder (%LOCALAPPDATA%\qilin\<game>), or data\<game>
// beside the download, as the launcher's kit says (game.txt's data_folder,
// which games\<game>.txt can override). The launcher passes the folder in
// QILIN_SAVE_DIR; this is for the game's program started by itself, from
// the kit's work\ (or work\<game>\, a download of several games). Outside
// a kit (a development build), data\<game> beside the program where the
// build asks for it (QILIN_DATA_BESIDE), the per-user folder otherwise.
std::filesystem::path windows_data_folder() {
    const std::filesystem::path folder = executable_folder();
    const std::filesystem::path work = folder.filename() == QILIN_APP ? folder.parent_path() : folder;
    const std::filesystem::path top = work.parent_path(), kit = top / "kit";
    std::error_code ec;
    if (work.filename() == "work" && std::filesystem::is_regular_file(kit / "game.txt", ec)) {
        auto where = kit_value(kit / "game.txt", "data_folder");
        if (auto own = kit_value(kit / "games" / (std::string(QILIN_APP) + ".txt"), "data_folder")) where = std::move(own);
        if (!where || *where == "user") return per_user_folder();
        if (*where == "beside") return top / "data" / QILIN_APP;
        die("%s says data_folder = %s (user or beside)", utf8(kit / "game.txt").c_str(), where->c_str());
    }
#if defined(QILIN_DATA_BESIDE)
    return folder / "data" / QILIN_APP;
#else
    return per_user_folder();
#endif
}
#endif

}  // namespace

std::filesystem::path user_folder() {
    static const std::filesystem::path folder = [] {
        std::filesystem::path p;
        std::error_code ec;
#if defined(_WIN32)
        if (const wchar_t* env = _wgetenv(L"QILIN_SAVE_DIR"); env && *env) p = env;
        else p = windows_data_folder();
#else
        if (const char* env = std::getenv("QILIN_SAVE_DIR"); env && *env) p = env;
        else p = per_user_folder();
#endif
        std::filesystem::create_directories(p, ec);
        if (ec) die("can't create %s: %s", utf8(p).c_str(), ec.message().c_str());
        return p;
    }();
    return folder;
}

}  // namespace qilin::host
