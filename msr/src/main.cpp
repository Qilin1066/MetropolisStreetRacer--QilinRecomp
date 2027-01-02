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
#include <filesystem>
#include <fstream>
#include <functional>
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
#include "bootfile.hpp"
#include "game.hpp"
#include "game_places.hpp"
#include "gdrom.hpp"
#include "guest.hpp"
#include "memory.hpp"
#include "menu.hpp"
#include "onchip.hpp"
#include "interrupts.hpp"
#include "clock.hpp"
#include "console.hpp"
#include "disc_audio.hpp"
#include "frame_rate.hpp"
#include "launcher.hpp"
#include "loading.hpp"
#include "movie.hpp"
#include "program.hpp"
#include "pvr.hpp"
#include "rtc.hpp"
#include "save_history.hpp"
#include "scene.hpp"
#include "sound.hpp"
#include "sh4.hpp"
#include "ta.hpp"
#include "video.hpp"
#include "command_line.hpp"
#include "kept_clock.hpp"
#include "path.hpp"
#include "qilin/host/file_store.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/vulkan.hpp"
#include "sha256.hpp"
#include "sound_cpu.hpp"
#include "system.hpp"
#if defined(MSR_RETRO_ACHIEVEMENTS)
#include "retro_achievements.hpp"
#endif

#if defined(__ANDROID__)
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_messagebox.h>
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

#if defined(__ANDROID__)
// Android: no launcher watches the game's process, as the desktops' does (it shows the errors
// log's last lines), and stderr goes nowhere, so a fatal error or a stop closed the game with no
// word: back to the app's first screen as if nothing had happened. Said in a message box,
// pointing to the log, before the process ends.
void show_android(const char* text) {
    std::string shown = text;
    shown += "\n\nThe app's \"Save troubleshooting log\" saves the details to send with a report.";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Metropolis Street Racer", shown.c_str(), nullptr);
}
#endif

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

// A whole file of at most `limit` bytes; nullopt when it is missing, larger or can't be read
// (a stream iterator stops at a read error as at the end, which handed on a short file).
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
    std::unique_ptr<shinobi::Drive> drive;
    std::string program_name = "MSR.BIN";
    std::vector<uint8_t> program, ip_bin, movie;  // movie: MOVIES/MSR.SFD, the launcher's intro
    std::optional<qilin::GdFile> program_file;  // the program on the image; none from a folder
};

