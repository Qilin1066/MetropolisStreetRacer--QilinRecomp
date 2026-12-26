# Metropolis Street Racer — Recomp Roadmap & Design Targets

**Guiding principle: efficiency and reliability come first.** Every design choice is judged on whether it makes the game cheaper to run on low-end hardware and whether it fails loudly and predictably instead of silently misbehaving.

The requirements and scope are the same as GBTGhoulies--QilinRecomp's (Grabbed by the Ghoulies) and RhythmHeavenFever--QilinRecomp's. Where the Dreamcast differs from the Xbox and the Wii, this document says how the same rule applies. Anything marked *to confirm* is a starting position that the analysis of the real disc must prove or replace; nothing here is assumed silently.

## Targets
- **Game:** *Metropolis Street Racer* (Bizarre Creations, Sega, 2000–2001), the North American Dreamcast release: `MK-51012`, `V1.010`, dated 2000-11-30. The disc holds two programs that matter, a launcher (`1ST_READ.BIN`) and the game (`MSR.BIN`), each recognised by its SHA-256 (`disc-and-boot-analysis.md`). The web browser on the disc is out of scope. The three European pressings are other binaries and out of scope for now.
- **Platforms:** 64-bit Windows, Linux and macOS (Intel and Apple Silicon), on x86-64 or ARM64, with Vulkan. See *Hardware scope* below.
- **Language:** **C++23** throughout (recompiler, generated code and runtime). Minimum compilers: GCC 14, Clang 19, Xcode 16, Visual Studio 2022 17.10.
- **Graphics API:** **Vulkan 1.3, and only Vulkan.** We require the 1.3 core API, and only the optional features and limits that Mesa's v3dv driver on a Pi 4 provides, so one render path works everywhere (MoltenVK on macOS). See *Vulkan baseline* below.
- **Reference:** Flycast running the original game is ground truth for behaviour, visuals and audio; a real console where one is to hand. Flycast is GPL: it is a reference to run and compare against, and none of its code is copied (see `prior-art.md`).
- **Enhancement example target:** 3440×1440 (21:9) at 144 Hz.

