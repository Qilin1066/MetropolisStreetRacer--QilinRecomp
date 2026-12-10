# The runtime

What the lifted game runs on. The program players run is `msr` (`msr/src`). It is built when `QILIN_GEN_DIR` names `qilin lift`'s output:

```sh
build/qilin lift disc/MSR.BIN --out gen
cmake -S . -B build-game -DCMAKE_BUILD_TYPE=Release -DQILIN_WERROR=ON -DQILIN_GEN_DIR=$PWD/gen
cmake --build build-game -j2 --target msr      # -j2 on small machines: the lifted code is large
build-game/msr path/to/game.cue                # or a folder with the extracted MSR.BIN and IP.BIN
```

## Design

- **The game build of the lifted code** (the `msr` target: the lifted code linked with `msr_game`, the program and the runtime; the player kit's `libmsr_kit.a` is `msr_game` and all it links): RAM is the fast path. All sixteen of its views are mapped (`memory.hpp`), and an access is `base + address` after one check (`rt::in_ram`), folded away for constant addresses. Anything else goes to the **bus** (`bus.cpp`): the store queues and QACR, then the devices the port maps (`rt::map`), found through a table of 64 KB pages (a page several devices share is searched). An access nothing handles stops, naming the address. DMA from RAM (the drive's sectors, sound samples to the sound chip, channel 2) copies blocks: `rt::ram_range` gives RAM as host memory and `rt::bus_write_block` hands a device the whole block. While the bring-up lasts, `QILIN_BRINGUP` (on by default) has each access note its instruction (one store), so a stop names it.
- **Native code at guest addresses** (`system.cpp`): `rt::provide` registers native functions at addresses that have no lifted function. An indirect call finds its lifted function through a hash table of the function table; one to such an address runs the native code, which returns to PR. Anything else is a bad jump. It is used for the boot ROM, which this project doesn't have and doesn't use (`bios.cpp`).
- **Reports** (`rt::report`, `rt::backtrace`): what stopped, where, the registers, and the return addresses on the guest stack. In the game build the registers are the context's as of the last call: the stopped function's own are host locals.
- **The program** (`msr/src/main.cpp`):
  - reads `MSR.BIN` and IP.BIN from the player's disc image (`.cue` or `.gdi`, read in place), or from a folder for development;
  - checks the file is the one the build was lifted from (SHA-256 in `table.cpp`);
  - loads both where the boot ROM would (`0x8C010000`, `0x8C008000`);
  - enters the game with r15 = `0x8C00F400` (start-up paints the stack below that address with `SEGA`), guest threads on (`dispatch.cpp`);
  - opens the log (`msr.log`, the run before kept as `msr.old.log`), reports crashes and raises its priority on Windows through the Dreamcast layer's `dreamcast::program` (`dreamcast/src/program.hpp`), the same in every port;
  - hands the sound chip the disc image's CD audio as `dreamcast::CdAudio` (`shinobi::DiscAudio`, `shinobi/src/disc_audio.hpp`, over `GdRom::read_audio`; none for a folder).
- **The console below Shinobi** (`shinobi/src`, namespace `shinobi`, library `shinobi_hw`, built in CI without the game; the same files as 18 Wheeler--QilinRecomp's, mastered here: `docs/shared-code.md`):
  - `onchip.cpp`: the SH-4's control registers, one table entry each, saying what a write does here;
  - `bios.cpp`: the boot ROM's system calls (`install_bios`; the region the boot ROM reports, `set_bios_region`, NTSC by default, which MSR leaves);
  - `rtc.cpp`, `drive.cpp`, `romfont.cpp`: the real-time clock, the disc, the boot ROM's font;
  - `sound_cpu.cpp` (in `msr_game`, as it runs the lifted driver): `Session(std::nullopt)` here, since MSR loads its driver from the disc itself.
- **The game's own port** (`msr/src`, library `msr_port`): the launcher's replacement, the ADX decoder, the console's settings and the frame rate (`msr::install_launcher`, `install_console_settings`, `install_frame_rate`).

  The Dreamcast's devices (the PowerVR2, the tile accelerator, the AICA, the Maple bus) come from Toy Commander's `dreamcast/` layer (`roadmap-and-design-targets.md`).

## The hardware the code names

`qilin hardware MSR.BIN [--list]` lists the literal-pool addresses in code that fall in a device, with the functions that use them. Masks such as `0xE0000000` or `0xFF00FF00` look like addresses and are counted too. The devices the game's libraries program, from that list:

| Device | Registers named | Functions |
|---|---|---|
| Holly system bus (`0x005F6800`): DMA, interrupt status and masks | 14 | 19 |
| PowerVR2 core (`0x005F8000`) | 8 | 6 |
| PowerVR interface, TA DMA (`0x005F7C00`) | 7 | 2 |
| G2 bus DMA (`0x005F7800`) | 2 | 2 |
| Maple bus (`0x005F6C00`) | 1 | 1 |
| AICA (`0x00702C00`, ARM reset) and its clock (`0x00710000`) | 4 | 6 |
| Sound RAM (`0x00800000`) | 15 | 36 |
| Video RAM (`0x04000000`, `0x05000000`) | 2 | 8 |
| Tile accelerator FIFO (`0x10000000`, through P2 `0xB0000000`) | 1 | 6 |
| Store queues (`0xE0000000`, `0xE1000000`: TA and YUV) | 3 | 71 |
| Operand cache address array (`0xF4000000`, cache flushes) | 2 | 12 |
| TLB arrays (`0xF6000000`, `0xF7000000`) | 2 | 3 |
| CCN: CCR, MMUCR, EXPEVT, QACR0/1 | ~6 | many |
| TMU (`0xFFD80000`) | 11 | 22 |
| INTC (`0xFFD00000`) | 3 | 3 |
| DMAC channel 2 (`0xFFA00020`) | 5 | 5 |
| BSC (`0xFF800000`): port A (the video cable) | 2 | 2 |
| CPG, UBC, SCIF (debug output) | a few | a few |

No GD-ROM register is named: the disc is reached through the boot ROM's system calls, like flash memory and the ROM font.

## Bring-up log

Each step: run `msr`, read where it stops, provide what it needs, run again.

1. **The cache control register** (CCR, `0xFF00001C`), at the first instruction: the on-chip register table (`onchip.cpp`), stored.
2. **Port A's data** (PDTRA, `0xFF800030`): its bits 9–8 are the video cable (`0x8C11A608`, printed as `cblCable`). Reads give VGA, the display the port shows.
3. **The boot ROM's SYSINFO call** (vector `0x8C0000B0`, `0x8C1210D8`): the vectors and their native code (`bios.cpp`). Initialise, then the ID's address. Start-up reads byte 12 of that area as the television standard (`0x8C11A57C`, printed as `cblBroadcast`): `'0'`, NTSC.
4. **The interrupt controller** (ICR, IPRA–IPRC): stored, for the interrupt delivery to read.
5. **The Holly system bus registers** (`0xA05F6800`, from `0x8C1230B4`): Toy Commander's `dreamcast/` and `host/` layers brought in (below). `map_pvr` (system bus, PowerVR2 registers, video memory), `ta::map` and `map_sh4_peripherals` (timer unit, DMA controller, operand cache address array) are mapped.
6. **VBR** read as 0 by start-up's exception set-up (`0x8C130918`, which copies the libraries' exception code to VBR + 0x100 to 0x600): the boot ROM leaves VBR at `0x8C000000`, and so does `msr` now.
7. **MMUCR** (`0xFF000010`), read to decide whether to map the store queues through the TLB (`0x8C130ECC`): stored, reset 0; a write turning translation on stops (no MMU here).
8. **The real-time clock** (`0xA0710000`, read through a G2 copy by `0x8C131038`): `rtc.cpp`, the host's clock as seconds since 1950, with a time the game sets kept as an offset.
9. **The boot ROM's GDROM calls** (vector `0x8C0000BC`, r6 = 0, r7 the function; first initialise, from `0x8C12E3BC`). These are now `bios.cpp`'s, from Toy Commander's replacement of the same calls (its `gdrom_bios.cpp`). Each command is done as it is sent:
   - PIO and DMA reads, the table of contents, initialisation, the version string;
   - the drive's state, the main loop, abort and reset.

   CD audio commands stop for now. The drive (`drive.cpp`) is the disc image, or, for development, a folder of the extracted files served as an ISO 9660 file system built in memory. A unit test reads one back.