// A file in an extracted disc folder, its path's parts matched without regard to case (the
// disc's names are upper case; a copy's may not be).
std::optional<std::vector<uint8_t>> read_in_folder(const std::filesystem::path& folder, std::initializer_list<std::string_view> parts,
                                                   size_t limit, bool* present = nullptr) {
    std::filesystem::path at = folder;
    for (const std::string_view part : parts) {
        // Stepped with an error code: the range-for's increment throws on a folder entry that
        // can't be read, which ended the game with "an exception nobody caught" instead of the
        // missing file's message.
        std::error_code ec;
        bool found = false;
        for (std::filesystem::directory_iterator it(at, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = qilin::utf8_path(it->path().filename());
            if (qilin::iso9660::same_path(name, part)) {
                at = it->path(), found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }
    if (present) *present = true;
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
        if (auto ip = read_in_folder(path, {"IP.BIN"}, kProgram - kIpBin)) d.ip_bin = std::move(*ip);
        else rt::log("msr: no readable IP.BIN in %s (qilin extract writes it): its place in RAM (0x%08X) stays empty", shown.c_str(), kIpBin);
        bool canonical_present = false;
        auto program = read_in_folder(path, {d.program_name}, kRamEnd - kProgram, &canonical_present);
        const auto bootstrap = qilin::IpBin::parse(d.ip_bin);
        const auto boot = bootstrap ? qilin::iso9660::boot_name(bootstrap->boot_file) : std::string_view{};
        if (!canonical_present && !boot.empty() && !qilin::iso9660::same_path(boot, "IP.BIN")) {
            d.program_name = boot;
            program = read_in_folder(path, {d.program_name}, kRamEnd - kProgram);
        }
        if (!program || program->empty())
            rt::fatal("%s: missing, oversized or unreadable %s", shown.c_str(), d.program_name.c_str());
        d.program = std::move(*program);
        if (load_intro) {
            if (auto movie = read_in_folder(path, {"MOVIES", "MSR.SFD"}, kMaxIntroBytes)) d.movie = std::move(*movie);
            else rt::log("msr: skipping missing or unreadable intro in %s", shown.c_str());
        }
        std::string why;
        d.drive = shinobi::Drive::of_folder(path, why);
        if (!d.drive) rt::fatal("%s: %s", shown.c_str(), why.c_str());
        return d;
    }
    auto disc = qilin::GdRom::open(path);
    // (Most of the reader's messages name the file, and the line of a sheet, already: the path
    // once, not twice.)
    if (!disc) rt::fatal("%s%s%s", disc.error().contains(shown) ? "" : shown.c_str(), disc.error().contains(shown) ? "" : ": ",
                         disc.error().c_str());
    auto files = disc->files();
    if (!files) rt::fatal("%s: %s", shown.c_str(), files.error().c_str());
    for (const qilin::GdFile& f : *files)
        if (load_intro && qilin::iso9660::same_path(f.path, "MOVIES/MSR.SFD")) {
            if (f.size > kMaxIntroBytes) {
                rt::log("msr: the intro in %s is %llu bytes, more than the %u MB allowed for it (a damaged image?): not shown",
                        shown.c_str(), static_cast<unsigned long long>(f.size), kMaxIntroBytes >> 20);
                load_intro = false;  // said why: not again below
            } else if (auto bytes = disc->read_file(f)) {
                d.movie = std::move(*bytes);
            } else {
                rt::log("msr: cannot read intro in %s: %s", shown.c_str(), bytes.error().c_str());
                load_intro = false;
            }
        }
    if (load_intro && d.movie.empty()) rt::log("msr: skipping missing or unreadable intro in %s", shown.c_str());
    auto ip = disc->system_area();
    if (!ip) rt::fatal("%s: IP.BIN: %s", shown.c_str(), ip.error().c_str());
    d.ip_bin = std::move(*ip);
    const auto bootstrap = qilin::IpBin::parse(d.ip_bin);
    const auto* program = qilin::game_program(*files, "MSR.BIN", bootstrap ? std::string_view(bootstrap->boot_file) : std::string_view{});
    if (!program || program->size == 0) rt::fatal("%s: no game program on this disc", shown.c_str());
    d.program_name = program->path;
    d.program_file = *program;
    if (program->size > kRamEnd - kProgram) rt::fatal("%s: %s is larger than RAM", shown.c_str(), program->path.c_str());
    auto bytes = disc->read_file(*program);
    if (!bytes) rt::fatal("%s: %s: %s", shown.c_str(), program->path.c_str(), bytes.error().c_str());
    d.program = std::move(*bytes);
    d.drive = shinobi::Drive::of_image(std::move(*disc));
    return d;
}

// Bring-up: every five seconds of guest time, a line saying where the game is (the instruction
// of its last access outside the CPU's registers) and how many pictures it has shown, so a
// run that shows nothing still says whether the game is running and where. Only with
// QILIN_PROGRESS=1 (dreamcast::video::on_blank): a player's errors log stays free of it.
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

// The time zone the player chose in the game, for the next start (as the clock, below).
void keep_the_time_zone() {
    static const std::filesystem::path file = qilin::host::user_folder() / "time_zone.txt";
    if (shinobi::rtc_scripted()) return;
    std::string text;
    std::optional<int> kept;
    if (qilin::host::read_file(file, text, nullptr, 64)) kept = msr::kept_zone(text);
    msr::keep_time_zone(kept, [](std::optional<int> zone) {
        qilin::host::file_writer().post([zone] {
            std::error_code ignored;
            if (!zone) std::filesystem::remove(file, ignored);
            else if (!qilin::host::atomic_write(file, std::to_string(*zone) + "\n")) rt::log("msr: the time zone couldn't be kept");
        }, "the game's time zone");
    });
}

// The clock as the player set it in the game at an earlier start (kept_clock.hpp).
void keep_the_clock() {
    static const std::filesystem::path file = qilin::host::user_folder() / "clock.txt";
    if (shinobi::rtc_scripted()) return;
    std::string text;
    bool missing = false;
    const int64_t offset = qilin::host::read_file(file, text, &missing, 4096) ? msr::clock_offset(text) : 0;
    if (offset) rt::log("msr: the game's clock is %lld minutes from the computer's, as it was set in the game", static_cast<long long>(offset / 60));
    shinobi::keep_rtc(offset, [](int64_t now) {
        qilin::host::file_writer().post([now] {
            if (!qilin::host::atomic_write(file, msr::clock_text(now))) rt::log("msr: the game's clock couldn't be kept: it is the computer's at the next start");
        }, "the game's clock");
    });
}

int run(int argc, char** argv) {
    // Windows: the arguments as UTF-8, from the UTF-16 command line (the disc's path may be any text).
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count();
    argv = command_line.values();
    // A wrong command line opens no log (that would move the last run's to <game>.old.log):
    // the build line and the usage to stderr.
    // --version and --help answer on stdout and exit 0, as qilin's do: taken as a disc's path, they
    // opened the log (moving the last run's to msr.old.log) only to stop on a file not found.
    if (argc == 2 && (std::strcmp(argv[1], "--version") == 0 || std::strcmp(argv[1], "-V") == 0)) {
        std::printf("%s\n", dreamcast::program::build_line());
        return 0;
    }
    const bool help = argc == 2 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0);
    if (argc != 2 || help) {
        std::fprintf(help ? stdout : stderr,
                     "%s\nusage: msr <disc image (.cue, .gdi or .chd), or a folder of the extracted disc>\n"
                     "       msr --version | --help\n",
                     dreamcast::program::build_line());
        return help ? 0 : 1;
    }
#if !defined(QILIN_IOS)  // (an app runs once, in a container of its own)
    // One copy of the game to a data folder (qilin/host/paths.hpp), before the log is turned over:
    // a second (Play pressed twice, a shortcut beside the launcher) moved the first's log to
    // msr.old.log and wrote its settings and memory cards over the first's. 3 s: a restart (the
    // menu's "Restore and restart") starts the next copy just before this one ends.
    if (!qilin::host::lock_user_folder(3000)) {
        std::fprintf(stderr, "%s\n", dreamcast::program::build_line());
        rt::fatal("Metropolis Street Racer is already running with the data folder %s. Close it first: two copies would "
                  "overwrite each other's saves and settings",
                  qilin::utf8_path(qilin::host::user_folder()).c_str());
    }
#endif
    // The log, crash reports and the process's priority (dreamcast/src/program.hpp).
    dreamcast::program::open_log();
#if defined(__ANDROID__)
    rt::on_fatal(show_android);
#endif
    dreamcast::program::report_crashes();
    dreamcast::program::run_above_background();
    // A stop or a fatal error right after the game saved, or the settings changed: those are written before
    // the end (finish_saves waits for the save writers and the file writer's settings and captures).
    rt::on_end([] { (void)dreamcast::finish_saves(); });
    // The host layer's fatal errors (Vulkan, SDL, the sound device) end the game as its own do.
    qilin::host::set_fatal_handler([](const char* message) { rt::fatal("%s", message); });
    dreamcast::set_command_line(argc, argv);  // for the menu's "Restore and restart"
    const char* headless = std::getenv("QILIN_HEADLESS");
    const bool load_intro = !(headless && *headless && *headless != '0');
    // Static, as the memory below: the CD audio (the sound thread) reads the image and the boot
    // ROM's GD-ROM calls use the drive until the process ends, after run has returned (a stop's
    // report, the game's end). A local here was freed under them as run returned.
    static Disc disc;
    disc = read_disc(qilin::native_path(argv[1]), load_intro);
    // The game this build was lifted from, and nothing else: lifted code is that file's.
    const std::string sha = qilin::sha256_hex(disc.program);
    if (sha != rt::g_lifted_sha256) {
        // Which disc the build is from (the known build's title, product and version), so the
        // player knows what to start it with: a hash alone told them nothing.
        std::string made_from = rt::g_lifted_sha256;
        if (const qilin::KnownBuild* b = qilin::known_build(rt::g_lifted_sha256))
            made_from += ": " + std::string(b->title) + ", " + std::string(b->product_number) + " " + std::string(b->version);
        rt::fatal("%s: this disc's %s (SHA-256 %s) differs from the program used for this build (%s). "
                  "Start the game with the disc image it was built from, or build it again from this one.",
                  argv[1], disc.program_name.c_str(), sha.c_str(), made_from.c_str());
    }
    // What was started, for a report: the image or a development folder, and what it held.
    rt::log("msr: %s (%s): %s %zu bytes, the build's; IP.BIN %zu bytes; intro %zu bytes", argv[1],
            disc.drive->image() ? "disc image" : "extracted folder", disc.program_name.c_str(), disc.program.size(),
            disc.ip_bin.size(), disc.movie.size());
    // Another build of the game than the port's (qilin lift --unchecked made it from this disc's
    // MSR.BIN): no places for the port's own parts (game_places.hpp), and every stop says what the
    // disc is and what to report.
    const msr::GamePlaces* places = msr::game_places(sha);
    if (!places) {
        const auto ip = qilin::IpBin::parse(disc.ip_bin);
        static const std::string ip_sha = qilin::sha256_hex(disc.ip_bin);
        static const std::string title = ip ? ip->title : std::string(), product = ip ? ip->product_number : std::string(),
                                 version = ip ? ip->version : std::string();
        dreamcast::program::set_unchecked({.game = "Metropolis Street Racer", .title = title, .product = product, .version = version,
                                           .boot_file = disc.program_name, .boot_sha256 = sha, .ip_sha256 = ip_sha,
                                           .issues = "https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues"});
        // The port's own parts where their places are found in this program (as qilin lift
        // --unchecked found them, from the same functions). A part that isn't there is left to
        // the game's own code.
        std::vector<uint32_t> starts;
        starts.reserve(rt::g_function_count);
        for (size_t i = 0; i < rt::g_function_count; ++i) starts.push_back(rt::g_functions[i].addr);
        static const msr::UncheckedParts parts = msr::find_unchecked_parts(disc.program, kProgram, starts);
        places = &parts.places;
        msr::set_other_region(true);
        rt::log("msr: experimental build: %zu of the %zu functions looked for are as in the North American build; "
                "%zu native, %zu wrapped, start-a-program %08X (argument block %08X), settings' work area %08X",
                parts.functions_matched, parts.functions_known, parts.replaced.size(), parts.wrapped.size(),
                places->start_program, places->argument_block, places->settings_work_area);
        for (const std::string_view what : parts.missing)
            rt::log("msr: experimental build: goes without %.*s (not found in this disc's program)", static_cast<int>(what.size()), what.data());
        if (parts.missing.empty()) rt::log("msr: experimental build: every part of the port was found in this disc's program");
    }
    msr::use_game_places(places);

    // Static: run returns (a stop's report, the game's end) with the sound, interrupt and display
    // threads still using guest memory, and main ends the process without destructors. A local
    // here was unmapped under them as run returned.
    static rt::GuestMemory memory;
    if (!memory.ok()) rt::fatal("can't map the guest's memory: %s", memory.error());
    rt::g_mem = memory.base();
    load_program(disc.program, disc.ip_bin);

#if defined(MSR_RETRO_ACHIEVEMENTS)
    msr::ra::register_game([path = qilin::native_path(argv[1])] {
        const auto ip = qilin::IpBin::parse(disc.ip_bin);
        if (!ip || !qilin::iso9660::same_path(qilin::iso9660::boot_name(ip->boot_file), "1ST_READ.BIN")) return std::string{};
        // Hash from the original disc independently of the guest drive's open handles.
        if (disc.drive->image()) {
            const auto image = qilin::GdRom::open(path);
            if (!image) return std::string{};
            const auto files = image->files();
            if (!files) return std::string{};
            for (const auto& file : *files) {
                if (!qilin::iso9660::same_path(file.path, "1ST_READ.BIN") || file.size > rt::GuestMemory::kRamSize) continue;
                const auto bytes = image->read_file(file);
                return bytes ? msr::ra::hash_disc(disc.ip_bin, *bytes) : std::string{};
            }
        } else if (auto bytes = read_in_folder(path, {"1ST_READ.BIN"}, rt::GuestMemory::kRamSize)) {
            return msr::ra::hash_disc(disc.ip_bin, *bytes);
        }
        return std::string{};
    }, {memory.ram(), rt::GuestMemory::kRamSize});
#endif

    shinobi::map_onchip();
    dreamcast::map_pvr();
    dreamcast::ta::map();
    dreamcast::map_sh4_peripherals();
    keep_the_clock();
    shinobi::map_rtc();
    // The driver runs lifted, not through the AUDIO64 stand-in. The game loads it from the disc
    // (SOUND/MANATEE.DRV) itself: not checked at the reset's release, as a driver a boot program
    // carries is.
    // Static, as the disc audio: run returns with the sound CPU's thread still going, and the
    // chip stays hooked to it to the end (rt::end), not unhooked under that thread.
    static const shinobi::sound_cpu::Session sound_cpu(std::nullopt);
    // CD audio from the disc image (a folder of extracted files has none).
    static std::optional<shinobi::DiscAudio> disc_audio;  // static, as the disc: the sound thread reads it to the end
    if (const qilin::GdRom* image = disc.drive->image()) disc_audio.emplace(*image);
    dreamcast::map_aica(disc_audio ? &*disc_audio : nullptr);
    // The refresh the program starts with, from its file (where it's loaded: kProgram).
    double own_refresh = 60.0;
    if (const uint32_t at = places->frame_rate.refresh - kProgram;
        places->frame_rate.refresh >= kProgram && at < disc.program.size() && disc.program.size() - at >= 4) {
        uint32_t bits = 0;
        std::memcpy(&bits, disc.program.data() + at, 4);
        own_refresh = static_cast<double>(rt::f32(bits));
    }
    msr::install_frame_rate(*places, own_refresh);  // (before the menu, which offers the rates a build can have)
    if (places->view) dreamcast::video::offer_draw_distance();
    dreamcast::Menu::explain_frame_rate(!dreamcast::game::frame_rate_choice());
    // The gas and the brake: said on the Controls page and on the buttons drawn on the screen; a tilt steers while they are in use.
    dreamcast::Menu::set_control_note(dreamcast::kCtlR, dreamcast::ControlNote::gas);
    dreamcast::Menu::set_control_note(dreamcast::kCtlL, dreamcast::ControlNote::brake);
    dreamcast::video::start();
    msr::play_intro(std::move(disc.movie));  // the launcher's cold start, before the game's sound starts
    dreamcast::sound::start();
    // A disc read that hangs or fails doesn't end the game: it stands still, tries again and asks. (These reads are the
    // window's thread's own: nothing else runs the guest.)
    shinobi::set_disc_help({[](const std::function<bool()>& read) {
                                return dreamcast::video::read_disc(read, [](const std::function<void()>& on_window) { on_window(); });
                            },
                            [](const std::function<bool()>& read) {
                                return dreamcast::video::help_disc([&] {
                                    return read() && (!disc.program_file || shinobi::same_disc(*disc.drive, *disc.program_file, rt::g_lifted_sha256));
                                });
                            }});
    shinobi::install_bios(*disc.drive);
    // The argument block the game is started again with (the launcher's hand-back); 0: none known.
    static uint32_t argument_block = 0;
    if (places->start_program && places->argument_block) {
        msr::install_launcher(places->start_program);
        argument_block = places->argument_block;
    }
    msr::install_console_settings(*places);
    msr::install_time_zone(*places);
    if (places->time_zone_select) keep_the_time_zone();
    msr::install_scene(*places);
    msr::install_loading(*places);
    msr::set_after_camera([](rt::Context& c) {
        msr::widen_view(c);
        msr::extend_draw_distance(dreamcast::video::draw_distance());
    });
    // A GD-ROM DMA's end is the system bus's normal event 14 (0xA40), delivered at the next poll.
    // (Only the normal events 0xA00-0xAE0 are that; another would wrap into a wrong event.)
    shinobi::set_bus_event([](rt::Context& c, uint32_t event) {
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
        rt::set_rounding(c.fpscr);  // to nearest: a restart can come from code rounding to zero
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
#elif defined(__ANDROID__)
            show_android("The game reached something this port doesn't do yet, and has stopped.");
#else
            dreamcast::program::tell_stop("The game reached something this port doesn't do yet.");
#endif
            return 2;
        } catch (const msr::StartGame& start) {
            // The game handed back to the launcher, which starts it again with these arguments.
            rt::end_guest_threads();
            shinobi::restart_bios();
            msr::restart_frame_rate();
            msr::restart_widescreen();
            msr::restart_time_zone();
            load_program(disc.program, disc.ip_bin);
            if (!argument_block) rt::fatal("the game handed back to the launcher, whose argument block isn't known in this build");
            if (!msr::write_argument_block({rt::g_mem + argument_block, msr::kArgumentBlockSize}, start.args))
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
            // (Not "._" files: the Mac's resource forks, made by some copies.) An entry whose type
            // can't be read (a broken link) is passed over: its error is its own, not the folder's,
            // which ended the scan there and hid the images after it.
            std::error_code entry_error;
            if (!name.empty() && name[0] != '.' && it->is_regular_file(entry_error) && qilin::GdRom::is_image(it->path()))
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
    dreamcast::program::open_log();  // the build line first, even where no disc is found (run's call then does nothing)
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
