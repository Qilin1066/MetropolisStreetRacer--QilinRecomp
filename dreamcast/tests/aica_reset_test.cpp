#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>

#include "aica.hpp"
#include "bus.hpp"
#include "pvr.hpp"
#include "sound.hpp"

namespace {

constexpr uint32_t kRam = 0x00800000u, kRegs = 0x00700000u;
constexpr uint32_t kReset = kRegs + 0x2C00u, kQueue = kRam + 0xB200u, kFlag = kRam + 0xB400u;
qilin::rt::Device ram{}, registers{};
std::mutex sound_lock;
unsigned syncs = 0;
uint8_t pan_at_sync = 0, cd_gain_at_sync = 0;

// The lifted sound CPU's hooks (set_sound_cpu), for the test of them: one register of its own.
constexpr uint32_t kCpuRegister = 0x2D04u;
constexpr uint32_t kCpuValue = 0x5Au;
std::atomic<unsigned> ram_writes_seen{0};
bool cpu_access(uint32_t offset, bool write, uint32_t& value, unsigned) {
    if (offset != kCpuRegister) return false;
    if (!write) value = kCpuValue;
    return true;
}
void cpu_ram_written() { ram_writes_seen.fetch_add(1, std::memory_order_relaxed); }

bool expect(bool condition, const char* message) {
    if (!condition) std::fprintf(stderr, "aica_reset_test: %s\n", message);
    return condition;
}

}  // namespace

namespace qilin::rt {
void map(const Device& device) {
    if (device.lo == kRam) ram = device;
    if (device.lo == kRegs) registers = device;
}
}  // namespace qilin::rt

bool sound_line = false;  // the sound chip's external event (bit 1)

namespace dreamcast {
void raise_external_event(unsigned bit) {
    if (bit == 1) sound_line = true;
}
void clear_external_event(unsigned bit) {
    if (bit == 1) sound_line = false;
}
}  // namespace dreamcast

namespace dreamcast::sound {
std::unique_lock<std::mutex> lock() { return std::unique_lock(sound_lock); }
void attach(const uint8_t*, uint8_t*, const CdAudio*) {}
void sync() {
    ++syncs;
    pan_at_sync = sound_registers()[0xA4u];  // channel 1's pan
    cd_gain_at_sync = sound_registers()[0x2041u];
}
void key_execute() {}
uint32_t position(unsigned) { return 0; }
bool finished(unsigned) { return false; }
uint32_t monitor(uint32_t, unsigned) { return 0; }
void set_tick(void (*)()) {}
}  // namespace dreamcast::sound

