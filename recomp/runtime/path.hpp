#pragma once
// UTF-8/native filesystem conversion, with no platform API headers.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

namespace qilin {
inline std::filesystem::path native_path(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}
inline std::string utf8_path(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

// An environment variable's text as UTF-8 (empty: not set): on Windows from
// its UTF-16 value, where getenv gives the ANSI code page's spelling, with
// question marks for every other character (a folder named in Japanese).
inline std::string env_utf8(const char* name) {
#if defined(_WIN32)
    const std::string_view narrow(name);
    const wchar_t* value = _wgetenv(std::wstring(narrow.begin(), narrow.end()).c_str());  // (the names are ASCII)
    return value ? utf8_path(std::filesystem::path(value)) : std::string();
#else
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
#endif
}
// std::fopen on UTF-8 text: through its UTF-16 name on Windows, where a
// narrow name is read in the ANSI code page.
inline std::FILE* open_utf8(std::string_view path, const char* mode) {
#if defined(_WIN32)
    const std::string_view narrow(mode);
    return _wfopen(native_path(path).c_str(), std::wstring(narrow.begin(), narrow.end()).c_str());
#else
    return std::fopen(std::string(path).c_str(), mode);
#endif
}

} // namespace qilin
