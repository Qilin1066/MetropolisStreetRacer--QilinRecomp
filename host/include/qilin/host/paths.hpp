// Where this port keeps what it writes (saves, settings, the pipeline cache).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <filesystem>

namespace qilin::host {

// The game's data folder, QILIN_SAVE_DIR if set, created if missing.
// Otherwise qilin/<the game> in the platform's per-user application data
// (Windows: %LOCALAPPDATA%; macOS: ~/Library/Application Support; iPadOS and
// iOS: the app's Documents, which the Files app shows; elsewhere
// $XDG_DATA_HOME or ~/.local/share). On Windows, data/<the game> beside the
// download instead where its launcher's kit says data_folder = beside, and
// beside the program outside a kit where the build defines QILIN_DATA_BESIDE.
std::filesystem::path user_folder();

}  // namespace qilin::host
