// The game's reading of its files, natively where it takes the most time: the unpacking, a byte at
// a time, and its waits for the disc and the sound (loading.cpp).
#pragma once

#include "game_places.hpp"
#include "system.hpp"

namespace msr {

extern LoadingPlaces g_loading;  // the build's (install_loading)

// The game's routines (each the wrapper of one, called in its place with its lifted body).
void unpack_byte(qilin::rt::Context& c, qilin::rt::Body body);  // 0x8C097054
void wait_done(qilin::rt::Context& c, qilin::rt::Body body);    // 0x8C02D972
void read_ahead(qilin::rt::Context& c, qilin::rt::Body body);   // 0x8C02E30E
void next_sector(qilin::rt::Context& c, qilin::rt::Body body);  // 0x8C02E388

void install_loading(const GamePlaces& places);

}  // namespace msr
