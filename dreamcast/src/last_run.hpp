// Whether the run before ended with an error, by its log: every crash, stop report and fatal error repeats the
// build line, the log's first (program.hpp). Where no box can show that at once (Windows' tell_stop), the next
// start says it.
#pragma once

#include <string_view>

namespace dreamcast {

// `first`: the log's first line; `rest`: what follows it, or its last part.
inline bool ended_in_error(std::string_view first, std::string_view rest) {
    if (first.empty()) return false;
    while (!rest.empty()) {
        const size_t end = rest.find('\n');
        if (rest.substr(0, end) == first) return true;
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return false;
}

}  // namespace dreamcast
