// The Maple bus (maple.hpp).
//
// The command table, as the hardware reads it: for each frame, a control
// word (bits 0-7 the frame's data length in words, 8-10 the pattern, 16-17
// the port, bit 31 the last frame), the reply's address, then the frame: a
// header word (bits 0-7 the command, 8-15 the recipient, 16-23 the sender,
// 24-31 the data length in words) and its data. A reply has the same header
// (its command a reply code) and its data. A port with nothing on it answers
// 0xFFFFFFFF.
//
// The device information a controller gives is the documented format
// (Sega's "Maple Bus" specification, cited by title): the functions it has,
// a word per function saying which of its controls exist, the region, the
// connector's direction, a name, a licence string and its power draw. The
// controller's word lists the standard pad's controls: A, B, X, Y, Start,
// the d-pad, both triggers and the stick; its name is the standard pad's.
#include "maple.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <vector>

#include "card_import.hpp"
#include "clock.hpp"
#include "guest.hpp"
#include "pvr.hpp"
#include "save_history.hpp"
#include "qilin/host/file_store.hpp"
#include "path.hpp"
#include "qilin/host/paths.hpp"
#include "system.hpp"
#include "video.hpp"

namespace dreamcast::maple {

namespace rt = qilin::rt;

namespace {

constexpr uint32_t kMdstar = 0x005F6C04u, kMdtsel = 0x005F6C10u, kMden = 0x005F6C14u, kMdst = 0x005F6C18u;
constexpr uint32_t kMsys = 0x005F6C80u, kMmsel = 0x005F6CE8u;
constexpr unsigned kDmaEnd = 12;  // the system bus's normal event

// Commands and replies.
enum : uint32_t {
    kDeviceInfo = 1, kAllInfo = 2, kReset = 3, kShutdown = 4, kInfoReply = 5, kAllInfoReply = 6, kOk = 7, kDataReply = 8, kGetCondition = 9,
    kSetCondition = 14,
    kUnsupported = 0xFE, kUnknownCommand = 0xFD, kRetry = 0xFC,
};
constexpr uint32_t kController = 0x01000000u;  // the function, as the words carry it (big-endian bit 0)

bool g_trace = std::getenv("QILIN_TRACE_MAPLE") != nullptr;
bool g_hardware_trigger_used = false;

// DMA uses physical addresses in the main RAM window.
constexpr uint32_t kRamStart = 0x8C000000u, kRamEnd = 0x90000000u;

void check_ram_span(uint32_t a, uint32_t bytes) {
    if ((a & 3u) || a < kRamStart || a >= kRamEnd || bytes > kRamEnd - a)
        throw rt::Stop{rt::Stop::Unsupported, 0, a};
}

uint32_t ram(uint32_t physical) {
    const uint32_t a = (physical & 0x1FFFFFFFu) | 0x80000000u;
    check_ram_span(a, 4);
    return a;
}

uint32_t be(uint32_t v) { return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24; }

uint32_t wire_word(uint32_t value) { return pvr_register(kMmsel) & 1u ? value : be(value); }

uint32_t canonical_ram(uint32_t address) { return kRamStart | (address & 0x00FFFFFFu); }
uint32_t read_dma_word(uint32_t address) { return rt::ld32(canonical_ram(address)); }
void write_dma_word(uint32_t address, uint32_t value) { rt::st32(canonical_ram(address), value); }
uint32_t read_frame_word(uint32_t address) { return wire_word(read_dma_word(address)); }

// Writes a reply: the header, then `n` data words.
void reply(uint32_t to, uint32_t command, uint32_t recipient, uint32_t sender, const uint32_t* data, uint32_t n) {
    check_ram_span(to, (n + 1) * 4);
    write_dma_word(to, wire_word(command | recipient << 8 | sender << 16 | n << 24));
    for (uint32_t k = 0; k < n; ++k) write_dma_word(to + 4 + k * 4, wire_word(data[k]));
}

// Emulated devices have only the mandatory fixed information. The optional
// device-specific bytes can be omitted from an All Device Request reply.
uint32_t info_reply(uint32_t command) { return command == kAllInfo ? kAllInfoReply : kInfoReply; }

void device_info(uint32_t command, uint32_t to, uint32_t recipient, uint32_t sender) {
    uint8_t info[112] = {};
    const uint32_t words[4] = {kController, be(0x000F06FEu), 0, 0};  // the controls: A B X Y Start, d-pad; triggers, stick
    std::memcpy(info, words, 16);
    info[16] = 0xFF;  // every region
    info[17] = 0;     // the connector faces the cable's end
    // The product name: games tell devices apart by it (Toy Racer compares it
    // with "Dreamcast Controller" and "Racing Controller", the names its own
    // boot file holds, and takes no input from a pad it doesn't recognise).
    const char name[] = "Dreamcast Controller";
    std::memset(info + 18, ' ', 30 + 60);
    std::memcpy(info + 18, name, sizeof name - 1);
    const uint16_t standby = 430, max = 500;  // in 0.1 mA
    std::memcpy(info + 108, &standby, 2);
    std::memcpy(info + 110, &max, 2);
    uint32_t data[28];
    std::memcpy(data, info, sizeof info);
    reply(to, info_reply(command), recipient, sender, data, 28);
}

// ---- the memory card (Sega's Visual Memory): a sub-unit with three
// functions, storage, its screen and its clock. The storage is 256 blocks
// of 512 bytes, kept as a file in the data folder (memory_card_a1.bin, an
// image any Visual Memory tool reads). One card for the game, whatever the
// region of the disc played: the data folder is the game's (QILIN_APP), not
// the build's, so another region's disc of the same game finds the saves its
// own region's made, under the names the game gives them. Sega's Maple bus and Visual Memory
// specifications, cited by title, have the commands' formats and the file
// system's.
constexpr uint32_t kStorage = 0x02000000u, kScreen = 0x04000000u, kClock = 0x08000000u;
enum : uint32_t { kMediaInfo = 10, kBlockRead = 11, kBlockWrite = 12, kWriteDone = 13 };
constexpr uint32_t kBlocks = 256, kBlockBytes = 512, kWriteParts = 4;
constexpr uint32_t kScreenWidth = 48, kScreenHeight = 32, kScreenWords = kScreenWidth * kScreenHeight / 32;
constexpr uint32_t kFileError = 0xFB;
std::mutex g_screen_mutex;
CardScreen g_screen;
std::atomic<uint32_t> g_screen_revision{0};

std::vector<uint8_t> g_card;
std::filesystem::path g_card_file;
struct PendingWrite {
    std::array<uint8_t, kBlockBytes> data{};
    uint32_t block = 0;
    uint32_t phases = 0;
    bool completed = false;
} g_pending_write;

// A block written is saved off the game's thread (SaveWriter: the whole
// card, written safely, about 10 ms a block on an SSD, which a save of many
// blocks held the game's picture for). A save is many block writes: the card
// as it was before the first of them (the first after two seconds without
// one) is kept in the saves' history (save_history.hpp), so a save cut short
// can be undone from the menu.
SaveWriter& g_card_writer = *new SaveWriter("the memory card");  // (never destroyed: its thread runs to the end)

void commit_block() {
    auto* destination = g_card.data() + g_pending_write.block * kBlockBytes;
    const auto& data = g_pending_write.data;
    // Taken also while the disk doesn't take the card: the writer keeps it and tries again, and the
    // player is told (take_save_news). Refused, the save stopped at the block after the one that
    // failed, and the half of it before went to the disk at the next try.
    if (std::equal(data.begin(), data.end(), destination)) return;
    std::memcpy(destination, data.data(), data.size());
    g_card_writer.post(g_card.data(), g_card.size());
}

// A block written in all its parts but not yet completed (command 13) when another block's
// write starts or the card is reset: a real card has written each part as it came, and the
// game may already have read it back, so it is kept, not dropped.
void settle_pending_write() {
    if (g_pending_write.phases == kWriteParts && !g_pending_write.completed) commit_block();
}

// The file system's layout, which the media information reports too: the
// root block last (255), the FAT before it (254, one block), the directory
// below that (253 down to 241), 200 blocks for files from block 0 (and 31
// more above them that a Visual Memory game can use).
constexpr uint16_t kRoot = 255, kFat = 254, kFatBlocks = 1, kDirectory = 253, kDirectoryBlocks = 13, kUserBlocks = 200, kExtraBlocks = 31;
constexpr uint16_t kDefaultLayout[] = {kBlocks - 1, 0, kRoot, kFat, kFatBlocks, kDirectory, kDirectoryBlocks, 0, kUserBlocks, kExtraBlocks, 0, 0};

bool local_now(std::tm& date) {
    if (exact_time()) {  // (clock.hpp: the same date in every such run, Thursday 30 November 2000, noon)
        date.tm_year = 100, date.tm_mon = 10, date.tm_mday = 30, date.tm_hour = 12, date.tm_wday = 4;
        return true;
    }
    const std::time_t now = std::time(nullptr);
    if (now == static_cast<std::time_t>(-1)) return false;
#if defined(_WIN32)
    return localtime_s(&date, &now) == 0;
#else
    return localtime_r(&now, &date) != nullptr;
#endif
}

uint8_t bcd(int v) { return static_cast<uint8_t>((v / 10) << 4 | (v % 10)); }

// A newly formatted card: the root block (sixteen 0x55 bytes, the date it
// was formatted in BCD, then the layout as 16-bit fields from 0x40, as in
// the media information), the FAT (each block's next, 0xFFFC free, 0xFFFA
// the last of its chain: the directory's blocks chained downwards, the FAT
// and the root alone) and an empty directory.
void format_card() {
    auto put16 = [](uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v), p[1] = static_cast<uint8_t>(v >> 8); };
    uint8_t* root = g_card.data() + kRoot * kBlockBytes;
    std::memset(root, 0x55, 16);
    std::tm t{};
    local_now(t);
    const int year = t.tm_year + 1900;
    const uint8_t when[8] = {bcd(year / 100), bcd(year % 100), bcd(t.tm_mon + 1), bcd(t.tm_mday), bcd(t.tm_hour), bcd(t.tm_min), bcd(t.tm_sec),
                             static_cast<uint8_t>((t.tm_wday + 6) % 7)};
    std::memcpy(root + 0x30, when, sizeof when);
    for (unsigned k = 0; k < std::size(kDefaultLayout); ++k) put16(root + 0x40 + 2 * k, kDefaultLayout[k]);
    uint8_t* fat = g_card.data() + kFat * kBlockBytes;
    for (unsigned b = 0; b < kBlocks; ++b) put16(fat + 2 * b, 0xFFFCu);
    for (unsigned b = kDirectory; b > kDirectory - kDirectoryBlocks + 1; --b) put16(fat + 2 * b, static_cast<uint16_t>(b - 1));
    put16(fat + 2 * (kDirectory - kDirectoryBlocks + 1), 0xFFFAu);
    put16(fat + 2 * kFat, 0xFFFAu);
    put16(fat + 2 * kRoot, 0xFFFAu);
}

// The saves the player put into import-saves in the data folder go onto the card, once; each file then lies in
// "done" there. The card as it was is kept in the saves' history, as before any save.
void import_saves() {
    namespace fs = std::filesystem;
    const fs::path folder = qilin::host::user_folder() / "import-saves";
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) return;
    const auto ending = [](const fs::path& file) {
        std::string text = qilin::utf8_path(file.extension());
        for (char& ch : text)
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        return text;
    };
    std::vector<fs::path> files;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) files.push_back(it->path());
    std::sort(files.begin(), files.end());
    const auto bytes_of = [](const fs::path& file) {
        std::string text;
        if (!qilin::host::read_file(file, text, nullptr, g_card.size())) text.clear();
        return std::vector<uint8_t>(text.begin(), text.end());
    };
    std::vector<fs::path> taken;
    unsigned count = 0;
    for (const fs::path& file : files) {
        const std::string kind = ending(file);
        std::optional<card::Save> save;
        std::vector<fs::path> both{file};
        if (kind == ".dci") save = card::from_dci(bytes_of(file));
        else if (kind == ".vms") {
            const auto beside = std::find_if(files.begin(), files.end(), [&](const fs::path& f) { return ending(f) == ".vmi" && f.stem() == file.stem(); });
            if (beside == files.end()) {
                rt::log("saves: import-saves: %s has no .vmi of the same name beside it", qilin::utf8_path(file.filename()).c_str());
                video::notify("A save in import-saves couldn't be put on the memory card: the log says why.");
                continue;
            }
            save = card::from_vms(bytes_of(file), bytes_of(*beside));
            both.push_back(*beside);
        } else continue;
        const std::string why = save ? card::put(g_card, *save) : "the file is damaged";
        if (!why.empty()) {
            rt::log("saves: import-saves: %s: %s", qilin::utf8_path(file.filename()).c_str(), why.c_str());
            video::notify("A save in import-saves couldn't be put on the memory card: the log says why.");
            continue;
        }
        rt::log("saves: %s put on the memory card from import-saves", save->name().c_str());
        ++count;
        taken.insert(taken.end(), both.begin(), both.end());
    }
    if (!count) return;
    g_card_writer.post(g_card.data(), g_card.size());
    video::notify("Saves put on the memory card: " + std::to_string(count));
    fs::create_directories(folder / "done", ec);
    for (const fs::path& file : taken) {
        fs::rename(file, folder / "done" / file.filename(), ec);
        if (ec) rt::log("saves: import-saves: %s couldn't be moved to \"done\": it is put on the card again at the next start", qilin::utf8_path(file.filename()).c_str());
    }
}

