#include <array>
#include <bit>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>

#include "clock.hpp"
#include "guest.hpp"
#include "maple.hpp"
#include "memory.hpp"
#include "pvr.hpp"
#include "save_history.hpp"
#include "qilin/host/paths.hpp"
#include "system.hpp"
#include "video.hpp"

namespace {
namespace fs = std::filesystem;
namespace rt = qilin::rt;

constexpr uint32_t kDmaTable = 0x8C000000u, kReply = 0x8C000100u;
uint32_t dma_status = 0, interrupt = 0;
uint32_t table = kDmaTable, trigger = 0, enabled = 1, system_control = 0, native_words = 1;
fs::path data_folder;
uint32_t controller_instance = 123;
bool second_controller = false;

bool expect(bool condition, const char* what) {
    if (!condition) std::fprintf(stderr, "maple_test: %s\n", what);
    return condition;
}
}  // namespace

namespace qilin::rt {
uint32_t bus_read(uint32_t, unsigned) { std::abort(); }
void bus_write(uint32_t, uint32_t, unsigned) { std::abort(); }
void bus_store32(uint32_t, uint32_t) { std::abort(); }
void log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}
void fatal(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
    std::exit(70);
}
}  // namespace qilin::rt

namespace qilin::host {
std::filesystem::path user_folder() { return data_folder; }
}  // namespace qilin::host

namespace dreamcast {
uint32_t pvr_register(uint32_t address) {
    switch (address) {
    case 0x005F6C04u: return table & 0x1FFFFFFFu;
    case 0x005F6C10u: return trigger;
    case 0x005F6C14u: return enabled;
    case 0x005F6C80u: return system_control;
    case 0x005F6CE8u: return native_words;
    default: std::abort();
    }
}
void set_pvr_register(uint32_t address, uint32_t value) {
    if (address != 0x005F6C18u) std::abort();
    dma_status = value;
}
void raise_event(unsigned event) { interrupt = event; }
}  // namespace dreamcast

namespace dreamcast::video {
maple::Controls controls(unsigned port) {
    maple::Controls state;
    state.connected = port == 0 || (port == 1 && second_controller);
    state.controller_instance = state.connected ? controller_instance + port : 0;
    return state;
}
void notify(const std::string&) {}
}  // namespace dreamcast::video

