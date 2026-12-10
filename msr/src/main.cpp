// msr: Metropolis Street Racer, recompiled. The program players run.
//
// Bring-up stage (docs/runtime.md): it loads the game from the player's disc
// image into guest RAM as the console's boot ROM and the disc's launcher
// would (the launcher is replaced natively: launcher.hpp), runs it, starts it
// afresh each time the game hands back to the launcher, and stops with a
// report at the first thing the port doesn't provide yet.
//
// Runtime code: no std::format.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "aica.hpp"
#include "bios.hpp"
#include "drive.hpp"
#include "game.hpp"
#include "gdrom.hpp"
#include "guest.hpp"
#include "memory.hpp"
#include "onchip.hpp"
#include "interrupts.hpp"
#include "clock.hpp"
#include "console.hpp"
#include "frame_rate.hpp"
#include "launcher.hpp"
#include "movie.hpp"
#include "pvr.hpp"
#include "rtc.hpp"
#include "save_history.hpp"
#include "sound.hpp"
#include "sh4.hpp"
#include "ta.hpp"
#include "video.hpp"
#include "command_line.hpp"
#include "path.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/vulkan.hpp"
#include "sha256.hpp"
#include "sound_cpu.hpp"
#include "system.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <csignal>
#endif

#if defined(QILIN_IOS)
// iPadOS and iOS: SDL's own main starts UIKit and calls this file's main
// (renamed SDL_main) on the main thread (docs/platforms.md, the iPad).
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <exception>
#include "qilin/host/ios.hpp"
#endif

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kIpBin = 0x8C008000u;     // where the boot ROM loads IP.BIN
constexpr uint32_t kProgram = 0x8C010000u;   // where the game is loaded and entered
constexpr uint32_t kStackTop = 0x8C00F400u;  // r15 on entry: start-up paints the stack below it
constexpr uint32_t kRamEnd = 0x8D000000u;
constexpr uint32_t kMaxIntroBytes = 128u << 20;

// The game's image and IP.BIN in RAM, and RAM above the image cleared, as on a first start. Low
// RAM below the image (the boot ROM's vectors and SYSINFO) is the console's and stays.
// (Checked here, where it is copied: read_disc checks as it reads, and a restart loads it again.)
void load_program(const std::vector<uint8_t>& program, const std::vector<uint8_t>& ip_bin) {
    if (program.size() > kRamEnd - kProgram || ip_bin.size() > kProgram - kIpBin)
        rt::fatal("the game's program (%zu bytes) or IP.BIN (%zu bytes) is larger than its place in RAM", program.size(), ip_bin.size());
    std::memcpy(rt::g_mem + kProgram, program.data(), program.size());
    std::memset(rt::g_mem + kProgram + program.size(), 0, kRamEnd - kProgram - program.size());
    if (!ip_bin.empty()) std::memcpy(rt::g_mem + kIpBin, ip_bin.data(), std::min<size_t>(ip_bin.size(), 0x8000u));
}

std::optional<std::vector<uint8_t>> read_whole(const std::filesystem::path& p, size_t limit) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return std::nullopt;
    const auto size = f.tellg();
    if (size < 0 || static_cast<uint64_t>(size) > limit) return std::nullopt;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (size && (!f.seekg(0) || !f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))))
        return std::nullopt;
    return bytes;
}

struct Disc {
    std::unique_ptr<msr::Drive> drive;
    std::vector<uint8_t> program, ip_bin, movie;  // movie: MOVIES/MSR.SFD, the launcher's intro
};