void read_card();
void load_card() {
    if (!g_card.empty()) return;
    read_card();
    import_saves();
}

void read_card() {
    g_card_file = qilin::host::user_folder() / "memory_card_a1.bin";
    g_card_writer.set_file(g_card_file);
    g_card.assign(kBlocks * kBlockBytes, 0);
    std::string bytes;
    bool missing = false;
    if (!qilin::host::read_file(g_card_file, bytes, &missing, g_card.size())) {
        if (!missing)
            rt::fatal("cannot read the existing memory card %s; it has been left unchanged. Close any program using it (a sync "
                      "client, an antivirus scan) and check you may read that folder, then start the game again",
                      qilin::utf8_path(g_card_file).c_str());
        format_card();
        if (qilin::host::atomic_create(g_card_file, [](std::FILE* output) {
                return std::fwrite(g_card.data(), 1, g_card.size(), output) == g_card.size();
            })) return;
        // A card may have appeared after the first read. Use it without replacing it.
        if (!qilin::host::read_file(g_card_file, bytes, &missing, g_card.size()))
            rt::fatal("cannot create or read the memory card %s: check that its folder may be written to and its drive "
                      "has room, then start the game again", qilin::utf8_path(g_card_file).c_str());
    }
    if (bytes.size() != g_card.size())
        rt::fatal("the memory card %s is %zu bytes, not %zu: it has been left unchanged. It isn't a raw 128 KB card image "
                  "(another tool's .vmi or .dci export, or a damaged copy): move it out of that folder to start with a new card, "
                  "or put back a copy from save-backups beside it", qilin::utf8_path(g_card_file).c_str(), bytes.size(), g_card.size());
    std::memcpy(g_card.data(), bytes.data(), bytes.size());
}

