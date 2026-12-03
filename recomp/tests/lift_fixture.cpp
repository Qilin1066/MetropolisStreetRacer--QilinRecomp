// Writes the two images of lift_programs.hpp into a folder: program_sh4.bin for
// `qilin lift --test-program` and program_arm.bin for `qilin armlift`. The build runs it, then
// the lifters, and compiles what they write into qilin_lifted_test (CMakeLists.txt).
#include <cstdio>
#include <string>
#include <vector>

#include "lift_programs.hpp"

namespace {
bool write(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return std::fclose(f) == 0 && written;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: qilin_lift_fixture <folder>\n");
        return 2;
    }
    const std::string folder = argv[1];
    try {
        if (!write(folder + "/program_sh4.bin", qilin::lift_test::sh4_program().bytes) ||
            !write(folder + "/program_arm.bin", qilin::lift_test::arm_program().bytes)) {
            std::fprintf(stderr, "qilin_lift_fixture: cannot write into %s\n", folder.c_str());
            return 1;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "qilin_lift_fixture: %s\n", e.what());
        return 1;
    }
    return 0;
}