10. **A jump into an unrolled copy** (`0x8C0DE3D2`, from the C library's `0x8C0DE3A4`). The copy goes through a table of absolute addresses (`mov.l Ltab,rT; mov.l @(r0,rT),rT; add #-4,r0; jmp @rT`), into the unrolled loads and stores after it (Duff's device). The CFG resolves such tables now (`recompiler-core.md`).
11. **The GD-ROM DMA's end** (system bus event `0xA40`), which the file system waits for after a DMA read (`0x8C12E6AA`): **interrupt delivery**.
    - The lifter polls at every loop's head (`QILIN_POLL_IRQ`, 2,939 places; nothing in checked builds).
    - Toy Commander's interrupt service (`dreamcast/src/interrupts.cpp`) calls the game's own handlers as the libraries' entry at VBR + 0x600 would (`msr/src/game.cpp`): from the table at VBR + 0x200 + (INTEVT − 0x200) / 8, with INTEVT in r4, IMASK 15, and the registers put back after. Level 6 is INTEVT 0x320 (entry 0x224), level 4 is 0x360 (0x22C).
    - Start-up fills the table with `0x8C122F1C`, the unhandled-exception reporter, which counts as no handler.
    - The service acknowledges a level-4 event before handing it on (Toy Commander's native chain needs that). This game's handler reads and acknowledges the status itself, so the event is raised again for it.
    - A DMA read's end is raised as normal event 14 and delivered at the next poll. The vertical blank runs at 60 Hz.
12. **The libraries' scheduler returning into a task's entry** (`0x8C13190C`, an entry stub: `bra common; mov #n,r4`, seven of them, and one that falls in, `0x8C131978`). The CFG now takes such stubs as functions (`recompiler-core.md`). The scheduler then starts the tasks as guest threads: the first real use of the fibers.
13. **The game proper**: tasks run, the file system reads files, and the game's code runs deep (frames from `0x8C0307CE` down through the file system). It stops at **GD-ROM command 28** (`CD_CMD_DMAREAD_STREAM`, from `0x8C120C72`, the file system's streaming read), which the drive doesn't do yet. Command 28 streams data until it reaches the end or is aborted. The game then moves the data with calls 6 and 7 (transfer, then the bytes still to come), and while the stream lasts `check_command` returns 3, "streaming" (the KallistiOS documentation of the same calls). Next: what this game's driver sends and expects there, read from its code.
14. **Written next** (2026-11-22).
    - **Streaming reads:**
      - command 28 is sent with {frame address, sectors} (the driver's `0x8C12E44A`); the file system's stream reader `0x8C120C72` counts in sectors;
      - call 6, {buffer, bytes}, hands out the next bytes by DMA, ending with event 0xA40 (`0x8C12E466`);
      - call 7 gives the bytes of that piece still to come (`0x8C12E5EC`): none here;
      - call 1 answers 3, streaming, while data is left, then 2;
      - abort and reset end a stream.

      From the driver's own wrappers (`0x8C12E2B8` + 0x14 n for calls 0–10, `0x8C12E394` and `0x8C12E3A8` for MISC 0 and 1) and from what the KallistiOS documentation says about the same calls.
    - **Seek** (command 27).
    - **FLASHROM:** info, read, write and erase over `dreamcast/src/flash.cpp`.
    - **ROMFONT:** lock and unlock succeed; a request for the font stops, since the boot ROM's font isn't here.
    - **SYSTEM** (`0x8C0000E0`): the game handing back to the console, so the program ends.
    - **`msr` now starts the window, the renderer and the settings menu** (`video::start`) **and the sound output** (`sound::start`), and maps the sound chip (`map_aica`). CD audio needs the disc image; with a folder it stops.
    - **The sound driver** is lifted too (`docs/sound.md`): `qilin armlift` beside the game's code, and the sound CPU (`shinobi/src/sound_cpu.cpp`) runs it when the SH-4 releases the sound CPU's reset.
    - **Before that, the finding:** the game loads `SOUND\MANATEE.DRV` (Sega's later driver, with MLT sound banks), not `AUDIO64.DRV`, which is also on the disc. Toy Commander's stand-in is for AUDIO64 (versions 1.80 and 1.90) and stops on any other driver when the game releases the sound CPU. This disc's AUDIO64 is version 1.90f.2, with the interface table `0xAAC`, `0xAEC`, `0xB34`. A stand-in for Manatee comes next.
15. **The launcher's replacement** (`docs/disc-and-boot-analysis.md`, "The hand-over"). `msr` runs the game in a loop. Start-a-program (`0x8C02F68A`, replaced natively) given `1st_read.bin` throws `msr::StartGame`. That exception unwinds the guest frames: a guest thread passes it to its resumer, so it reaches the host stack. Then `rt::end_guest_threads()` makes each suspended thread unwind its own frames, as a thread whose stack is taken over does. The drive forgets its requests, the image and RAM are loaded again, the argument block is written, and the game is entered afresh. The devices run on as the console's do: the game's start-up sets them up again.
16. **The game's graphics and Maple bus**. `qilin hardware --list` shows the devices the game's code names. Most are already in Toy Commander's layers: the tile accelerator's input, channel 2's DMA, the render start, the palette, the fog table, Maple's DMA and its controllers, memory card and Jump Pack (both games use Shinobi's peripheral library). Three were missing: PVR-DMA (Kamui 2's functions `0x8C13A420` and `0x8C13D2A0`), G2 DMA (`0x8C131180`), and the texture path at `0x11000000` (store queues through `0xE1000000`/`0xE1800000`, `0x8C130ECC`). `pvr.cpp` now does all three. The Maple bus needs no code of this game's own until a run shows a device or command the layer stops on.
17. **The first screen** (2026-11-23, headless, on the extracted disc, with silent stand-ins of the same size for the four large `SOUND/*.AFS` archives). The game boots past its loading and shows Clock Settings, drawn correctly, at 60 pictures a second. The fixes along the way are in the changelog. The main ones:
   - the GD-ROM stream protocol as the game's library reads it;
   - files at the disc's own sectors (`disc.json`);
   - timer interrupts;
   - the interrupt entry's FPSCR;
   - ARM functions whose code reaches below their start.
18. **Past Clock Settings** (2026-11-25, on the author's PC with the whole extracted disc, real sound archives included, headless). The sound driver stopped at once on "a return to an unexpected address": two kinds of computed jump into straight-line code that the ARM lifter took for returns (`docs/sound.md`). With them lifted as switches, the game runs at 60 pictures a second: Clock Settings waits 60 seconds with no input, then the KUDOS title card and the CRI Sofdec/ADX logos follow, and the title screen ("PRESS START BUTTON"). Left there, the game called `0x8C03B3E2`, a function the analysis had missed; with the hidden entries found (`docs/recompiler-core.md`) the attract demo plays: a 3D flyover of London ("London, Trafalgar, 12.39pm") and a recorded race, at 30 pictures a second, for as long as it was left (240 s).

## The boot ROM's font

The game asks the boot ROM for its font (ROMFONT, function 0) and reads glyphs from it through Sega's font library, linked into `MSR.BIN` at `0x8C1406B4`. The console's font is Sega's and can't be shipped, so `msr` serves GNU Unifont's glyphs in the same layout (`shinobi/src/romfont.*`, `bios.cpp`).

**The layout**, from the library's code, which computes each glyph's offset from the font's start (`0xA0100020`):
- narrow glyphs, 12x24, 36 bytes each, from offset 0: index `c - 32` for `c` = 32 to 127, `96 + c - 160` for 160 to 255 (ISO 8859-1); 288 slots;
- wide glyphs, 24x24, 72 bytes each, from offset `0x2880`: JIS X 0208 rows 1 to 7 at `(row - 1) * 94 + cell - 1`, then rows 16 to 84 at `658 + (row - 16) * 94 + cell - 1` (row 8, box drawing, isn't there); 7,056 slots, ending at `0x7E900`;
- then the library's two tables of icons: 22 of 24x24 at `0x7E900` and 32x32 ones at `0x7EF30` (its types 5 and 6). `msr` leaves these blank and logs the first read there; the game hasn't read them so far.

Pixels are packed row after row, most significant bit first: the game's unpacking at `0x8C0B38D8` takes bit `7 - (x & 7)` of byte `y * 3 + x / 8` of a wide glyph.

**What the game uses it for.** At start-up, before Clock Settings, `0x8C0B3394` (through `0x8C0B3808`, which accepts Shift-JIS `0x8140`-`0x8396` and `0x889F`-`0x9872` and reports anything else) builds an atlas of 396 wide glyphs: full-width digits and letters, kana and kanji. Read in order, they spell the game's Japanese strings ("この車２台デモレースがご覧になれます。", and so on). The English menus use the game's own font, and look the same with a blank ROM font. So this font shows only where the game draws its Japanese text, which needs the console's language to reach the game (below).

**The glyphs.** `tools/make_romfont.py` takes GNU Unifont 18.0.01's Japanese variant (`unifont_jp-18.0.01.hex.gz`, SHA-256 checked), maps each slot's JIS X 0208 code to Unicode with Python's own EUC-JP codec, and writes the 8x16 and 16x16 glyphs in slot order to `shinobi/src/romfont_glyphs.inc` (committed, about 0.5 MB): 190 narrow, 6,847 wide, the rest of JIS's slots empty. JIS's Latin-1 symbols (´ ¨ ° ± × ÷ § ¶), half-width in Unifont, are centred in their wide cells; the soft hyphen has no glyph. When the game first reads the font, `msr` scales every glyph by 3/2: Scale3x (Andrea Mazzoleni's algorithm, as described at https://www.scale2x.it/algorithm) to three times the size, then each 2x2 block set if at least two of its pixels are. Unifont is GPL-2.0-or-later with the font embedding exception, and OFL-1.1; the generated file says so and stays under those terms.

**The language.** This disc (USA) has English text only, and asks for the console's language once (below). Its Japanese strings are drawn whatever the language.

## Waiting

Most of the time outside a race, the game's main thread is in one loop: `0x8C12B980`, in `0x8C12B8DE`. It calls entry 7 of the libraries' table at `0x8C5C35D4` (an `rts`), then tests a bit of `0x8C5BE3FC`, and goes round while it's set. Only an interrupt's handler clears it. The console spins there too; on the PC the loop took a whole core, about 5 seconds of CPU every 5 seconds through the menus.

The known-build table lists such loops (`KnownBuild::idle`). At each listed head, `qilin lift` writes `QILIN_IDLE` in place of the usual interrupt poll. The idle loop sleeps until a device event, vertical blank or SH-4 timer wakes it. The guest thread publishes deadlines to the scheduler, which parks while guest time is paused and coalesces missed blanks after stalls. A listed address that isn't a loop's head, or is in no function, stops `qilin lift`.

## The console's settings

The game asks Shinobi's settings library (1.68, from `0x8C1303EC`) for the console's language and sound mode. On the console, each query first copies the settings block from flash memory to the boot ROM's copy in RAM: block 5 of partition 2, through `0x8C1411D4`, into `0x8C000078`-`0x8C00007F`. The language is that copy's byte 5 (`0x8C00007D`) and the sound mode its byte 6 (`0x8C00007E`, 0 stereo, 1 mono). With blank flash memory the sound-mode query failed, and the game wrote stereo there itself at every first start.

`msr` answers the three functions natively from `msr.ini`'s `[console]` (`msr/src/console.cpp`; `msr/recomp/known_builds.cpp` lists them as replaced), as Toy Commander's port does:

| Address | Called by | Native |
|---|---|---|
| `0x8C1304BC` | `0x8C05B630`, once | The language through r4 (Shinobi's numbers: 1 English, 2 German, 3 French, 4 Spanish), and into `0x8C00007D`. |
| `0x8C13043E` | `0x8C06BB4C` (stereo when 0) | The sound mode through r4, and into `0x8C00007E`. |
| `0x8C130408` | `0x8C06BB82`, the game's sound option | Sets the sound mode (0 or 1, else -1) in `0x8C00007E`, and `msr.ini` keeps it (`video.cpp`). Flash memory isn't written: the settings file is the record. |

Each fails (-1) with a null r4 or with no work area (the word at `0x8C151E08`, set by the library's start), as the lifted code does. The library's start and end stay lifted. Nothing else in the game reads flash memory at start-up now (`QILIN_TRACE_FLASH=1` logs every FLASHROM call and its caller). The clock code (`0x8C1411D4` with a field mask) would still write the date to block 5; it hasn't been called so far.

**On to the car's options** (2026-11-25, headless, driven by `QILIN_PRESS`). From the title: Create a new game, Player Details (first name, nickname and last name each need one character at least; CONTINUE asks "You will be known as …", No selected first), then File Save. Confirming the name made the game sound the memory card's buzzer, a command the card didn't take (now answered: the changelog). The save is written to the card, and the menus go on to Your Garage, The Showroom (Challenge) and Car Options Select. CONTINUE there (four presses of down) leads to the challenge's introduction (San Francisco, Fisherman's Wharf) and START RACE: **the first race**, at a steady 30 pictures a second. With the right trigger pulsed (`rt@6000-8000/20`, on for 10 pictures in 20) the car only creeps, and the speedometer rightly shows 0 MPH; the dial is the tachometer (to 8, red from 7). Held (`rt@6000+1800`), the car reaches 64 MPH in 3rd gear in eight seconds, then, unsteered, runs into the first barrier. On the way the game read the boot ROM's code at address `0x5D` (`0x8C09C9E2`, a byte at offset 93 of a null pointer, its value unused), which the port didn't map; the boot ROM's code area now reads as 0, logged once (`bios.cpp`).

The presses that get there from a fresh save folder, with `QILIN_SHOT=<folder>,60` (the timing assumes the shots are taken; without them the menus come at other pictures): `a@300,start@600-1800/60,a@1900,a@1990,up@2100,a@2140,down@2180,a@2220,down@2360,a@2420,up@2540,a@2580,down@2620,a@2660,down@2800,a@2860,up@2980,a@3020,down@3060,a@3100,down@3240,a@3300,left@3400,a@3460,a@3700-5050/150,down@5250,down@5290,down@5330,down@5370,a@5410,a@5600-5900/150,rt@6000+1800` (about 170 seconds).

Switches for such runs: `QILIN_PRESS` (`<button>@<picture>` a press of ten pictures, `@<first>-<last>/<every>[+<pictures>]` repeated, `@<first>+<pictures>` held; `lt`, `rt`, `stick-x` and `stick-y` take `=<0-255>`, 128 the stick's centre; `<port>:` in front, 1 to 4, for another port, and `QILIN_PRESS_2` to `_4` take events for ports 2 to 4; the syntax is the Dreamcast ports' shared `dreamcast/src/frame_tools.hpp`, from 18 Wheeler); `QILIN_SHOT=<folder>[,<every>[,<from>-<to>]]` (the last only between two pictures) or `<folder>,@<picture>[,...]` (just those); `QILIN_PICTURES=<n>` ends the run once picture n is shown and its captures written; `QILIN_DUMP=<folder>,<picture>[,...]` writes main RAM (16 MB from `0x8C000000`) to `ram_<picture>.bin` when that picture is shown, for comparing the game's state between pictures (each dump takes a moment, which shifts the pictures after it); with `QILIN_SHOT_SCREEN=1` (headless) each shot is also written as the screen shows it, `screen_<picture>.ppm`; `QILIN_RESIZE=<width>x<height>@<picture>[,...]` (headless) resizes the screen at those pictures, as a window being resized would. At 60 a second (`frame_rate = 60`) the race's pictures come twice as often: the same script with the right trigger held from picture 6099 (`rt@6099+3600`) presses it at the same moment.

Clock Settings, at every start, is the game's own screen: its races follow the real time of day, and it asks the player to check the local time each time. The RTC starts from the host's local calendar, not UTC. Each half-register updates its own 16 bits while writes are enabled: the game's `syRtcSetDate` writes the low half first (`0x8C121CC8`), then the high half (`0x8C121CD6`). Requiring the opposite order corrupted adjustments (issue #3). The tests cover both orders, repeated adjustments, a high-half boundary and timezones either side of UTC. `QILIN_CLOCK=2000-11-30T12:00:00` starts the clock at that local time instead, and runs it with guest time, not the host's: a scripted run then sees the same time of day, and its races the same light, every time, so two runs of one script can be compared byte for byte (`QILIN_PHYSICS_LOG`). A value that isn't a date and time in that form stops at start-up. In a headless Windows game run, one-frame presses changed seconds, minutes and hours by one each; a normal ten-frame press also changed seconds by one. Before the fix, a single seconds adjustment changed about 09:28 to 01:49.

## Frame rate

The game draws a picture every vertical blank (60 a second) in its menus and every second one (30) in a race. `frame_rate` in `msr.ini` (the Display page's Frame rate) chooses a race's: `original` (30), any number from 31 to 1000 (60, 120, 144 and so on), `display` (the display's refresh; the desktop preset) or `unlimited` (as fast as the PC draws; with vsync on, that's the display's refresh). The vertical blank follows the choice in a race (`dreamcast::set_blank_rate`; unlimited services it every millisecond); menus stay at the console's 60. A change of choice (the settings menu, or the display's refresh changing under `display`) comes with a vertical blank, which is taken at any of the lifted code's polls, inside a game step too; it takes effect at the next task runner, between pictures. Unlimited measures each picture and sets the next one's rate from it, never below just above the game's own rate (at exactly that, a share of 1, the port would take the game's own path and measure no more). At every rate the race's physics is exactly the original's (`msr/src/frame_rate.cpp`).

**The game's frame rate.** Two setters choose it, called through a table of the game's: `0x8C02D0D0` (a picture every blank) and `0x8C02D0E6` (every second one). Each stores the blanks a picture at `0x8C1AC2B4`, which the wait for the next picture goes by, and the pictures a second at `0x8C1BB95C`: the display's refresh (`0x8C1BB960`, 60.0) divided by the blanks. Both are native (`KnownBuild::replaced`): they keep what the game asked for and store the player's choice. The game's timing reads that float in about 80 places, so most of it follows the rate by itself. `rt::g_frame_share` holds the game's pictures in one of the port's (30 / 144 at 144).

**The race clock** counts whole milliseconds a picture, `trunc(1000 / pictures a second)`: 33 at 30 a second (the console's clock runs 1% slow, and the challenges' target times were set by it); at 60 that's 16, which would run it 4% slow. The two truncations (`0x8C07E0D2`, the lap clock, and `0x8C07E108`, the countdown) are listed in `KnownBuild::frame_steps`. The lifter emits a call to `rt::frame_step` for each one. At higher frame rates it apportions the original 33 ms step using the same elapsed time as the race simulation. A late picture advances at most one original step. At a steady 60 FPS the steps alternate between 16 and 17 ms. At a steady 144 FPS, 24 pictures add up to 165 ms. Switching to the original rate or restarting clears the fractional carry.

**The physics.** A car keeps its velocity, rotation and wheel spins per picture and is stepped in pictures. Run every picture at a higher rate, the game's own frame-rate handling isn't enough: its suspension puts each wheel back on the road a quarter of the way a picture, its engine smooths its revs 5% a picture, its stiction and clamps are thresholds on speeds per picture, and the race's world step works out each car's velocity from how far it moved since the last picture. A first 60 drove differently: from a standing start the car was 0.4 s ahead by second gear. Rescaling those constants can't make a position-based solver like this one match (a test that stepped one car's update at 30, 60 and 120 a second from the same RAM showed it), so the physics isn't run faster at all.

**The game's timeline.** The task runner (`0x8C02CBBC`: the game's tasks in order, once a picture) moves a timeline in the game's pictures on by the guest time since the last picture, at most one of the game's (a slow picture slows the game, as the original's did, rather than catching up). The game's pictures that fall due in a picture, whole ones passed, are how many times the tasks kept at the game's rate run in it, each at that rate. `KnownBuild::wrapped` lists them: `qilin lift` keeps the lifted function as `fn_<address>_body`, and the function becomes a call to the port's wrapper (`rt::wrapped`, `rt::provide_wrappers`), which runs the body when it chooses. They are:
- the race's **world step** (`0x8C03BAD4`: every car's step, their collisions, the velocities from positions). Each picture shows each car the timeline's fraction of the way from its pose before the last step (its matrix, `+0` to `+3C`) to the one after, wheels turned as far; the next step starts from the true pose, as the game left it. Inside, a car's step (`0x8C03C14E`) notes its car for that. Outside the world step a car's per-picture values (velocity, rotation, wheel spins, wheel speeds, the velocity the update started from) are kept in the port's units, as the rest of the game (speedometer, camera, sound) reads them, and the true values are put back for it exactly (a round trip through 30 / 144 isn't exact in floating point);
- the cars' **corners** (`0x8C03DCBC`, the task after the world step: each wheel's and corner's position from the pose, and counters on the wheels the next step reads), once after each world step, on the true poses;
- the race's **presentation** (`0x8C074204`: its title, the camera's sweep, the countdown to GO), which counts pictures;
- the **scenery**: the race's tasks (by the names in its task table) that read none of the game's timing and step once a picture: ANIM_TEXT, BIRDS, BOAT, CHOPPER, CONES, FLAGS, FOGSETUP, PARTICLE, PLANE, RAINDROPS, SEAGULL, SPARKS, SPRAY, STOPZONES, TRAFFIC, TRAIN and LANDSCAPE (the sky's turn). The others either read the timing (the cars, the HUD, the entry and exit, GAMESTUFF), are empty, or are the ones above. Each is called only from its task entry. At 144 the flags' counter (`0x8C528890`) moves 60 a second and the sky 0.3, as at 30;
- the **count of the game's pictures** (`0x8C098278`, native: the float at `0x8C54571C` and the seconds, that count over the pictures a second, at `0x8C545718`, which the physics reads), one for each of the game's pictures due.

The race's setup (`0x8C03B3E2`, a task that puts the cars on the grid and settles them, calling their update in loops) and a car's update called on its own (`0x8C0AB7B8`) run at the game's rate throughout. The port notes each car's pose and wheel angles as it last wrote them: a word the game has changed since (the setup's grid, a restart, a reset onto the road) is the car's true value, before and after, rather than overwritten with the last step's. When the race ends (the game's own rate again) the cars are put back and forgotten. Before this, the next race's first step put the car back where the last race had left it: in the air, off the track (issue #7).

The result is bit-exact. `QILIN_PHYSICS_LOG=<file>` writes, after each world step, its number, the player's throttle, a hash of the player's car (2 KB, but for what its drawing keeps there: its lighting colour at +4F0, running totals at +4FC and +504) and the picture count and seconds, a line a step, and the car itself in `<file>.bin`. Driven the same way (the intro skipped and the throttle pressed on the same world steps), races at 60 and at 144 give the same 622 lines as at 30, from the start through GO to the end; unlimited, whose throttle can't be timed to a step, the same up to the press and GO on the same step. The lap clock is the same to the millisecond, and the camera, compared at the same lap time, frames the same picture. What differs is what the eye sees: more pictures, the cars between their physics steps, and the scenery between its steps.

**The scenery between its steps.** Run at the game's rate, the scenery would move 30 times a second while the cars and camera move every picture. Each task's drawing (its second entry in the task table, called for every picture through the camera's draw loop) works the picture out from a few fields its frame function steps, and those fields are known from its code; the port lists them (`msr/src/frame_rate.cpp`, one function a task), and each picture shows each the timeline's fraction of the way from its value before the task's last step to its value after, as the cars are shown. A field moves straight, or round a loop (an angle at 360, a distance along a closed path at the path's length, `+60` of the path), taken the short way; an object carries a key that stays the same while it goes on through a step, so a spawn, a respawn or a reset is shown as it is. After the task runner (just before the main loop builds the picture, `0x8C02C094`) the fields are written; before the game's tasks run again, the true values are put back where nothing else has changed them, so nothing the game works out (the physics, the cones' and sparks' tests against the player's car, the random numbers the boats, traffic, birds, flags and sparks share) reads one between.
- **LANDSCAPE** (`0x8C07660C`): the sky's turn, `0x8C53B50C`, degrees (+`0x8C53B510` a step, 0.01).
- **FLAGS** (`0x8C04334A`): header `0x8C528864` (+0 count, +4 the flags, 48 bytes). A cloth flag (type 0) moves its model's vertices: +16 nodes, +20 the nodes (20 bytes: +0 pinned, +4 the vertex). The header's gust angles only feed the cloth. This course's two are static.
- **PLANE** (`0x8C04B660`): count `0x8C52ACD4`, planes at `*0x8C52ACD8` (12 bytes: +0 the distance along the path at +8, a loop). Its trail and model come from the distance.
- **TRAIN** (`0x8C0516CC`): count `0x8C536854`, at `*0x8C536858` (36 bytes: +0 the distance; +32 the path, a loop if its +56 has bit 2, else the train shuttles, smoothly).
- **CHOPPER** (`0x8C03FF9C`) and **BOAT** (`0x8C03F818`): counts `0x8C5286CC`, `0x8C5286A8`, at `*0x8C5286D0`, `*0x8C5286AC` (24 bytes: +0 the distance along the path at +20, a loop; +4 the speed and +8 its change, which tilt the model).
- **TRAFFIC** (`0x8C0511E6`): count `0x8C536830`, at `*0x8C536834` (16 bytes: +0 the distance; near the path's end a vehicle starts again as another, +12: a reset).
- **CONES** (`0x8C041A90`): header `0x8C5287F8` (+4 count, +8 the cones, 232 bytes): the matrix the model's drawn with, rotation rows `+0`..`+44`, position `+48`..`+56`.
- **BIRDS** (`0x8C03ECDC`): count `0x8C528670`, flocks at `*0x8C528674` (36 bytes: +28 birds, +32 the birds, 64 bytes: +0 position, +12 the forward direction the model is turned to). The wing's frame (+60, 0-9) picks a table entry: see below.
- **SPARKS** (`0x8C04E8F4`): 20 at `0x8C530DD4` (240 bytes), live while +24 (frames left) is above 0; +28 points from +48 (24 bytes: a position and the one before). Frames left plus age (+32) is the key.
- **SPRAY** (`0x8C04EBFE`): the live nodes, a list from `0x8C5367D8` in the 240 at `0x8C532094` (76 bytes: +8 position, +48 size). Life (+60) goes down by one a step: life plus the step is the key.
- **RAINDROPS** (`0x8C04C7BC`), when it rains (`0x8C1A3F34` at least 2): 300 at `0x8C52AFAC` (40 bytes: +0 position, +12 the streak's tail; +36 state, 0 falling). Its drawing (`0x8C04C5A8`) copies its camera matrix (`0x8C52AE80`) to the previous one (`0x8C52AD80`) and the live camera's (`*0x8C1AC3E8`) to it, and the streaks stretch by the difference, which the next step's drops also start ahead by: once a step in the original. Drawn faster, the previous one is set so the difference is still the last step's move, and the step sees both as they were at the step.
- **SEAGULL** (`0x8C04DA68`) only sets the gulls up; its drawing (`0x8C04D834`) circles them as a function of the seconds (`0x8C545718`), so it's given the seconds the picture shows: the count the timeline's fraction of the way through its last step, over the game's rate.
- **PRESENTATION**: the intro camera's callback (`0x8C074532`, in the camera's description at `0x8C0740B4`) sets the eye and target (`+64`..`+84` of `0x8C53B3A0`) from a shot's paths at the shot's fraction (`0x8C114318`), which moves on a step at a time. The intro's drawing sets that fraction after the camera's draw in the draw order, so a new value comes a picture after the step: the picture shows the value moving from the last one to the new one over one of the game's pictures from when it came (at 144, 970 pictures of the intro with no step back), and a new shot (the fraction starting again) as it is.
- Nothing between steps: FOGSETUP (the time of day, by whole seconds), STOPZONES (no picture), ANIM_TEXT (whole frames of animated textures) and PARTICLE (nothing in it ever runs: its allocator has no callers).

At 144 the sky's turn and the plane's distance, read where the picture is built, move on evenly every picture.

**What the drawing does once a picture.** The tasks' drawing (their second entries, the camera's, the cars') runs for every picture, where the original ran it once a step. To find what in it keeps state, all of RAM was compared, at 30, from the end of one task-runner pass to the start of the next (the drawing, and the interrupts), every 97th picture through a race, and the words that changed were compared over three pictures at 30 and at 144, the car parked: a word moving by the same amount a picture at both rates is a per-picture accumulator. Most were the renderer's buffers and its own counts (renders, a car's "drawn on picture n" stamp, the text printer's running width, the draw loop's counters, the libraries' frame counts), right once a picture. The rest are handled:
- the camera's drawing (`0x8C01CC20`) eases a scale (`0x8C10A014`) towards its target 0.8 of the way left a picture, and, outside races, turns an angle (`0x8C10A03C`) 10 degrees a picture: drawn faster, 0.8 to the power of the picture's share of the game's, and the share of the turn;
- the cars' lights fade (`0x8C036310`, by 0.2 to 0 or 1, called from the cars' drawing through `0x8C036350` and `0x8C0369E8`, for each viewport): it moves on once for each of the game's pictures due and each viewport (byte `0x8C10AD99`), as the original's did (the car's words stay the original's: the physics log hashes them), and each picture shows the value between, the true one put back for the game's tasks. It showed in the log as a light coming up 0.2 a picture after the intro was skipped;
- the birds' wings: the drawing (`0x8C03EC14`) takes each bird's wing from its frame (0-9, one a step) out of the table at `0x8C528680` (0.15 sin(2 pi i / 10)); drawn between steps, the table is rewritten for the picture so entry k is the wing at k - 1 plus the timeline's fraction, every bird's frame being k after the step, and put back after;
- the game's random numbers (`0x8C02FC08`, seed `0x8C114888`) are shared by the tasks and the drawing (the intro picks its shots): a picture drawn between steps leaves the seed as it found it, so the tasks draw the numbers they drew at 30.

The vertical blank runs at the chosen rate in a race, so code counting blanks counts faster: what the comparison found is a check every 30 blanks (`0x8C01013A`: the drive's status, 6) that polls sooner, nothing timed.

At the game's own rate (the menus, between races) nothing of a race's steps is kept: the scenery's pairs, the fades, the rain's camera, the intro camera (kept a viewport each, and started again after a quarter of a second without a call). A step that asks for a frame rate keeps it (`at_game_rate` puts back the game's float only where nothing was stored meanwhile).

Every blended field must be a float of sensible size (zero, or between 1e-20 and 1e9): a field listed wrong for scenery not seen on Fisherman's Wharf (an integer or an address read as a float) is shown as it is rather than blended. A new game offers only the first challenge, so the boats, helicopter, traffic, train, cones, cloth flags, sparks and rain are from the code; Fisherman's Wharf has the sky, the plane, two static flags, 2 flocks of 25 birds and the spray.

**Two scenes in flight.** The game builds a scene's lists in one of two parameter buffers (TA_ISP_BASE, `0x000000` or `0x400000`) while the other's scene renders, and starts a render (STARTRENDER) when the last one's done, naming its buffer (PARAM_BASE). With the vertical blank faster than 60, the render of one scene was sometimes started after the next one's lists had begun, and the port, which kept one scene, drew the new one half built: its opaque list only, without the punch-through (trees, fences) and translucent lists (shadows, the HUD); 29 of 40 pictures in one run at 144 flickered. The tile accelerator (`dreamcast/src/ta.cpp`) now keeps the scene finished in each buffer and the renderer draws the one PARAM_BASE names: no picture flickers in 340 in a row.

Development tools from that work: `QILIN_SHOT=<folder>,<every>,<from>-<to>` takes the shots only between two pictures (a dense look at a moment), and the CMake option `QILIN_WATCH` (with `QILIN_BRINGUP`; off by default, slower) lets `QILIN_WATCH=<from>-<to>` log each instruction that stores into a range of guest memory, once for each instruction and word: how the writers of a car's fields were found.

## Widescreen

The game draws a 4:3 picture and has no wide screen mode of its own. On a wider screen (the settings file's `aspect`, auto by default: the window's shape, from 4:3 to 4:1, widening at most 3 times), a race and the attract demo show more of the world across, never stretched; the menus, the title and other 2D screens stay 4:3 between black bars (`msr/src/game.cpp`).

**The game's view.** There is one, at `0x8C1AC3F0`, set up by `0x8C092B26` (its arguments for the whole screen in `0x8C011E28`: the viewport 0,0 to 640,480, near 0.1, far 18000, half width 320, half height 240):
- `+0x10`, `+0x14`: the centre on screen (320, 240);
- `+0x18`: the focal distance d in pixels (960 from `0x8C109E10` at the start, about 37 degrees across; the camera changes it);
- `+0x28`: the vertical scale (0.9, from `0x8C10A01C`);
- `+0x2C`, `+0x34`: the sides' culling plane, (d, half width) made unit length; `+0x30`, `+0x38` the top and bottom's, (d, half height);
- `+0x15C`: the camera's matrix; `+0x1DC`: the projection `0x8C092CE6` builds (x' = d/near x + cx/near z, y' = 0.9 d/near y + cy/near z, w' = z/near: a point is drawn at cx + d x/z, cy + 0.9 d y/z); `+0x19C`: the projection times the camera's matrix (`0x8C097A4A`, through the copy of the projection at `0x8C5454A4` that `0x8C0979B0` makes), which the drawing transforms by (one transform routine is `0x8C0DE088`: `ftrv`, then x and y times 1/z).

Found by reading the lifted code: the 4:3 constants in the boot file (320.0, 240.0 at `0x8C011F08`), the function that takes them, and the functions after it.

**Widening it.** The camera's drawing (`0x8C01CC20`, every picture and viewport) sets the view up: it calls `0x8C092B26` when the viewport or the focal distance changes and rebuilds the projection every picture (`0x8C092F1C` or `0x8C01DA0C`); nothing after that in it uses the projection. It is already a wrapped function (frame rate, `camera_draw`), and after it the port (`msr::widen_view`, through `msr::set_after_camera`) widens the view by the screen's widening w:
- the projection's x scale (`+0x1DC`) divided by w, and `+0x19C` worked out again by the game's own `0x8C0979B0` and `0x8C097A4A` (called as the game calls them, the registers put back after);
- the sides' plane turned out to w times the half width, so what comes into the wider view isn't culled.

A point is then drawn at cx + (d/w) x/z, and the renderer spreads the picture w times wider about its middle (`Source::widen`): the world keeps its shape, and each viewport stays centred on its own centre. The focal distance, which the game also reads for sizes (sprites, levels of detail), and the vertical scale stay as they were. Each value is widened from the game's own: one still as the port wrote it is first taken back to the game's, so a picture whose camera didn't rebuild it isn't widened twice.

**Which pictures.** The renderer asks `game::widening()` at each render: the widening that render's scene was built with (the parameter buffer, TA_ISP_BASE `0x005F8128` when the camera was set up, against PARAM_BASE `0x005F8020` at the render), or 1 for a scene with no camera set up in the last two renders (the menus, the title, loading screens: shown 4:3). The HUD, the race's captions and the attract demo's "REC" and "PRESS START BUTTON" are flat and in front, so the renderer keeps them 4:3 in the middle of the wider picture (the HUD stays where it was on the 4:3 screen; it isn't moved out to the corners). `QILIN_TRACE_WIDEN=1` logs each widened camera (buffer, widening, projection scale and side plane).

**Checked** (headless, `QILIN_SHOT_SCREEN=1`): 1920x1080 (w = 4/3) and 2560x1080 (w = 16/9), the attract demo's flyover of London and its recorded race, and the first race (the script above): the world wider and in shape, the HUD and captions 4:3 in the middle, the title 4:3 between bars. The race's physics is the same with and without widening: `QILIN_PHYSICS_LOG` from the same script at 1280x960 (no widening), 1920x1080 and 2560x1080 gives identical files: 2,157 world steps (1,800 of them with the throttle held, the car up to 35 MPH and into the first barrier), the same text and the same 4.4 MB of car states.

## The Dreamcast and host layers

Since December 2026 `dreamcast/` and `host/` are identical copies of Toy Commander--QilinRecomp's (its `dreamcast` group, with the player kit's scripts, the workflows and `tools/shared/`: `docs/shared-code.md`): changed there and copied here by `tools/shared/sync.py`, and checked by ctest's `shared_files_check`. Their builds are `host/host.cmake` and `dreamcast/dreamcast.cmake`: this project calls `qilin_host_library(msr ...)`, `qilin_dreamcast_menu`, `qilin_dreamcast_tests` and `qilin_host_tests`, and builds `dreamcast_hw` from `QILIN_DREAMCAST_SOURCES`. CD audio is read through `dreamcast/src/cd_audio.hpp`, which names no disc reader (this port's adapter is `shinobi/src/disc_audio.hpp`); the log, crash reports and priority, once in `msr/src/main.cpp`, are `dreamcast/src/program.cpp`. What follows is how the copies came together.

`dreamcast/` and `host/` were Toy Commander--QilinRecomp's, kept in step: first taken on 2026-11-22, and merged up to its commit `0c4789e` on 2026-11-25 (three-way, from `e5f8486`, the commit MSR's copy matched). That merge brought multisample anti-aliasing, texture packs (replacements and dumps), the checked file store (`qilin_file_store`) for the settings, the saves' history and flash memory (one history copy a save), CD audio read ahead from a file kept open, the scene built while the GPU finishes the last render, strips drawn by index, and the game hooks for widescreen (`game::widening`, `widen_to`, `movie_playing`; this game doesn't widen yet: its cameras stay 4:3). Where both sides had fixed the same thing, Toy Commander's was kept: its texture cache's eviction (1,200 renders), its twiddle tables, and its mailbox for external events raised from other threads (the sound threads), in place of this port's atomic status words. `rt::end` came with it (out, no static destructors; `fatal` ends through it), and `gdrom::AudioReader` over `GdRom::read_audio` for the read-ahead.

Compared again on 2026-12-08 with Toy Commander's `91faa4e`, commit by commit for every change to its `dreamcast/` and `host/` since the first copy: every fix there is here, mostly in this port's later rewrites (the display's lost surfaces and stuck acquires, settings read past a bad line, flash and memory card saves, the timer unit, the per-pixel sort, the audio queue). Left out on purpose: its aspect ratio list (`aspect`, `aspect.hpp`) and HUD placement (`hud.*`), which act on a widened picture: they come with this game's widescreen. Its Windows data folder beside the program is launcher 16's `data_folder = beside` now, off here, so `host/src/paths.cpp` keeps the per-user folder. Later the same day `host/` was made identical to Toy Commander's but for that folder (`paths.*` and `paths_test.cpp`): this port's sound-device fallback (`keep_playing`), fatal handler, mixer name and `refresh_rate` went there, and its `padtest` focus checks and `Display::resize_headless` (unused here) came here.

Its iPadOS side was taken on 2026-11-28, from its merge `4c307a0` (the runtime and the iOS kit; `docs/platforms.md`): `host/src/ios.cpp`, `host/src/moltenvk.cpp`, `host/include/qilin/host/ios.hpp` and the `QILIN_IOS` parts of `display.cpp` (here beside the SMAA and FSR passes, which need nothing of their own: `show` draws nothing in the background), `vulkan.cpp` (which also names an instance extension it lacks, and asks for portability enumeration only where offered, on the desktops too), `audio.cpp` (`set_paused`), `paths.cpp`, `menu.cpp` (the safe area; the window and refresh-rate settings hidden, this port's frame-rate setting kept), `video.cpp` (`park_in_background`), `sound.cpp` (`set_paused`) and `save_history.cpp`, and `rt::on_fatal` in `recomp/runtime/system.*`.

Beyond Toy Commander's, the present pass has three options from Grabbed by the Ghoulies--QilinRecomp (same owner), in the settings menu's Display page:
- **SMAA 1x** (`antialiasing = smaa`): luma edge detection, blending weights and neighbourhood blending on the picture at its own size, before it is scaled to the window. SMAA's tables and `SMAA.hlsl` are fetched at configure time (pinned, hash-checked: THIRD_PARTY.md); the shaders (`host/src/smaa/smaa.glsl`) are compiled once to SPIR-V by `tools/smaa_spirv.sh` (`smaa_spirv.inc`, committed).
- **AMD FidelityFX FSR 1** (`fsr`, `sharpness`): where the picture is shown larger than it's drawn and not at whole multiples, EASU scales it to the shown size and RCAS sharpens it (two compute passes into images of that size), which the present pass then samples one to one, so the CRT look still applies. The constants come from AMD's header built for the CPU (`host/src/fsr/fsr_constants.cpp`); SPIR-V from `tools/fsr_spirv.sh`.
- **Low latency** is on by default. With vsync it requests the fewest swapchain images the driver allows and waits for the preceding present where Vulkan supports it. The display fence, present wait and image acquisition share one timeout budget derived from the monitor's refresh rate. MSR retries the latest picture at a later vertical blank when the display is backed up. Queue submission, surface rebuilds and headless capture have their own synchronization. Set QILIN_PRESENT_STATS=1 to log accepted presentations and the three classes of timeout every ten seconds.

The Game page chooses the **sound device** (`sound_device`, from the next start; one that isn't there falls back to the system's default, logged). The Display page's **frame rate** (`frame_rate = original | 31-1000 | display | unlimited`, the first as Ghoulies names it; "Frame rate" above) is this game's own work, not Ghoulies' (that game has its own time step). Not taken: 5.1 output (this game mixes stereo). `qilin_vktest` checks SMAA blends a hard edge and FSR keeps a flat picture flat inside its bars.

The changes made to fit this runtime:
- `settings` has `frame_rate` (original, 31 to 1000, display or unlimited; the desktop preset display), `game.hpp` `frame_rate_choice` and `set_frame_rate(rate, display_hz)` (called at every vertical blank, with the display's refresh from `host::Display::refresh_rate`), `interrupts` `set_blank_rate`, and the menu shows the choice when the game offers it (`Menu::offer_frame_rates`). Toy Commander's `game.cpp` needs the two functions (false; nothing) when these are taken back.
- `video.cpp`'s `QILIN_SHOT` takes a window of pictures.
- `ta.cpp` keeps a scene for each parameter buffer (`list_init(base)`, `scene(base)`): a render draws the scene built in the buffer PARAM_BASE names ("Frame rate", "Two scenes in flight"). Worth taking back to Toy Commander's.
- `sound.cpp` read CD audio through `qilin::GdRom` (`read_audio`, added to `recomp/src/gdrom`); now through `dreamcast::CdAudio`, adapted by `shinobi::DiscAudio`. Its tracks start at the file's first sector, pregap included, where Toy Commander's start at index 1.
- `guest.hpp` gained the interrupt hooks (`g_irq_pending`, `g_irq_waiting`, `g_irq_service`, `QILIN_POLL_IRQ`) and `set_sr`'s re-raise when IMASK drops. The lifter doesn't poll yet.
- `aica.cpp` is built: its sound RAM and registers are the game's; its driver stand-in is for AUDIO64 (versions 1.80 and 1.90) and stops on this game's Manatee driver. `map_aica` and `sound::attach` take the disc's CD audio by pointer, null for a folder (CD audio then stops).
- `pvr.cpp` has what Kamui 2 uses and Toy Commander's library doesn't. These are worth offering back to Toy Commander:
  - **PVR-DMA** (`0x005F7C00`-`0x005F7C18`) between RAM and video memory, with its end event (11);
  - **G2 DMA** (`0x005F7800` + 0x20 n) between RAM and the sound chip, with end events 15-18;
  - the tile accelerator's **texture path** (`0x11000000`-`0x11FFFFFF`, written directly or through store queues) and channel 2's DMA to it, by the path `LMMODE0`/`LMMODE1` choose. Channel 2 used to stop on the 32-bit path.

  Each stops on a mode it doesn't do: another trigger, a length that isn't whole 32-byte blocks, or an address outside RAM, video memory or the sound chip.

The game's side of `game.hpp` is `msr/src/game.cpp`. No interrupt handler is known yet, so the interrupt service holds every event back, and a system bus event that needs delivering stops.

Built in CI without the game: `dreamcast_hw` (the devices, the renderer and the program's frame), `dreamcast_menu_msr` (settings, menu, saves' history), `qilin_host_msr`, `shinobi_hw`, `msr_port`, and their tests. The renderer, the Vulkan layer and the pads are tested under Xvfb with Mesa's software Vulkan.

## Developing without the disc image

The disc image is too large for some test machines' upload limit (400 MB per file). The extracted disc on the author's PC holds 778 files, 795 MB in all, none over 125 MB. They can be staged, and a drive that serves a folder through an ISO 9660 image built in memory would stand in for the image. The player's build reads the image itself.

## Other switches

Read at start-up, besides those above (`QILIN_HEADLESS`, `QILIN_SHOT`, `QILIN_PRESS`, `QILIN_DUMP`, `QILIN_TRACE_FLASH`, `QILIN_WATCH`, `QILIN_PHYSICS_LOG`, `QILIN_PRESENT_STATS`, `QILIN_TRACE_WIDEN`, `QILIN_CLOCK`) and `QILIN_SAVE_DIR` (`README.md`). Those marked *set* are on when the variable is set at all; the others when it is set and doesn't start with `0`.

- `QILIN_SCREEN=<width>x<height>`: the headless screen's size, 64 to 8192 each way (1280x960 if not set; ignored with a window). `QILIN_SCALE=<n>`: host pixels per Dreamcast pixel, 1 to 8, over the settings file's `scale`.
- `QILIN_WAV=<file>`: the mix, as the host hears it, into a 16-bit stereo WAV file (`dreamcast/src/sound.cpp`).
- `QILIN_PARTIAL_DISC`: runs an extracted folder that lacks some of the files `disc.json` lists (a partly staged disc, above); the missing files read as zeros, and their number is logged. Without it such a folder is refused, naming the first missing file (`shinobi/src/drive.cpp`).
- `QILIN_DUMP_SCENE=<picture>`: every strip of the first render at or after that picture, to stderr. `QILIN_TRACE_RENDERS` (*set*): each render's frame buffer, format and clips, and any texture read from where a render wrote (`dreamcast/src/video.cpp`).
- `QILIN_TRACE_GDROM`: every GD-ROM system call with its arguments, result and caller, a repeat with the same result counted rather than logged (`shinobi/src/bios.cpp`). `QILIN_TRACE_BUS` (*set*): every access the bus hands to a mapped device. `QILIN_TRACE_MAPLE` (*set*): each Maple frame. `QILIN_TRACE_SOUND` (*set*): each command `dreamcast/src/aica.cpp`'s driver stand-in takes.
- `QILIN_INPUT_LOG` (*set*): every change of the pad's buttons. `QILIN_SOUND_STATS`: the sound queue's figures every 10 seconds, not only when it ran dry or dropped, and the sound CPU's polls, sound RAM and register accesses, FIQs and sleeps a second (`shinobi/src/sound_cpu.cpp`).
- `QILIN_SORT_BY_TRIANGLE` (*set*): the translucent list sorted by triangle instead of per pixel. `QILIN_NO_DYNAMIC_BLEND`, `QILIN_NO_PRESENT_WAIT`: leave `VK_EXT_extended_dynamic_state3`'s blend state or `VK_KHR_present_wait` unused, for a driver that misbehaves with either (`host/src/vulkan.cpp`).
- `QILIN_LOG=console` (iOS): messages stay on the console instead of `log.txt` in the data folder.
- `QILIN_RENDER_STATS`: every 10 seconds, the renders and where their time went, each on average and at worst: the scene built on the CPU, the wait for the last render's GPU work, recording and submitting, and the GPU's own time (timestamps; `dreamcast/src/renderer.cpp`). A headless race at `frame_rate = unlimited` on the author's PC: about 165 renders a second, 0.8 ms of CPU each (0.55 building the scene), under 0.02 ms waiting, 0.3 to 0.9 ms on the GPU; the rest of each picture's 6 ms is the game's own code.
- `QILIN_PRIORITY=normal` (Windows): the process keeps normal priority instead of above normal (`dreamcast/src/program.cpp`).
