// `qilin identify <disc image> --json [--build <title>]`: what the player's
// disc is, for the players' launcher (tools/player-kit/launcher), as the
// contract every project's recompiler keeps (ADOPTING.md there; modelled on
// Toy Commander--QilinRecomp's). One JSON object on standard output:
//
//   {"ok": true|false, "title": "...", "id": "...", "version": "...", "message": "...", "checked": true|false}
//
// and the exit code: 0 when it is the supported build (`--build`'s, or any
// this port knows without it), 3 when it can be read but isn't (the message
// names what it is and what's needed), 2 when it can't be read at all. The
// message is a plain sentence for the player. Here: the disc's file system
// holds a boot program with a supported SHA-256 (the game's
// known_builds.cpp). IP.BIN says what the disc claims to be.
//
// Another release of a supported game (its bootstrap names the game: the
// same title, or the same product number, or the American one with "50"
// after it as Sega's European numbers are) whose program none of the known
// builds is: exit 0 with "checked": false, a message that says it is built
// unchecked (`qilin lift --unchecked`) and where to report it, and its
// hashes, which cmd_identify also prints on standard error. Nothing is
// written.
#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace qilin {

// A disc this port can be built from: its name (game.txt's `build`), the
// product number and version IP.BIN gives, and the program on it that is
// lifted, with that file's SHA-256.
struct SupportedDisc {
    std::string_view title;    // "Some Game (USA)"
    std::string_view product;  // "MK-00000"
    std::string_view version;  // "V1.010"
    std::string_view program;  // "1ST_READ.BIN": its path on the disc
    std::string_view sha256;
    std::string_view ip_title;  // the game's title as IP.BIN gives it ("SOME GAME"): another release's has it too
    std::string_view issues;    // where a player reports an unchecked release (the project's issues page)
    std::string_view others = {};  // what a player gets of another release, a sentence or two (empty: the general words)
};

// What this port supports (the game's known_builds.cpp).
std::span<const SupportedDisc> supported_discs();

struct Identity {
    int code = 2;  // 0, 3 or 2, as above
    bool ok = false;
    bool checked = true;  // false: another release of the game, built unchecked
    std::string title, id, version, message;
    std::string report;  // an unchecked release: what to report (program and hashes), for standard error
};

// `want` is a supported disc's title, or empty for any; `discs` the discs
// this port knows (the tests give their own).
Identity identify(const std::filesystem::path& input, std::string_view want, std::span<const SupportedDisc> discs);
inline Identity identify(const std::filesystem::path& input, std::string_view want) { return identify(input, want, supported_discs()); }

std::string to_json(const Identity& identity);

}  // namespace qilin