int main() {
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    data_folder = fs::temp_directory_path() / ("qilin-maple-test-" + std::to_string(tick));
    if (!expect(fs::create_directory(data_folder), "could not create a scratch data folder")) return 1;
    struct Cleanup {
        ~Cleanup() {
            std::error_code error;
            fs::remove(data_folder / "memory_card_a1.bin", error);
            fs::remove_all(data_folder / "import-saves", error);
            fs::remove_all(data_folder / "save-backups", error);
            fs::remove(data_folder, error);
        }
    } cleanup;
    {   // A save from elsewhere (card_import.hpp), for the card's first use.
        fs::create_directory(data_folder / "import-saves");
        std::string dci(32 + 512, '\0');
        dci[0] = 0x33;
        dci.replace(4, 12, "IMPORTED____");
        std::ofstream(data_folder / "import-saves" / "one.DCI", std::ios::binary) << dci;
        std::ofstream(data_folder / "import-saves" / "alone.vms", std::ios::binary) << "no .vmi";
    }

    rt::GuestMemory memory;
    if (!expect(memory.ok(), "guest RAM is available")) return 1;
    rt::g_mem = memory.base();

    const auto send = [](uint32_t unit, uint32_t command, std::span<const uint32_t> data = {}, uint32_t port = 0) {
        dma_status = 1;
        interrupt = 0;
        const uint32_t words = static_cast<uint32_t>(data.size());
        rt::st32(kDmaTable, 0x80000000u | port << 16 | words);
        rt::st32(kDmaTable + 4, kReply & 0x1FFFFFFFu);
        rt::st32(kDmaTable + 8, words << 24 | unit << 8 | command);
        uint32_t address = kDmaTable + 12;
        for (const auto word : data) {
            rt::st32(address, word);
            address += 4;
        }
        dreamcast::maple::start();
        return rt::ld32(kReply);
    };
    bool passed = true;
    for (const uint32_t unit : {0x20u, 0x01u, 0x02u}) {
        const uint32_t sender = unit == 0x20u ? 0x23u : unit;
        const uint32_t standard = send(unit, 1);
        passed &= expect(standard == (28u << 24 | sender << 16 | 5u), "standard request has a fixed 112-byte device reply");
        std::array<uint32_t, 28> fixed;
        for (uint32_t i = 0; i < fixed.size(); ++i) fixed[i] = rt::ld32(kReply + (i + 1) * 4);

        const uint32_t all = send(unit, 2);
        passed &= expect(all == (28u << 24 | sender << 16 | 6u), "all-status request has the all-status reply code");
        for (uint32_t i = 0; i < fixed.size(); ++i)
            passed &= expect(rt::ld32(kReply + (i + 1) * 4) == fixed[i], "all-status reply preserves the fixed information");
        passed &= expect(dma_status == 0 && interrupt == 12, "all-status request completes the DMA and signals the interrupt");
    }
    // The VMU's function definitions, as a real one gives them (and Flycast): clock, screen, storage.
    send(0x01u, 1);
    passed &= expect(rt::ld32(kReply + 4) == 0x0E000000u && rt::ld32(kReply + 8) == 0x403F7E7Eu &&
                         rt::ld32(kReply + 12) == 0x00100500u && rt::ld32(kReply + 16) == 0x00410F00u,
                     "VMU device info gives the clock's, screen's and storage's definitions in the bus's order");
    constexpr uint32_t clock = 0x08000000u;
    const uint32_t query_clock[] = {clock, 0};
    const uint32_t clock_reply = send(0x01u, 11, query_clock);
    passed &= expect(clock_reply == 0x03010008u && rt::ld32(kReply + 4) == clock, "VMU clock read returns the date and time");
    const uint32_t date = rt::ld32(kReply + 8), time = rt::ld32(kReply + 12);
    const std::time_t now = std::time(nullptr);
    const std::tm* local = std::localtime(&now);
    passed &= expect(local && (date & 0xFFFFu) == uint32_t(local->tm_year + 1900) &&
                         ((date >> 16) & 0xFFu) >= 1 && ((date >> 16) & 0xFFu) <= 12 &&
                         (date >> 24) >= 1 && (date >> 24) <= 31 && (time & 0xFFu) < 24 &&
                         ((time >> 8) & 0xFFu) < 60 && ((time >> 16) & 0xFFu) <= 60 &&
                         (time >> 24) == uint32_t((local->tm_wday + 6) % 7),
                     "VMU clock uses binary date and time fields, then the day of the week from Monday");
    const uint32_t invalid_clock[] = {clock, 1};
    passed &= expect(send(0x01u, 11, invalid_clock) == 0x000100FCu, "VMU clock rejects an invalid block by requesting a retry");

    constexpr uint32_t screen = 0x04000000u;
    const uint32_t query_screen[] = {screen, 0};
    passed &= expect(send(0x01u, 10, query_screen) == 0x02010008u && rt::ld32(kReply + 4) == screen &&
                         rt::ld32(kReply + 8) == 0x02101F2Fu,
                     "VMU LCD reports 48 by 32 monochrome geometry");
    std::array<uint32_t, 50> bitmap{screen, 0};
    bitmap.back() = 0x01020304u;
    passed &= expect(send(0x01u, 12, bitmap) == 0x00010007u, "VMU LCD acknowledges a complete bitmap");
    const auto card_screen = dreamcast::maple::card_screen();
    passed &= expect(card_screen.revision == 1 && card_screen.dots[0] == 0x80 && card_screen.dots[1] == 0x40 && card_screen.dots[2] == 0xC0 &&
                         card_screen.dots[3] == 0x20 && card_screen.dots[4] == 0,
                     "the card's screen is kept, turned as it hangs in the controller");
    passed &= expect(send(0x01u, 12, std::span(bitmap).first(49)) == 0x000100FCu, "VMU LCD requests a retry for a short bitmap");
    passed &= expect(dreamcast::maple::card_screen_revision() == 1, "a short bitmap leaves the screen as it was");
    const auto request_without_stop = [&](uint32_t command, std::span<const uint32_t> request, uint32_t expected) {
        try {
            return send(0x01u, command, request) == expected && dma_status == 0 && interrupt == 12;
        } catch (const rt::Stop&) {
            return false;
        }
    };
    const uint32_t unknown_vmu_function[] = {0x00010000u, 0};
    passed &= expect(request_without_stop(11, unknown_vmu_function, 0x000100FEu),
                     "unsupported VMU functions reply without stopping the guest");
    passed &= expect(request_without_stop(12, {}, 0x000100FCu) &&
                     request_without_stop(14, std::span(query_clock).first(1), 0x000100FCu),
                     "incomplete VMU requests ask for a retry");
    constexpr uint32_t storage = 0x02000000u;
    const uint32_t invalid_partition[] = {storage, 1};
    passed &= expect(send(0x01u, 11, invalid_partition) == 0x000100FCu &&
                     !fs::exists(data_folder / "memory_card_a1.bin"),
                     "VMU discovery, clock, screen, and rejected packets leave card storage untouched");
    const uint32_t media_info[] = {storage, 0};
    passed &= expect(send(0x01u, 10, media_info) == 0x07010008u && rt::ld32(kReply + 4) == storage &&
                         rt::ld32(kReply + 20) == 13u,
                     "a fresh VMU reports the default media layout");
    passed &= expect(fs::file_size(data_folder / "memory_card_a1.bin") == 256u * 512u,
                     "the first storage read initializes the card");
    std::array<uint32_t, 34> root_phase{storage, 0xFF000000u};  // block 255, phase 0
    root_phase[2] = root_phase[3] = root_phase[4] = root_phase[5] = 0x55555555u;
    root_phase[18] = 0x000000FFu;
    root_phase[19] = 0x00FE00FFu;
    root_phase[20] = 0x00FD0001u;
    root_phase[21] = 0x0023000Du;  // the volume's chosen icon
    root_phase[22] = 0x001F00C8u;
    passed &= expect(send(0x01u, 12, root_phase) == 0x00010007u, "VMU accepts a card root-block update");
    passed &= expect(send(0x01u, 10, media_info) == 0x07010008u && rt::ld32(kReply + 20) == 0x0023000Du,
                     "VMU reports formatted media metadata from the card");
    passed &= expect(send(0x01u, 3) == 0x00010007u && send(0x01u, 10, media_info) == 0x07010008u && rt::ld32(kReply + 20) == 13u,
                     "reset cancels an unfinished root-block update");
    // First write a different block, including bytes deliberately different from the root's layout.
    const uint32_t read_root[] = {storage, 0xFF000000u};
    std::array<uint32_t, 34> other_phase{storage, 0x0A000000u};
    other_phase[18] = 0xC0FFEE00u;
    passed &= expect(send(0x01u, 12, other_phase) == 0x00010007u, "VMU accepts a different block");
    // A fresh part zero really contains the layout sector; later parts must not change that sector.
    passed &= expect(send(0x01u, 12, root_phase) == 0x00010007u, "VMU accepts root phase zero");
    const uint32_t early_done[] = {storage, 0xFF000400u}, other_done[] = {storage, 0x0A000400u};
    passed &= expect(send(0x01u, 13, other_done) == 0x000100FBu && send(0x01u, 13, early_done) == 0x000100FBu,
                     "VMU rejects unrelated and incomplete completion requests");
    passed &= expect(send(0x01u, 11, read_root) == 0x82010008u && rt::ld32(kReply + 12 + 0x4C) == 0x0023000Du,
                     "failed completion leaves received VMU phases readable");
    const uint32_t bad_read[] = {storage, 0x00010000u}, bad_part[] = {storage, 0x00000001u};
    passed &= expect(send(0x01u, 11, bad_read) == 0x000100FCu &&
                     send(0x01u, 10, std::span(media_info).first(1)) == 0x000100FCu &&
                     send(0x01u, 11, bad_part) == 0x000100FCu &&
                     send(0x01u, 12, std::span(root_phase).first(33)) == 0x000100FCu &&
                     send(0x01u, 13, read_root) == 0x000100FCu, "malformed VMU storage packets request retry");
    passed &= expect(send(0x01u, 3) == 0x00010007u, "cancel the fixture's partial write");
    passed &= expect(send(0x01u, 13, other_done) == 0x000100FBu,
                     "VMU completion without a matching write returns a file error");
    for (uint32_t part = 0; part < 4; ++part) {
        other_phase[1] = 0x0A000000u | part << 8;
        other_phase[2] = 100 + part;
        passed &= expect(send(0x01u, 12, other_phase) == 0x00010007u, "VMU accepts all phases of a complete block");
    }
    passed &= expect(send(0x01u, 13, other_done) == 0x00010007u &&
                     send(0x01u, 13, other_done) == 0x00010007u,
                     "a matching VMU completion may be retransmitted");
    passed &= expect(send(0x01u, 13, early_done) == 0x000100FBu,
                     "a completed VMU write does not acknowledge a different block");
    passed &= expect(dreamcast::finish_saves(), "drain the accepted VMU write");
    {
        std::ifstream card(data_folder / "memory_card_a1.bin", std::ios::binary);
        for (uint32_t part = 0; part < 4; ++part) {
            card.seekg(10 * 512 + part * 128);
            uint32_t word = 0;
            card.read(reinterpret_cast<char*>(&word), sizeof word);
            passed &= expect(bool(card) && word == 100 + part, "VMU completion persists every written phase");
        }
    }
    passed &= expect(send(0x01u, 3) == 0x00010007u && send(0x01u, 13, other_done) == 0x000100FBu,
                     "VMU reset clears the previous completion");
    {
        // A block written in all four parts and then a reset before its completion: kept, as a
        // real card writes each part as it comes (the game may have read it back already).
        std::array<uint32_t, 34> whole{storage, 0x0B000000u};
        for (uint32_t part = 0; part < 4; ++part) {
            whole[1] = 0x0B000000u | part << 8;
            whole[2] = 200 + part;
            passed &= expect(send(0x01u, 12, whole) == 0x00010007u, "VMU accepts every part of a block left uncompleted");
        }
        const uint32_t read_whole[] = {storage, 0x0B000000u};
        passed &= expect(send(0x01u, 3) == 0x00010007u && send(0x01u, 11, read_whole) == 0x82010008u &&
                             rt::ld32(kReply + 12) == 200u && rt::ld32(kReply + 12 + 384) == 203u,
                         "a reset keeps a block written in all its parts but not yet completed");
        passed &= expect(dreamcast::finish_saves(), "drain the kept VMU block");
    }
    {
        // The disk doesn't take the save's last block: the game has written its save, the player is
        // told, and it goes to the disk as soon as that takes it.
        const auto card = data_folder / "memory_card_a1.bin";
        std::error_code ec;
        std::filesystem::remove(card, ec);
        std::filesystem::create_directories(card / "in the way", ec);
        std::array<uint32_t, 34> last{storage, 0x0C000000u};
        for (uint32_t part = 0; part < 4; ++part) {
            last[1] = 0x0C000000u | part << 8;
            last[2] = 300 + part;
            passed &= expect(send(0x01u, 12, last) == 0x00010007u, "VMU accepts the last block's parts");
        }
        const uint32_t last_done[] = {storage, 0x0C000400u};
        passed &= expect(send(0x01u, 13, last_done) == 0x00010007u, "VMU accepts the last block while the disk doesn't");
        passed &= expect(!dreamcast::finish_saves() && dreamcast::take_save_news() == dreamcast::SaveNews::waits,
                         "the last block's failure is known without another write");
        std::filesystem::remove_all(card, ec);
        passed &= expect(dreamcast::finish_saves() && dreamcast::take_save_news() == dreamcast::SaveNews::written,
                         "the kept card is written once the disk takes it");
        std::ifstream written(card, std::ios::binary);
        uint32_t word = 0;
        written.seekg(12 * 512 + 3 * 128);
        written.read(reinterpret_cast<char*>(&word), sizeof word);
        passed &= expect(bool(written) && word == 303u, "with its last block");
    }
    passed &= expect(send(0x01u, 0x7Fu) == 0x000100FDu &&
                     send(0x01u, 0x7Fu, unknown_vmu_function) == 0x000100FDu,
                     "unknown VMU commands return the unknown command response");

    constexpr uint32_t controller = 0x01000000u;
    const uint32_t get_condition[] = {controller};
    const auto native = send(0x20, 9, get_condition);
    const uint32_t input = rt::ld32(kReply + 8);
    native_words = 0;
    const uint32_t msb_function[] = {std::byteswap(controller)};
    rt::st32(kDmaTable + 8, std::byteswap(0x01002009u));
    rt::st32(kDmaTable + 12, msb_function[0]);
    dreamcast::maple::start();
    passed &= expect(rt::ld32(kReply) == std::byteswap(native) && rt::ld32(kReply + 4) == msb_function[0] &&
                         rt::ld32(kReply + 8) == std::byteswap(input),
                     "MSB selection transforms frame headers and payloads in both directions");
    native_words = 1;

    rt::st32(kDmaTable + 4, (kReply & 0x1FFFFFFFu) + 0x0100001Cu);
    rt::st32(kDmaTable + 8, 0x01002009u);
    rt::st32(kDmaTable + 12, controller);
    rt::st32(kReply, 0);
    table = kDmaTable + 0x02000000u;
    dreamcast::maple::start();
    passed &= expect(rt::ld32(kReply) == native, "Maple DMA table and replies can use RAM mirrors and ignore reply alignment bits");
    table = kDmaTable;

    rt::st32(kDmaTable, 3u << 8);  // one bus reset descriptor, followed by a normal frame
    rt::st32(kDmaTable + 4, 0x80000000u);
    rt::st32(kDmaTable + 8, kReply & 0x1FFFFFFFu);
    rt::st32(kDmaTable + 12, 0x00002001u);
    dreamcast::maple::start();
    passed &= expect(rt::ld32(kReply) == 0x1C230005u, "bus reset consumes a single descriptor word");

    passed &= expect(send(0x20, 0x7F) == 0x002300FDu, "controllers report an unknown guest command in a reply");
    passed &= expect(send(0x02, 0x7F) == 0x000200FDu, "Jump Packs report an unknown guest command in a reply");
    passed &= expect(send(0x02, 14, get_condition) == 0x000200FEu, "Jump Packs report unsupported functions in a reply");
    const uint32_t bad_source[] = {0x00010000u, 0};
    passed &= expect(send(0x02, 14, bad_source) == 0x000200FCu, "Jump Packs request retry for invalid source data");

    // Freeze the hold timer while simulating controller changes.
    dreamcast::pause_guest_time(true);
    const uint32_t start_rumble[] = {0x00010000u, 0x7010u};
    using dreamcast::maple::vibration;
    passed &= expect(send(0x02, 14, start_rumble) == 0x00020007u && vibration(0, controller_instance) == 1.0f,
                     "Jump Pack vibrates on the controller that received the command");
    passed &= expect(vibration(4, controller_instance) == 0.0f, "an invalid vibration port cannot alias port A");
    passed &= expect(vibration(0, 0) == 0.0f && vibration(0, controller_instance) == 0.0f,
                     "disconnect clears the command, even if the same connection returns to the slot");
    send(0x02, 14, start_rumble);
    ++controller_instance;
    passed &= expect(vibration(0, controller_instance) == 0.0f,
                     "a replacement controller cannot inherit the previous controller's vibration");
    passed &= expect(send(0x02, 14, start_rumble) == 0x00020007u && vibration(0, controller_instance) == 1.0f,
                     "a replacement controller can receive a new vibration command");
    passed &= expect(send(0x02, 3) == 0x00020007u && vibration(0, controller_instance) == 0.0f,
                     "Jump Pack reset stops vibration");
    const uint32_t weak_rumble[] = {0x00010000u, 0x3010u}, stop_rumble[] = {0x00010000u, 0x0010u};
    send(0x02, 14, start_rumble), send(0x02, 14, weak_rumble), send(0x02, 14, stop_rumble);
    passed &= expect(vibration(0, controller_instance) == 1.0f && vibration(0, controller_instance) == 0.0f,
                     "a knock begun and ended between two pictures is felt once, at its strongest");
    controller_instance = 0;
    send(0x02, 14, start_rumble);
    // (Each picture asks for both, as video.cpp does: the phone's motor ran for one picture only.)
    passed &= expect(dreamcast::maple::vibration_without_controller() == 1.0f && vibration(0, 0) == 0.0f &&
                     dreamcast::maple::vibration_without_controller() == 1.0f, "with no controller the phone plays the rumble until it ends");
    send(0x02, 14, stop_rumble);
    passed &= expect(dreamcast::maple::vibration_without_controller() == 0.0f, "and stops with it");
    send(0x02, 14, start_rumble);
    controller_instance = 789;
    passed &= expect(vibration(0, 5) == 0.0f, "nor does another controller");
    controller_instance = 0;
    send(0x02, 14, start_rumble);
    controller_instance = 789;
    passed &= expect(vibration(0, controller_instance) == 0.0f,
                     "vibration sent while using keyboard does not activate a newly joined controller");
    second_controller = true;
    send(0x02, 14, start_rumble);
    send(0x42, 14, start_rumble, 1);
    const auto reset_bus = [](uint32_t port) {
        rt::st32(kDmaTable, 0x80000300u | port << 16);
        interrupt = 0;
        dma_status = 1;
        dreamcast::maple::start();
        return dma_status == 0 && interrupt == 12;
    };
    passed &= expect(reset_bus(1) && vibration(0, controller_instance) == 1.0f &&
                     vibration(1, controller_instance + 1) == 0.0f, "a Maple reset clears rumble only on the selected port");
    send(0x42, 14, start_rumble, 1);
    const uint32_t vm_location[] = {storage, 0x10000000u};
    const auto before_reset = send(0x01, 11, vm_location);
    const auto original_word = rt::ld32(kReply + 12);
    std::array<uint32_t, 34> staged_phase{storage, vm_location[1], original_word ^ 0xffffffffu};
    const auto staged_reply = send(0x01, 12, staged_phase);
    const bool reset_a = reset_bus(0);
    passed &= expect(reset_a && vibration(0, controller_instance) == 0.0f &&
                     vibration(1, controller_instance + 1) == 1.0f, "reset on port A preserves another controller's rumble");
    passed &= expect(staged_reply == 0x00010007u && send(0x01, 11, vm_location) == before_reset &&
                     rt::ld32(kReply + 12) == original_word, "reset on port A discards partial VMU writes");
    second_controller = false;
    dreamcast::pause_guest_time(false);

    trigger = 1;
    system_control = 1u << 12;
    enabled = 0;
    interrupt = 0;
    dreamcast::maple::vblank();
    passed &= expect(interrupt == 0, "a disabled hardware trigger does not launch DMA");
    enabled = 1;
    dreamcast::maple::vblank();
    passed &= expect(interrupt == 12, "the first enabled hardware trigger completes DMA");
    interrupt = 0;
    dreamcast::maple::vblank();
    passed &= expect(interrupt == 0, "one-shot hardware trigger waits for acknowledgement");
    dreamcast::maple::clear_hardware_trigger();
    dreamcast::maple::vblank();
    passed &= expect(interrupt == 12, "clearing the hard trigger rearms DMA");
    trigger = 0;
    dreamcast::maple::vblank();
    trigger = 1;
    system_control = 0;
    for (int i = 0; i < 2; ++i) {
        interrupt = 0;
        dreamcast::maple::vblank();
        passed &= expect(interrupt == 12, "automatic mode triggers on successive vertical blanks");
    }
    passed &= expect(fs::exists(data_folder / "import-saves" / "done" / "one.DCI") && !fs::exists(data_folder / "import-saves" / "one.DCI") &&
                     fs::exists(data_folder / "import-saves" / "alone.vms"), "a save from elsewhere is put on the card once, and one without its .vmi stays");
    return passed ? 0 : 1;
}
