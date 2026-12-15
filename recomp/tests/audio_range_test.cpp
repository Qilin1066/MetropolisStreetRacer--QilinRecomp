// Invalid guest audio requests must fail before allocating their entire output.
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <new>
#include <vector>
#include "gdrom.hpp"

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
    if (root.parent_path() != fs::current_path() || !root.filename().string().starts_with("audio-range-")) return 2;
    fs::create_directories(root);
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code ec; fs::remove_all(root,ec); } } cleanup{root};
    for (const char* name : {"data.bin","high.bin"}) { std::ofstream file(root/name,std::ios::binary); file.seekp(2047); file.put(0); }
    std::vector<uint8_t> audio(2*2352); audio[0]=0xfe; audio[1]=0xff; audio[2350]=0x34; audio[2351]=0x12; audio[4702]=0x78; audio[4703]=0x56;
    for (const char* name : {"audio.bin", "audio-4.bin", "audio-5.bin"}) {
        std::ofstream file(root/name, std::ios::binary);
        file.write(reinterpret_cast<const char*>(audio.data()), std::streamsize(audio.size()));
    }
    { std::ofstream file(root/"disc.gdi"); file << "5\n1 0 4 2048 data.bin 0\n2 100 0 2352 audio.bin 0\n3 45000 4 2048 high.bin 0\n4 45001 0 2352 audio-4.bin 0\n5 45003 0 2352 audio-5.bin 0\n"; }
    const auto disc = qilin::GdRom::open(root/"disc.gdi");
    if (!disc) { std::fprintf(stderr,"fixture: %s\n",disc.error().c_str()); return 2; }
    const auto valid=disc->read_audio(100,2);
    if (!valid || valid->size()!=2352 || (*valid)[0]!=-2 || (*valid)[1175]!=0x1234 || (*valid)[2351]!=0x5678) return 1;
    const auto empty=disc->read_audio(100,0);
    if (!empty || !empty->empty() || disc->read_audio(0,1) || disc->read_audio(101,2)) return 1;
    const auto crossed=disc->read_audio(45002,3);
    if (!crossed || crossed->size()!=3528 || (*crossed)[1175]!=0x5678 || (*crossed)[1176]!=-2 || (*crossed)[3527]!=0x5678) return 1;
    bool failed=false;
    for (uint32_t count : {0xffffffffu, 1u<<20}) {
        limited=true;
        try { if (disc->read_audio(100,count)) failed=true; }
        catch (const std::bad_alloc&) { failed=true; }
        limited=false;
    }
    if (failed) std::fprintf(stderr,"invalid audio range allocated unbounded output before rejecting\n");
    return failed ? 1 : 0;
}
