# Sound: the game's driver

## What the game uses

The game's sound library is Sega's (its messages name `MWSND`, the audio manager). It loads `SOUND\MANATEE.DRV`, the sound CPU's driver, into sound RAM, along with sound banks such as `SOUND\SFXREV6.MLT`, and releases the sound CPU (the AICA's ARM7, reset at `0x00702C00`). Streaming music and speech come through CRI's ADX library on the SH-4, into channels the driver plays. The disc also has `AUDIO64.DRV` (version 1.90f.2, 2000-03-16) in its root, but nothing in the game's strings names it. `BROWSER\DPETC\MANATEE.DRV` belongs to the web browser on the disc.

`MANATEE.DRV`: 36,192 bytes, "1999.08.24: DigitalMedia: Y.Kashima / K.Suyama".
- A 32-byte header (`SDRV`, the file's size `0x8D60` at +8), then the ARM's vectors: reset at its address 0 branches to `0x100`, and FIQ, the sound chip's timer and channel interrupts, to `0x244`. Addresses here are the ARM's: the file's offset less 0x20.
- Start-up sets the stack at `0xB000`, initialises, enables FIQ, and runs a main loop (`0x194`). The loop waits on flags the FIQ handler sets, then runs the sequencer, the effects and the command handling.
- Toy Commander's stand-in (`dreamcast/src/aica.cpp`) is for AUDIO64, versions 1.80 and 1.90: it answers that driver's command queue natively and stops on any other driver, so it stops here. Manatee is a different design: a MIDI-style sequencer over MLT banks (MPB/MSB/MDB/FPB/FOB sections: the `SMSBENDB`, `SFOBENDB` and `SFPBENDB` markers), with effects, reverb (`e-reverb`) and a mixer.

## The approach: lift the driver too

Replacing Manatee natively, as Toy Commander replaced AUDIO64, would mean writing its sequencer again from a disassembly: large, and hard to get exactly right. The driver is a program like the game, so the port does the same with it: **static recompilation of its ARM code to C++**, ahead of time, with no interpreter or JIT. The ARM7 in the AICA is an ARMv4 core without Thumb, which makes a small instruction set:
- data processing with shifted operands;
- the multiplies;
- word and byte loads and stores, and halfword ones (ARMv4 has them);
- `LDM`/`STM`;
- `B`/`BL`, `SWP`, `MRS`/`MSR`.

Every instruction can be conditional.

The plan, in the order it will be written:
1. ✅ **An ARM decoder** (`recomp/src/arm/`), table-driven like the SH-4 one, checked against `arm-none-eabi-objdump` over the driver's words. The full 32-bit encoding space is too large to sweep, so the check covers every word of the drivers and a random sample of the rest.
2. ✅ (first version) **Discovery and lifting**:
   - functions from the reset and FIQ vectors and from `BL` targets;
   - literal pools (`LDR rN,[pc,#k]`);
   - jump tables (`ADD PC,PC,rN,LSL #2` and `LDR PC,[...]` forms);
   - every byte accounted for, as for the game.

   Registers are host locals, flags are four `bool`s, and the banked registers are kept per mode (FIQ has its own r8–r14).
3. ✅ **The sound CPU's side of the AICA**:
   - its view of sound RAM (address 0 up) and of the chip's registers (`0x00800000` up, its own addresses for the same registers `sound.cpp` reads);
   - the timers and the interrupt controller that raise FIQ;
   - the main-CPU interrupt it can raise (the SH-4's level-4 `0xB20` event, through the system bus).
4. **Running it**: the lifted driver runs on a host thread in step with the mixer's sample clock (guest time). The driver's FIQ is delivered at its loops' heads, as the SH-4's interrupts are. Releasing the ARM's reset starts it. `aica.cpp`'s AUDIO64 stand-in stays for Toy Commander, and for this game the lifted driver takes its place.
5. **Checking**: the lifted driver against the original under an ARM reference run as a black box (`qemu-arm` in system mode, or the emulator used for Flycast-based checks), like the SH-4 differential test.

The driver is the game's data: like `MSR.BIN`, it is lifted from the player's disc at build time and never committed.

## Progress

- **The decoder** (2026-11-22). `recomp/src/arm/decoder.{hpp,cpp}` decodes every class of the instruction set: data processing (with rotated immediates and shifts), the multiplies, swaps, status transfers, word and byte transfers, block transfers, branches, `swi`, and the coprocessor space, which the AICA doesn't have. ARMv4's halfword transfers and long multiplies decode but are marked, since the ARM7DI is an ARMv3 core. Fields the architecture says should be zero (rn of `mov`/`mvn`, rd of the compares) make a word undefined, as do compares without S, which are other instructions on later cores.
  - `qilin armdis <file>` prints each word decoded.
  - `tools/check/verify_arm.py` compares the operation and condition with `arm-none-eabi-objdump -m armv4`. Over both drivers on the disc and 300,000 random words (313,700 in all) there are **0 unexplained differences**. The known ones are encodings objdump prints as later architectures' instructions or marks undefined itself.
  - CI runs the random part; unit tests cover the driver's start-up instructions.
- **Discovery and lifting** (2026-11-22). `recomp/src/arm/lifter.{hpp,cpp}` and `qilin armlift MANATEE.DRV --out gen` write `arm_functions.hpp`, `arm_lifted_NN.cpp` and `arm_table.cpp` (every function sorted, and the driver's SHA-256). The runtime side is `recomp/runtime/arm_guest.hpp`: the context with the banked registers per mode, sound RAM from address 0 and the chip's registers from `0x800000` through hooks, the shifter with its carry, the flags, MSR/MRS, mode changes and exception returns, calls through the function table, and the FIQ poll.
  - **Where functions come from**:
    - the eight vectors and every `BL` target;
    - the entries of tables of addresses (`ldr rT,[pc,#k]; ldr rT,[rT,rN,lsl #2]; mov pc,rT`);
    - after that, data words that point at code. Those are kept only if everything their code reaches is an instruction this core runs.
  - **The driver's switches**: tables of branches, written `add pc,pc,rN,lsl #2`, or `add rP,pc,#k` then `add rT,rP,rN` and `mov pc,rT` (or `add pc,rP,rN`). They become `switch`es over the branches' addresses. The instruction after a conditional jump is its default.
  - **Jumps into straight-line code** (2026-11-25): `add rP,pc,#0; add pc,rP,rI` where the entries are ordinary instructions, not branches (the driver's `0x5ED4` and `0xA1C`/`0xA94` pick a shift right, none or a shift left of a step). With `rI` last set by an unconditional `and rI,rX,#mask` a few instructions before, the entries are the word offsets the mask allows (`0x5ED4`: mask `0xC`, four). With the index loaded from memory (`0xA1C`, `0xA94`: a byte stored masked elsewhere), every word from the base to the block's first unconditional jump other than `b` is an entry, at most 64. Both are `switch`es whose default stops (`BadJump`, with the value). They used to be lifted as returns, and the driver stopped ("a return to an unexpected address") as soon as the real sound archives were played.
  - **Writes to the pc**:
    - after `mov lr,pc` they are calls through a register;
    - any other write leaves the function with the address in `ret`, which the caller checks. A "return" to a function's start is a jump to it, a tail call through a register, and the caller runs it.
  - **Lifting**: every instruction is lifted under its condition. The registers live in the context for now; locals synced at calls, as for the SH-4, would be faster. Loads give an unaligned word rotated, as this core does. `stm`/`ldm` with `^` and no pc (the user bank) stop. Halfword transfers, long multiplies, `swi` and the coprocessor space stop too.
  - **Result**: 186 functions, 18,144 lifted instructions (shared code is lifted in each function that reaches it), 4,751 distinct words of the driver's 9,032. The rest is data: the header text, tables and the literal pools (253 words). 4 places reach something that isn't code here, and stop. It compiles with `-Wall -Wextra -Werror` under GCC 14 and Clang 19.
- **The sound CPU** (2026-11-22). `shinobi/src/sound_cpu.cpp`:
  - **The chip's sound-CPU registers:**
    - timers A, B and C, counted from guest time at 44.1 kHz with their prescale; a wrap sets the source's pending bit;
    - SCIEB/SCIPD/SCIRE and SCILV0–2, the sound CPU's interrupt controller;
    - MCIEB/MCIPD/MCIRE, the interrupt to the SH-4, which raises the system bus's external event 1;
    - INTREQ and INTCLEAR.
  - **Who sees them:** both sides. A hook added to `aica.cpp` (`set_sound_cpu`) routes those offsets to it, and starts the lifted driver instead of the AUDIO64 stand-in when the SH-4 releases the sound CPU's reset.
  - **The driver's thread:** it runs from the reset vector on a thread of its own, so its main loop is the thread's loop. At each loop's head the poll brings the timers up to now and takes FIQ if a source is due: SPSR_fiq is CPSR, FIQ mode is entered with both interrupts masked, the vector runs, and it returns through its exception return.
  - **Idling** (2026-12-24): a driver that only waits sleeps. Waiting means 256 polls in a row that changed nothing: no sound RAM store that changes a value, other than into the frames of the calls its main loop makes (below the stack pointer at the loop's head, which change from call to call but are dead each time round); no register store that changes a register's value or does something (a channel's KYONEX word, the MIDI output byte, DMA, timers, interrupts, reset, clock); no register read that differs from that register's last. It then sleeps until the next timer wrap (or the next sample, with the sample interrupt on), at most a millisecond, woken earlier by an SH-4 store to the sound CPU's registers, an SH-4 store or DMA to sound RAM (a command for the driver; `aica.cpp`'s `SoundCpu::ram_written`, 2026-12-24), or a reset. The waits are in `shinobi/src/sound_wait.hpp`. On Windows the wait is a high-resolution waitable timer, which wakes on a grid of about 0.5 ms, so up to that late. On macOS and iOS it is a pthread condition variable with a relative, monotonic timeout; libc++'s `std::condition_variable::wait_for` waits for a wall-clock deadline, so a clock set back would have stalled the thread. Elsewhere it is `std::condition_variable`. `aica_test` tests the wait on every OS.
    - **Waking for an interrupt** (2026-12-24, wave 5): a wait whose end is an interrupt the sound CPU takes (an enabled timer's wrap or sample, or one within the early wake of the wait's own end) sleeps until the host's lateness before it. The rest is waited out awake, without running the driver. The lateness is a running estimate of the wakes' 90th percentile, at most 0.4 ms, so a wait is always taken. Before, a lateness above about 0.65 ms made every idle wait too short to take, and the estimate never came down. A wait that ends at a timer the driver may poll for, or at the budget's catch-up, isn't woken early. While guest time stands still (the settings menu), nothing is waited out awake.
    - **Timing:** a timer reload from the handler of the interrupt being taken counts from the timer's wrap (or from when its source was enabled, if later), as the chip's handler gets there within a sample; a late wake or a preempted thread then delays the tick's work but not the next tick. A reload late enough that the timer has wrapped again raises the interrupt again, past the handler's acknowledgement, so no tick is lost.
    - **18 Wheeler:** asleep 75 % of the time while it is silent (the first 15 s) and about half of it in the menus with music; in a race its main loop's round of the channels (monitor select, EG and play position read into each channel's record, at `0x984`) changes something every turn and the thread holds a core, as before. **Manatee** (this game) never idles either: every turn writes a chip register and a channel's record (`QILIN_SOUND_STATS`: some 1.4 million changing register stores and 1,002 FIQs a second).
  - **The cycle budget** (2026-12-24): the driver runs no faster than the chip's ARM7 could. `qilin armlift` counts each straight run of instructions at its start (`QILIN_ARM_CYCLES`), and `arm_guest.hpp` each data access. Both are counted at sound RAM's random cycle, 4 clocks of the ARM's 22.5792 MHz in the AICA manual's memory timing, the least an uncached instruction fetch or an access can cost, so the chip is never faster than the count. That is 512 cycles a sample. The poll adds them to the ARM's own clock. Once that clock is a millisecond ahead of the chip's samples, the main loop's thread sleeps until they catch up or until the next timer wrap, whichever comes first.
    - Interrupts are still taken at the first poll after they're due, whatever the budget. An interrupt's handler isn't held back (its cycles are paid back in the main loop), and a timer reload in it still counts from the wrap, so the tick's period and the FIQ rate stay exact (1,002 a second in both games). A wait for an interrupt wakes early as above, so a timer's FIQ comes 2.2 samples after its wrap on average in MSR's menus (62 % at once), against 14 in wave 4, and 1.2–4.1 in 18 Wheeler (62–73 % at once). That costs about 9 % of a core waited out awake on Windows (15 % in 18 Wheeler while silent), and little where the host's timers are precise. The driver doesn't run in that time, so it never runs ahead of the chip. The budget's rounds while it holds the driver count once toward idling, not once each. A new start (a reset's release) is at the chip's time, without the last driver's lead.
    - An ARM clock fallen behind (a late wake, a preempted thread) catches up by at most 20 ms. With FIQ masked in the main loop (start-up, a critical section), only the budget applies. `QILIN_SOUND_CPU_MHZ` sets the clock (`0`: no budget, the driver at the host's speed).
    - **Measured** (40 s headless runs, the same presses, before against after): Metropolis Street Racer, in its menus, went from 1.12 to 0.17 host cores. Its driver had run at some 830 M of the chip's cycles a second, 37 times the chip, going round its channels; its thread is now asleep 95 % of the time. 18 Wheeler, on the Arcade route into a race, went from 0.94 to 0.34 cores, with its thread asleep 86 % in the race (0 % before). The WAV's 4-second RMS levels are within about 1 dB of the earlier runs, and no peak is clipped. The runs aren't deterministic, so this is a level comparison, not a sample-by-sample one.
    - `QILIN_SOUND_STATS` also gives the share of time asleep, what kept the thread awake (changing RAM stores, changing register stores, changed register reads a second), the three driver instructions that did most of it, SCIEB/MCIEB, the budget's share of the time asleep, the ARM's cycles a second, and how many samples after its wrap a timer's FIQ is taken (on average, at most, and the share at 0, 1, 2–3, 4–7, 8–15, 16–31 and more), the share of time waited out awake, and the host's lateness estimate.
  - **Interrupt sources:** bit 10 of SCIPD and MCIPD (the one-sample interval) is set at each sample, as the AICA manual has it. Bit 4 (the end of the chip's own DMA, `0x2880`–`0x288C`, between sound RAM and its registers) never comes: the port doesn't run that DMA, and logs the first time a driver starts it. Neither game here enables either (Manatee: SCIEB `0x048`, MCIEB `0x020`; 18 Wheeler: SCIEB `0x080`, MCIEB `0x020`), and neither driver names the DMA registers.
  - Its sound RAM accesses go straight to the chip's array under the sound lock, which the thread keeps from one access to the next and lets go at register accesses and at accesses and polls that find another thread waiting.
  - **The build:** `msr` needs the lifted driver in `QILIN_GEN_DIR`; CMake stops with the `qilin armlift` command to run if it isn't there.
  - **Open:**
    - which pending source wins when several are due (the lowest-numbered here);
    - verify sound CPU reset and reload sequences against a retail game run.
