// What every game's program does around the game (program.hpp). Merged from
// Toy Commander's shinobi/src/main.cpp and Metropolis Street Racer's and
// 18 Wheeler's main.cpp: the Windows filter is Metropolis Street Racer's, the
// signal handler Toy Commander's (only what a signal handler may call) with
// Metropolis Street Racer's own stack for it and its signals.
#include "program.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <filesystem>
#include <system_error>

#include "aica.hpp"
#include "clock.hpp"
#include "guest.hpp"
#include "last_run.hpp"
#include "path.hpp"
#include "qilin/host/crash_report.hpp"
#include "qilin/host/crash_stack.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/short_memory.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/host/writes_under_way.hpp"
#include "pvr.hpp"
#include "run_end.hpp"
#include "save_history.hpp"
#include "sound.hpp"
#include "system.hpp"
#include "video.hpp"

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

// Where the game's messages are, under a reason shown in a box (tell_stop).
std::string log_note() {
    return "\n\nIts messages are in " + qilin::utf8_path(qilin::host::user_folder() / QILIN_APP ".log") + ".";
}

LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    // (A C++ exception nobody caught: the runtime's filter makes it std::terminate, and `terminated`
    // says what it was.)
    if (g_runtime_filter && qilin::host::is_cxx_exception(e)) return g_runtime_filter(e);
    qilin::host::begin_crash_report();
    static char what[768];  // (one report at a time; a used-up stack has little room)
    qilin::host::describe_exception(e, what, sizeof what);
    for (std::FILE* out : {stderr, rt::log_file()}) {  // (and into the log file)
        if (!out) continue;
        std::fprintf(out, "%s\n" QILIN_APP ": crashed: %s\n", kBuildLine, what);
#ifdef QILIN_PROGRAM_KNOWS_PC
        std::fprintf(out, QILIN_APP ": the game was at %08X\n", rt::g_pc);
#endif
        std::fflush(out);
    }
    qilin::host::settle_writes();  // (a save or the settings another thread is writing: two seconds at most)
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) tell_stop((std::string("The game crashed: ") + what).c_str());
    return g_runtime_filter ? g_runtime_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}

// std::abort, an invalid argument to the C library, a pure virtual call: past the filter above.
void library_stopped(const char* what) {
    rt::log("%s", kBuildLine);
    rt::log(QILIN_APP ": crashed: %s", what);
    qilin::host::settle_writes();
    tell_stop((std::string("The game crashed: ") + what).c_str());
    std::fflush(nullptr);
    std::_Exit(70);
}
#elif !defined(QILIN_IOS)
// The log file's descriptor, for the signal handler (open_log).
int g_log_fd = -1;

// Only what a signal handler may call: the lines are put together by hand (describe_signal) and
// written with write(). The first thread to crash reports; the default is then taken back and the
// signal raised again, so the system ends the program as it would have (with its core dump or
// crash report). It runs on a stack of its own, so a used-up stack is reported too.
void crashed(int sig, siginfo_t* info, void* context) {
    qilin::host::begin_crash_report();
    static char line[1024];  // (one report at a time)
    size_t n = 0;
    const auto text = [&](const char* t) {
        while (*t && n < sizeof line - 1) line[n++] = *t++;
    };
    text(kBuildLine);
    text("\n" QILIN_APP ": crashed: ");
    static char what[512];
    qilin::host::describe_signal(sig, info, context, what, sizeof what);
    text(what);
#ifdef QILIN_PROGRAM_KNOWS_PC
    text("; the game was at ");
    for (int k = 7; k >= 0 && n < sizeof line - 1; --k) line[n++] = "0123456789ABCDEF"[(rt::g_pc >> (4 * k)) & 15u];
#endif
    text("\n");
    (void)!write(2, line, n);
    if (g_log_fd >= 0) (void)!write(g_log_fd, line, n);  // (the log file is unbuffered: nothing of it is waiting)
    qilin::host::settle_writes();  // (a save or the settings another thread is writing: two seconds at most)
    qilin::host::end_with_signal(sig);
}
#endif

// An exception nothing caught (a std::filesystem error, no memory, a stop
// thrown on a thread that has no report of its own), on any thread: what it
// says, before the program ends. (Not std::abort: that would be reported
// again as a crash.)
[[noreturn]] void terminated() {
    qilin::host::begin_crash_report();
    rt::log("%s", kBuildLine);
    std::string why = "The game stopped by an error nothing caught.";
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const rt::Stop& s) {
            rt::log(QILIN_APP ": stopped outside the game's own thread: stop %u at %08X (value %08X)", static_cast<unsigned>(s.kind), s.pc,
                    s.value);
        } catch (const std::bad_alloc&) {
            why = "The computer has no memory left for the game. Close other programs, or lower the internal resolution or MSAA in the settings.";
            rt::log(QILIN_APP ": out of memory: close other programs, or lower the internal resolution or MSAA in the settings");
        } catch (const std::exception& x) {
            rt::log(QILIN_APP ": stopped by an exception nothing caught: %s", x.what());
            why = std::string("The game stopped by an error: ") + x.what();
        } catch (...) {
            rt::log(QILIN_APP ": stopped by an exception nothing caught");
        }
    } else {
        rt::log(QILIN_APP ": std::terminate was called");
    }
#ifdef QILIN_PROGRAM_KNOWS_PC
    rt::log(QILIN_APP ": the game was at %08X", rt::g_pc);
#endif
    // A save the game made before is still written, and one that failed tried again; not where the
    // disk doesn't answer, or on the thread that was writing: that would never end.
    if (qilin::host::settle_writes(std::chrono::seconds(5))) finish_saves();
    std::fflush(nullptr);
    tell_stop(why.c_str());
    std::_Exit(70);
}

}  // namespace