// A read sees accepted data and any phases received for the same block. After
// a failed completion, the previous accepted contents remain visible until a retry succeeds.
const uint8_t* readable_block(uint32_t block, std::array<uint8_t, kBlockBytes>& scratch) {
    const auto* accepted = g_card.data() + block * kBlockBytes;
    const auto& pending = g_pending_write;
    if (pending.block != block || !pending.phases) return accepted;
    std::memcpy(scratch.data(), accepted, scratch.size());
    std::memcpy(scratch.data(), pending.data.data(), pending.phases * (kBlockBytes / kWriteParts));
    return scratch.data();
}

void memory_card(uint32_t header, uint32_t data_at, uint32_t to) {
    const uint32_t command = header & 0xFFu, recipient = (header >> 8) & 0xFFu, sender = (header >> 16) & 0xFFu, words = header >> 24;
    const uint32_t me = recipient;
    switch (command) {
    case kDeviceInfo:
    case kAllInfo: {
        uint8_t info[112] = {};
        // The functions, and a word for each from the highest: the clock's,
        // the screen's (48 x 32, one bit a pixel: 192-byte blocks, written in
        // 1 part), the storage's (one partition, 512-byte blocks, written in 4
        // parts, read in 1). As the bus carries them, a real VMU's words
        // (40 3F 7E 7E, 00 10 05 00 and 00 41 0F 00 in its replies' order): the
        // clock's and the screen's were swapped end for end, which told a game
        // the screen takes 544-byte blocks in no parts.
        const uint32_t ids[4] = {kStorage | kScreen | kClock, 0x403F7E7Eu, 0x00100500u, be(0x000F4100u)};
        std::memcpy(info, ids, 16);
        info[16] = 0xFF, info[17] = 0;
        const char name[] = "Visual Memory";
        std::memset(info + 18, ' ', 30 + 60);
        std::memcpy(info + 18, name, sizeof name - 1);
        const uint16_t standby = 124, max = 130;
        std::memcpy(info + 108, &standby, 2), std::memcpy(info + 110, &max, 2);
        uint32_t data[28];
        std::memcpy(data, info, sizeof info);
        reply(to, info_reply(command), sender, me, data, 28);
        return;
    }
    case kReset:
    case kShutdown:
        settle_pending_write();
        g_pending_write = {};
        reply(to, kOk, sender, me, nullptr, 0);
        return;
    case kMediaInfo:
    case kBlockRead:
    case kBlockWrite:
    case kWriteDone:
    case kSetCondition:
        break;
    default: reply(to, kUnknownCommand, sender, me, nullptr, 0); return;
    }
    const uint32_t function = words >= 1 ? read_frame_word(data_at) : 0;
    if (function == kScreen && (command == kMediaInfo || command == kBlockWrite)) {
        const uint32_t required_words = command == kMediaInfo ? 2u : 2u + kScreenWords;
        if (words != required_words || read_frame_word(data_at + 4) != 0) {
            reply(to, kRetry, sender, me, nullptr, 0);
        } else if (command == kMediaInfo) {
            const uint32_t data[] = {kScreen, (kScreenWidth - 1) | (kScreenHeight - 1) << 8 | 0x02100000u};
            reply(to, kDataReply, sender, me, data, 2);
        } else {
            // A card in a controller hangs upside down: the game sends the picture turned by half a turn.
            CardScreen next;
            for (uint32_t k = 0; k < kScreenWords * 4; ++k) {
                const uint8_t byte = uint8_t(read_frame_word(data_at + 8 + (k & ~3u)) >> (8 * (k & 3u)));
                uint8_t turned = 0;
                for (unsigned bit = 0; bit < 8; ++bit) turned = uint8_t(turned | ((byte >> bit) & 1u) << (7 - bit));
                next.dots[kScreenWords * 4 - 1 - k] = turned;
            }
            // (The same picture is often sent again, 18 Wheeler's with every frame.)
            if (const std::lock_guard lock(g_screen_mutex); next.dots != g_screen.dots || !g_screen.revision) {
                next.revision = g_screen.revision + 1;
                g_screen = next;
                g_screen_revision.store(next.revision, std::memory_order_release);
                for (unsigned y = 0; g_trace && y < kScreenHeight; ++y) {
                    char row[kScreenWidth + 1] = {};
                    for (unsigned x = 0; x < kScreenWidth; ++x) row[x] = next.dots[y * 6 + x / 8] >> (7 - x % 8) & 1u ? '#' : '.';
                    std::fprintf(stderr, "maple: screen %u |%s|\n", next.revision, row);
                }
            }
            reply(to, kOk, sender, me, nullptr, 0);
        }
        return;
    }
    if (command == kBlockRead && function == kClock) {
        std::tm t{};
        if (words != 2 || read_frame_word(data_at + 4) != 0 || !local_now(t)) {
            reply(to, kRetry, sender, me, nullptr, 0);
            return;
        }
        const uint32_t date = uint32_t(t.tm_year + 1900) | uint32_t(t.tm_mon + 1) << 16 | uint32_t(t.tm_mday) << 24;
        // Then the day of the week, Monday 0 (as the card's root block has it): it was always 0.
        const uint32_t time = uint32_t(t.tm_hour) | uint32_t(t.tm_min) << 8 | uint32_t(t.tm_sec) << 16 |
                              uint32_t((t.tm_wday + 6) % 7) << 24;
        const uint32_t data[] = {kClock, date, time};
        reply(to, kDataReply, sender, me, data, 3);
        return;
    }
    // The clock's set condition, one word: the buzzer's tone (Metropolis Street Racer sends one
    // once the player's name is confirmed). The port has no buzzer: the card answers that it's done.
    if (command == kSetCondition && function == kClock) {
        reply(to, words == 2 ? kOk : kRetry, sender, me, nullptr, 0);
        return;
    }
    if (function != kStorage) {
        reply(to, words ? kUnsupported : kRetry, sender, me, nullptr, 0);
        return;
    }
    // The location: [0] the partition, [1] the part of the block, [2] the block, high byte first.
    const uint32_t location = words >= 2 ? read_frame_word(data_at + 4) : 0;
    const uint32_t partition = location & 0xFFu, part = (location >> 8) & 0xFFu, block = (location >> 24) | ((location >> 8) & 0xFF00u);
    if (partition != 0) {
        reply(to, kRetry, sender, me, nullptr, 0);
        return;
    }
    switch (command) {
    case kMediaInfo: {
        // In 16-bit fields: the last block, the partition, the system area
        // (the root block), the FAT's block and its size, the directory's
        // first block and its size, the icon, the save area's first block
        // and its size, the area reserved for a game.
        if (words != 2) {
            reply(to, kRetry, sender, me, nullptr, 0);
            return;
        }
        std::array<uint8_t, kBlockBytes> scratch;
        load_card();
        const uint8_t* root = readable_block(kRoot, scratch);
        uint32_t data[7] = {kStorage};
        if (std::all_of(root, root + 16, [](uint8_t byte) { return byte == 0x55; }))
            std::memcpy(data + 1, root + 0x40, sizeof kDefaultLayout);
        else
            std::memcpy(data + 1, kDefaultLayout, sizeof kDefaultLayout);
        reply(to, kDataReply, sender, me, data, 7);
        return;
    }
    case kBlockRead: {
        if (block >= kBlocks || part != 0 || words != 2) {
            reply(to, kRetry, sender, me, nullptr, 0);
            return;
        }
        load_card();
        uint32_t data[2 + kBlockBytes / 4] = {kStorage, location};
        std::array<uint8_t, kBlockBytes> scratch;
        std::memcpy(data + 2, readable_block(block, scratch), kBlockBytes);
        reply(to, kDataReply, sender, me, data, 2 + kBlockBytes / 4);
        return;
    }
    case kBlockWrite: {
        constexpr uint32_t part_bytes = kBlockBytes / kWriteParts;
        if (block >= kBlocks || part >= kWriteParts || words != 2 + part_bytes / 4) {
            reply(to, kRetry, sender, me, nullptr, 0);
            return;
        }
        auto& pending = g_pending_write;
        if (part == 0) {
            settle_pending_write();
            pending.block = block;
            pending.phases = 0;
            pending.completed = false;
        }
        if (block != pending.block || part > pending.phases) {
            reply(to, kFileError, sender, me, nullptr, 0);
            return;
        }
        load_card();
        for (uint32_t k = 0; k < part_bytes; k += 4) {
            const uint32_t w = read_frame_word(data_at + 8 + k);
            std::memcpy(pending.data.data() + part * part_bytes + k, &w, 4);
        }
        pending.phases = std::max(pending.phases, part + 1);
        reply(to, kOk, sender, me, nullptr, 0);
        return;
    }
    case kWriteDone: {
        if (block >= kBlocks || part != kWriteParts || words != 2) {
            reply(to, kRetry, sender, me, nullptr, 0);
            return;
        }
        auto& pending = g_pending_write;
        // A retransmitted completion can acknowledge the same committed block.
        if (block != pending.block || (!pending.completed && pending.phases != kWriteParts)) {
            reply(to, kFileError, sender, me, nullptr, 0);
            return;
        }
        if (!pending.completed) {
            commit_block();
            pending.phases = 0;
            pending.completed = true;
        }
        reply(to, kOk, sender, me, nullptr, 0);
        return;
    }
    default: reply(to, kUnknownCommand, sender, me, nullptr, 0); return;
    }
}

