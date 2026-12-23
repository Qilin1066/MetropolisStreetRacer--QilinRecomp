// What every game's program does around the game (program.hpp). Merged from
// Toy Commander's shinobi/src/main.cpp and Metropolis Street Racer's and
// 18 Wheeler's main.cpp: the Windows filter is Metropolis Street Racer's, the
// signal handler Toy Commander's (only what a signal handler may call) with
// Metropolis Street Racer's own stack for it and its signals.
#include "program.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <filesystem>
#include <system_error>

#include "guest.hpp"
#include "path.hpp"
#include "qilin/host/crash_stack.hpp"
#include "qilin/host/paths.hpp"
#include "save_history.hpp"
#include "system.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#ifndef QILIN_APP
#error "QILIN_APP (the game's short name) is the host layer's: link qilin_host_<game>"
#endif
#ifndef QILIN_VERSION
#error "QILIN_VERSION (the project's version) is the game's library's: define it where QILIN_DREAMCAST_SOURCES are built"
#endif

// The build line's system and processor (open_log).
#if defined(_WIN32)
#define QILIN_PROGRAM_OS "Windows"
#elif defined(__ANDROID__)
#define QILIN_PROGRAM_OS "Android"
#elif defined(QILIN_IOS)
#define QILIN_PROGRAM_OS "iOS"
#elif defined(__APPLE__)
#define QILIN_PROGRAM_OS "macOS"
#else
#define QILIN_PROGRAM_OS "Linux"
#endif
#if defined(__x86_64__) || defined(_M_X64)
#define QILIN_PROGRAM_ARCH "x86-64"
#elif defined(__aarch64__) || defined(_M_ARM64)
#define QILIN_PROGRAM_ARCH "ARM64"
#else
#define QILIN_PROGRAM_ARCH "another processor"
#endif

// Where the game was: rt::g_pc, which checked and bring-up builds note.
#if defined(QILIN_CHECKED_MEMORY) || defined(QILIN_BRINGUP)
#define QILIN_PROGRAM_KNOWS_PC 1
#endif

namespace dreamcast::program {

namespace rt = qilin::rt;

namespace {

// (A literal: the signal handler writes it as it is.)
constexpr const char* kBuildLine = QILIN_APP_TITLE " QilinRecomp " QILIN_VERSION " (" QILIN_PROGRAM_OS " " QILIN_PROGRAM_ARCH ")";

#if defined(_WIN32)
// The C runtime's own filter, which this one takes the place of: it is what turns an exception
// nobody caught into std::terminate (and so into `terminated`'s line), so it is called on
// (APB's crash.cpp found the filter without it ended the program before std::terminate ran).
LPTOP_LEVEL_EXCEPTION_FILTER g_runtime_filter = nullptr;

LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    for (std::FILE* out : {stderr, rt::log_file()}) {  // (and into the log file)
        if (!out) continue;
        std::fprintf(out, "%s\n", kBuildLine);
#ifdef QILIN_PROGRAM_KNOWS_PC
        std::fprintf(out, QILIN_APP ": crashed: exception %08lX at host %p; the game was at %08X\n",
                     static_cast<unsigned long>(e->ExceptionRecord->ExceptionCode), e->ExceptionRecord->ExceptionAddress, rt::g_pc);
#else
        std::fprintf(out, QILIN_APP ": crashed: exception %08lX at host %p\n", static_cast<unsigned long>(e->ExceptionRecord->ExceptionCode),
                     e->ExceptionRecord->ExceptionAddress);
#endif
        std::fflush(out);
    }
    return g_runtime_filter ? g_runtime_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}
#elif !defined(QILIN_IOS)
// The log file's descriptor, for the signal handler (open_log).
int g_log_fd = -1;

// Only what a signal handler may call: the line is put together by hand and
// written with write(). The handler is taken off as it's entered
// (SA_RESETHAND), so returning runs the instruction again and the system
// ends the program as it would have (with its core dump or crash report).
// It runs on a stack of its own, so a used-up stack is reported too.
void crashed(int sig, siginfo_t* info, void*) {
    char line[256];
    size_t n = 0;
    const auto text = [&](const char* t) {
        while (*t && n < sizeof line - 1) line[n++] = *t++;
    };
    const auto hex = [&](unsigned long long v, int digits) {
        for (int k = digits - 1; k >= 0 && n < sizeof line - 1; --k) line[n++] = "0123456789ABCDEF"[(v >> (4 * k)) & 15u];
    };
    text(kBuildLine);
    text("\n" QILIN_APP ": crashed: ");
    text(sig == SIGSEGV ? "a segmentation fault"
         : sig == SIGBUS ? "a bus error"
         : sig == SIGILL ? "an illegal instruction"
         : sig == SIGFPE ? "an arithmetic fault"
                         : "an abort");
    text(" (signal ");
    hex(static_cast<unsigned>(sig), 2);
    text(" hex) at host address ");
    hex(reinterpret_cast<unsigned long long>(info ? info->si_addr : nullptr), 16);
#ifdef QILIN_PROGRAM_KNOWS_PC
    text("; the game was at ");
    hex(rt::g_pc, 8);
#endif
    text("\n");
    (void)!write(2, line, n);
    if (g_log_fd >= 0) (void)!write(g_log_fd, line, n);  // (the log file is unbuffered: nothing of it is waiting)
}
#endif

// An exception nothing caught (a std::filesystem error, no memory, a stop
// thrown on a thread that has no report of its own), on any thread: what it
// says, before the program ends. (Not std::abort: that would be reported
// again as a crash.)
[[noreturn]] void terminated() {
    rt::log("%s", kBuildLine);
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const rt::Stop& s) {
            rt::log(QILIN_APP ": stopped outside the game's own thread: stop %u at %08X (value %08X)", static_cast<unsigned>(s.kind), s.pc,
                    s.value);
        } catch (const std::exception& x) {
            rt::log(QILIN_APP ": stopped by an exception nothing caught: %s", x.what());
        } catch (...) {
            rt::log(QILIN_APP ": stopped by an exception nothing caught");
        }
    } else {
        rt::log(QILIN_APP ": std::terminate was called");
    }