int main() {
    dreamcast::map_aica(nullptr);
    const auto reset = [](bool held) { registers.write(kReset, held ? 1u : 0u, 4); };
    const auto write = [](uint32_t address, uint32_t value) { ram.write(address, value, 4); };
    const auto read = [](uint32_t address) { return ram.read(address, 4); };
    reset(true);
    write(kRam + 0xE0u, 0x1468u);  // the 1.80 stand-in control addresses
    write(kRam + 0xE4u, 0x14A8u);
    write(kRam + 0xE8u, 0x14F0u);
    reset(false);

    constexpr uint32_t kSetUpCd = 0x3Eu;
    write(kQueue, kSetUpCd);
    write(kFlag, 1);
    bool passed = expect(read(kFlag) == 0 && read(kQueue) == 0, "driver consumed the first command");
    reset(true);
    write(kQueue + 16, kSetUpCd);
    write(kFlag, 1);
    passed &= expect(read(kFlag) == 1 && read(kQueue + 16) == kSetUpCd, "held reset prevents old driver commands");
    write(kQueue + 16, 0);  // the replacement driver's RAM image
    write(kFlag, 0);
    reset(false);
    write(kQueue, kSetUpCd);
    write(kFlag, 1);
    passed &= expect(read(kFlag) == 0 && read(kQueue) == 0, "restarted driver starts from command slot zero");
    const unsigned previous_syncs = syncs;
    write(kQueue + 16, 0x05010097u);  // channel 1 pan changes from 0 to 11
    write(kQueue + 32, 0x28100035u);  // CD gain registers change from 0x1F to 2/5
    write(kFlag, 1);
    passed &= expect(syncs == previous_syncs + 1 && pan_at_sync == 0 && cd_gain_at_sync == 0x1F,
                     "driver command batch mixes elapsed audio before changing pan and CD gains");
    const auto* chip = dreamcast::sound_registers();
    passed &= expect(chip[0xA4u] == 11 && chip[0x2041u] == 2 && chip[0x2045u] == 5, "driver applies new pan and CD gains");

    // The interrupt to the SH-4 (0x9F): pending in MCIPD, up only while MCIEB
    // enables it, and down again when the SH-4 writes MCIRE.
    constexpr uint32_t kMciEb = kRegs + 0x28B4u, kMciPd = kRegs + 0x28B8u, kMciRe = kRegs + 0x28BCu;
    constexpr uint32_t kInterrupt = 0x9Fu;
    write(kQueue + 48, kInterrupt);
    write(kFlag, 1);
    passed &= expect(registers.read(kMciPd, 4) == 0x20u && !sound_line, "a disabled interrupt is pending without the line");
    registers.write(kMciEb, 0x20u, 4);
    passed &= expect(sound_line, "enabling a pending interrupt raises the line");
    registers.write(kMciRe, 0x20u, 1);
    passed &= expect(registers.read(kMciPd, 4) == 0 && registers.read(kMciRe, 4) == 0 && !sound_line,
                     "MCIRE clears the pending interrupt and drops the line");
    write(kQueue + 64, kInterrupt);
    write(kFlag, 1);
    passed &= expect(sound_line, "the next interrupt raises the line again");
    registers.write(kMciPd, 0x40u, 4);
    registers.write(kMciRe, 0x20u, 4);
    passed &= expect(registers.read(kMciPd, 4) == 0 && !sound_line, "the SH-4 cannot raise the sound CPU's interrupts");

    // The lifted sound CPU's hooks: its register reads its value, a store to sound RAM tells it,
    // and once unhooked the chip's own register is back and RAM stores aren't passed on.
    const uint32_t chip_value = registers.read(kRegs + kCpuRegister, 4);
    dreamcast::set_sound_cpu({cpu_access, cpu_ram_written});
    passed &= expect(registers.read(kRegs + kCpuRegister, 4) == kCpuValue, "a hooked sound CPU answers its own register");
    write(kRam + 0x100000u, 1);
    passed &= expect(ram_writes_seen.load() == 1, "a store to sound RAM is passed to the hooked sound CPU");
    dreamcast::set_sound_cpu({});
    passed &= expect(registers.read(kRegs + kCpuRegister, 4) == chip_value, "an unhooked sound CPU's register is the chip's again");
    write(kRam + 0x100000u, 2);
    passed &= expect(ram_writes_seen.load() == 1, "an unhooked sound CPU isn't told of stores");
    // Hooked and unhooked on another thread while this one reads (a port's exit, with the sound
    // CPU's thread still running): each read is one or the other, never a call through a null hook.
    std::atomic<bool> stop{false};
    std::thread toggler([&stop] {
        for (unsigned i = 0; !stop.load(std::memory_order_relaxed); ++i)
            dreamcast::set_sound_cpu(i & 1u ? dreamcast::SoundCpu{} : dreamcast::SoundCpu{cpu_access, cpu_ram_written});
    });
    bool each_read_whole = true;
    for (unsigned i = 0; i < 20000; ++i) {
        const uint32_t v = registers.read(kRegs + kCpuRegister, 4);
        each_read_whole &= v == kCpuValue || v == chip_value;
        write(kRam + 0x100000u, i);
    }
    stop = true;
    toggler.join();
    dreamcast::set_sound_cpu({});
    passed &= expect(each_read_whole, "reads while the sound CPU is hooked and unhooked see one of the two");
    return passed ? 0 : 1;
}
