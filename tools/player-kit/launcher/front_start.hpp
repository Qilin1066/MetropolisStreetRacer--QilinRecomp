// How this launcher was started and what came of it: the data folder a frontend (Quiver Launcher, Recomp
// Launcher) gives, whether anybody reads what is said on standard error, the discs lying beside the game,
// and launcher.log, which has a line for every start, press and refusal.
#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "kit.hpp"

namespace qilin::launcher {

// The data folder a frontend gives: `--data=<folder>`, else RECOMPLAUNCHER_DATA. On a Mac an app is started with
// `open`, and the option gets there for certain. Empty: none was given, or it is no whole path (a frontend that
// doesn't fill in `{data}` passes it as it is).
std::filesystem::path given_data_folder(std::string_view option, std::string_view variable);
// The value of the last `--data=` among the arguments ("" without one).
std::string_view data_option(int argc, const char* const* argv);

// Whether a game was set up in this data folder: it remembers a disc (each game of several in a folder of its own).
bool set_up_in(const std::filesystem::path& data);
// The frontend's data folder beside the download (`recompdata`, in the folder with the .app on a Mac), if a game
// was set up in it. Empty: there is none.
std::filesystem::path frontend_data_beside(const std::filesystem::path& top);

// The download's games for the window. The player's usual data folder, as long as a game is set up there; else the
// one the frontend gave (`given`) or left beside the download, so that a game the frontend set up isn't asked for
// and built a second time. `given_first`: `given`, whatever the usual folder holds (a frontend's Play that led here).
std::expected<std::vector<Kit>, std::string> load_window_kits(const std::filesystem::path& launcher, const std::filesystem::path& given, bool given_first);

// Nobody reads standard error: it is closed, or the null device (an app macOS's `open` starts, a program a desktop
// starts). A refusal said there only is a button that does nothing.
bool nobody_listens();

// The disc images the download reads that lie beside it, in it or in its data folder, for a player who put the disc
// "in the folder": at most `most`, looked for for a moment only. `home`: the player's own folder.
std::vector<std::filesystem::path> discs_nearby(const std::vector<Kit>& kits, const std::filesystem::path& home, std::size_t most = 4);
// macOS asks the player before a program may look into these: Downloads, Desktop, Documents, and other drives.
bool macos_asks_first(const std::filesystem::path& folder, const std::filesystem::path& home);

// check_apple_tools' words where there is no window, and so no installer's button and no "Check again".
std::string apple_words_without_window(std::string message);

// launcher.log in `folder` from now on, with the lines logged before it was known. Kept small: the oldest go.
void keep_start_log(const std::filesystem::path& folder);
// A line with the time. The player's own folder's name is left out of it. Any thread.
void log_line(std::string text);

}  // namespace qilin::launcher
