#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <system_error>

#include "path.hpp"

namespace qilin {

// A sheet created on a case-insensitive filesystem may spell a track
// differently from the actual file. Prefer an exact path; only fall back
// to a unique ASCII case match when a component is missing.
inline std::expected<std::filesystem::path, std::string> resolve_disc_track(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto error = [&] { return std::unexpected("cannot open " + utf8_path(path) + ": " + ec.message()); };
    auto resolved = fs::canonical(path, ec);
    if (!ec) return resolved;
    if (ec != std::errc::no_such_file_or_directory) return error();

    const auto fold = [](std::string name) {
        for (char& c : name)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return name;
    };
    const auto absolute = fs::absolute(path, ec);
    if (ec) return error();
    resolved = absolute.root_path();
    for (const auto& component : absolute.relative_path()) {
        const auto exact = resolved / component;
        if (fs::exists(exact, ec)) {
            resolved = exact;
            continue;
        }
        if (ec) return error();
        const auto wanted = fold(utf8_path(component));
        fs::path match;
        for (fs::directory_iterator it(resolved, ec), end; !ec && it != end; it.increment(ec)) {
            if (fold(utf8_path(it->path().filename())) != wanted) continue;
            if (!match.empty()) return std::unexpected("ambiguous track path " + utf8_path(path) + " in " + utf8_path(resolved));
            match = it->path();
        }
        if (ec) return error();
        if (match.empty()) return std::unexpected("cannot open " + utf8_path(path) + ": missing " + utf8_path(component));
        resolved = std::move(match);
    }
    auto canonical = fs::canonical(resolved, ec);
    if (ec) return error();
    return canonical;
}

} // namespace qilin