## Architecture
- **Game code:** static recompilation, SH-4 → **generated C++**, compiled AOT by clang/GCC/MSVC for each target. No interpreter, no JIT, and no emulator underneath. Hand-written C++ replaces lifted functions over time (hot paths, bugs, enhancement hooks) through a function override table.
- **Decoder:** **our own, table-driven** (`recomp/src/decoder.*`, done in v0.1.0). SH-4's encoding is fixed-width and tiny: 16-bit words, 209 instruction forms. It is **verified against GNU binutils on all 65,536 words**, at both PC alignments, in CI; with 16-bit instructions that is the whole encoding space, not a sample. Words that aren't SH7091 instructions decode as invalid.
- **Code and data are mixed.** The boot file is a flat image with no section table, and SH-4 code keeps its constants in literal pools between and inside functions. Function discovery therefore decides what is code: recursive descent from the entry point and every proven code pointer, with each literal a `mov.w`/`mov.l @(disp,PC)` or `mova` reads marked as data. `qilin coverage` must account for every byte (code, literal, table, padding, data or unknown) before anything is lifted.
- **Delay slots:** a delayed branch and the instruction after it are lifted as one unit: the slot instruction runs, then the branch takes effect, with the branch's own operands read first where the slot changes them. A branch into a delay slot, or an instruction in a slot that raises an illegal slot exception on the console, is a build error.
- **Floating-point modes:** the meaning of a floating-point instruction depends on FPSCR's PR bit (single or double precision) and SZ bit (`fmov` of 32 or 64 bits), and `frchg` swaps the register banks. The analysis tracks these bits through each function (`lds`/`lds.l` to FPSCR, `fschg`, `frchg`) and across calls. A function whose mode can't be proven doesn't lift; there is no run-time mode check as a fallback. Every function is taken to be entered in the program's mode and is checked to call and return in it, so the proof is by induction over the whole program (`recompiler-core.md`).
- **Floating-point results:** native `float`/`double`, bit-exact, with `-ffp-contract=off` so the host compiler fuses nothing by itself. As the game runs the FPU (v0.7.0): round to nearest, denormals flushed, the default NaN; FPSCR's flag and cause bits aren't kept, because nothing reads them back for a decision and keeping them would cost a check per operation; a load of FPSCR asking for anything else stops. Whether `fmac` rounds once or twice, and what the approximate instructions (`fsca`, `fsrra`, `fipr`, `ftrv`) return, is defined by the console: each is reproduced from a reference model, proven by the differential test, and the same on every host.
- **Symbol naming:** *to confirm.* No decompilation of this game is known (`prior-art.md`). Sega's libraries are named by signature where a permissively licensed source of names exists; game functions are `fn_<address>` until analysis names them.
- **Register model:** guest registers held in host locals inside each lifted function and synced to a context struct only at call/indirect boundaries: R0–R15, the T bit kept apart from SR, MACH/MACL, PR, GBR, FPUL, FPSCR, and the two banks of sixteen floating-point registers. No global or thread-local register variables (that model blocks host register allocation).
- **Calling conventions:** the SH-4 C convention (arguments in R4–R7 and FR4–FR11, results in R0 and FR0, R8–R14 and FR12–FR15 preserved). Lifted code still keeps full register state across calls; ABI recovery only where hand-written C++ replaces a function.
- **Fail loudly:** an undecodable or unsupported instruction is a build error, never a comment; an unknown indirect-call target at runtime traps with its address logged.
- **Control flow:** recursive-descent CFG with resolved jump tables (the compiler's `mova`/`mov.w @(r0,rN)`/`braf` and `jmp @rN` table patterns), sized by analysis. Indirect calls (`jsr @rN` through function pointers) dispatch through a generated sorted function table; an unknown target traps with the address logged (never silently continues), and the address is added as a seed.
- **Endianness:** the Dreamcast runs its SH-4 little-endian, as every host is. Loads and stores need no byte swapping.
- **Lifter efficiency:** the T bit is computed only where it is read; flat memory (4 GB host reservation, `base + addr`, no bounds checks).
- **Memory map and mirrors:** the game sees 16 MiB of RAM at `0x8C000000`, with the same memory at the uncached and user-space views of the SH-4's address space (`0xAC000000`, `0x0C000000`), plus video RAM, sound RAM and hardware registers. Because the hardware-facing libraries are replaced, during bring-up any access to a mirror or a hardware register traps, so we learn exactly which ones lifted code uses. Only those get aliased mappings (file mapping / memfd / Windows placeholder views) or native handling. Known case: the store queues (see *Graphics*).
- **Exceptions and interrupts:** the game's interrupt and exception handlers (reached through VBR) are part of the system layer that is replaced. Lifted code never runs in an interrupt; the runtime calls the game's callbacks (vertical blank, end of render, sound, peripherals) at the points the console would.
- **System software (the Dreamcast's "kernel and XDK"):** there is no kernel. The game links Sega's libraries and drives the hardware directly, with a handful of calls into the boot ROM (GD-ROM, flash memory, the ROM font) through vectors in low RAM. ✅ Confirmed from the disc (v0.3.0): this game uses Sega's own libraries (Shinobi 1.68, Kamui 2, CRI's ADX and Sofdec), not Windows CE. The hardware-facing libraries are **replaced natively at their API**, not recompiled: the system and interrupt layer, the GD-ROM file system (files over the extracted disc), the graphics library (Vulkan), the sound library (native mixer), the Maple bus (controllers, memory cards, vibration), flash settings and the real-time clock. Libraries whose exact behaviour matters more than native speed are **lifted** with the game: the C runtime, maths and any pure-software middleware. This is the starting boundary; analysis confirms it library by library, as Ghoulies moved the CRT and XAPI to the lifted side. Hot, simple lifted functions can still get native versions, each checked against the lifted original.
- **Graphics:** API-level translation of Sega's graphics library to Vulkan, not PowerVR2 emulation. **Plus a decoder for the Tile Accelerator's parameter stream**, for whatever game code writes to it directly through the SH-4's store queues (`pref` flushes a queue; the lifter turns a flush to the Tile Accelerator's address into a call). Polygons and their list types (opaque, punch-through, translucent, modifier volumes) become draws; unknown parameters stop the runtime. The PowerVR2 sorts translucent polygons per pixel when a scene asks it to: which lists and sort modes this game uses is measured in analysis, and how they are drawn on the v3dv feature set is decided and recorded here then. Texture formats (twiddled, VQ-compressed, paletted) are decoded on upload. Shading configurations are collected in analysis and converted to SPIR-V offline; prebuilt pipeline cache (no runtime compile stutter).
- **Audio:** the console's sound chip (AICA) has its own ARM7 processor running a driver the game uploads. The driver is not recompiled or emulated: the sound library is replaced at the API the game calls, over a native mixer (ADPCM and PCM voices) on SDL3. Streamed music and speech are decoded natively. *To confirm:* which sound library and stream formats the game uses.
- **Input and saves:** Maple bus devices → SDL3: gamepad (analogue stick and triggers), a wheel for the Race Controller, vibration for the Jump Pack, keyboard. Memory-card saves go to a file in the game's data folder, in the card's own format.
- **Clock:** the game reads the console's real-time clock (time of day in its cities follows it). The replacement returns the host's clock.
- **Online features:** the game's modem features have no service to talk to. The modem is reported absent, as on a console without one.
- **Threads:** audio mixing and Vulkan submission off the game thread.
- **The launcher is replaced natively** (decided 2026-11-21). The disc boots a launcher that plays the intro movie and then starts the game with a command line; the game hands back to it for the attract loop. Only the game (`MSR.BIN`) is lifted. The runtime plays the movie itself (skippable, scaled like everything else), starts the game with the arguments the launcher would have passed, and restarts it when the game asks for the launcher. It is the same rule as for the hardware-facing libraries: plumbing is replaced, the game's own code is lifted. It saves lifting and proving 2,676 functions and a runtime that swaps programs in one address space, and it gives the settings and enhancements menu a place to live before the game starts. What the replacement must reproduce, and what is still to confirm, is in `disc-and-boot-analysis.md`. A request from the game to start anything the replacement doesn't know stops the runtime.
- **Portability rules:** no inline asm or host intrinsics in the runtime; ARM64 Linux builds from day one.

