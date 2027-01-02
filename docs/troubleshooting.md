# Troubleshooting

What to do when Metropolis Street Racer doesn't start, build or play as it should. The words in quotes are the messages' own, in English; the launcher and the settings menu show them in your language.

**Where things are.** The settings, saves and the game's own log (`msr.log`) are in the data folder: **Open the data folder** on the settings menu's Game page (F1 or Esc) opens it, and so does **Open the saves folder** in the launcher. It is `%LOCALAPPDATA%\qilin\msr` on Windows, `~/.local/share/qilin/msr` on Linux and `~/Library/Application Support/qilin/msr` on a Mac. The build's messages are in `build.log`, which **Show build.log** in the launcher opens, and the game's last errors in `run-errors.log`. On Android, **Save troubleshooting log** in the app puts them all in one file.

## The disc isn't accepted

| What it says | What to do |
|---|---|
| "This isn't the ... this download needs" | It is another game or release. The [README](../README.md#your-disc) names the disc this download is made for. |
| It refuses a `.zip` or `.7z` | Unpack it first, and keep all its files in one folder. |
| It refuses a `.cdi` or `.iso` | These leave out part of a GD-ROM. Use a `.cue` with its `.bin` files, a `.gdi` with its tracks, or a `.chd`. |
| "made as an ordinary CD's" | The `.chd` has lost the GD-ROM's two areas. Make it again from the `.gdi`, or from a Redump `.cue`, with a current `chdman createcd`. |
| A track is missing | The `.bin` files must be beside the `.cue` (the tracks beside the `.gdi`), with the names written in it. |

## The launcher does nothing

- **"Set up and play" in Quiver Launcher, and nothing happens (Mac):** versions up to 0.17.0 gave their reason where nobody saw it. Update, or open the app itself in the Finder: its window says what is missing. Putting the `.chd` into the app's folder isn't enough in those: choose it in the window.
- **No window to choose the file:** it may be behind the launcher's. **Choose here instead** opens the launcher's own.
- **Anything else:** `launcher.log` in the data folder has a line for every start and press. Started by Quiver Launcher, the data folder is `recompdata`, beside the app. Send the log with your report.

## The game doesn't build

| What it says | What to do |
|---|---|
| "Free some space there" | Make room on the drive it names, then **Try again**. What was compiled is kept. |
| "This computer ran out of memory" | Close other programs, then **Try again**. |
| "This download is incomplete" | An antivirus program may have taken a file, or not all of it was unpacked. **Repair this download**, or unpack it again, and tell the antivirus program to leave the folder alone. |

If it fails again, **Build again from scratch** compiles everything anew.

## The game doesn't start

| What it says | What to do |
|---|---|
| "no Vulkan loader was found", "the Vulkan loader is older than 1.3", "no GPU here has what the renderer needs" | The game needs Vulkan 1.3. Install the newest driver for the graphics card from its maker (on Linux, Mesa's Vulkan drivers or NVIDIA's own). |
| "This account may not use the graphics card" (Linux) | Add your account to the groups `render` and `video`, then sign out and in again. |
| Windows or macOS stops the program the first time | Windows: **More info**, then **Run anyway**. macOS: **System Settings**, **Privacy & Security**, **Open Anyway**. |

If a setting keeps the game from starting, close it and rename `msr.ini` in the data folder: it starts with the default settings.

## Picture and speed

- **Slow or uneven:** press F3. If the graphics card is at its limit, choose **Light** on the settings menu's Display page, or a lower internal resolution. If the processor is, a lower resolution won't help: close other programs.
- **Presses show late:** **Least delay** on the Display page turns vsync off. The picture may tear.
- **The picture is wrong:** tick **Original** on the Display page. If the fault goes, one of the settings there causes it. With a texture pack, untick **Texture packs** too.
- **Too dark, too pale, or colours hard to tell apart:** **Colours** on the Display page. **The game's own colours** puts them back.
- **The wrong graphics card draws** (a laptop with two): **Device** at the foot of the Display page, from the next start.

## Sound

- **None at all:** see that **Mute** isn't ticked on the Game page and the volume isn't 0. If the sound goes to the wrong place, choose another **Sound device** there, and **Hear it** to try it.
- **Only on one side:** put **Balance** on the Game page back to 0, or tick **Both sides the same (mono)**.
- **Too quiet beside loud moments:** **Night mode**.

## Controllers

- **A button does nothing, or the wrong thing:** **Test the controllers** on the Controls page shows what the controller sends. If a button shows there, set it in the table below; **Back to the default controls** undoes all changes.
- **The car steers by itself:** the stick drifts. The test shows it; raise **Stick dead zone** until it stands still.
- **Players are on the wrong port:** **Choose the ports again**, then press a button on each controller in turn.
- **"this account may not read it" (Linux):** install your distribution's `steam-devices` package, then connect the controller again.
- **Steam Deck, buttons do nothing:** choose the **Gamepad** layout in Steam's controller settings.

## Phones and tablets

- **No controls on the screen:** touch it once. They stay away while a controller is connected; **Show them** on the Controls page can show them always.
- **They are in the way:** **Move them** on the Controls page, then drag each to where you want it.
- **It gets hot:** tick **Ease off when the device is hot or saves its battery** on the Display page, or choose **Light** there.

## Saves

- **"The save couldn't be written":** the drive is full, locked or gone. The save is kept in memory and tried again until it is written: make room, or connect the drive, before you close the game.
- **An earlier save back:** **Previous saves** on the Game page. The present one is kept as a copy first.

## Reporting a problem

Press F9 when it happens: the next pictures, the log and the settings go into one file in the data folder's `captures`. If the game stopped, **Save crash report** in the launcher packs its logs. Say what happened in a race, and whether it happens again there: [open an issue](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues).