// A file in an extracted disc folder, its path's parts matched without regard to case (the
// disc's names are upper case; a copy's may not be).
std::optional<std::vector<uint8_t>> read_in_folder(const std::filesystem::path& folder, std::initializer_list<std::string_view> parts,
                                                   size_t limit) {
    std::filesystem::path at = folder;
    for (const std::string_view part : parts) {
        std::error_code ec;
        bool found = false;
        for (const auto& e : std::filesystem::directory_iterator(at, ec)) {
            const std::string name = qilin::utf8_path(e.path().filename());
            if (std::ranges::equal(name, part, [](char x, char y) { return std::toupper(static_cast<unsigned char>(x)) == y; })) {
                at = e.path(), found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    return read_whole(at, limit);
}

// The game and IP.BIN from the player's disc image (.cue, .gdi or .chd), or, for
// development, from a folder of the extracted disc (served as a disc too).
Disc read_disc(const std::filesystem::path& path, bool load_intro) {
    Disc d;
    const std::string shown = qilin::utf8_path(path);  // for messages (a Windows path may be any text)
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        // Matched without regard to case, as the intro is: a copy made on a system that lowers
        // names (msr.bin) is the same disc.
        auto program = read_in_folder(path, {"MSR.BIN"}, kRamEnd - kProgram);
        if (!program || program->empty()) rt::fatal("%s: missing, oversized or unreadable MSR.BIN", shown.c_str());
        d.program = std::move(*program);
        if (auto ip = read_in_folder(path, {"IP.BIN"}, kProgram - kIpBin)) d.ip_bin = std::move(*ip);
        if (load_intro) {
            if (auto movie = read_in_folder(path, {"MOVIES", "MSR.SFD"}, kMaxIntroBytes)) d.movie = std::move(*movie);
            else rt::log("msr: skipping missing or unreadable intro in %s", shown.c_str());
        }
        std::string why;
        d.drive = msr::Drive::of_folder(path, why);
        if (!d.drive) rt::fatal("%s: %s", shown.c_str(), why.c_str());
        return d;
    }
    auto disc = qilin::GdRom::open(path);
    if (!disc) rt::fatal("%s: %s", shown.c_str(), disc.error().c_str());
    auto files = disc->files();
    if (!files) rt::fatal("%s: %s", shown.c_str(), files.error().c_str());
    for (const qilin::GdFile& f : *files)
        if (f.path == "MSR.BIN") {
            if (f.size > kRamEnd - kProgram) rt::fatal("%s: MSR.BIN is larger than RAM", shown.c_str());
            auto bytes = disc->read_file(f);
            if (!bytes) rt::fatal("%s: MSR.BIN: %s", shown.c_str(), bytes.error().c_str());
            d.program = std::move(*bytes);
        } else if (load_intro && f.path == "MOVIES/MSR.SFD" && f.size <= kMaxIntroBytes) {
            if (auto bytes = disc->read_file(f)) d.movie = std::move(*bytes);
            else rt::log("msr: cannot read intro in %s: %s", shown.c_str(), bytes.error().c_str());
        }
    if (d.program.empty()) rt::fatal("%s: no MSR.BIN on this disc (is it Metropolis Street Racer?)", shown.c_str());
    if (load_intro && d.movie.empty()) rt::log("msr: skipping missing or unreadable intro in %s", shown.c_str());
    auto ip = disc->system_area();
    if (!ip) rt::fatal("%s: IP.BIN: %s", shown.c_str(), ip.error().c_str());
    d.ip_bin = std::move(*ip);
    d.drive = msr::Drive::of_image(std::move(*disc));
    return d;
}

// Bring-up: every five seconds of guest time, a line saying where the game is (the instruction
// of its last access outside the CPU's registers) and how many pictures it has shown, so a
// run that shows nothing still says whether the game is running and where.
void progress() {
    // Every five seconds of guest time (the blanks' rate can change: frame_rate.cpp).
    static uint64_t reported = 0;
    const uint64_t seconds = dreamcast::guest_ns() / 1'000'000'000u;
    if (seconds < reported + 5) return;
    reported = seconds - seconds % 5;
#ifdef QILIN_BRINGUP
    const uint32_t pc = rt::g_pc;
    std::fprintf(stderr, "msr: %llu s: at %08X (in fn_%08X), %llu pictures shown\n",
                 static_cast<unsigned long long>(reported), pc, rt::function_containing(pc),
                 static_cast<unsigned long long>(dreamcast::video::pictures_shown()));
#else
    std::fprintf(stderr, "msr: %llu s: %llu pictures shown\n", static_cast<unsigned long long>(reported),
                 static_cast<unsigned long long>(dreamcast::video::pictures_shown()));
#endif
    std::fflush(stderr);
}

#ifdef _WIN32
// A crash in native code (no stop report): its code and, in bring-up builds, the game's last
// noted instruction, before Windows ends the program.
// The C runtime's own filter, which this one takes the place of: it is what turns an exception
// nobody caught into std::terminate (and so into `terminated`'s line), so it is called on
// (APB's crash.cpp found the filter without it ended the program before std::terminate ran).
LPTOP_LEVEL_EXCEPTION_FILTER g_runtime_filter = nullptr;

LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    for (std::FILE* out : {stderr, rt::log_file()}) {  // (and into the log file)
        if (!out) continue;
#ifdef QILIN_BRINGUP
        std::fprintf(out, "msr: crashed: exception %08lX at host %p; the game was at %08X\n",
                     e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress, rt::g_pc);
#else
        std::fprintf(out, "msr: crashed: exception %08lX at host %p\n", e->ExceptionRecord->ExceptionCode,
                     e->ExceptionRecord->ExceptionAddress);
#endif
        std::fflush(out);
    }
    return g_runtime_filter ? g_runtime_filter(e) : EXCEPTION_CONTINUE_SEARCH;
}
#else
// The same on Linux and macOS, where a fault in native code otherwise ends the program with at
// most the shell's "Segmentation fault" (after Mario Kart: Double Dash's crash handler). What it
// does isn't async-signal-safe (formatting, stdio), but the program is ending either way: the
// handler is in place once (SA_RESETHAND), so on its return the fault happens again with the
// system's own action (a core file, where those are kept), as does a second fault in here.
void crashed(int sig, siginfo_t* info, void*) {
    const char* kind = sig == SIGSEGV ? "a segmentation fault"
                       : sig == SIGBUS ? "a bus error"
                       : sig == SIGILL ? "an illegal instruction"
                       : sig == SIGFPE ? "an arithmetic fault"
                                       : "an abort";
    for (std::FILE* out : {stderr, rt::log_file()}) {  // (and into the log file)
        if (!out) continue;
#ifdef QILIN_BRINGUP
        std::fprintf(out, "msr: crashed: %s (signal %d, address %p); the game was at %08X\n", kind, sig,
                     info ? info->si_addr : nullptr, rt::g_pc);
#else
        std::fprintf(out, "msr: crashed: %s (signal %d, address %p)\n", kind, sig, info ? info->si_addr : nullptr);
#endif
        std::fflush(out);
    }
}
#endif

// An exception nothing caught (a std::filesystem_error, std::bad_alloc) on any thread: said, with
// its text, before the program ends; without this it ends with nothing, or the C++ library's line.
[[noreturn]] void terminated() {
    const char* what = "an error nothing caught (std::terminate)";
    std::string text;
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            text = std::string("an exception nothing caught: ") + x.what();
            what = text.c_str();
        } catch (...) {
            what = "an exception nothing caught";
        }
    }
