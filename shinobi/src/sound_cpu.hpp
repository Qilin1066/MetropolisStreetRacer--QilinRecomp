// The sound CPU: the AICA's ARM7, running the game's driver as lifted code
// (qilin armlift; docs/sound.md), and its side of the chip: the three timers,
// the interrupt controller that raises its FIQ, and the interrupts it and the
// SH-4 send each other.
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <optional>

namespace shinobi::sound_cpu {

// Hooks the sound CPU into the chip (dreamcast/src/aica.cpp) while it lives:
// releasing its reset starts the lifted driver on a thread of its own.
// `driver_size`: the bytes at sound RAM's start that must be the lifted
// driver (its SHA-256, qilin armlift's) at each release, or nullopt where
// that isn't checked (a driver the game loads from a file of its own).
class Session {
public:
    explicit Session(std::optional<std::size_t> driver_size);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
};

}  // namespace shinobi::sound_cpu
