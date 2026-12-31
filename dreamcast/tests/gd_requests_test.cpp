#include "gd_requests.hpp"

#include <cstdio>

int main() {
    dreamcast::GdRequests requests;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) std::printf("FAIL %s\n", what), ++failures;
    };
    check(!requests.find(0) && !requests.find(1), "nothing sent yet");
    requests.add({1, 2048}), requests.add({2, 4096});
    for (const uint32_t id : {1u, 2u, 1u}) check(requests.find(id) && requests.find(id)->bytes == id * 2048, "either of two requests, in any order");
    check(!requests.find(0) && !requests.find(3), "one never sent");
    for (uint32_t id = 3; id <= 17; ++id) requests.add({id, 0});
    check(!requests.find(1) && requests.find(2) && requests.find(17), "the last sixteen are kept");
    if (!failures) std::puts("ok");
    return failures ? 1 : 0;
}
