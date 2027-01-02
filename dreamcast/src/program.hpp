// What every game's program does around the game, whatever runs it: the log
// file, reports of crashes and of exceptions nothing caught, and the process's
// priority. One copy for every Dreamcast port (docs/shared-code.md); the
// game's short name is QILIN_APP.
//
// Runtime code: no std::format.
#pragma once

#include <string>
#include <string_view>

namespace dreamcast::program {

// The log, beside the settings in the data folder: <game>.log for this run
// (the build line first, "<title> QilinRecomp <version> (<system>
// <processor>)", say "Toy Commander QilinRecomp 0.19.9 (Windows x86-64)",
// with the version (QILIN_VERSION) the game's library is compiled with, the
// player kit's too; then rt::log's lines, fatal errors, stop reports and
// crashes, as stderr has them; F9's capture takes it), and <game>.old.log the
// run before, so that starting the game again after a crash doesn't lose what
// the crash said (from Punch-Out's and Ridge Racer 7's). Unbuffered: a crash
// loses none of it. On iPadOS, where stderr is the log already
// (host/src/ios.cpp), only the build line. Fatal errors, stop reports, crash
// reports and an exception nothing caught repeat the build line, so each
// says on its own which build it came from (rt::set_build_line). Once: a
// second call does nothing.
void open_log();

// Linux and the Mac, after open_log: that the run before ended with an error, and where its log is, for
// the screen ("": it didn't). Windows says it in a box as it happens; the phones' app has its own report.
std::string last_run_error();

// The build line alone, for what a program prints before its log is open
// (a usage error, say).
const char* build_line();

// A crash in native code has no stop report: say what it was and where (and,
// in a checked build, the game's last noted instruction) before the system
// ends the program, so the launcher's run log has a line to send; and an
// exception nothing caught, on any thread, with its text (exit code 70).
// After open_log. On iPadOS only the latter: the host's iOS side reports
// signals (host/src/ios.cpp). From then on, too, an allocation the system refuses is tried again
// for a moment before it fails (qilin/host/short_memory.hpp).
void report_crashes();

// Windows: why the program is about to stop, in a box, where the player would see no message of it
// (started by a double click: the window vanished without a word). report_crashes has it said for
// crashes and fatal errors; for a stop whose report (rt::report) is printed, the game's main calls
// it. Nothing elsewhere, nor under the launcher, which shows the messages itself.
void tell_stop(const char* reason);

// Windows: the process at above-normal priority (QILIN_PRIORITY=normal
// leaves it normal), so a busy machine's other programs (a build, say) don't
// take the processor from the game's threads (the guest's, the interrupt
// clock's, the sound's) for long stretches: Grabbed by the Ghoulies' worst
// picture under a background build went from 1.6 s to about 150 ms with it.
// Threads that lower themselves (the renderer's pipeline saver) stay below
// the game's. Nothing elsewhere: raising a priority there needs privileges.
void run_above_background();

// An unchecked build: the disc is the game, but its boot program is none of
// the builds the port was made and checked with (the game's
// recomp/known_builds.cpp), and `qilin lift --unchecked` lifted it with the
// control flow its analysis finds on its own: no jump or callback tables, no
// native replacements, none of the port's game-specific parts. It runs until
// the first indirect jump or call to code the analysis didn't find, or the
// first thing the port doesn't provide, and stops there. What the disc is:
struct UncheckedDisc {
    std::string_view game;          // the port's game, "Metropolis Street Racer"
    std::string_view title;         // IP.BIN's title, as the disc gives it
    std::string_view product;       // IP.BIN's product number, "MK-51012"
    std::string_view version;       // IP.BIN's version, "V1.010"
    std::string_view boot_file;     // the program's name on the disc, "MSR.BIN"
    std::string_view boot_sha256;   // its SHA-256, lower-case hex
    std::string_view ip_sha256;     // IP.BIN's (empty: not known)
    std::string_view issues;        // where to report it (the project's issues page)
};
// The note for such a build: what it is, its hashes, and what to send.
std::string unchecked_note(const UncheckedDisc& disc);
// Says so in the log now, and makes every stop report and fatal error end
// with that note (rt::set_report_note), so the player has the disc, its
// build and its hashes to report. Once, before the game starts.
void set_unchecked(const UncheckedDisc& disc);
// Whether set_unchecked was called: the game's own parts stay off.
bool unchecked();

}  // namespace dreamcast::program
