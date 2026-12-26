// The console's flash memory (flash.cpp) as the boot ROM's calls give it: the
// partitions, reads and writes inside them and nothing past the end, writing
// that only clears bits, erasing a partition back to ones, and the file in
// the data folder holding what was written.
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "flash.hpp"
#include "guest.hpp"
#include "memory.hpp"
#include "qilin/host/paths.hpp"
#include "save_history.hpp"
#include "system.hpp"

namespace {
namespace fs = std::filesystem;
namespace rt = qilin::rt;

fs::path data_folder;

bool expect(bool condition, const char* what) {
    if (!condition) std::fprintf(stderr, "flash_test: %s\n", what);
    return condition;
}

std::vector<uint8_t> file_bytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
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

int main() {
    namespace flash = dreamcast::flash;
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    data_folder = fs::temp_directory_path() / ("qilin-flash-test-" + std::to_string(tick));
    if (!expect(fs::create_directory(data_folder), "could not create a scratch data folder")) return 1;
    struct Cleanup {
        ~Cleanup() {
            std::error_code error;
            fs::remove_all(data_folder, error);
        }
    } cleanup;
    rt::GuestMemory memory;
    if (!expect(memory.ok(), "guest RAM is available")) return 1;
    rt::g_mem = memory.base();
    constexpr uint32_t kBuffer = 0x8C010000u;
    bool passed = true;

    // The partitions where the console has them.
    constexpr std::array<std::array<uint32_t, 2>, 5> kExpected{{{0x1A000u, 0x2000u}, {0x18000u, 0x2000u}, {0x1C000u, 0x4000u},
                                                               {0x10000u, 0x8000u}, {0x00000u, 0x10000u}}};
    bool layout = true;
    for (uint32_t p = 0; p < kExpected.size(); ++p) {
        uint32_t offset = 0, size = 0;
        layout = layout && flash::info(p, offset, size) && offset == kExpected[p][0] && size == kExpected[p][1];
    }
    uint32_t offset = 0, size = 0;
    passed &= expect(layout && !flash::info(5, offset, size), "five partitions, at the console's offsets and sizes");

    // Erased until written; out of range refused, nothing created.
    passed &= expect(flash::read(0x1C000u, kBuffer, 4) == 4 && rt::ld32(kBuffer) == 0xFFFFFFFFu, "unwritten flash reads as ones");
    passed &= expect(flash::read(0x1FFFEu, kBuffer, 4) == -1 && flash::write(0x20000u, kBuffer, 1) == -1 &&
                         flash::read(0x20001u, kBuffer, 0) == -1,
                     "reads and writes past the end are refused");
    passed &= expect(flash::read(0x1C000u, kBuffer, 0) == 0, "an empty read is done at once");
    passed &= expect(!fs::exists(data_folder / "flash.bin"), "reading doesn't make the file");

    // Writing programs bits: ones become zeros, never back.
    rt::st32(kBuffer, 0x0F0F00FFu);
    passed &= expect(flash::write(0x1C000u, kBuffer, 4) == 4, "a write in range is taken");
    rt::st32(kBuffer, 0xFFFFFFFFu);
    passed &= expect(flash::write(0x1C000u, kBuffer, 4) == 4, "writing ones over zeros is taken");
    rt::st32(kBuffer + 16, 0);
    flash::read(0x1C000u, kBuffer + 16, 4);
    passed &= expect(rt::ld32(kBuffer + 16) == 0x0F0F00FFu, "a write can't set bits a write cleared");
    rt::st32(kBuffer, 0x00FFFFFFu);
    flash::write(0x1C000u, kBuffer, 4);
    flash::read(0x1C000u, kBuffer + 16, 4);
    passed &= expect(rt::ld32(kBuffer + 16) == 0x000F00FFu, "a second write clears more bits");

    passed &= expect(dreamcast::finish_saves(), "the writes are saved");
    auto saved = file_bytes(data_folder / "flash.bin");
    passed &= expect(saved.size() == 0x20000u && saved[0x1C000u] == 0xFFu && saved[0x1C001u] == 0x00u &&
                         saved[0x1C002u] == 0x0Fu && saved[0x1C003u] == 0x00u && saved[0x1C004u] == 0xFFu,
                     "flash.bin holds the 128 KB as written");

    // Erasing: only at a partition's start, and only that partition.
    rt::st32(kBuffer, 0x12345678u);
    flash::write(0x10000u, kBuffer, 4);
    passed &= expect(flash::erase(0x1C001u) == -1, "an erase that isn't at a partition's start is refused");
    passed &= expect(flash::erase(0x1C000u) == 0, "a partition is erased");
    flash::read(0x1C000u, kBuffer + 16, 4);
    flash::read(0x10000u, kBuffer + 20, 4);
    passed &= expect(rt::ld32(kBuffer + 16) == 0xFFFFFFFFu && rt::ld32(kBuffer + 20) == 0x12345678u,
                     "an erase sets its partition back to ones and leaves the others");
    passed &= expect(dreamcast::finish_saves(), "the erase is saved");
    saved = file_bytes(data_folder / "flash.bin");
    passed &= expect(saved.size() == 0x20000u && saved[0x1C001u] == 0xFFu && saved[0x10000u] == 0x78u,
                     "flash.bin holds the erase");
    return passed ? 0 : 1;
}
