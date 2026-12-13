#include <cstdio>
#include <mutex>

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

namespace dreamcast {
void raise_external_event(unsigned) {}
}  // namespace dreamcast

namespace dreamcast::sound {
std::unique_lock<std::mutex> lock() { return std::unique_lock(sound_lock); }
void attach(const uint8_t*, const uint8_t*, const CdAudio*) {}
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
    return passed ? 0 : 1;
}