#ifdef QILIN_BRINGUP
    rt::log("msr: stopped: %s; the game was at %08X", what, rt::g_pc);
#else
    rt::log("msr: stopped: %s", what);
#endif
    std::fflush(nullptr);
    std::_Exit(70);
}

#if !defined(QILIN_IOS)
// The log, beside the settings in the data folder: msr.log for this run (rt::log's lines, fatal
// errors, stop reports and crashes, as stderr has them; F9's capture takes it), and msr.old.log
// the run before, so that starting the game again after a crash doesn't lose what the crash said
// (from Punch-Out's and Ridge Racer 7's). Unbuffered: a crash loses none of it. (iPadOS: stderr
// is the log already, host/src/ios.cpp.)
void open_log() {
    const std::filesystem::path dir = qilin::host::user_folder(), log = dir / "msr.log";
    std::error_code ec;
    std::filesystem::rename(log, dir / "msr.old.log", ec);
    std::FILE* f = qilin::open_utf8(qilin::utf8_path(log), "w");
    if (!f) {
        std::fprintf(stderr, "msr: the log %s can't be written: only here\n", qilin::utf8_path(log).c_str());
        return;
    }
    std::setvbuf(f, nullptr, _IONBF, 0);
    rt::set_log_file(f);  // open until the process ends
}
#endif

void report_crashes() {
    std::set_terminate(terminated);
#ifdef _WIN32
    if (const LPTOP_LEVEL_EXCEPTION_FILTER before = SetUnhandledExceptionFilter(crashed); before != crashed) g_runtime_filter = before;
#else
    // A stack of its own for the handler on this thread, so a used-up stack can still be reported.
    static char stack[64u << 10];
    stack_t alternate{};
    alternate.ss_sp = stack;
    alternate.ss_size = sizeof stack;
    // (Not given: a crash is still reported, unless it is the stack that ran out.)
    if (sigaltstack(&alternate, nullptr) != 0) rt::log("msr: no stack of its own for the crash report: a used-up stack won't be reported");
    struct sigaction action {};
    action.sa_sigaction = crashed;
    action.sa_flags = SA_SIGINFO | SA_RESETHAND | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        if (sigaction(sig, &action, nullptr) != 0) rt::log("msr: signal %d's crash report can't be set up", sig);
#endif
}

// Windows: the process at above-normal priority (QILIN_PRIORITY=normal leaves
// it), so a busy machine's other programs (a build, say) don't take the
// processor from the game's threads for long stretches (Grabbed by the
// Ghoulies--QilinRecomp's: its worst picture under a background build went
// from 1.6 s to about 150 ms). Threads that lower themselves (the renderer's
// pipeline saver) stay below the game's. Nothing elsewhere.
void run_above_background() {
#if defined(_WIN32)
    const char* e = std::getenv("QILIN_PRIORITY");
    if (e && std::strcmp(e, "normal") == 0) return;
    if (!SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS))
        rt::log("msr: the process's priority stays normal (error %lu)", static_cast<unsigned long>(GetLastError()));
