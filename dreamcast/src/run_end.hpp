// Whether the run before ended as one should, by the last of its log: "the game just closes" from a player can be a
// crash, which the log tells, or the system ending it (no memory left, the power, a task manager), which it can't.
#pragma once

#include <algorithm>
#include <string_view>

namespace dreamcast {

inline bool ended_unexplained(std::string_view log) {
    if (log.empty()) return false;
    if (log.size() > 4096) log.remove_prefix(log.size() - 4096);
    constexpr std::string_view kEnds[] = {"the program ends here", "crashed: ", ": stopped ", ": out of memory", ": std::terminate"};
    return std::none_of(std::begin(kEnds), std::end(kEnds), [&](std::string_view end) { return log.find(end) != log.npos; });
}

}  // namespace dreamcast
