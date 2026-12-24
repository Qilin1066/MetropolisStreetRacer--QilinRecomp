// The runtime around the lifted program: the registry of native code for
// guest addresses with no lifted function (the boot ROM's system calls, and
// later whatever the port replaces), lookups in the function table, and the
// one way the runtime stops when it meets something it doesn't handle: a
// report naming what was reached, where from, and the guest's registers.
//
// From Toy Commander--QilinRecomp's runtime (the same design), kept in step.
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <cstdio>
#include <span>

#include "guest.hpp"

#if defined(__GNUC__) || defined(__clang__)
#define QILIN_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define QILIN_PRINTF(f, a)
#endif

namespace qilin::rt {

// What qilin lift generates (table.cpp): every function by address, and the
// SHA-256 of the boot file it lifted (lower-case hex).
extern const FnEntry g_functions[];
extern const size_t g_function_count;
extern const char g_lifted_sha256[];

// Native code for a guest address. Arguments are in r4-r7 (and fr4-fr11),
// the result goes in r0 (or fr0), as SHC passes them; it returns to the
// caller by returning (the runtime sets c.ret to PR). It must leave r8-r15
// as they were and write no register its guest counterpart doesn't.
using Native = void (*)(Context&);
struct Provided {
    uint32_t entry;  // its address (P1; a call through P2 or P0 reaches it too)
    const char* name;
    Native fn;
};

// Registers native code. Registering an address twice is a mistake and stops.
void provide(std::span<const Provided> natives);
// Native code around a lifted function (KnownBuild::wrapped): called in its place with its lifted
// body, which it may run (with the context as the function was entered) or not. When it doesn't,
// the function returns to its caller as an empty one would.
struct Wrapper {
    uint32_t entry;
    const char* name;
    void (*fn)(Context& c, Body body);
};
void provide_wrappers(std::span<const Wrapper> wrappers);
// The native code for an address, or nullptr; and its name.
const Provided* native_at(uint32_t entry);
const char* native_name(uint32_t entry);

// The start of the function holding `address` (the table's last entry at or
// below it), or 0.
uint32_t function_containing(uint32_t address);

// Calls a guest function from native code: PR is set to a return address no
// guest code has, and the call must come back to it.
inline constexpr uint32_t kHostReturn = 0xFFFFFFF0u;
void call_guest(Context& c, uint32_t entry);

// The report: what stopped, where, the caller, the registers.
void report(std::FILE* out, const Stop& s, const Context* c);
// The return addresses on the guest stack from r15 up to `stack_top`, as a
// call chain.
void backtrace(std::FILE* out, const Context& c, uint32_t stack_top, unsigned most = 24);
// Ends the program with `code`, everything written out first. No static destructors run: guest
// threads may be parked on host threads (fibers), and other threads (sound) still running.
[[noreturn]] void end(int code);
[[noreturn]] void fatal(const char* format, ...) QILIN_PRINTF(1, 2);  // the message, then end(3)
// Also given fatal's message, before it ends the program: where nobody sees
// stderr (an iPad app), the host shows it.
void on_fatal(void (*show)(const char* message));
// Run by end() (and so by fatal() and a stop's end) before the program ends, once: what is
// still being written (the save the game just made, the settings changed a moment before),
// which a stop right after it lost.
void on_end(void (*before_end)());
void log(const char* format, ...) QILIN_PRINTF(1, 2);
// The game's short name (QILIN_APP: msr, wheeler), which messages from code
// several ports share start with; "qilin" in the tools.
const char* app_name();
// The log file in the data folder (<game>.log, dreamcast/src/program.cpp), open until the
// process ends: log, fatal and the stop report write to it as well as to
// stderr. Null until set (and on iPadOS, where stderr is the log).
void set_log_file(std::FILE* file);
std::FILE* log_file();
// The build, "<title> QilinRecomp <version> (<system> <processor>)", which
// the log starts with (dreamcast/src/program.cpp): the stop report and fatal
// write it first, so a report pasted on its own still says which build it
// came from. Set once, before the game starts; nothing until then (the tools).
void set_build_line(const char* line);
void write_build_line(std::FILE* out);
// A note every stop report and fatal error ends with, after the rest: for a build of the game this
// port has never been checked with (dreamcast::program::set_unchecked), what it is and what to
// report. Set once, before the game starts; nothing until then.
void set_report_note(const char* note);
void write_report_note(std::FILE* out);

}  // namespace qilin::rt