#endif
}

int run(int argc, char** argv) {
    // Windows: the arguments as UTF-8, from the UTF-16 command line (the disc's path may be any text).
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count();
    argv = command_line.values();
    if (argc != 2) {
        std::fprintf(stderr, "usage: msr <disc image (.cue, .gdi or .chd), or a folder of the extracted disc>\n");
        return 1;
    }
#if !defined(QILIN_IOS)
    open_log();
#endif
    report_crashes();
    run_above_background();
    // The host layer's fatal errors (Vulkan, SDL, the sound device) end the game as its own do.
    qilin::host::set_fatal_handler([](const char* message) { rt::fatal("%s", message); });
    dreamcast::set_command_line(argc, argv);  // for the menu's "Restore and restart"
    const char* headless = std::getenv("QILIN_HEADLESS");
    const bool load_intro = !(headless && *headless && *headless != '0');
    Disc disc = read_disc(qilin::native_path(argv[1]), load_intro);
    // The game this build was lifted from, and nothing else: lifted code is that file's.
    const std::string sha = qilin::sha256_hex(disc.program);
    if (sha != rt::g_lifted_sha256)
        rt::fatal("this disc's MSR.BIN (SHA-256 %s) isn't the one this build was made from (%s)", sha.c_str(),
                  rt::g_lifted_sha256);

    // Static: run returns (a stop's report, the game's end) with the sound, interrupt and display
    // threads still using guest memory, and main ends the process without destructors. A local
    // here was unmapped under them as run returned.
    static rt::GuestMemory memory;
    if (!memory.ok()) rt::fatal("can't map the guest's memory: %s", memory.error());
    rt::g_mem = memory.base();
    load_program(disc.program, disc.ip_bin);

    msr::map_onchip();
    dreamcast::map_pvr();
    dreamcast::ta::map();
    dreamcast::map_sh4_peripherals();
    msr::map_rtc();
    msr::sound_cpu::install();  // the driver runs lifted, not through the AUDIO64 stand-in
    dreamcast::map_aica(disc.drive->image());
    dreamcast::video::start();
    msr::play_intro(std::move(disc.movie));  // the launcher's cold start, before the game's sound starts
    dreamcast::sound::start();
    msr::install_bios(*disc.drive);
    msr::install_launcher();
    msr::install_console_settings();
    msr::install_frame_rate();
    msr::set_after_camera(msr::widen_view);  // widescreen (game.cpp)
    // A GD-ROM DMA's end is the system bus's normal event 14 (0xA40), delivered at the next poll.
    // (Only the normal events 0xA00-0xAE0 are that; another would wrap into a wrong event.)
    msr::set_bus_event([](rt::Context& c, uint32_t event) {
        if (event < 0xA00u || event > 0xAE0u || (event & 0x1Fu)) throw rt::Stop{rt::Stop::Unsupported, c.pr, event};
        dreamcast::raise_event((event - 0xA00u) / 0x20u + 12u);
    });

    dreamcast::video::on_blank(progress);
    dreamcast::start_interrupts();

    rt::g_guest_threads = true;
    for (;;) {
        rt::Context c;
        c.r[15] = kStackTop;
        c.fpscr = 0x00040000u;  // DN = 1: denormals flushed, as the console starts
        c.vbr = 0x8C000000u;    // the boot ROM's: start-up copies its exception code there (0x8C130918)
        try {
            rt::call_guest(c, kProgram);
        } catch (const rt::Stop& s) {
            for (std::FILE* out : {stderr, rt::log_file()}) {  // (and into the log file)
                if (!out) continue;
                rt::report(out, s, &c);
                rt::backtrace(out, c, kStackTop);
            }
#if defined(QILIN_IOS)
            qilin::host::ios::show_fatal("The game reached something this port doesn't do yet.");
#endif
            return 2;
        } catch (const msr::StartGame& start) {
            // The game handed back to the launcher, which starts it again with these arguments.
            rt::end_guest_threads();
            msr::restart_bios();
            msr::restart_frame_rate();
            msr::restart_widescreen();
            load_program(disc.program, disc.ip_bin);
            if (!msr::write_argument_block({rt::g_mem + msr::kArgumentBlock, msr::kArgumentBlockSize}, start.args))
                rt::fatal("the arguments for the game's restart don't fit its argument block");
            continue;
        }
        rt::log("msr: the game returned to the boot ROM");
        return 0;
    }
}

}  // namespace

