// The console's boot ROM, as far as the game calls it: there is no boot ROM
// here (none is used anywhere in this project), so its system calls, which
// the game reaches through the vectors at 0x8C0000B0-0x8C0000E0 in low RAM,
// are native code. Each vector points at an address in the boot ROM's area
// that no lifted code has; the dispatcher finds the native code there.
// Unknown calls stop, naming the vector and function.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <functional>

#include "guest.hpp"

namespace shinobi {

class Drive;

// Writes the vectors into guest RAM and registers their native code. The
// GDROM calls read `drive` (which must outlive the run).
void install_bios(Drive& drive);
// What the port does about a read of the disc that hangs or fails (video.hpp's read_disc and
// help_disc, which this layer, built without the host layer too, doesn't know): `first` does one
// read and says whether it worked; `again` tries one that failed until it works, asking the
// player. Without them a read is just done, and a failed one ends the game.
struct DiscHelp {
    std::function<bool(const std::function<bool()>& read)> first, again;
};
void set_disc_help(DiscHelp help);
// The console the game finds in SYSINFO's record (0x8C000068, 24 bytes), whose
// bytes 8 to 12 are ASCII digits: 8 and 9 '0'; 10 the country ('0' Japan, '1'
// the Americas, '2' Europe); 11 the language ('0' Japanese, '1' English, '2'
// German, '3' French, '4' Spanish, '5' Italian); 12 the television standard
// ('0' NTSC, '1' PAL, '2' PAL-M, '3' PAL-N). By default only byte 12 is given,
// '0' (Metropolis Street Racer's North American disc reads nothing else); a
// port whose game reads the rest sets the region, and the language with it
// (English until set_bios_language).
void set_bios_region(char country, char broadcast);
void set_bios_language(unsigned language);
// How the boot ROM's calls raise a system bus event (the GD-ROM DMA's end,
// 0xA40): the port's interrupt delivery (its game.cpp).
void set_bus_event(void (*raise)(qilin::rt::Context& c, uint32_t event));
// A program start (Metropolis Street Racer's launcher.cpp): no GD-ROM request,
// stream or DMA end carries over to the new program.
void restart_bios();

}  // namespace shinobi