// ---- the Jump Pack: a sub-unit in every controller's second slot (0x02)
// with one function, vibration. Its device information's word for it, read
// by Shinobi's vibration library (0x8C0C17C4-0x8C0C1C0C) as bytes, is the
// number of vibration sources and how many run at once: one each.
//
// What the game sends, read from that library and traced in a mission: a
// set condition (14) with one word per source, its bytes the source (bits
// 7-4 of the first, here 1), then the power (bits 6-4 one way, 2-0 the
// other, 0-7; bits 7 and 3 the library's flags), the frequency and the
// ramp. The engine (0x8C066E84) sends its vibration again every frame for
// as long as it should last and never sends a stop, so a pack here stops
// by itself when the commands stop: 100 ms after the last.
constexpr uint32_t kVibration = 0x00010000u;
constexpr uint64_t kVibrationHold = 100'000'000u;  // ns

struct Pack {
    uint32_t controller_instance = 0;
    uint32_t power = 0;  // 0-7
    uint64_t until = 0;  // guest ns
    uint32_t knock = 0;  // the strongest since it was last asked: a knock begun and ended between two pictures is felt once
};
std::mutex g_pack_mutex;
std::array<Pack, 4> g_packs;

void set_pack(unsigned port, Pack pack) {
    const std::lock_guard lock(g_pack_mutex);
    g_packs[port] = pack;
}