void tell_stop(const char* reason) {
#if defined(_WIN32)
    qilin::host::show_stop_reason(QILIN_APP_TITLE, (std::string(reason) + log_note()).c_str());
#else
    (void)reason;
#endif
}

const char* build_line() { return kBuildLine; }

// An exact run (clock.hpp): every 60th picture, a line with the guest's time and the hashes of its
// memories and of the sound so far. Two runs are the same as far as these lines are.
static void log_exact_state() {
    static uint64_t last = 0;
    const uint64_t pictures = video::pictures_shown();
    if (pictures == last) return;
    last = pictures;
    if (pictures % 60) return;
    const auto hash = [](const uint8_t* bytes, size_t n) {
        uint64_t h = 0xCBF29CE484222325u, word = 0;
        for (size_t k = 0; k < n; k += 8) {
            std::memcpy(&word, bytes + k, 8);
            h = (h ^ word) * 0x9E3779B97F4A7C15u;
            h ^= h >> 32;
        }
        return static_cast<unsigned long long>(h);
    };
    const sound::Heard heard = sound::exact_heard();
    rt::log("exact: picture %llu, %.6f s: RAM %016llx, video %016llx, sound RAM %016llx, sound registers %016llx, heard %llu %016llx",
            static_cast<unsigned long long>(pictures), double(guest_ns()) / 1e9,
            hash(rt::g_mem + 0x8C000000u, 16u << 20), hash(vram(), 8u << 20), hash(sound_ram(), 2u << 20),
            hash(sound_registers(), 0x10000), static_cast<unsigned long long>(heard.frames), static_cast<unsigned long long>(heard.hash));
}

static std::string g_last_error;  // last_run_error's
#if !defined(QILIN_IOS) && !defined(__ANDROID__)
// The log's first line, and its end: what an error or a run that was ended leaves there.
static void read_ends(const std::string& log, std::string& first, std::string& rest) {
    std::FILE* f = qilin::open_utf8(log, "rb");
    if (!f) return;
    char line[256] = "";
    if (std::fgets(line, sizeof line, f)) {
        constexpr long kTail = 65536;
        const long after_first = std::ftell(f);
        if (std::fseek(f, 0, SEEK_END) == 0 && std::fseek(f, std::max(after_first, std::ftell(f) - kTail), SEEK_SET) == 0) {
            rest.resize(size_t(kTail));
            rest.resize(std::fread(rest.data(), 1, rest.size(), f));
        }
    }
    std::fclose(f);
    first = line;
    while (first.ends_with('\n') || first.ends_with('\r')) first.pop_back();
}
#endif

std::string last_run_error() { return g_last_error; }

void open_log() {
    if (exact_time()) add_exact_step(log_exact_state);
    static bool opened = false;  // (the iPad's main opens it before it looks for the disc, and run again)
    if (opened) return;
    opened = true;
    // The first line, on stderr too (and alone there where the log can't be written).
    rt::set_build_line(kBuildLine);
    std::fprintf(stderr, "%s\n", kBuildLine);
#if !defined(QILIN_IOS)
    const std::filesystem::path dir = qilin::host::user_folder(), log = dir / QILIN_APP ".log";
    std::error_code ec;
#if !defined(__ANDROID__)  // (there the system ends every app left alone for long, and has its own report)
    std::string first, rest;
    read_ends(qilin::utf8_path(log), first, rest);
    const bool unexplained = ended_unexplained(rest.empty() ? first : rest);
#if !defined(_WIN32)
    if (ended_in_error(first, rest))
        g_last_error = "The game ended with an error last time. What it said is in " + qilin::utf8_path(dir / QILIN_APP ".old.log");
#endif
#endif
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
#if !defined(__ANDROID__)
    if (unexplained)
        rt::log("the last run ended without a word: no crash, the system or someone ended it (no memory left, the power, a task manager), "
                "or it is still running. Its log is " QILIN_APP ".old.log");
#endif
#endif
}

void report_crashes() {
    std::set_terminate(terminated);
    qilin::host::watch_memory();  // (an allocation refused is tried again for a moment: short_memory.hpp)
#if defined(_WIN32)
    rt::on_fatal(tell_stop);  // (a stop's reason in a box, where nobody would see the messages)
    qilin::host::report_c_library_stops(library_stopped);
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
    qilin::host::prepare_signal_reports();
    struct sigaction action {};
    action.sa_sigaction = crashed;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int sig : qilin::host::kCrashSignals)
        if (sigaction(sig, &action, nullptr) != 0) rt::log(QILIN_APP ": signal %d's crash report can't be set up", sig);
#endif
}

std::string unchecked_note(const UncheckedDisc& d) {
    const auto text = [](std::string_view v) { return std::string(v.empty() ? std::string_view("(none)") : v); };
    std::string note = "experimental build: " + text(d.title) + " (" + text(d.product) + " " + text(d.version) + "), " +
                       text(d.boot_file) + " SHA-256 " + text(d.boot_sha256);
    if (!d.ip_sha256.empty()) note += ", IP.BIN SHA-256 " + std::string(d.ip_sha256);
    note += ".\n  This disc is " + text(d.game) + ", in a release this port has no description of: it was lifted with "
            "the control flow the recompiler finds on its own, without the tables a supported build has, so it can stop at "
            "an indirect jump or call to code it didn't find, or at something the port doesn't do for it.\n  Please report this message, with the hashes above";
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
    if (!qilin::host::priorities_raised()) return;
    if (!SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS))
        rt::log(QILIN_APP ": the process's priority stays normal (error %lu)", static_cast<unsigned long>(GetLastError()));
#else
    qilin::host::raise_through_desktop();
    (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::game);
#endif
}

}  // namespace dreamcast::program
