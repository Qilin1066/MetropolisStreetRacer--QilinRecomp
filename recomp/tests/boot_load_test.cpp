// Oversized executable files must be rejected before an unbounded read allocates their contents.
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <new>
#include <vector>
#include "bootfile.hpp"

namespace { bool limited = false; }
void* operator new(std::size_t size) {
    if (limited && size > (1u << 20)) throw std::bad_alloc();
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    if (argc != 2) return 2;
    const auto root = fs::absolute(argv[1]).lexically_normal();
    if (root.parent_path() != fs::current_path() || !root.filename().string().starts_with("boot-load-")) return 2;
    std::error_code ec; fs::remove_all(root,ec); fs::create_directories(root);
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code e; fs::remove_all(root,e); } } cleanup{root};
    { std::ofstream file(root/"valid.bin",std::ios::binary); file.put(0x0b); file.put(0); }
    const auto valid = qilin::BootFile::load(root/"valid.bin");
    if (!valid || valid->u16(valid->base()) != 0x000b) return 1;
    if (qilin::BootFile::load(root)) return 1;
    { std::ofstream file(root/"large.bin",std::ios::binary); file.seekp(qilin::kRamSize); file.put(0); }
    bool failed = false;
    limited = true;
    try { if (qilin::BootFile::load(root/"large.bin")) failed = true; }
    catch (const std::bad_alloc&) { failed = true; }
    limited = false;
    if (failed) std::fprintf(stderr,"oversized boot image was allocated or accepted before checking its size\n");
    return failed ? 1 : 0;
}