void jump_pack(uint32_t port, uint32_t header, uint32_t data_at, uint32_t to, uint32_t controller_instance) {
    const uint32_t command = header & 0xFFu, recipient = (header >> 8) & 0xFFu, sender = (header >> 16) & 0xFFu, words = header >> 24;
    const uint32_t me = recipient;
    switch (command) {
    case kDeviceInfo:
    case kAllInfo: {
        uint8_t info[112] = {};
        const uint32_t ids[4] = {kVibration, 0x00000101u, 0, 0};  // one source, one at a time
        std::memcpy(info, ids, 16);
        info[16] = 0xFF, info[17] = 0;
        const char name[] = "Puru Puru Pack";
        std::memset(info + 18, ' ', 30 + 60);
        std::memcpy(info + 18, name, sizeof name - 1);
        const uint16_t standby = 200, max = 1600;
        std::memcpy(info + 108, &standby, 2), std::memcpy(info + 110, &max, 2);
        uint32_t data[28];
        std::memcpy(data, info, sizeof info);
        reply(to, info_reply(command), sender, me, data, 28);
        return;
    }
    case kReset:
    case kShutdown:
        set_pack(port, {});
        reply(to, kOk, sender, me, nullptr, 0);
        return;
    case kSetCondition: {
        if (words != 2 || read_frame_word(data_at) != kVibration) {
            reply(to, kUnsupported, sender, me, nullptr, 0);
            return;
        }
        const uint32_t w = read_frame_word(data_at + 4);
        const uint32_t source = (w >> 4) & 0xFu, power = std::max((w >> 12) & 7u, (w >> 8) & 7u);
        if (source != 1) {
            reply(to, kRetry, sender, me, nullptr, 0);
            return;
        }
        if (g_trace) std::fprintf(stderr, "maple: port %u vibration %08X: power %u\n", port, w, power);
        {
            const std::lock_guard lock(g_pack_mutex);
            Pack& pack = g_packs[port];
            const uint32_t unread = pack.controller_instance == controller_instance ? pack.knock : 0;
            pack = {controller_instance, power, guest_ns() + kVibrationHold, std::max(unread, power)};
        }
        reply(to, kOk, sender, me, nullptr, 0);
        return;
    }
    default: reply(to, kUnknownCommand, sender, me, nullptr, 0); return;
    }
}