## Hardware scope
**Supported: 64-bit hosts with a Vulkan 1.3 driver.** In practice that means:
- **Windows and Linux** on x86-64 or ARM64 with a Vulkan-capable GPU and driver;
- **macOS on Intel and Apple Silicon Macs**, through MoltenVK (Vulkan on top of Metal): any 64-bit Mac with a Metal GPU running macOS 10.15 (Catalina) or later: officially the 2012 and later Intel models, and every Apple Silicon Mac. MoltenVK has Vulkan 1.3 from v1.3.0, and its releases up to v1.4.1 still run on 10.15 (v1.4.2 raised the floor to 12), so Macs on 10.15–11 get one of those. The runtime (what players run) is built for macOS 10.15, and CI builds both architectures. It doesn't use `std::format`, which Apple's libc++ only has from macOS 13.3. The developer tools (`qilin`, the tests) use `std::format` and need macOS 13.3;
- **ARM boards** with Vulkan 1.3 drivers, e.g. Raspberry Pi 4 and newer (Mesa v3dv, Mesa 24.3 or later).

**Out of scope:** anything without Vulkan 1.3 (or, on Apple, a Vulkan translation layer that provides it), 32-bit hosts, and phones and tablets (Android; iPadOS and iOS only through a Mac, as `docs/platforms.md` describes: the macOS download builds the game for an iPad from the player's disc). That rules out the Raspberry Pi 1–3 and Zero (OpenGL ES 2 only), the first Intel Macs (32-bit Core Duo, 2006), and Macs without a Metal GPU or that can't run macOS 10.15. Because of this there is one renderer (Vulkan) and one memory model: the Dreamcast's 32-bit address space mapped flat into a 64-bit host's address space, with no windowing cost on memory accesses.

### Vulkan baseline: 1.3
The renderer targets **Vulkan 1.3** as its minimum API version, chosen for how widely it's supported:
- **Raspberry Pi 4 and 5:** Mesa's v3dv driver is Vulkan 1.3 conformant from Mesa 24.3.
- **macOS:** MoltenVK supports Vulkan 1.3 from v1.3.0, on Intel and Apple GPUs alike. Older Intel GPUs may lack some of the v3dv feature set; the start-up check names what's missing.
- **Windows and Linux:** current desktop GPU drivers (AMD, Intel, NVIDIA, Mesa) all ship 1.3.

1.3 makes several things core that would otherwise be extensions to probe for, and the renderer is designed around them:
- **Dynamic rendering:** no render pass or framebuffer objects. That suits render-to-texture and the PowerVR2's list-by-list rendering.
- **Synchronization2:** simpler, less error-prone barriers.
- **Extended dynamic state:** cull mode, depth test and write, compare op, topology and stencil can be set per draw. That cuts down how many pipelines the PowerVR2's per-polygon state needs, which matters for the prebuilt pipeline cache.
- **Timeline semaphores** (core since 1.2): CPU–GPU pacing for frame timing.
- **Others:** `maintenance4`, inline uniform blocks, and pipeline creation cache control.

1.3 core is the floor, but optional features and device limits aren't: v3dv is the reference for those. The renderer checks the features it uses at startup and fails with a clear message if one is missing, rather than taking a fallback path. Nothing beyond 1.3 core and the v3dv feature set is used without a decision recorded here. Vulkan 1.4 is out of scope for the baseline.

**Low-end reference:** a Raspberry Pi 4–class board is our reference for typical low-end hardware. It's what we measure efficiency against and test on. It is not a floor: anything with Vulkan 1.3 that's slower is fair game if the efficiency work gets us there. The Vulkan feature set we use is kept small (1.3 core, plus what v3dv on a Pi 4 supports) so the one render path runs on all of it.

## Settings, not platform branches
All enhancements live behind a settings file with presets, e.g.:
- *Low-end:* 1× resolution, no AF, no MSAA, original aspect and frame rate.
- *Desktop:* scaled resolution, 16× AF, MSAA, widescreen, high refresh rate.

All enhancements live in `msr.ini` with the same presets as the sister projects: `original`, `low-end`, `desktop`.

### The settings menu
The same menu as the other recomps, found on 2026-11-22. Its model is Punch-Out's `punchout/src/menu.cpp`, and the Dreamcast version is Toy Commander's `dreamcast/src/settings.*` and `menu.*`. It uses Dear ImGui, and the projects are kept in step.
- **Opening:** F1 or Esc; on a controller, Back + Start. It pauses the game and saves the settings on close. **Close** and **Quit the game** sit top right.
- **Controls:** the controllers found, rumble, and every button of the Dreamcast controller, set by pressing it (kept in `[controls]`), with a way back to the defaults.
- **Display:**
  - the window: full screen with F11 or Alt+Enter, and which display;
  - the picture: whole multiples, fit or fill the window; plain or CRT television with scanlines and phosphor stripes; smooth;
  - vsync, low latency (with vsync, at most one frame waiting), and frame times (F3);
  - refresh rate: full screen at a multiple of 60 Hz, or variable refresh;
  - "look at the picture": the menu hidden while held.
- **Game:**
  - the enhancements: internal resolution, AF, MSAA, SMAA, AMD FSR 1 with its sharpness, texture packs and texture dumps, the frame rate (any from 31 to 1000, the display's or unlimited, the physics at the game's own rate: `runtime.md`, "Frame rate"); widescreen to 21:9 as its roadmap step arrives;
  - the graphics device;
  - the console's own settings (language, sound mode), read the next time the game starts;
  - sound: volume, muting when another window has the keyboard, and the playback device;
  - about.
- **Conventions around it:**
  - the window is named after the game and opens at the largest whole multiple of 640×480 that fits;
  - every gamepad is opened and their buttons added up;
  - the data folder is `<per-user data>/qilin/msr`.

The menu arrives with the playable build (step 5), as in the sister projects. The enhancements behind it are steps 6 to 8.

### The Dreamcast layer from Toy Commander
Toy Commander--QilinRecomp (same owner) already has what a Dreamcast port needs under the game, with no guest addresses in it:
- `dreamcast/src/`:
  - hardware: the PowerVR2 and tile accelerator, the timer unit, guest time, interrupts, sound RAM and the sound chip, the Maple bus (controller, memory card, Jump Pack), flash memory;
  - the Vulkan renderer;
  - the settings and the menu;
  - the save history;
  - `game.hpp`, what each game's program supplies.
- `host/`: the window, Vulkan, audio, pads, paths and frame times, on SDL3. It is shared by all the recomps.

This runtime takes those layers rather than writing new ones, and keeps them in step with Toy Commander's. What differs is above them: here the libraries' system code is lifted (`recompiler-core.md`) and interrupts must be delivered to it natively.

## Roadmap
1. **Analysis:** 🔨 in progress (`disc-and-boot-analysis.md`, `recompiler-core.md`). ✅ GD-ROM image reader (Redump CUE and GDI, raw and cooked sectors, the high-density area's ISO 9660 file system; every raw sector's own address checked against the track layout); ✅ IP.BIN's fields; ✅ boot-file loader; ✅ `qilin disc`, `extract`, `info`, `insns`, `disasm`, `profile`; ✅ SH-4 decoder, 209 forms, 0 unexplained disagreements with binutils on all 65,536 words; ✅ CI on six configurations, warnings as errors, plus the decoder sweep (v0.1.0); 🔨 function discovery and CFG: constant propagation for calls through the literal pool, delay slots, literals, the Hitachi compiler's jump tables with proven sizes, `qilin cfg`, `coverage`, `suspects`, tested on synthetic programs and on another game's boot file (v0.2.0). ✅ the disc read and recorded: build, both programs' hashes, the system layer (Sega's libraries, not Windows CE), the file list; the decoder cross-check on every word of both programs, 0 unexplained; function discovery run on both (the game: 5,209 functions, all 21 jump tables, 83% of bytes accounted for) (v0.3.0). ✅ the hand-over between launcher and game read from both programs, and the launcher's replacement decided. ✅ data runs, pointer tables in data, tail calls after PR is restored, dead bytes: 99.2% of the game's bytes accounted for, 5,247 functions (v0.4.0). ✅ the floating-point mode analysis: PR, SZ and FR proven at 66,433 of the game's 66,561 mode-dependent instructions, none in the wrong precision, nine functions left (v0.5.0). To do: confirm the hand-over's open points against the original running; identify each library; the 43 spans still unknown; the floating-point mode analysis; the hardware-access profile (store queues, Tile Accelerator, other registers, mirrors, boot ROM calls); asset, sound and video formats; the frame and audio timing model.
2. **Recompiler core (C++23):** 🔨 in progress (`recompiler-core.md`). ✅ slice 1, integer code (v0.6.0); ✅ the differential test against the original code under QEMU's SH-4 (Unicorn, which the sister projects use, has no SH-4) (v0.6.0); ✅ slice 2, floating point: 5,115 of the game's 5,247 functions lifted, the output warning-free under GCC and Clang (v0.7.0); the differential test over all of them, floating point included: 0 failures, 2,452 functions pass, 2,663 not yet conclusively tested (v0.7.0). To do: a reference for `fipr`/`ftrv`/`fsca`/`fsrra` and the 64-bit `fmov` order (Flycast or a console); raise the tested share. The plan: lifter slices (integer, loads and stores, branches with delay slots, calls and jump tables; then floating point with the mode analysis; then `fipr`/`ftrv`/`fsca`/`fsrra`); a differential test of every lifted function against the original code under a reference SH-4, whole call trees included, also under UBSan.
3. **Runtime skeleton:** `msr` (the game's program, `msr/src/main.cpp`) loads the game (`MSR.BIN`) into guest RAM, sets up the state the boot ROM, IP.BIN and the launcher leave (its argument block included), and runs start-up as the game's libraries run it; the native launcher (intro movie, starting and restarting the game); a replacement registry that stops on anything unregistered, naming it and its caller; the system, file-system, flash and clock replacements.
4. **Boot to first frame:** the graphics library on Vulkan, the first frame presented.
5. **Playable at original spec:** 640×480, 4:3, original frame rate; matches Flycast; tested on low-end reference hardware at every milestone.
6. **Resolution / AF / MSAA:** scaled render targets (decided per render-to-texture target), 2D half-pixel fixups, framebuffer readback handling. The enhancements menu.
7. **Widescreen 16:9 → 21:9:** Hor+ projection, wider culling, HUD re-anchored, pillarboxing where a scene can't widen.
8. **High refresh rate:** investigate the game's tick model first; it decides whether higher refresh rates need interpolation or just pacing.
9. **Extras:** texture replacement packs (hash on upload), etc.

## Later

Wanted, and what each takes. The shared parts (`host/`, `dreamcast/`) are done once, in Toy Commander, for the three Dreamcast ports:

- **A graphics card that is lost** (a driver update or reset): the game ends with the reason. Going on takes making the device, the display, the menu's pictures and the renderer anew, with the textures taken from the console's memory again (pictures drawn to a texture are lost until drawn again), and a switch that pretends the loss to test it.
- ✅ **Touch controls** on Android and the iPad: the shared overlay (`dreamcast/src/touch_controls.hpp`), steering at the left, gas and brake at the right.
- ✅ **The settings menu in the player's language** (`dreamcast/src/menu_phrases.inc`; `menu_text.hpp` says how to add a phrase or a language). Left: the Android app's own texts, moved to `strings.xml`, and the RetroAchievements page.
- **At most 30 pictures a second while a phone is hot**: the system's thermal state read once a second, and the extra pictures held back while the game keeps its speed.
- **Brightness, contrast, gamma, saturation and a colour blindness aid**: a term in the shared display's last pass.
- **Sound**: a night mode, mono for one ear and balance at the end of the mixer; the volume changed over 10 ms instead of in one step; the sound device opened on a thread of its own.
- **The display**: vsync changed without making the swapchain again, and present fences instead of waiting for the card to be idle before one goes. Both want trying on several drivers.
- **After a crash**: the callers listed in the report, and outside Windows, where no box is shown, a word about it and where the log is at the next start.
- **More memory on an iPad** (an entitlement): only if a game turns out short of it, as a free Apple account may not be able to sign it.
