#include "flash.hpp"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <filesystem>
#include <string>
#include <vector>

#include "guest.hpp"
#include "qilin/host/paths.hpp"
#include "save_history.hpp"
#include "qilin/host/file_store.hpp"
#include "path.hpp"
#include "system.hpp"

namespace dreamcast::flash {

namespace rt = qilin::rt;

namespace {

// The console's flash memory: 128 KB, its partitions where the console has
// them (0 and 1 the factory's and a reserved one, 2 the system's settings,
// 3 and 4 for games and the network settings). Only their sizes matter to
// Shinobi's format: it counts its 64-byte blocks from them.
constexpr uint32_t kBytes = 0x20000u;
constexpr struct {
    uint32_t offset, size;
} kPartitions[] = {{0x1A000u, 0x2000u}, {0x18000u, 0x2000u}, {0x1C000u, 0x4000u}, {0x10000u, 0x8000u}, {0x00000u, 0x10000u}};

std::vector<uint8_t> g_flash;
std::filesystem::path g_file;
SaveWriter& g_writer = *new SaveWriter("the console's flash memory");  // (commit below; never destroyed: its thread runs to the end)

void load() {
    if (!g_flash.empty()) return;
    g_file = qilin::host::user_folder() / "flash.bin";
    g_writer.set_file(g_file);
    g_flash.assign(kBytes, 0xFF);
    std::string bytes;
    bool missing = false;
    if (qilin::host::read_file(g_file, bytes, &missing, g_flash.size())) {
        if (bytes.size() != g_flash.size())
            rt::fatal("the console flash memory %s is %zu bytes, not %zu: it has been left unchanged", qilin::utf8_path(g_file).c_str(),
                      bytes.size(), g_flash.size());
        std::copy(bytes.begin(), bytes.end(), g_flash.begin());
    } else if (!missing) {
        rt::fatal("cannot read the existing console flash memory %s; it has been left unchanged", qilin::utf8_path(g_file).c_str());
    }
}

// The whole file, through a temporary one (a crash leaves the old), off the
// game's thread (SaveWriter). A save is several writes (Shinobi writes
// 64-byte blocks, after an erase): the file as it was before the first of
// them (the first after two seconds without one) is kept in the saves'
// history (save_history.hpp), as the memory card's is, so the history's few
// copies are whole saves, not one save's steps.

bool commit(std::vector<uint8_t>& image) {
    // The last write failed (logged by the writer): this one is refused, and
    // the flash as the game last had it accepted is tried again.
    if (g_writer.failed()) {
        g_writer.post(g_flash.data(), g_flash.size());
        rt::log("flash: a write refused: the last save to %s failed", qilin::utf8_path(g_file).c_str());
        return false;
    }
    if (image.empty()) return true;  // The operation did not change any flash bytes.
    g_flash.swap(image);
    g_writer.post(g_flash.data(), g_flash.size());
    return true;
}

bool inside(uint32_t offset, uint32_t n) { return offset <= kBytes && n <= kBytes - offset; }

}  // namespace

bool info(uint32_t partition, uint32_t& offset, uint32_t& size) {
    if (partition >= std::size(kPartitions)) return false;
    offset = kPartitions[partition].offset, size = kPartitions[partition].size;
    return true;
}

int32_t read(uint32_t offset, uint32_t to, uint32_t n) {
    if (!inside(offset, n)) return -1;
    if (!n) return 0;
    load();
    for (uint32_t k = 0; k < n; ++k) rt::st8(to + k, g_flash[offset + k]);
    return static_cast<int32_t>(n);
}

int32_t write(uint32_t offset, uint32_t from, uint32_t n) {
    if (!inside(offset, n)) return -1;
    if (!n) return 0;
    load();
    std::vector<uint8_t> image;
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t index = offset + k;
        const auto value = static_cast<uint8_t>(g_flash[index] & rt::ld8(from + k));
        if (value == g_flash[index]) continue;
        // Finish reading the guest's input before changing the accepted image.
        if (image.empty()) image = g_flash;
        image[index] = value;
    }
    return commit(image) ? static_cast<int32_t>(n) : -1;
}

int32_t erase(uint32_t offset) {
    for (const auto& p : kPartitions)
        if (p.offset == offset) {
            load();
            std::vector<uint8_t> image;
            const auto start = g_flash.begin() + p.offset;
            if (std::any_of(start, start + p.size, [](uint8_t value) { return value != 0xFF; })) {
                image = g_flash;
                std::fill_n(image.begin() + p.offset, p.size, uint8_t{0xFF});
            }
            return commit(image) ? 0 : -1;
        }
    return -1;
}

}  // namespace dreamcast::flash