void frame(uint32_t port, uint32_t header, uint32_t data_at, uint32_t to) {
    const uint32_t command = header & 0xFFu, recipient = (header >> 8) & 0xFFu, sender = (header >> 16) & 0xFFu;
    const Controls in = video::controls(port);
    if (g_trace)
        std::fprintf(stderr, "maple: port %u command %u to %02X from %02X, %u words, reply at %08X, buttons %04X\n", port, command, recipient, sender,
                     header >> 24, to, in.buttons);
    // The main unit (0x20 | the port's bits) on a port with a pad, a memory
    // card in its first slot (sub-unit 0x01) on port A and a Jump Pack in
    // every pad's second (0x02).
    const bool card = port == 0 && in.connected;
    if (in.connected && card && (recipient & 0x3Fu) == 0x01u) {
        memory_card(header, data_at, to);
        return;
    }
    if (in.connected && (recipient & 0x3Fu) == 0x02u) {  // a Jump Pack in the second slot
        jump_pack(port, header, data_at, to, in.controller_instance);
        return;
    }
    if (!in.connected || (recipient & 0x3Fu) != 0x20u) {
        write_dma_word(to, 0xFFFFFFFFu);
        return;
    }
    const uint32_t me = recipient | (card ? 0x01u : 0u) | 0x02u;  // the reply's sender: the main unit, with its sub-units' bits
    switch (command) {
    case kDeviceInfo:
    case kAllInfo: device_info(command, to, sender, me); return;
    case kGetCondition: {
        if ((header >> 24) != 1 || read_frame_word(data_at) != kController) {
            reply(to, kUnsupported, sender, me, nullptr, 0);
            return;
        }
        // Buttons are active low.
        const uint32_t data[3] = {kController, uint32_t(uint16_t(~in.buttons)) | uint32_t(in.rt) << 16 | uint32_t(in.lt) << 24,
                                  uint32_t(in.x) | uint32_t(in.y) << 8 | 128u << 16 | 128u << 24};
        reply(to, kDataReply, sender, me, data, 3);
        return;
    }
    case kReset:
    case kShutdown:
    case kSetCondition: reply(to, kOk, sender, me, nullptr, 0); return;  // a controller has nothing to set
    default: reply(to, kUnknownCommand, sender, me, nullptr, 0); return;
    }
}