#if !defined(QILIN_IOS)
// Ended with rt::end, as the iPad's is: run returns with the sound, interrupt and display
// threads still going, and returning from main would run static destructors under them.
int main(int argc, char** argv) { rt::end(run(argc, argv)); }
#else
namespace {

// The disc: on iPadOS there's no command line, so it's the one disc image
// (.cue, .gdi or .chd, by its name) in the app's Documents, where the Mac
// app's "Play on iPad" copies it (with a .cue's or .gdi's tracks) and the
// Files app shows it (On My iPad, the game's name). The game reads the image
// itself, as on the desktops. None, or more than one: a message saying what
// to do, and "Check again". Empty in the self test.
std::string disc_in_documents() {
    const std::filesystem::path folder = qilin::host::ios::documents();
    for (;;) {
        std::vector<std::filesystem::path> found;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = qilin::utf8_path(it->path().filename());
            // (Not "._" files: the Mac's resource forks, made by some copies.)
            if (!name.empty() && name[0] != '.' && it->is_regular_file(ec) && qilin::GdRom::is_image(it->path()))
                found.push_back(it->path());
        }
        std::sort(found.begin(), found.end());
        if (found.size() == 1) return qilin::utf8_path(found[0]);
        std::string text;
        if (found.empty()) {
            text = "No disc image here yet. " QILIN_APP_TITLE " is built from your own disc: put its image in this app's folder, "
                   "as a .chd, or a .cue with its .bin tracks, or a .gdi with its tracks. The Mac app's \"Play on iPad\" copies it "
                   "there; or use the Files app (On My iPad, " QILIN_APP_TITLE "). Then press Check again.";
        } else {
            text = "There's more than one disc image in this app's folder:";
            for (const auto& f : found) text += " " + qilin::utf8_path(f.filename()) + ",";
            text.back() = '.';
            text += " Leave only one there (the Files app: On My iPad, " QILIN_APP_TITLE "), then press Check again.";
        }
        if (qilin::host::ios::self_test()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: no disc: %s\n", text.c_str());
            return {};
        }
        if (!qilin::host::ios::ask(found.empty() ? "No disc" : "More than one disc", text.c_str(), "Check again", "Quit")) rt::end(0);
    }
}

// The self test's look at the guest's address space, which the game makes
// first thing: 4 GB reserved, main RAM at its sixteen addresses (the Mach
// remaps memory.cpp makes on iOS), a byte written at one seen at the others.
void self_test_memory() {
    rt::GuestMemory memory;
    if (!memory.ok()) rt::fatal("QILIN_IOS_SELFTEST: guest memory: %s", memory.error());
    uint8_t* const base = memory.base();
    base[rt::GuestMemory::ram_view(4) + 0x1234u] = 0x5Au;
    for (unsigned i = 0; i < rt::GuestMemory::kRamViews; ++i)
        if (base[rt::GuestMemory::ram_view(i) + 0x1234u] != 0x5Au)
            rt::fatal("QILIN_IOS_SELFTEST: guest memory: RAM's view at %08X doesn't show a write at %08X", rt::GuestMemory::ram_view(i),
                      rt::GuestMemory::ram_view(4));
    std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: 4 GB reserved, RAM at %u addresses\n", rt::GuestMemory::kRamViews);
}

std::string g_program, g_disc;
char* g_args[3];

}  // namespace

int main(int argc, char** argv) {
    qilin::host::ios::start();
    rt::on_fatal(qilin::host::ios::show_fatal);
    g_disc = disc_in_documents();
    if (qilin::host::ios::self_test()) {
        self_test_memory();
        return qilin::host::ios::self_test_display();
    }
    g_program = argc > 0 && argv[0] ? argv[0] : QILIN_APP;
    g_args[0] = g_program.data(), g_args[1] = g_disc.data(), g_args[2] = nullptr;
    // On a 16 MB stack of its own (iOS gives the main thread 1 MB; Windows
    // gives the desktop game 8 MB, Linux and macOS 8 MB too). Ended with
    // rt::end, as the desktop game ends: no static destructors while the
    // sound and interrupt threads run.
    qilin::host::ios::run_on_big_stack([](void*) -> int {
        try {
            rt::end(run(2, g_args));
        } catch (const std::exception& e) {  // nothing may be thrown past the stack's switch
            rt::fatal("%s", e.what());
        } catch (...) {
            rt::fatal("an exception nobody caught");
        }
    }, nullptr, 16u << 20);
    rt::end(0);
}
#endif