#ifdef QILIN_PROGRAM_KNOWS_PC
    rt::log(QILIN_APP ": the game was at %08X", rt::g_pc);
#endif
    finish_saves();  // (a save the game made before is still written)
    std::fflush(nullptr);
    std::_Exit(70);
}

}  // namespace

const char* build_line() { return kBuildLine; }

void open_log() {
    static bool opened = false;  // (the iPad's main opens it before it looks for the disc, and run again)
    if (opened) return;
    opened = true;
    // The first line, on stderr too (and alone there where the log can't be written).
    rt::set_build_line(kBuildLine);
    std::fprintf(stderr, "%s\n", kBuildLine);
#if !defined(QILIN_IOS)
    const std::filesystem::path dir = qilin::host::user_folder(), log = dir / QILIN_APP ".log";
    std::error_code ec;
    std::filesystem::rename(log, dir / QILIN_APP ".old.log", ec);
    // (By its UTF-8 name, wide on Windows: a user's folder may be outside the code page.)
    std::FILE* f = qilin::open_utf8(qilin::utf8_path(log), "w");
    if (!f) {
        std::fprintf(stderr, QILIN_APP ": the log %s can't be written: only here\n", qilin::utf8_path(log).c_str());
        return;
    }
    std::setvbuf(f, nullptr, _IONBF, 0);
    std::fprintf(f, "%s\n", kBuildLine);
#if !defined(_WIN32)
    g_log_fd = fileno(f);
#endif
    rt::set_log_file(f);  // open until the process ends
#endif
}

void report_crashes() {
    std::set_terminate(terminated);
#if defined(_WIN32)
    // A used-up stack: the filter runs on what is left of the thread's own stack, a page or two,
    // where its report (fprintf) overflowed again and the program vanished without a line. This
    // keeps 64 KB back for it on this thread, as the alternate stack does on the other systems.
    if (!qilin::host::keep_crash_stack()) rt::log(QILIN_APP ": no stack kept for the crash report: a used-up stack won't be reported");
    if (const LPTOP_LEVEL_EXCEPTION_FILTER before = SetUnhandledExceptionFilter(crashed); before != crashed) g_runtime_filter = before;
#elif !defined(QILIN_IOS)
    // A stack of its own for the handler on this thread, so a used-up stack can still be reported
    // (the program's other threads take theirs with keep_crash_stack at their start).
    // (Not given: a crash is still reported, unless it is the stack that ran out.)
    if (!qilin::host::keep_crash_stack()) rt::log(QILIN_APP ": no stack of its own for the crash report: a used-up stack won't be reported");
    struct sigaction action {};
    action.sa_sigaction = crashed;
    action.sa_flags = SA_SIGINFO | SA_RESETHAND | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        if (sigaction(sig, &action, nullptr) != 0) rt::log(QILIN_APP ": signal %d's crash report can't be set up", sig);
#endif
}

std::string unchecked_note(const UncheckedDisc& d) {
    const auto text = [](std::string_view v) { return std::string(v.empty() ? std::string_view("(none)") : v); };
    std::string note = "unchecked build: " + text(d.title) + " (" + text(d.product) + " " + text(d.version) + "), " +
                       text(d.boot_file) + " SHA-256 " + text(d.boot_sha256);
    if (!d.ip_sha256.empty()) note += ", IP.BIN SHA-256 " + std::string(d.ip_sha256);
    note += ".\n  This disc is " + text(d.game) + ", but not a build this port has been checked with: it was lifted with "
            "the control flow the recompiler finds on its own, without the jump tables, callbacks and native parts a "
            "checked build has, so it stops at the first indirect jump or call to code it didn't find, or at the first "
            "thing the port doesn't do for it.\n  Please report this message, with the hashes above";
    if (!d.issues.empty()) note += ", at " + std::string(d.issues);
    note += ": they say which disc to add.";
    return note;
}

namespace {
std::string g_unchecked_note;  // (kept: rt::set_report_note keeps its pointer)
}

void set_unchecked(const UncheckedDisc& disc) {
    if (!g_unchecked_note.empty()) return;
    g_unchecked_note = unchecked_note(disc);
    rt::log("%s", g_unchecked_note.c_str());
    rt::set_report_note(g_unchecked_note.c_str());
}

bool unchecked() { return !g_unchecked_note.empty(); }

void run_above_background() {
#if defined(_WIN32)
    const char* e = std::getenv("QILIN_PRIORITY");
    if (e && std::strcmp(e, "normal") == 0) return;
    if (!SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS))
        rt::log(QILIN_APP ": the process's priority stays normal (error %lu)", static_cast<unsigned long>(GetLastError()));
#endif
}

}  // namespace dreamcast::program