void run() {
    if (!(pvr_register(kMden) & 1u)) return;
    // Check the whole descriptor chain before executing any command. A bad
    // trailing descriptor must not leave earlier save or controller actions applied.
    struct Request {
        uint32_t port, header, data, reply;
        bool reset = false;
    };
    std::array<Request, 64> requests;
    size_t count = 0;
    uint32_t at = ram(pvr_register(kMdstar));
    for (size_t n = 0; n < requests.size(); ++n) {
        check_ram_span(at, 4);
        const uint32_t control = read_dma_word(at);
        const uint32_t length = control & 0xFFu, pattern = (control >> 8) & 7u, port = (control >> 16) & 3u;
        if (pattern == 0) {
            const uint32_t bytes = 12 + length * 4;
            check_ram_span(at, bytes);
            const uint32_t to = ram(read_dma_word(at + 4) & ~31u), header = read_frame_word(at + 8);
            if ((header >> 24) != length) throw rt::Stop{rt::Stop::Unsupported, 0, control};
            requests[count++] = {port, header, at + 12, to};
            at += bytes;
        } else if (pattern == 3) {  // bus reset on the selected port
            requests[count++] = {port, 0, 0, 0, true};
            at += 4;
        } else if (pattern == 7) {  // NOP
            at += 4;
        } else {
            throw rt::Stop{rt::Stop::Unsupported, 0, control};
        }
        if (control >> 31) {
            for (size_t i = 0; i < count; ++i) {
                const Request& request = requests[i];
                if (request.reset) {
                    set_pack(request.port, {});
                    if (request.port == 0) {
                        settle_pending_write();
                        g_pending_write = {};
                    }
                } else {
                    frame(request.port, request.header, request.data, request.reply);
                }
            }
            set_pvr_register(kMdst, 0);
            raise_event(kDmaEnd);
            return;
        }
    }
    throw rt::Stop{rt::Stop::Unsupported, 0, pvr_register(kMdstar)};  // a table without its last frame
}

}  // namespace

