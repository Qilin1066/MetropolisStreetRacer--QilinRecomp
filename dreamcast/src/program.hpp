// What every game's program does around the game, whatever runs it: the log
// file, reports of crashes and of exceptions nothing caught, and the process's
// priority. One copy for every Dreamcast port (docs/shared-code.md); the
// game's short name is QILIN_APP.
//
// Runtime code: no std::format.
#pragma once

namespace dreamcast::program {

// The log, beside the settings in the data folder: <game>.log for this run
// (rt::log's lines, fatal errors, stop reports and crashes, as stderr has
// them; F9's capture takes it), and <game>.old.log the run before, so that
// starting the game again after a crash doesn't lose what the crash said
// (from Punch-Out's and Ridge Racer 7's). Unbuffered: a crash loses none of
// it. Nothing on iPadOS, where stderr is the log already (host/src/ios.cpp).
void open_log();

// A crash in native code has no stop report: say what it was and where (and,
// in a checked build, the game's last noted instruction) before the system
// ends the program, so the launcher's run log has a line to send; and an
// exception nothing caught, on any thread, with its text (exit code 70).
// After open_log. On iPadOS only the latter: the host's iOS side reports
// signals (host/src/ios.cpp).
void report_crashes();

// Windows: the process at above-normal priority (QILIN_PRIORITY=normal
// leaves it normal), so a busy machine's other programs (a build, say) don't
// take the processor from the game's threads (the guest's, the interrupt
// clock's, the sound's) for long stretches: Grabbed by the Ghoulies' worst
// picture under a background build went from 1.6 s to about 150 ms with it.
// Threads that lower themselves (the renderer's pipeline saver) stay below
// the game's. Nothing elsewhere: raising a priority there needs privileges.
void run_above_background();

}  // namespace dreamcast::program
