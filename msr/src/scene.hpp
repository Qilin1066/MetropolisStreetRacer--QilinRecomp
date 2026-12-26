// The race's scenery, natively: its points through the matrix and its strips into the picture's
// list (scene.cpp).
#pragma once

#include "game_places.hpp"
#include "system.hpp"

namespace msr {

extern ScenePlaces g_scene;  // the build's (install_scene)

// The game's routines (each the wrapper of one, called in its place with its lifted body).
void place_points(qilin::rt::Context& c, qilin::rt::Body body);          // 0x8C0DE088
void place_points_clipped(qilin::rt::Context& c, qilin::rt::Body body);  // 0x8C0DE138
void place_vertices(qilin::rt::Context& c, qilin::rt::Body body);        // 0x8C0DE0E0
void send_strips(qilin::rt::Context& c, qilin::rt::Body body);           // 0x8C0944CC
void send_indexed(qilin::rt::Context& c, qilin::rt::Body body);          // 0x8C0DC63E
void send_indexed_reversed(qilin::rt::Context& c, qilin::rt::Body body);  // 0x8C0DC586: vertices kept backwards

void install_scene(const GamePlaces& places);

}  // namespace msr
