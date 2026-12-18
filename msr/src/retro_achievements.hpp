#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>

namespace msr::ra {
std::string hash_disc(std::span<const uint8_t> ip, std::span<const uint8_t> boot);
void register_game(std::function<std::string()> identify_disc, std::span<const uint8_t> ram);
}