void start() { run(); }

CardScreen card_screen() {
    const std::lock_guard lock(g_screen_mutex);
    return g_screen;
}
uint32_t card_screen_revision() { return g_screen_revision.load(std::memory_order_acquire); }

// The mutex held: how strong now, or the knock nobody has been told of yet.
static float felt(Pack& pack) {
    const uint32_t now = pack.power && guest_ns() < pack.until ? pack.power : 0;
    return float(std::max(now, std::exchange(pack.knock, 0u))) / 7.0f;
}

float vibration_without_controller() {
    const std::lock_guard lock(g_pack_mutex);
    return g_packs[0].controller_instance ? 0.0f : felt(g_packs[0]);
}

float vibration(unsigned port, uint32_t controller_instance) {
    if (port >= g_packs.size()) return 0.0f;
    const std::lock_guard lock(g_pack_mutex);
    Pack& pack = g_packs[port];
    // None sent to a controller, and none there: it may be playing on the phone's own motor, and runs out by itself.
    if (!controller_instance && !pack.controller_instance) return 0.0f;
    // Disconnects, reconnects and port reassignment cancel the old command.
    if (!controller_instance || pack.controller_instance != controller_instance) {
        pack = {};
        return 0.0f;
    }
    return felt(pack);
}

void vblank() {
    if (!(pvr_register(kMdtsel) & 1u)) {
        clear_hardware_trigger();
        return;
    }
    if (!(pvr_register(kMden) & 1u) || g_hardware_trigger_used) return;
    run();
    if (pvr_register(kMsys) & (1u << 12)) g_hardware_trigger_used = true;
}

void clear_hardware_trigger() { g_hardware_trigger_used = false; }

}  // namespace dreamcast::maple
