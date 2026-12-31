// For the tests of a build without the host layer (QILIN_HOST off), which has no data folder: a console with no flash
// memory and no saves to finish, where dreamcast/src/flash.cpp and save_history.cpp aren't built.
#include "flash.hpp"
#include "save_history.hpp"

namespace dreamcast {

namespace flash {
bool info(uint32_t, uint32_t&, uint32_t&) { return false; }
int32_t read(uint32_t, uint32_t, uint32_t) { return -1; }
int32_t write(uint32_t, uint32_t, uint32_t) { return -1; }
int32_t erase(uint32_t) { return -1; }
}  // namespace flash

bool finish_saves() { return true; }

}  // namespace dreamcast
