# MetropolisStreetRacer--QilinRecomp

**Plays on Windows, macOS, Linux and iPad / iPhone (iOS).** The Mac download installs it on your iPad or iPhone.

A static recompilation of **Metropolis Street Racer** (Bizarre Creations / Sega, Dreamcast, 2000) into portable C++23 with a Vulkan 1.3 renderer, for 64-bit Windows, Linux and macOS on x86-64 or ARM64. Any GPU with a Vulkan 1.3 driver is in scope, down to the Raspberry Pi 4 (Mesa 24.3+). Macs run it through MoltenVK: the macOS download needs macOS 14.5 (Sonoma) or later, for the Command Line Tools of Xcode 16 that build the game on the player's Mac.

> **No game data is included, and none ever will be.** You need your own copy of the game: the North American disc (`MK-51012`, `V1.010`), as a Redump-style `.cue` with its `.bin` tracks, a `.gdi` or a `.chd`. The tools read the disc image, or its extracted files, from a path you give them.

## Your disc

**Expanded disc inputs.** Multiple CUE tracks can share a single BIN file. The USA release in the table is pinned. European and Japanese editions are built as experimental builds (*Other versions*, below).

**Supported release:** Metropolis Street Racer (USA), the North American disc, product `MK-51012`, version 1.010 (the recompiler's known build, `msr/recomp/known_builds.cpp`).

**RetroAchievements on Windows:** Press F1 and open the RetroAchievements tab to sign in. This enables Casual mode for the USA Rev A disc and shows progress and unlocks from the [existing Dreamcast set](https://retroachievements.org/game/343). Sign-in lasts for the current game session, unless you tick "Stay signed in on this computer": the service's token (never your password) is then kept in `retroachievements.bin` in the data folder, encrypted for your Windows account, until you sign out. Neither goes into the settings file. Playing without signing in keeps the game offline.

**Files:** a GD-ROM `.cue` with its `.bin` files beside it, a `.gdi` with its track files beside it, or a `.chd` on its own. CUE tracks can share a single BIN file. The download reads them where they are: nothing else is needed, and nothing is uploaded. Other kinds are refused: a `.cdi`, an `.iso`, or a `.zip`/`.7z` of the dump (unpack it first).

**Make one from your own console:** dump your own GD-ROM as a Redump-style dump (a `.cue` and one `.bin` per track); this repository has no dumping guide of its own.

**Check your dump:** the launcher checks it as soon as you choose it, or run `qilin identify <disc.cue> --json` (exit 0 the right disc, or another release of the game, an experimental build; 3 another disc; 2 unreadable). It hashes the game's program on the disc, `MSR.BIN`, whose SHA-256 must be `7780f031bc7124dd68e2b411daf5e6fb636589ab4ea9b36427531d95517d9888`. The right disc: "This is Metropolis Street Racer (USA), MK-51012 version 1.010: the right disc." Another game's disc: "This disc isn't a version this download knows…", naming what the disc says it is (product, version, region, kind of file) and what is needed.

A reissue that names the game in IP.BIN can use a known build if IP.BIN points to a renamed, byte-identical copy of `MSR.BIN`. The launcher stages it under the usual filename for recompilation.

The boot filename in `IP.BIN` can use a different case or include an ISO version suffix such as `;1`. The launcher still checks the executable against the build it uses.

**Other versions:** another region's or version's disc of the game (the European one, or Japan's), whose bootstrap (IP.BIN) names it, is taken as an *experimental* build: identify answers exit 0, "a release of the game this port has no description of, so it is built as an experimental build", with its title, product, version, `MSR.BIN`'s and IP.BIN's SHA-256 (also on standard error), and the launcher builds it with `qilin lift --unchecked`. What the port adds (widescreen, higher frame rates, faster drawing and loading, the computer's time zone, the launcher's hand-back, the console's language and sound settings) is looked for in its program: each of the North American program's functions involved is known by a signature of what it does (`msr/recomp/signatures.hpp`), wherever it lies there. A part whose places aren't all found is left out, and `msr.log` names it ("goes without"). Its languages are those of its region: choose one on the menu's Game page. When it stops, its message names the disc and its hashes: please [open an issue](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues) with it, so the release can be added. Saves are the game's, not the region's: one memory card (`memory_card_a1.bin`) in the one data folder (`msr`), whichever disc the game was built from.

## Features

### Picture

- **Higher resolution** — 1 to 8 times the Dreamcast's 640 by 480, or chosen to match the screen
- **Anti-aliasing** — MSAA at 2x, 4x or 8x and SMAA, on their own or together
- **AMD FSR 1** — upscaling with adjustable sharpening where the picture is shown larger than it is drawn
- **Anisotropic filtering** — 2x to 16x, for sharper roads and walls at a slant
- **Texture packs** — replacement PNGs at any size; the game's own textures can be saved out to make one
- **A CRT look** — raster lines and phosphor stripes, each adjustable

### Performance

- **High frame rates** — races at 60, 120, 144, 165 or 240 frames a second (any rate up to 1000), the display's own or unlimited, instead of the console's 30; the cars' physics still runs at the original's step, so lap times are the same
- **Low latency** — vsync with at most one picture waiting, or vsync off; even frames on 144 Hz-class displays (120 Hz in full screen) and G-Sync, FreeSync and VRR support

### Play

- **Controller and keyboard** — any gamepad, with the Jump Pack as rumble and its strength adjustable; every control rebindable in the game
- **Settings menu in the game** — F1, Esc or Back + Start; F12 saves a screenshot
- **Save history** — a copy of the memory card is kept before each save, and the menu puts an earlier one back
- **Windows, Linux and macOS** — on x86-64 and ARM64 (a Raspberry Pi 4 or 5 included), with a launcher that builds the game from your disc; and the iPad, built and installed from the Mac
- **Bug reports in one key** — F9 captures the next pictures, the log and the settings into one file

In F1, tick **Original** to compare the original picture with your current display settings. Untick it to restore your settings.

## Status

The game boots through its title cards to the title screen and the attract demo, and from there through a new game, player details and a memory-card save to the first race (San Francisco, Fisherman's Wharf), which runs at a steady 30 frames a second, as on the console, or at a higher rate (60, 144, the display's or unlimited: `frame_rate` in the settings menu's Display page) with the cars' physics still the original's, and drives. No whole lap has been played yet.

| Part | State |
|---|---|
| Disc reader (Redump CUE + BIN, GDI, CHD; ISO 9660), IP.BIN and boot-file loader | ✅ every raw sector's address checked; the launcher and the game recognised by SHA-256 |
| SH-4 decoder (all 209 forms of the SH7091) | ✅ 0 unexplained differences with GNU binutils over all 65,536 words and every word of the game |
| Function discovery and control flow | ✅ 5,314 functions, 25 jump tables, 99.9% of bytes accounted for (760 unknown) |
| Floating-point mode analysis | ✅ 1,497 of 1,507 functions proven; the other 10 read the mode at run time |
| Lifter (SH-4 → C++) | ✅ every function; the generated code builds warning-free under GCC 14, Clang 19 and MSVC 19.44 |
| Differential test against QEMU's SH-4 | 🔨 0 failures; 5,241 of 5,252 functions conclusive in the v0.9.0 run (`docs/recompiler-core.md`) |
| Sound | 🔨 the game's sound driver (`MANATEE.DRV`) is lifted from ARM7 to C++ and runs on its own thread (`docs/sound.md`) |
| Runtime: start-up, guest threads, interrupts, GD-ROM, memory card, clock, launcher replaced natively | ✅ enough for the menus and the first race (`docs/runtime.md`) |
| Graphics | ✅ the menus, the attract demo and the race are drawn; widescreen races and attract demo to 21:9 and beyond (the HUD's corner pieces at the screen's corners), the menus 4:3 (`docs/runtime.md`, "Widescreen") |
| Intro movie (Sofdec, through pl_mpeg and an ADX decoder) | 🔨 written (`msr/src/movie.cpp`, `adx.cpp`) |

**F1 > Graphics > Draw distance** extends the 3D camera's visibility range from the original up to 16x. The setting is saved in `msr.ini`.

## Playing

Each release has a download for Windows, Linux (x86-64, and ARM64 for a Raspberry Pi 4 or 5 on the 64-bit Raspberry Pi OS) and macOS (Apple silicon and Intel) on the [Releases](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/releases) page: `MetropolisStreetRacer--QilinRecomp-X.Y.Z-windows-x64.zip`, `-linux-x86_64.tar.gz`, `-linux-arm64.tar.gz` and `-macos.dmg`. None of them holds anything from the game.

1. Unzip it (on a Mac, open the disk image and drag the app onto Applications), then double-click **Play Metropolis Street Racer**.
2. Choose your disc: its `.cue` (with the `.bin` tracks beside it), its `.gdi` or its `.chd`, or drag it onto the window. The window says at once whether it is the right disc (`qilin identify`).
3. The first start builds the game from it, once: the recompiler takes the game's program (`MSR.BIN`) and its sound driver (`SOUND/MANATEE.DRV`) from the image, lifts both to C++, and the bundled compiler (LLVM-MinGW on Windows, zig on Linux; Apple's own on a Mac, which the app offers to install) builds it with the prebuilt rest of the port. A few minutes on a desktop PC; much longer on a Raspberry Pi.
4. Click **Play**. The game reads the rest of the disc from the image itself: nothing else is copied.

On a Mac with Xcode, the app can also build the game for an iPad and install it there (**Play on iPad**, with your Apple ID; it copies the disc image across), as Toy Commander--QilinRecomp's does: `docs/platforms.md`.

The download's `README.txt` has the details: what each system needs (Vulkan 1.3 above all), where the logs, saves and settings go, updates, and the first-start warnings Windows and macOS show for unsigned programs. The downloads are built by `.github/workflows/player-kit*.yml` (`tools/player-kit/`, the launcher shared with Toy Commander--QilinRecomp).

Something doesn't work? [docs/troubleshooting.md](docs/troubleshooting.md) says what helps.

### Android

Each release also has `MetropolisStreetRacer--QilinRecomp-X.Y.Z-android.apk`, for a 64-bit ARM phone or tablet with Android 13 or later and a Vulkan 1.3 driver. It builds the game on the device itself; no PC is needed.

1. Download the APK on the device and open it (allow your browser or file manager to install apps when Android asks). If you installed an earlier preview APK, uninstall it first: the release APK is signed with the project's own key, which is the same for every release, so later updates install over it.
2. Open **Metropolis Street Racer** and choose your disc: **Choose game (CHD file)** for a `.chd`, or **Choose a GDI or CUE folder** for a folder holding the `.gdi` or `.cue` and its track files. It's copied into the app (only the sheet and the tracks it names), so the device needs room for the image, and more for the build. Changing to another disc keeps the current copy until the new one is complete, unless there's only room for one.
3. Tap **Build game** and keep the app on screen until it says **Ready to play** (the screen stays on meanwhile): the app recompiles and compiles the game on the device, which takes a while. Then **Play**. Play with a game controller or a keyboard; without a controller, touch the screen and the Dreamcast controller is drawn on it (its size and a left-handed layout are in the settings menu, which the cog at the top opens).

**Back up saves** writes your saves and settings to a zip where you choose, and **Restore saves** reads it back: Android deletes them with the app when it is uninstalled.

If something goes wrong, **Save troubleshooting log** saves the game's logs and the build's in one file to send with a report.

The APK is built by `.github/workflows/android-apk.yml` (`tools/player-kit/build-android-apk.sh`, the app in `tools/player-kit/android/`, whose Java `tools/player-kit/android/check-java.sh` checks without a device), which also runs the app's on-device toolchain check in an x86_64 Android emulator before each release (a self-test build of the app for that emulator, with x86_64 tools: the ARM64 APK's own compiler isn't run there).

### Building it yourself

Unpack the image so the `.cue` (or `.gdi`) and its tracks are in one folder, or use the `.chd`, then:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel --target qilin
build/qilin extract path/to/game.cue --out disc            # IP.BIN, every file of the disc, and disc.json
build/qilin lift    disc/MSR.BIN --out gen                 # the game, lifted to C++
build/qilin armlift disc/SOUND/MANATEE.DRV --out gen       # the sound driver, lifted beside it
cmake -S . -B build-game -DCMAKE_BUILD_TYPE=Release -DQILIN_GEN_DIR=$PWD/gen
cmake --build build-game -j2 --target msr                  # the lifted code is large: -j2 on small machines
build-game/msr path/to/game.cue                            # or the extracted folder, with disc.json beside or in it
```

`disc/` and `gen/` are derived from the game: never commit or share them. With Visual Studio, add `--config Release`; the programs land in `build\Release\` and `build-game\Release\`. On Linux, SDL3 needs the X11 and Wayland development packages listed in `.github/workflows/ci.yml`.

### Controls and settings

A controller, or the keyboard, is the pad on port A. Keys: Z X A S for A B X Y, Return for Start, I J K L for the d-pad, arrows for the stick, Q and W for the triggers; all can be rebound.

- **F1** or **Esc** (controller: Back + Start): settings. **F3**: frame times. **F12**: save a screenshot. **F9**: capture the next frames for a bug report (with the log and the settings, one `.tar` in `captures` in the data folder: send it). **F11** or **Alt+Enter**: full screen.
- The menu sets resolution, the aspect ratio (wider than 4:3, races and the attract demo show more of the world, with the HUD's corner pieces at the screen's corners; the menus stay 4:3), the frame rate in races (`original` 30, a number up to 1000, the display's refresh or unlimited, with the cars' physics kept at the original's step), anisotropic filtering, MSAA, SMAA, FSR 1, texture packs, low latency, the sound device and the console's language and sound mode (this USA disc's text is English whatever the language).
- `msr.ini`, the memory card, flash memory, F9's captures and the log (`msr.log`, and `msr.old.log` the run before) live in `%LOCALAPPDATA%\qilin\msr`, `~/Library/Application Support/qilin/msr` or `$XDG_DATA_HOME/qilin/msr` (default `~/.local/share/qilin/msr`); `MSR_SAVE_DIR` overrides, and `QILIN_SAVE_DIR` when `MSR_SAVE_DIR` isn't set.
- The game's own Clock Settings and Time Zone Select screens come up at every start: its races follow the time of day. Both start at the computer's own time and time zone; a time you set there is kept for the next starts (`clock.txt` and `time_zone.txt` in the data folder: delete them for the computer's time again).
- Saves from elsewhere: put a `.vms` with its `.vmi`, or a `.dci`, into `import-saves` in the data folder. They go on the memory card at the next start.

Test runs: `QILIN_HEADLESS=1`, `QILIN_SHOT=<folder>,<every>[,<from>-<to>]` (PPM screenshots), `QILIN_PRESS` (scripted presses) and `QILIN_DUMP` (RAM dumps); syntax and a script to the first race in `docs/runtime.md`.

## Building

The whole project (recompiler, runtime and generated code) is C++23. You need CMake 3.25 or later and one of:

| Compiler | Minimum | Notes |
|---|---|---|
| GCC | 14 | Debian 13 / Raspberry Pi OS (Trixie) and Ubuntu 24.04 (`g++-14`) have it |
| Clang | 19 | Older Clang can't use libstdc++'s `std::expected` |
| Apple Clang | Xcode 16 | |
| MSVC | Visual Studio 2022 17.10 | |

CMake stops if the compiler is too old or the target 32-bit. The libraries are fetched at configure time, pinned (`THIRD_PARTY.md`).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQILIN_WERROR=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The tests need no game files (graphical ones: `xvfb-run -a env QILIN_REQUIRE_GRAPHICS=1 ctest ...`). CI builds and tests on Linux x64 (GCC 14, Clang 19), Linux ARM64, macOS ARM64 and x64 and Windows x64 with warnings as errors, runs both decoder checks and `tools/build_shaders.py --check`, and uploads `qilin.exe` as the `qilin-windows-x64` artifact.

## Using it

```sh
build/qilin disc     path/to/game.cue [--json disc.json]        # tracks, IP.BIN's fields, the file list
build/qilin extract  path/to/game.cue --out disc                # IP.BIN, disc.json, and every file of the disc
build/qilin info     disc/MSR.BIN [--ip disc/IP.BIN] [--json info.json]   # SHA-256, supported build, load address
build/qilin profile  disc/MSR.BIN                               # instruction profile of a program
build/qilin insns    disc/MSR.BIN [-o listing.txt]              # every word of a program, decoded
build/qilin cfg      disc/MSR.BIN [--json cfg.json]             # function discovery and control flow, summary
build/qilin coverage disc/MSR.BIN [--list]                      # every byte classified (exit 3 if any unknown)
build/qilin suspects disc/MSR.BIN                               # functions with problems, for review
build/qilin fpmode   disc/MSR.BIN [--list]                      # floating-point mode proof (exit 3 if anything is unproven)
build/qilin trial    disc/MSR.BIN --base 0x8c0664cc             # why an address would or wouldn't be a function
build/qilin hardware disc/MSR.BIN [--list]                      # device addresses the code names, by function
build/qilin lift     disc/MSR.BIN --out gen                     # every function, to C++
build/qilin disasm   words.bin [--base 0x8c010000]              # a file of little-endian SH-4 words, decoded
build/qilin armdis   disc/SOUND/MANATEE.DRV                     # the sound driver (ARM7DI), decoded
build/qilin armlift  disc/SOUND/MANATEE.DRV --out gen           # the sound driver, to C++
```

`MSR.BIN` is the game and `1ST_READ.BIN` the launcher; the SH-4 commands take either. Only `MSR.BIN` is lifted: the launcher is replaced natively.

### Differential test

```sh
build/qilin lift disc/MSR.BIN --out gen
build/qilin armlift disc/SOUND/MANATEE.DRV --out gen
cmake -S . -B build-dt -DCMAKE_BUILD_TYPE=Release -DQILIN_GEN_DIR=$PWD/gen
cmake --build build-dt --parallel --target qilin_difftest
python3 tools/difftest/difftest.py --harness build-dt/qilin_difftest --bin disc/MSR.BIN --gen gen [--trials 3] [--only 8c0100a0]
```

Proves each lifted function matches the original: both run from the same random state, and every register (floating point included) and all of RAM must agree. The original runs under `qemu-system-sh4` (`apt install qemu-system-misc`) through its debugger port. A full run takes about 55 minutes.

### Decoder checks

```sh
python3 tools/check/verify_decoder.py --qilin build/qilin --sweep              # all 65,536 words (CI runs this)
python3 tools/check/verify_decoder.py --qilin build/qilin --bin disc/MSR.BIN   # every word of the game
python3 tools/check/verify_arm.py --qilin build/qilin --random 300000          # the ARM decoder (CI runs this)
```

Prove the decoders agree with GNU objdump: mnemonic and every operand, and a word valid for both or neither. Needs `binutils-sh4-linux-gnu` (or `sh-elf-objdump` with `OBJDUMP` set) and `binutils-arm-none-eabi`. The one reviewed SH-4 difference (SH-4A loads of SGR) is counted; anything else fails.

## Layout

| Path | What |
|---|---|
| `recomp/src/` | Recompiler: `gdrom` (disc images), `bootfile` (IP.BIN, the boot file, known builds), `decoder` (SH-4), `cfg` (function discovery, control flow, floating-point mode), `lifter` (SH-4 → C++), `arm/` (the sound CPU's decoder and lifter), `report` (JSON), `main` (the `qilin` CLI) |
| `recomp/runtime/` | What lifted code runs on: register context, guest memory, the bus, function dispatch, guest threads (fibers) |
| `recomp/tests/` | Unit tests on a synthetic disc image and synthetic programs |
| `dreamcast/` | The Dreamcast hardware: PowerVR2 and the Vulkan renderer, sound chip, Maple bus, timers, interrupts, flash, settings and menu, the program's log and crash reports, with tests (the same files in every Dreamcast port: `docs/shared-code.md`) |
| `host/` | The SDL3 window, Vulkan, audio and pads, SMAA and FSR 1, with tests (shared too) |
| `msr/src/` | The `msr` program and this game's own port: launcher replacement, intro movie, console settings, frame rate |
| `shinobi/` | The console below the lifted Shinobi library, shared with 18 Wheeler--QilinRecomp: SH-4 control registers, boot ROM calls, disc drive, clock, sound CPU, ROM font, with tests |
| `tools/player-kit/` | The downloads: the players' launcher (`launcher/`, Toy Commander--QilinRecomp's, copied unchanged), the packaging scripts, their checks and the README templates |
| `tools/check/` | The SH-4 and ARM decoder checks against GNU objdump (`verify_decoder.py`, `verify_arm.py`), and the sanitizer job's leak suppressions (`lsan.supp`) |
| `tools/difftest/` | The differential test: lifted code against the original under QEMU |
| `tools/shared/` | The list of the files shared with the other Dreamcast ports, their record and `sync.py`, which copies and checks them (`docs/shared-code.md`) |
| `tools/` | Shader, SMAA, FSR and ROM-font generators (`build_shaders.py`, `smaa_spirv.sh`, `fsr_spirv.sh`, `make_romfont.py`) |
| `docs/` | Roadmap and design targets, disc and boot analysis, recompiler core, runtime, sound, prior art |

## Versions and changes

Releases are tagged `vX.Y.Z` on GitHub, and every release is recorded in [`CHANGELOG.md`](CHANGELOG.md). The version lives in one place, `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it. A minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays the whole game.

## Licence

All rights reserved. No licence is granted for this project's own code or documentation: nobody may use, copy, change or distribute it without the owner's explicit written permission ([LICENSE](LICENSE)). Previously released versions remain subject to the licenses under which they were distributed. Third-party libraries (zlib, MIT, Apache-2.0) and the GNU Unifont glyphs standing in for the boot ROM's font are listed with their licences in [`THIRD_PARTY.md`](THIRD_PARTY.md).

The game itself is Sega's and Bizarre Creations' and is not covered by anything here: you need your own copy, and nothing built from it may be shared.

## Design targets

- **Efficiency and reliability come first**, with a Raspberry Pi 4-class board as the reference; failures are loud, never quiet.
- **Static recompilation, SH-4 → C++, compiled ahead of time.** No interpreter, no JIT, no emulator. Hand-written C++ can override any lifted function. The sound driver is recompiled too, ARM7 → C++.
- **Vulkan 1.3 only**, on a baseline the Pi 4's driver offers, so one render path runs everywhere.
- **The hardware-facing code is replaced natively**: boot ROM, system layer, GD-ROM, graphics, sound output, controllers, memory cards and the launcher. The C runtime and software libraries are lifted with the game.
- **Ground truth is Flycast** running the original game; the differential test uses QEMU's SH-4.
- **Display enhancements** can be compared with the console picture through the **Original** checkbox. Widescreen (to 21:9 and beyond) and race frame rates above the console's 30 are there, with the cars' physics kept at the original's step.

See [`docs/`](docs/) for the roadmap and the analysis notes. Before changing anything, read [docs/shared-lessons.md](docs/shared-lessons.md): how faults are found, how improvements are judged, and what each fault taught, for all 18 sister ports.
