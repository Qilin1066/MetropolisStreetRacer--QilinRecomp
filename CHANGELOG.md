# Changelog

All notable changes to this project are recorded here, newest first. Past entries are never rewritten.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html):

- **0.x.y** while the recompiler is being built. A **minor** bump (0.**x**) is a milestone, for example a new lifter slice or the runtime booting. A **patch** bump (0.x.**y**) is a fix.
- **1.0.0** will be the first build that plays the game end to end at original spec.

Each release is a git tag (`vX.Y.Z`) with a matching GitHub release. The version is set once, in `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it.

## [Unreleased]

- Mac, with Quiver Launcher: "Set up and play" no longer does nothing when the game can't start. The launcher's window opens and says what is missing.
- A game set up in Quiver Launcher isn't asked for its disc and built again when the launcher's own window opens.
- A disc image put into the game's folder is found and offered with one button.
- The launcher says when the system's window for choosing a file is open behind it, and has a chooser of its own beside that.
- A `.chd` made as an ordinary CD's is named as that, with how to make it right.
- `launcher.log` in the data folder has a line for every start and press. Send it when the launcher doesn't do what it should.
- Display, **Aspect ratio**: "21:9 ultrawide" is exactly 21:9. It was 64:27, a little wider; a setting made before is read as 21:9. "Auto" fills an ultrawide monitor to its edges.
- Less delay: a picture shows as soon as it is drawn. (**Low latency** on the Display page; not in split screen.)
- The European and Japanese discs get what the port adds to the North American one: the wide picture, the draw distance, higher frame rates, the faster drawing and loading, the computer's time zone. Each is looked for in the disc's own program and used where it is found; `msr.log` names what the game goes without ("goes without ...").
- The menu's Game page offers a language only where the disc has several. With the North American disc, which is in English only, the choice changed nothing.
- Split screen on a wide screen: each player's display keeps to that player's own part of the picture.
- The date and time you set in the game are kept: the next start goes on from them. So is the time zone you choose. Both went back to the computer's at every start, and with them the time of day in the three cities.
- The log says why a picture came late: the graphics card, the screen, a shader being made, new textures, the disc, or the game's own work and other programs. Send `msr.log` with a report of stutter.
- The log says that the run before was ended from outside (no memory left, for example), and what the game waited for when it froze: the graphics driver, the screen or the disc's drive.
- The log says why the sound was late, too: woken late by the system, waiting for the game, or its own work.
- Touch controls and the menu also answer while an intro film's last picture stands and its last notes play (#16).
- Controls: a dead zone for the triggers, for pedals and worn triggers that never quite reach zero.
- Controls: the right stick can be given to any control. As gas and brake, or as the steering, it works as far as it is pushed.
- Controls, **Steering**: how far the stick or the wheel has to go for full lock, and how gently it steers near the middle. With the arrow keys, the wheel can turn over as long as you choose instead of at once.
- Steer by tilting: turn a controller with motion sensors, or the phone or tablet itself, like a steering wheel, with the turn for full lock. It steers while you use the gas or the brake. Off until you turn it on.
- Controls: **Keep R held** holds the gas down with one press, until you press it again or brake. Give it a button or a key on the Controls page.
- The Controls page says what R and L do in the game, and on phones and tablets the buttons on the screen carry a word for it (Gas, Brake).
- Two players: the keyboard can play on another port than the first, so that one plays on the keyboard and one on a controller.
- Steering wheels that report their pedals a moment late get the gas and the brake on the right pedals.
- A controller's battery that runs low is said in the game, at 10% and at 5%, and a laptop's or handheld's too: full screen hides the system's own notice.
- Laptops and handheld PCs: "Ease off while the computer runs on its battery" on the Display page, for the game's own frame rate and no extras until it is plugged in again. Off unless you tick it. Going back and forth no longer has every shader made again in the middle of a race, on phones and tablets too.
- On a monitor turned on its side the automatic resolution goes by the picture's width: up to four times less work for the graphics card, and the picture as sharp.
- The internal resolution and the sound device change at once, no longer at the next start. The automatic resolution follows the window to another monitor.
- Sound: no click as the volume moves or the game is muted, nor where the sound runs out for a moment and comes back.
- Sound: the music and the rest (engine, voices, effects) each have a volume of their own.
- **Hear it**, beside the sound device, plays a short chime on the left, on the right and on both sides.
- The memory card's little screen can be shown over the game (Game page; off until you turn it on).
- Linux and Mac: after a run that ended with an error, the next start says so, and where its log is.
- "Copy the saves out of the memory card" on the Game page writes each save as a `.dci` into `export-saves` in the data folder.
- "Take a screenshot" can be given to a key or a button.
- The sound is rounded to the nearest step instead of cut off: quiet sounds keep more of their shape.
- Saves from elsewhere can be used: put a `.vms` with its `.vmi`, or a `.dci`, into a folder `import-saves` in the data folder, and they go on the memory card at the next start. A save of the same name is replaced; the card as it was stays under "Previous saves".
- Previous saves: besides the five latest copies, the last one of each of the seven days before is kept.
- RetroAchievements (Windows): "Stay signed in on this computer", if you tick it. Off otherwise.
- RetroAchievements: the page shows how many achievements and points you have, each one's points, and how far you are with those that count. The game says so as a challenge begins and as a count goes up.
- RetroAchievements: a wrong password and a missing connection are told apart, and "Try again" loads the set when that failed.
- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.
- The screen changing its mode just as the game starts (full screen, a monitor waking up) no longer ends the start with an error about the graphics card.

## [0.17.0] - 2027-01-02

- Discs from another region, such as the European one (experimental builds), no longer stop at the first press of a button (#17): the switch between the game's library tasks is now recognised by its shape.
- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.
- The launcher says where the compiled files go as you choose your disc, and lets you pick another folder there.
- Linux and Steam Deck: the downloads read Nintendo's Switch 2 controllers by USB cable (they need the system's libusb, and leave to open the controller, which the `steam-devices` rules give).
- Setting the game up with `--setup` says at once that Vulkan 1.3 or room on the drive is missing. It built the game all the same. A folder with too long a path is named as the reason when a build fails.
- Linux: started by a program that is an AppImage, the launcher no longer takes that program's libraries for a missing graphics driver.
- Reports leave out your account name in Windows' short form (`ALICES~1`), where the home folder is reached by a link, and where the name has accents, too.
- When the game froze and Windows closed it, the launcher says so.
- "This download is incomplete" is said only when a file is gone. A file that an antivirus holds for a moment is waited for.
- The launcher starts faster from FAT and exFAT drives (many USB sticks and cards): the game's files are no longer read whole each time.
- A disc's `.cue` or `.gdi` on a USB drive that got another letter, or on a card that is found in another place, no longer has the game built again.
- Files that Finder or Explorer leave in the download's folder no longer have the game built again.
- Above the original 30 frames a second, cars and the view move evenly from picture to picture, also in turns: how far they move goes by the pace the pictures are shown at, no longer by the moment the PC began each one (#14). With an unlimited frame rate this needs vsync on.
- Settings: a file cut short by a power cut is taken from the last good copy, as an empty one already was.
- The title screen, too, shows no lines at higher internal resolutions: 0.16.1 left one down its right side, below the middle (#15). Nor do windows narrower than 4:3.
- Android: the game no longer stands still for as long as another window, such as a handheld's floating panel or the other half of a split screen, holds the focus: a touch makes it go on, and the pause says why it is there.
- Android: the pause for another window no longer begins before the first picture.
- Android: the system's bars no longer lie over the game.
- Android: back from another app, however short the time away, the window's surface is made anew, where some makers' drivers refused the old one until the game ended.
- The game's last picture stays on the screen while it is paused for another window, and while its own window is being resized. It was black, or the intro's last picture.
- A pause for another window no longer wipes another message away, such as the one that a save couldn't be written.
- Phones and tablets: textures no longer in use are given back as the app leaves the front, or when the system is short of memory.
- A disc image that can't be read for a moment (a USB or network drive asleep, unplugged or out of reach) no longer ends the game: it is read again, and if that doesn't help the game pauses and asks you to connect the drive, with "Try again" and "Quit". While a read goes unanswered the game stands still and says so, and its window can still be moved and closed.
- When the graphics driver stops, the log holds the driver's own reason, where it gives one.
- Texture packs: a texture keeps one name every time. Bytes the picture doesn't use (padding, unused colours, the colours' place in memory) no longer change it, in any texture format. Packs made before still work.
- A mistake in a picture's drawing list, or a texture that gives two different sides where the console takes one, no longer ends the game.
- Linux: the game is compiled for one C library version (2.35) instead of your system's own. It keeps starting after Bazzite, Silverblue or SteamOS go back to an earlier image, and inside a Flatpak's or Steam's container.
- Windows: earlier saves are kept in a very long data folder too.
- Android: **Restore saves** waits for a game that is still closing, so that its last save doesn't replace the restored ones.
- Windows, Mac, Linux on ARM, iPad and iPhone now have what 0.16.1 brought: the startup logos show no lines at higher internal resolutions (#15), and on an iPad or iPhone the intro can be skipped by touch (#16).
- The graphics memory SMAA and FSR used is given back soon after they are turned off, and a screenshot the graphics card has no memory for is left out instead of ending the game.
- A key or stick held as the menu closes no longer blocks the controls for longer than a moment.
- Full screen moved to another monitor takes that monitor's refresh rate.
- Sound: when the system changes to another playback device (a Bluetooth headset connecting), the game no longer stands still until that one is open.
- Steam Deck: in game mode the full screen box in the menu is the desktop's setting only, F11 leaves the game over the whole screen, and the screen's refresh rate is left to game mode.
- The first press of Enter, or of a controller's A, answers the menu's questions ("Disc?", "Quit?", "Sure?"), and one held since the game answers nothing. The first press did nothing, and without the arrows or the D-pad none did. The same goes for the launcher. A controller's B now answers "Quit?" and "Sure?" with no, as Esc does.
- The intro's last notes are no longer cut off when the game is paused for another window as they play.
- A knock of the Jump Pack that begins and ends between two pictures is felt.
- The files that let the game start with its shaders ready are written when you open the menu or quit, no longer in the middle of play. Quitting closes the window at once.
- Dumping textures and F9's capture no longer hold up the picture: their files are made in the background.
- The settings menu is drawn only a few times a second while nothing in it changes, and it opens without waiting for a slow or sleeping drive.
- PNG textures of a texture pack load a little faster. On Windows they and saved pictures work in very deep folders too.
- Sound: a switch that mutes the game and keeps its volume, on the Game page, and "Mute the sound" on the Controls page, to which you can give a key or a button. New there too: both sides mixed into one (mono), the balance between left and right, and a night mode that makes quiet things louder and holds loud ones down.
- Picture: brightness, contrast, gamma and saturation, and an aid for eyes that see red, green or blue weakly (Display, Colours). Until you move them, the picture is exactly what it was.
- Display, "In one press": Light, Balanced or Best set the picture's quality and the frame rate for a weak, a usual or a strong graphics card; Least delay turns vsync off, so that a press shows sooner (the picture may tear).
- "Test the controllers" on the Controls page shows what each connected controller does just now: its buttons, sticks, triggers and battery. Every button can be tried: the controllers leave the menu alone meanwhile, and B or Circle held for a second ends the test.
- The frame times (F3) say what holds the frame rate back, the graphics card or the processor, when one of them does.
- Phones and tablets: move each control on the screen to where you want it ("Move them"; on a computer with the mouse).
- Android: with no controller connected, the device's own motor can play the rumble, and "Feel each press" adds a short tick to each press. Both are off until you turn them on.
- Phones and tablets: "Ease off..." on the Display page (off until you turn it on) leaves out anti-aliasing and upscaling and keeps to the game's own frame rate while the device is hot or told to save its battery.
- Android: uninstalling the app offers to keep its data.
- New: [help when something doesn't work](docs/troubleshooting.md).
- Launcher 48: moving the files folder, or unpacked discs, to another place no longer loses the rest of a file the drive couldn't read to its end. Such a file stays where it is, and the launcher names it.

## [0.16.1] - 2026-12-29

Linux (x86-64) and Android only. It already had most of what the next version lists; the other systems get all of it there.

- Startup logos no longer show lines at higher internal resolutions (#15).
- Android: the controls on the screen can be used while the intro plays, so it can be skipped by touch (#16).

## [0.16.0] - 2026-12-27

- The settings menu and the hint at the start call a controller's buttons by the names on your controller: View and Menu, Create and Options, Cross or Circle, instead of an Xbox 360 controller's.
- Android: the app speaks German, French, Spanish and Italian as well as English: your phone's language, or the one chosen for the app in Android's settings.
- On a computer busy with other programs the game keeps its speed: each picture begins at its time, however late the system wakes the game. A race that needed most of its time for a picture could drop to half its speed.
- Linux, Steam Deck, Mac and Android: on a device busy with other programs the game's work goes first, as it already did on Windows. On Android the system is also told how much time the game's pictures need, so that it gives them fast enough processor cores.
- Macs, phones and other ARM devices: pausing can no longer put the game's clock back by a hair (under a ten-thousandth of a millisecond), which could upset one of the game's timers. Found and checked with a stress test on an Apple M1; not seen in play.
- When the graphics driver stops or restarts (a driver update, a graphics card overheating, the PC woken from sleep), the game goes on where it was, each player with the same controller. It ended, and what wasn't saved was lost. While no graphics card is there, the window waits for one and can be closed. If it happens three times within two minutes, the game ends and says why.
- Phones and tablets: play without a controller. Touch the screen and the Dreamcast controller is drawn on it: the stick under one thumb, L and R under the other, pressed further the higher your thumb is. Slide from L or R onto A, B, X or Y to hold both. Size, strength and a left-handed layout are in the menu, and they go away when you connect a controller.
- Phones and tablets: the settings menu works with a finger: it scrolls, and its buttons are larger. The cog at the top of the screen opens it.
- The settings menu and its notices speak English, German, French, Spanish and Italian, in your system's language; "The menu's language" on the Game page changes it. The RetroAchievements page is in English. If a wording reads wrong in your language, tell us and it is corrected.
- The settings menu: a long note goes on in the next line, where it ran off the right edge of a smaller screen.
- Phones and tablets: the settings menu leaves out what only a computer has (full screen, the choice of display, refresh rates of monitors, other windows).
- The RetroAchievements page of the settings menu speaks German, French, Spanish and Italian too. The achievements keep the words of their set.
- Android: a new installation pauses the game while another app is in front: in split screen, under the notifications, on a call's screen. It goes on when you are back. "Pause when another app is in front" in the menu turns this on or off.
- Phones and tablets: the hint at the start and the list of keys name what a phone has (Back, a controller's Back + Start) instead of F1 and F11.
- Steam Deck: in game mode the game starts full screen. Its small window was enlarged and blurred.
- When the game stops with an error, the launcher offers "Save crash report": one file with the logs and your newest F9 capture, to send with a report. Nothing is sent by itself.
- A save that can't be written (a full or locked drive, one taken out) is told on the screen, kept, and tried again every few seconds until it is written. If the last part of a save failed, the game said it had saved and only the log knew. Closing the game with such a save warns you once first.
- Smoke, explosions and parts of the display no longer lose square or ragged pieces when many see-through things overlap in a picture the game draws in two parts.
- Sound: on a Bluetooth headset whose microphone is in use, and other devices of a low sample rate, music and voices no longer have a harsh hiss or ringing over them. Every other device sounds exactly as before.
- Music from the disc no longer stops the other sounds or holds up the game when the drive is slow to answer (one that was asleep, a card reader, a network folder). More than four seconds are read ahead; if the drive takes longer, only the music is silent, and it goes on at the right place.
- "Previous saves" lists each copy under the date it was made on, also after your computer's clock was ahead and then set right.
- After later updates the game is built again only when its code has changed. This update builds it once more.
- The launcher's download line and building time are wholly in German, French, Spanish and Italian. The time left was in English.
- The launcher calls a disc image damaged only when it is. A full drive or a folder that can't be written to is named for what it is.
- Windows: a download or update in the launcher that breaks off goes on where it stopped. It began again from the start.
- The launcher finishes an update that was cut off (a power cut, say) the next time you start it, and its leftover folder of over 1 GB is removed. A "Play ..." file to start is always there.
- The launcher's Update button finishes. 0.15.0 and 0.15.1 still stay at "Unpacking and installing..." when updating to this version, though it is in place by then: end the launcher (on Windows with Task Manager, or restart the computer) and start it again.
- The launcher waits longer for an antivirus that is still reading the game it has just built, and tries once more when one is in the way, where the build used to fail.
- The launcher says so when its folder is on a drive that was taken out during a build, or when the drive with the temporary files is the full one.
- Building leaves less on the disk: the recompiled code goes once the game is built (not on a Mac), and on Linux no second copy of it stays in your home folder.
- "Room on the disk" in the launcher also shows the download itself and what updates that didn't finish left beside it, which can be removed there.
- The launcher's line on which file to choose is in German, French, Spanish and Italian too.
- Windows: the game starts a little sooner.
- Windows: a disc in a very deep folder (paths of more than 260 characters) is found by the launcher and read by the game, on a network drive too, with the track files beside a `.cue` or `.gdi`.
- Windows: a saved copy of the memory card can be restored when the data folder is very deep in others (paths of more than 260 characters).
- Windows: a file with half a character in its name (rare) no longer ends the program when it lies in a folder the game reads (its data folder, texture packs).
- Linux: building the game takes less time and much less room.
- Mac: textures seen from far away have the detail the game asks for. Some were drawn too sharp (shimmering) or too soft.
- Mac: with MSAA on, see-through things no longer hang the graphics and end the game, and are no longer blended two or four times over.
- Mac: with MSAA on, a picture drawn in parts keeps the parts drawn before. Each part blackened the rest.
- Android: a phone that goes off or restarts just after the game was built or copied no longer leaves half a game that counts as ready. The app sees that it isn't whole and offers to build it.
- Android: when memory is short and Android ends a part of the build, that part is started again, up to twice, instead of the whole build stopping. After that the app says that memory ran out.
- Android: a copy or a build that was cut off is told of when you next open the app, with what to do.
- Android: a notification says when a build or a copy has ended while you are in another app, or why it failed.
- Android: Play pressed right after leaving the game waits until it has ended. The new game could be closed together with the last one.
- Android: plain messages, with what to do, when the game has to be built first, when an SD card or USB drive is taken out during a copy, and when the phone doesn't give the app its storage. In that case the app asked for the game again; it now says that your game is still there.
- Android: a saves file that was cut off while it was copied is always refused, and your saves stay as they are. One cut exactly between two files was taken for whole, and only the saves before the cut came back.
- Android: when restoring saves fails half way, all the saves you had are put back. Some were from the file then, and some your own.
- Android: up to four of the game's files are compiled at once, as far as the phone's memory allows. Many phones compiled only one or two at a time.
- Leftover files of up to 100 MB in the data folder, from a game that ended while it saved its compiled shaders, are removed.
- RecompLauncher shows a copy of the North American disc that matches Redump's record (a `.cue` with one `.bin` per track) as verified.
- The download has the full licence texts of the Vulkan headers.
- A `gamecontrollerdb.txt` saved in Windows' Notepad is read in full. One saved as "Unicode" gave no layouts, one saved as "UTF-8 with BOM" lost its first.
- The screen may turn off, as in other programs, once the game has been paused and untouched for a minute: its menu is open or it waits behind another window. The game kept it lit, on a phone until the battery was empty. The game and its sound wait where they were.
- Android: the phone's screen is asked for the rate of the game's pictures where the frame rate is the game's own, 60 or a number of yours. A 90 Hz screen can then show each for the same time, and one at 120 Hz needn't refresh twice for each.
- What the game draws takes less of the processor: from the start to the first race the game's main thread needed about 7 % less. Good for a phone's battery, and for a computer that only just keeps up.
- The processor rests while the game waits for the disc, where one core was kept busy, and the routines that draw the road and the buildings and unpack the game's files are written anew for current processors. From the start into the first race the game's main work takes about a third less processor time.

## [0.15.1] - 2026-12-25

- Windows: a memory card that a virus scanner or a cloud folder is using at that moment is waited for, two seconds at most, where the game stopped at once with a message.
- iPad: the picture no longer stands still for the rest of the run once you have left the app, or opened Control Centre or taken a call over it, and come back.
- iPad and Android: out of the app the game waits, its sound too, and goes on where it was when you come back. The settings changed in a menu left open and a save being written are finished as you leave, in case the system ends the app meanwhile.
- Android: the game stays sideways when the phone is held upright, where it became a strip across the middle.
- Android: closing the app while a save is being written gives it up to five seconds to finish.
- Another region's or version's disc is called an experimental build in every message, in the launcher and in the app.
- Linux: started from a launcher that is an AppImage (Quiver's Linux download), the build and the game no longer get that launcher's own programs and libraries, and an update uses the system's curl and tar, not ones packed in the AppImage.
- Linux: the bundled compiler ignores a developer's include and library settings (CPATH, LIBRARY_PATH, Nix's, ZIG_LIB_DIR), which could make it build the game against the wrong headers; build.log says when it left one out.
- Linux: when the system's security rules (SELinux, AppArmor) refuse to start the bundled compiler from where the download was unpacked, the message says so, instead of saying the file isn't marked as a program.
- Bazzite and Fedora Atomic: without Vulkan, the launcher suggests rpm-ostree, as dnf can't install there; and a disc kept in the download folder is still found after the folder is moved, though /home is a link there.

## [0.15.0] - 2026-12-25

- Settings menu: "Menu size" (60 to 200%) makes the menu's text larger or smaller, "Picture settings back to the defaults" undoes the Display page's picture settings alone, and "Try it" beside the rumble's strength shakes the controller. Going back to the default controls now asks first, as one press threw away every key and button you had set.
- A settings file a power cut left empty or full of zeros no longer means starting from the defaults: the last good start's settings are used, and the damaged file is kept beside it.
- Turning vsync on in full screen picks the even refresh rate at once, not only after leaving full screen.
- The Windows download is started on Windows before it is released, and the game can use folders deeper than 260 characters where Windows allows it. The Mac app tells Finder which macOS it needs (14.5), so an older one says so before you start.
- The downloads' README says what to do about Windows 11's Smart App Control, drives formatted as FAT, a controller Linux doesn't find, and how to set the game up on a Steam Deck.
- Graphics: short of graphics memory, a texture pack's picture gives way to the game's own and a texture is drawn smaller, and a frame's work waits a moment for its memory, where the game ended.
- Graphics: a window whose picture is refused for a moment (the screen changing mode, the graphics driver restarting, another program full screen) no longer ends the game: it is asked for again; and the log says when no picture has reached the window for three seconds.
- Graphics: two graphics cards of the same name can be told apart, and each card keeps its own file of compiled shaders, so changing between two no longer brings the first start's stutter back. Without a graphics driver the log says plainly that the picture is drawn on the processor, and slow isn't taken for hung.
- Graphics: with the disk full or the folder not writable, the compiled shaders are no longer written anew every two seconds, which kept the disk busy for the whole run.
- Graphics: at exactly the window's size the picture is no longer softened in places; on a phone held sideways it can't come out squeezed.
- Mac: with vsync in full screen, a mode of the desktop's size but a quarter of its sharpness is never chosen.
- Windows: a save, a memory card or settings file copied with a read-only mark is written all the same; every save to it failed.
- Windows: signing out, restarting or shutting down with the game open ends it properly too, the save and the settings written first; a cancelled sign-out leaves it running. Windows doesn't tell a program with a window this the way it tells of Ctrl+C.
- A crash waits, two seconds at most, for a save or the settings being written at that moment, which were lost with it.
- Android: "Back up saves" and "Restore saves" in the app write and read a zip of the memory card, flash memory, earlier saves and settings, for a new phone or before uninstalling; a restore can be undone at once.
- Android: "Restore and restart" in the settings menu opens the game again; it only closed it.
- Building the Android app tries again when a server refuses one of its downloads.
- Settings menu: "Quit the game" asks first; "Copy details for a report", "Save a screenshot" and "Open the data folder" on the Game page; on Android the phone's Back button opens and closes the menu instead of leaving the game.
- Android: copying a disc and building go on with the screen off or another app open, with a notification saying how far they are; Android could end them halfway.
- Android: what a build has compiled is kept, so a stopped build goes on where it was and an update compiles only what changed. A file whose compiler Android ended for want of memory is compiled again on its own.
- Android: when the game stopped with an error or for want of memory, the app says so when you are back in it.
- Android: "Stop" ends a copy or build, and "Remove the game from this device" frees the disc copy and the build, gigabytes; the saves stay. The app's buttons no longer lie under Android 15's status and navigation bars.
- Android: a cloud folder still loading is waited for instead of being read half; room Android can free itself counts as free; a device without a file picker is told so. A controller's rumble has the permission it needs.
- F12 saves the picture as a PNG in `screenshots/` in the data folder, unless F12 is one of your controls.
- The window opens where and as large as you left it (maximized too), always within the screen, and can't be made too small to use.
- After the computer has slept the game waits, its settings open (Game page: *Pause when the computer sleeps*, on). Off unless you tick them: pause when another window has the focus, and when a playing controller is disconnected.
- After the computer has slept the game goes on where it was; its clock used to jump ahead by the whole time.
- The "F1 or Esc: settings" hint shows at the game's first start only.
- Controllers: the Share button, back paddles and touch pad can be bound; steering wheels SDL has no layout for work as a controller; a `gamecontrollerdb.txt` in the data folder or beside the game is read; on Linux a controller your account may not read is named, with what to install.
- Alt+Enter works with the keypad's Enter too, and the picture follows the window's size while you drag its edge.
- Sound: when it keeps running dry a little more is held ready until it is calm again, so it stops crackling; changing the volume can't hold up the game; two devices of the same name can be told apart.
- Graphics: if the best graphics card's driver won't start, the next card is used; a processor-drawn one is taken last.
- Graphics: without enough graphics memory for the internal resolution, MSAA, SMAA or FSR you chose, the game lowers it or goes without and says so, instead of ending.
- Graphics: AMD FSR 1 no longer reads past the picture's edges when it sharpens (a wrong line of pixels there on some cards); textures share memory, so new scenes load with fewer hitches; without vsync a G-Sync or FreeSync display keeps following the game.
- After a start that never showed a picture, the next one leaves other programs' Vulkan overlays out; `QILIN_VULKAN_LAYERS=off` always does.
- Crash reports say what kind of crash it was and where, and on Windows a box gives the reason when the game was started without the launcher. The log names the computer, the graphics driver, overlays and the settings you changed, and says when the game has stood still for ten seconds.
- Short of memory, the game waits a moment for it instead of ending at once.
- Ctrl+C, closing the console window, or signing out ends the game properly, with the save being written finished; on Linux and macOS closing the terminal it writes to no longer kills it.
- The settings file isn't written when nothing changed; an edit you make while the game runs is kept as `.edited`; a settings file that is a link stays one.
- The launcher is new (40): the big files can go to another folder or drive, split disc images are joined, the window speaks German, French, Spanish and Italian, and a stopped download goes on where it was. The first start after this update compiles the game once in full; later updates compile only what changed.
- Building it yourself: a source file whose download is refused is tried again three times before the build stops.
- Sound CPU: at the end of a run (a stop, or the game returning to the boot ROM) the sound chip is no longer unhooked from the lifted sound CPU while that CPU's thread is still running: its session lives, as the disc's CD audio does, until the process ends. The chip's hooks are also published atomically now (shared files from Toy Commander), where they were a plain struct written under that thread, a data race at exit.
- Sound CPU (shared with 18 Wheeler): the sound driver's register writes and reads reach the sound chip at the driver's own time, not when the computer ran its thread. A timer interrupt taken late (a slow wake, a busy computer) keys its notes on at the timer's tick, and the main loop's writes land at its own clock under the cycle budget. The mixer stays 3 ms behind the present to leave room for that (the chip's `sound::sync_to` and access time, from Toy Commander's shared sound code).
- Fixed two menu choices that would have stopped the game ("a jump or call to an address with no function"): going back from the list of rounds to practise on a race's opening screen, and opening a car's kudos records from the car model list. The recompiler now finds callbacks known only from a pointer that set the next function's arguments and run on into it, whatever their length and wherever their epilogue ends. (The crash in 0.13.0 on choosing Time Attack's city was Test Drive's, fixed in 0.13.4 and 0.13.10, #12 and #9: the two modes share that screen.)
- The mouse cursor hides after three seconds without the mouse over the game's window, and comes back when it moves, clicks or scrolls, or leaves the window (shared from Toy Commander).
- Texture packs (shared from Toy Commander): a mip-mapped 16-bit texture has one name. The three texels stored before its smallest level, which nothing draws and the game never writes, are left out of its hash; they held whatever video memory had before, so the same texture was dumped under several names and a replacement matched only some of the time. A replacement saved under such a name is still used when those bytes match, as before.
- Settings and captures: the settings saved by F3, full screen (F11, Alt+Enter), closing the menu and the game's own sound option, and F9's capture for a report, are written on a thread of their own. They were written, with a sync to the disk, on the thread that presents the picture, which stopped while the disk worked (a moment for the settings, longer for a capture of several pictures). The newest settings are the ones written; a failure is still said in the menu and the log; quitting and a fatal stop wait for what is being written.
- Saves: a fatal stop (an error message and the end) right after the game saved, or just after the settings changed, writes them before the end, as quitting does. They were lost.
- Sound CPU (shared with 18 Wheeler): the driver's timer interrupt comes on time again, about 2 samples after the timer's wrap on average (over 60 % at once) instead of about 14 (a third of a millisecond). The thread wakes a little before the interrupt and waits the rest out without running the driver. That costs about a tenth of a host core on Windows: the game takes 0.37 of one in its menus, against 0.29 before and 1.1 before the cycle budget.
- Sound CPU: a slow-waking computer (wakes from a timed wait later than about 0.65 ms) no longer turns every idle wait of the sound driver into polling. A stopped game clock (the settings menu) no longer lets a driver held by its cycle budget run on a millisecond every quarter of a second.
- Sound CPU (macOS, iOS): the driver's waits time out on the monotonic clock. Before, the system clock being set back (a time server's correction) could stall the sound driver for that long.
- Sound CPU (shared with 18 Wheeler): the sound driver runs no faster than the Dreamcast's sound processor could, instead of going round its 64 channels tens of times faster than the chip and holding a host core all the time. Its interrupts and timers keep their timing. The whole game now takes about 0.2 of a host core in its menus instead of 1.1, and 18 Wheeler about a third of one on its way into a race instead of nearly all of one. `QILIN_SOUND_CPU_MHZ=0` lifts the limit.
- Sound CPU: a store from the main CPU to sound RAM (a command for the driver) wakes the waiting driver at once, instead of up to a millisecond later.
- Sound CPU (shared with 18 Wheeler): the sound driver's thread sleeps while the driver only waits, until its next timer tick, the next sample's interrupt or a store from the main CPU, instead of holding a host core all the time. A store of a value already there, the frames of the calls its main loop makes, and a register store that changes nothing no longer count as work; 18 Wheeler's thread now sleeps three quarters of the time while it is silent and about half of it in its menus. (In a race both games' drivers scan their 64 channels' state without pause, which is work, and keep their core.) `QILIN_SOUND_STATS` also says how long it slept, what kept it awake and where in the driver.
- Sound CPU: a timer reloaded in its own interrupt's handler counts from the timer's wrap, as on the chip, so a late wake or a busy computer no longer stretches the driver's tick (music tempo, envelopes); a reload so late that the timer has wrapped again since gets the next interrupt at once, so no tick is lost.
- Sound CPU: the one-sample interval interrupt (bit 10 of SCIPD and MCIPD) is raised at each sample, as the AICA's manual has it. A driver starting the chip's own DMA, which the port doesn't run, is logged once.
- Sound chip (shared with Toy Commander): each channel's envelope is played (attack, the two decays and the level between them, key-rate scaling, the loop-start link), a key off fades out at the channel's release rate instead of cutting the sound at once, and the LFO's vibrato and tremolo are played; the effects DSP runs the sound driver's own program (reverb and echo through its ring buffer in sound RAM); each channel's resonant low-pass filter is played with its own envelope, its cutoff following Yamaha's chart (about an octave per 0x200) instead of opening far too soon.
- Sound chip: the effects DSP reads its program as the Dreamcast's chip lays it out, not the Saturn's (TEMP's addresses, the ring buffer's address and each step's coefficient came from the wrong bits, so the reverb and echo read and wrote the wrong places with the wrong gains); a quiet signal through the DSP's ring buffer keeps its low bits.
- Sound chip: 4-bit ADPCM's difference from one sample to the next is held to 15 bits, as the chip holds it, so a loud sound no longer sticks at the top or bottom of the range with a DC offset to its end; the output's DC offset is taken out below 4 Hz, as a line output does, so it no longer uses up the headroom and gets squeezed by the limiter.
- RetroAchievements (Windows): the sets are evaluated once a console vertical blank (60 a second), as on the console, instead of once for each of the port's blanks, which follow a race's frame rate: at 144 a second (or unlimited) every timed condition ran 2.4 (up to 16) times too fast. In a race drawn faster than 30 they are evaluated after each of the game's physics steps, on the game's own values, instead of on the cars shown between steps with their velocities in the port's units.
- RetroAchievements: a server error, a lost connection (unlocks kept and sent later) and its return, and a completed set are said in the game, not only on the RetroAchievements tab; the session's periodic work (retries of pending unlocks, pings) goes on while a race is paused or the menu is open.
- Android: a fatal error or a stop is shown in a message box pointing to "Save troubleshooting log", instead of closing the game without a word.
- iPad: a broken link in the app's folder no longer ends the search for the disc image there (the images after it were missed).
- A disc whose program isn't the build's says which disc the build was made from (title, product, version) and names the image started; a disc reader's error names the image once, not twice; the log says what was started (image or folder, the program's, IP.BIN's and the intro's sizes).
- RecompLauncher: the race frame rate, the picture's shape, the internal resolution, the draw distance, vsync and stereo or mono can be set from the launcher.
- Time Zone Select opens at the computer's own time zone (its offset from UTC, daylight saving included, to the nearest hour) instead of Pacific time, as Clock Settings already starts at the computer's time. Scripted runs with `QILIN_CLOCK` keep the game's default.
- Other regions' discs (built unchecked): the launcher's start-a-program and the console's language and sound-mode queries are found in the program by their shape and replaced as on the North American disc, so the game starts again when its attract demo hands back to the launcher, and follows the language and stereo or mono of `msr.ini`, instead of stopping there. `qilin lift --unchecked` lists what it found.

## [0.14.4] - 2026-12-21

- Expand Dreamcast disc detection and graphics controls.
- Match race camera velocity to the interpolated car pose.
- Redact local profile paths in crash reports and GPU captures.

## [0.14.3] - 2026-12-18

- Fix the GCC 14 build by trimming the intro's decoded audio buffer at the ADX end marker.

## [0.14.2] - 2026-12-18

- `msr --version` and `msr --help` answer (exit 0) instead of opening the log, which moved the last run's to `msr.old.log`, and stopping on a file named `--version`.
- `qilin identify`: the North American disc whose `MSR.BIN` isn't the known file is called what it is, a damaged or modified dump to check against Redump or dump again, instead of "a release of the game this port hasn't been checked with"; text that isn't UTF-8 (a Latin-1 file name, a system message in the code page) no longer makes its JSON answer unreadable; a failed write of its answer exits 2 instead of 0; `--build` without a value or given twice is said so; a path that can't be made UTF-8 gives a JSON answer instead of an abort.
- `qilin`: an empty (0-byte) track file is reported as empty (copy or download it again) instead of "isn't a whole number of 2352-byte sectors"; `armlift` on the game's `MSR.BIN` stops with a message instead of lifting the SH-4 program as ARM code over the sound driver; an option where a value should be (`--out --unchecked`) is refused; `extract` looks for the boot file before writing a gigabyte; a file read short or a folder given as a file is refused; JSON printed to standard output is checked to the end; `--help`; `--unchecked` in the usage.
- The intro movie keeps its pictures with its sound after a stall (a window dragged or resized, a PC that hitched) instead of racing to catch up, and can be skipped, with the window answering, while it waits for a picture.
- The intro's sound: a stream cut short plays what it has instead of nothing, CRI's end-of-stream frame ends it instead of a burst of noise, and an encrypted stream is refused instead of played as noise.
- A rival's lights fade in as its car comes into view at more than 30 pictures a second, instead of snapping on.
- The sound driver's bus error is reported at the sound CPU's instruction, with its registers, instead of the SH-4's (0 in a release build).
- A write to the boot ROM (a null-pointer store) is dropped, as the console drops it, instead of stopping the game; a zero-byte stream transfer fails instead of raising an endless DMA end.
- Guest threads (the game's tasks) get 8 MB of stack, as the main thread has, on every system: on Linux and macOS a task with deep calls crashed with no report at 1 MB.
- The ARM lifter stores a base register written back by the same store as it was before (`str r0,[r0],#4`), and a word loaded into the pc is a word address; the SH-4 lifter stops on an instruction run in the precision it isn't defined for (fmac, fipr, ftrv, fsca, fsrra, fldi0/1 in double precision; fcnvsd/fcnvds in single) instead of running it, and no longer writes `rN = rN;` (Clang's -Wself-assign).
- Differential test: functions right in any floating-point mode are tried in other modes again (the marker it looked for had gone, so none were); mode stops no longer count as reading FPSCR; a run that tested nothing, or crashed the harness, fails; a `--gen` folder without an `rts ; nop` function is said so.
- Players' downloads: the Windows README can no longer be shipped cut off by a template mistake; RecompLauncher's saves and settings panels follow `MSR_SAVE_DIR` too (`--save-env`); release notes list every download whichever workflow creates the release, with a link to the changes; the Android APK's version is checked against CMakeLists.txt as the other downloads' are.
- Android: a disc the check refuses shows what identify said ("This disc isn't a version this download knows...") instead of "Disc check failed (3)"; after a failed build or import, "Save troubleshooting log" saves the build log; a build that ends after the player left the screen no longer crashes the app; the folder picker's text says the disc needs a folder of its own (Android doesn't let an app open Download itself).
- Docs: THIRD_PARTY.md lists what the Android APK carries; README and the Android workflow say what the emulator check runs (an x86_64 self-test build); the macOS README lists the iOS kit; docs/platforms.md's launcher version and runner; comments no longer call the project GPL-3.0 (LICENSE: all rights reserved).
- A build made unchecked from another release's disc, started with a different image, says so and what to do, instead of "this build plays only the North American disc".
- Tests: the boot ROM's GD-ROM calls are tested (a stream piece by piece, the zero-byte and over-long transfers, a stream ended by a new one, a DMA read, the high-density table of contents, a program start forgetting requests).
- Tests: the folder drive's test folder is named for the program, so 18 Wheeler's tests running at the same time no longer remove it.
- Android (from 18 Wheeler's app): a cue sheet with a UTF-8 byte-order mark no longer loses track 1; a sheet naming a track twice in different case copies it once; other files in the chosen folder with the same name or a "/" no longer refuse the import (only the disc's own files must be unique); the free space is checked before copying, and replacing a disc no longer needs room for two copies; error dialogs say the message, not "java.io.IOException", and a failed build shows the build log's last lines; "Save troubleshooting log" saves msr.log, msr.old.log and the build log in one file; a file picked as a CHD is checked by its header before it is copied; a double tap on Play no longer ends the game just started; Play without a controller says there are no touch controls; the screen stays on while copying or building; a language, font-size or display-size change no longer ends the game or the copy under way; the app has its icon; the device compiles several lifted files at once; TVs get their low-latency mode. A plain-Java check (`tools/player-kit/android/check-java.sh`) runs in the APK workflow.
- Only one copy of the game runs on a data folder: a second (Play pressed twice, a shortcut beside the launcher) says the game is already running and ends, instead of moving the first's log to `msr.old.log` and writing its settings and memory cards over the first's.
- At more than 30 pictures a second, a race restarted mid-race settles its cars on their true values instead of on velocities shown in the port's units (a quarter of the game's at 120) and poses between steps.
- Recompiler: the floating-point exit modes settle however deep calls are nested (after 16 rounds they were left part way, without a word, and the outer callers lifted for a mode their callees no longer returned in), and end for recursion whose mode flips each round; a pool word code may write (the libraries' handler table) is called where it points at run time, not at the function it first held; a literal the code reads or writes through, or whose bytes use a register no caller sets as an address, is a pointer to data and no longer made a function from whatever its bytes decode as (18 Wheeler's European disc had five such functions; this disc's lift is unchanged); the ARM lifter stores a base register that the same `stm` writes back as the ARM7 does (the old value only as the lowest register).
- Disc images: a cue or gdi sheet saved as UTF-16 (Notepad's "Unicode") or with classic Mac line ends (CR alone) is read instead of refused ("NUL in track sheet", or one long line).
- A stop on one of the game's tasks (a guest thread, on a stack of its own) shows its call chain; the report showed none.
- Tests: the widescreen's view (widened from the game's own values each picture, never twice over, a value the game sets again widened anew, menus at 4:3), the race's setup at high frame rates, the deep and recursive exit modes, calls through writable pool words, literals read through, `stm` with the base in its list, UTF-16 and CR-only sheets, a task's backtrace.

## [0.14.1] - 2026-12-18

- Windows players can opt in to RetroAchievements Casual mode from the RetroAchievements tab in F1 settings. Sign in there to load achievements for the disc and record unlocks during that session.

## [0.14.0] - 2026-12-17

- Another region's or version's disc of the game (its bootstrap names Metropolis Street Racer) is now taken by the launcher: `qilin identify` answers it as "a release of the game this port hasn't been checked with, so it is built unchecked" (exit 0, `"checked": false`) with its title, product, version, `MSR.BIN`'s and IP.BIN's SHA-256 and where to report it, instead of refusing it; the download's steps (desktop and Android) pass `--unchecked` to `qilin lift`, which the USA build ignores. Its saves go to the same memory card as the USA disc's. README "Your disc" has a new "Other versions" paragraph.
- Tests no longer fail only because other builds are loading the computer: the sound output test waits for SDL's dummy device to ask for samples (up to 30 s after the old minimum) instead of judging after a fixed 300 ms or 0.3-0.6 s of puts; shinobi_aica_test gives the sound CPU's thread 30 s rather than 2 s to leave reset.
- Another region's or version's disc can be tried unchecked: `qilin lift --unchecked` lifts a program the port doesn't know with the control flow the recompiler finds on its own, and the game then stops at the first indirect jump or call it couldn't follow, with the disc's title, product number, version and hashes to report. The build-specific places the port's own parts use (the console settings, the launcher, the frame rate, the widescreen) are a row per build beside its known build (`msr/recomp/game_places.hpp`); the frame-rate setters and the race clock's steps can be found by their shape, and the frame rate takes the program's own display refresh instead of assuming 60 Hz (a PAL program at 50 Hz runs its blanks at 50). The North American disc's lift is byte-identical.
- The errors log (`run-errors.log`, whose last lines the launcher shows after a crash) no longer gets a progress line every five seconds ("msr: 120 s: ... pictures shown"), which pushed the real error out of view: the line is now a debug option, `QILIN_PROGRESS=1`.
- iPad: when the app leaves the front (Control Centre, a call, the home screen), drawing stops at that moment, as the system requires, instead of at the game's next look at its events, by which time a picture could already have been sent to the GPU in the background.
- On a 50 Hz screen with vsync on, the game no longer runs a sixth slow: pictures are presented at most at the screen's rate instead of each present holding up the game's 60 vertical blanks a second.
- A race frame rate the PC can't keep up with no longer puts part of the game in slow motion (the race clock, the scenery, what moves a set step a picture): the game is told the rate the pictures really come at, up to the one chosen.
- Disc images: a CUE or GDI sheet whose track names aren't UTF-8 is reported as such (save it as UTF-8) instead of "The recompiler failed", and a disc on a RAM disk or network mount that can't give its files' full paths is read all the same.
- Extracting the disc to a drive without room for it now says how much space is needed, before writing anything; it failed near the end with "cannot write <file>".
- A crash in a game task started by another task is reported as a crash, instead of the program failing with no report.
- The game's exit and the soft reset (A+B+X+Y+Start) finish writing a save in progress before the program ends; a save made just before was lost.
- A streamed disc read that the game finished with no longer stops the game when the loader asks about it once more ("a transfer from a stream that isn't open").
- After an interrupt, the game's floating-point rounding mode is put back as it was (it stayed at round-to-nearest).
- A sound output chosen in the settings and then unplugged (a USB or Bluetooth headset) no longer leaves the game silent: the sound moves to the system's default output.
- Overlapping see-through surfaces at the same depth are blended in the order the game drew them, and a scene with more than 64 see-through shadow volumes no longer stops the game (the rest are left out, with one line in the log).
- A display that briefly loses its picture (a monitor plugged or unplugged, a mode switch) no longer ends the game; it waits up to five seconds for it to come back. Android: the swapchain is no longer rebuilt over and over on phones held in landscape.
- Closing the window while the settings menu is open keeps the changes made in it; a settings file that can't be saved shows a message on screen; binding a control while the left stick is pushed binds the button pressed, not a D-pad direction.
- A save is written even when its history copy can't be made (the log says so); before, the save itself was skipped. A looping sound whose loop is empty ends instead of stopping the game.
- Launcher: a CUE or GDI sheet whose track names aren't UTF-8 gives a message instead of crashing; a download error that merely contains "403" or "429" is no longer reported as GitHub's rate limit; crash reports include the newest F9 capture; two results finishing in one frame are both shown; macOS no longer leaves an `open` process behind for each button that opens a page. Windows: a game restarted by "Restore and restart" writes to the same log as before.
- The end of the intro movie's sound is no longer cut off: after the last picture the rest of it plays out (at most 3 s, still skippable).
- After a restart (the attract demo handing back, LAUNCH BROWSER) that follows a race drawn at more than 30 pictures a second, the game's start-up runs at the console's 60 Hz again, not at the race's rate.
- README and docs/runtime.md describe the widescreen HUD as it is (its corner pieces at the screen's corners) and say the USA disc's text is English whatever the language setting.
- Go back to the title screen when LAUNCH BROWSER is chosen, instead of stopping the game (the port has no web browser).
- Stop a second crash after the game stops or ends: the disc and its CD audio stay open while the sound thread still reads them.
- README: a "Your disc" section says which release works (USA `MK-51012` 1.010), which files the download reads (`.cue`/`.bin`, `.gdi`, `.chd`; not `.cdi`, `.iso` or an archive), how to make one from your own console and how to check it (`MSR.BIN`'s SHA-256 and `qilin identify`'s answer).
- `qilin identify` on a disc this download doesn't support now names its region and the kind of file chosen (".gdi image"), as well as its product and version, and, run without `--build`, the release(s) the download is for.
- The download's README lines up its "What's in here" list (the long "Play Metropolis Street Racer" name pushed the first line out of its column).
- The launcher: a build that fails because the drive filled up says so, naming the drive and its free space (it said only "failed (exit code 1)", with "No space left on device" in build.log), and its text wraps only between words (a file type such as `.wbfs` was split as "(." and "wbfs").
- Windows: the data folder's `.lock` file is no longer left behind after the game closes. It is deleted when it is let go, by the game or by Windows however the game ends, as in Billy Hatcher; a player took the one left there for a sign the game hadn't closed properly.
- Android: every release now has an APK (`-android.apk`) that builds the game on the phone or tablet from your own disc, with no PC needed. It's signed with the same key every release, so updates install over it; an earlier preview APK must be uninstalled first. You can choose a CHD file, or a folder holding a GDI or CUE sheet and its track files. The game is now linked without OpenGL ES (it draws with Vulkan), which the phone's build was missing. Android's own rotation of the picture is used, so it's no longer shown sideways and stretched in landscape. CI builds the APK and runs its on-device toolchain in an Android emulator before each release.
- The recompiler (shared with 18 Wheeler--QilinRecomp) now also finds functions that follow nop padding after data and are reached only through a table of pointers.

## [0.13.10] - 2026-12-16

- Fix the Test Drive crash after choosing a city: the recompiler now finds the callbacks the game reaches only through stored pointers (#12, #9).
- Take controller and keyboard input in the settings menu every time it is opened, not only the first time.
- Put the build's version and platform on the first line of every log and crash report.
- Stop a clipped sample's overshoot carrying into the following samples of ADX music and sound.
- Stop the game crashing when a disc folder holds an entry it can't read.
- Tell the player what to do at the wrong-disc and LAUNCH BROWSER stops, and name a missing `IP.BIN` or an intro over the size limit in the log.
- Correct the README: the Mac download needs macOS 14.5 (not 10.15), widescreen and high refresh rates are done, and the Aspect ratio and Frame rate settings are named.

## [0.13.9] - 2026-12-15

- Lift the indirect Test Drive callback used when choosing a city.
- Fix Windows descriptor-pool compiler warnings and use valid CUE test sector positions.

## [0.13.3] - 2026-12-14

- Fix Windows launchers reporting a complete player kit as incomplete
- Fix a compiler error in the desktop launcher build
- Verify recovered Dreamcast restore transactions
- Handle long Windows launcher input and tool paths
- Fix Windows launcher reopening player kit files
- Publish display state only after a successful present
- Recover playback across audio device and queue changes
- Journal Dreamcast save restores until the staged replacement commits
- Keep Dreamcast memory card writes and save snapshots consistent during retries
- Keep the active Android game intact until its replacement is ready
- Recover Android on-device builds and serialize game imports
- Keep Dreamcast screen captures and RAM dumps aligned with picture requests
- Preserve pending F9 reports on exit and track accepted presents
- Finish F9 reports with the readable frames collected
- Keep settings navigation in focus and consume picture preview presses
- Route Escape to active settings widgets and reset menu state between visits
- Track settings shortcuts in event order and honor binding deadlines
- Keep settings menus usable after resizing, reopening and controller changes
- Fix Vulkan settings menu initialization and format recovery
- Select a compute-capable Vulkan queue from complete device lists
- Fix swapchain capture policy and reject oversized headless resizes
- Honor screenshot cancellation and complete requests on window close
- Use FSR only for supported viewport upscaling
- Reuse Dreamcast framebuffer attachments and descriptor capacity
- Reclaim idle Dreamcast texture upload buffers

## [0.13.2] - 2026-12-14

### Fixed

- Fixed Windows launchers reporting a complete player kit as incomplete when opening the icon object or another file with an extended-length path. [Issue #11](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues/11)

## [0.13.1] - 2026-12-13

### Changed

- **The lifted code keeps RAM's base in a register** (as Toy Commander's lifter does): each function copies `rt::g_mem` into a local at its start (`QILIN_MEM`) and passes it to the memory accessors (`rt::ld32(mem, a)`), where the global was loaded again after every store and call (a four-push prologue loaded it four times). The game's program is 1.5% smaller (26.8 to 26.4 MB), and the scripted first race (docs/runtime.md, 176 s) used 28.2 s of the game thread's CPU instead of 31.0 (two runs each); the physics log and car states are byte for byte the same.
- **Saves are written off the game's thread** (Toy Commander's `SaveWriter`, `dreamcast/src/save_history.cpp`): a memory-card block or a flash write copies the contents and returns; a writer thread writes the file safely (a temporary file, flushed, renamed over) and makes the save history's backup before the first write of a save. Each block was a whole 128 KB file written and flushed on the game's thread: 8.5 ms on average, up to 28 ms, measured on this PC's drives; a save of many blocks now writes the card once. A write that fails is logged and the next block refused, as before; quitting, a restart and a stop wait for the writes in hand.
- **Smoother edges at a higher internal resolution** (shared `host/shaders/plain.frag`, from Toy Commander): where the picture is drawn larger than the window shows it (supersampling), each window pixel is now the average of the frame's pixels under it, in linear light, instead of one bilinear tap that skipped most of them. `qilin_vktest` checks a 4x picture of one-pixel stripes comes out as their average.
- SMAA runs at its ULTRA preset (was HIGH): fainter edges found, and long and diagonal edges followed further.
- The host layer (`host/`) is its own shared group, `host`, carried by all three Dreamcast ports and Tokyo Bus Guide--QilinRecomp (PlayStation 2), with Toy Commander's as the master (`tools/shared/manifest.json`, `tools/shared/host.sha256`). Merged with Tokyo Bus Guide's: SMAA and FSR 1 in their own file (`host/src/post.cpp`), the pipeline cache's and cache files' code, the picture's layout, the sticks' dead zone; with vsync and low latency the swapchain keeps the fewest images, waits for a picture are bounded by the refresh's budget, and a dropped picture is reported. The data folder is `MSR_SAVE_DIR`, then `QILIN_SAVE_DIR`, then on Windows a kit's `data_folder`, then the per-user folder, as before. New host tests: `qilin_layout_test`, `qilin_pipeline_cache_test`, `qilin_paths_game_variable_test`, `qilin_audio_out_test`, `qilin_folder_lock_test`, `qilin_cache_file_test`, `qilin_analog_test`.
- **The code shared with the other Dreamcast ports is now identical copies, checked** (`docs/shared-code.md`). `host/`, `dreamcast/`, the player kit's scripts and the CI workflows are Toy Commander--QilinRecomp's files, copied by `tools/shared/sync.py` and checked by a new ctest, `shared_files_check`; what differs between the projects is in `tools/game.conf`. The build calls the shared CMake functions (`host/host.cmake`, `dreamcast/dreamcast.cmake`): the libraries are now `qilin_host_msr` and `dreamcast_menu_msr`. The program's log, crash reports and priority are the shared `dreamcast/src/program.cpp`, and CD audio reaches the sound chip through `dreamcast::CdAudio` (`shinobi/src/disc_audio.hpp`).
- **The console below the lifted Shinobi library moved to `shinobi/`** (namespace `shinobi`): the boot ROM's system calls and font, the on-chip registers, the real-time clock, the drive and the sound CPU, with their tests (`shinobi_port_test`, `shinobi_aica_test`; once `msr_port_test` and `dreamcast_aica_test`), in the new library `shinobi_hw`. They and `recomp/` are the `lifted-shinobi` group, the same files in 18 Wheeler--QilinRecomp, of which this repository is the master.

### Fixed

- **Races drawn above 30 pictures a second no longer start in the air, off the track** (issue #7). To draw the cars between their physics steps, the port keeps each car's pose from the last step and puts it back before the next. It kept those poses after a race ended, and put them back over anything else that had moved the car since. The next race's first step (or a restart's) then put the car back where the last race had left it: in the air, off the track, sometimes a race that could not be finished. The port now notes what it last wrote to each car. A pose or wheel angle the game has changed since (the grid, a restart, a reset onto the road) is taken as the truth, and the cars are forgotten when the race ends. When the game leaves a race, only the words still as the port wrote them are put back: the cars' memory may already be something else's. A scripted race with the throttle held, crash into the first barrier included, steps the car exactly as at 30 at 60 a second (1,898 steps), and the same as before this change. `qilin_tests` covers a restart in the race and a new race in the same car's memory; both failed before the fix.
- **Split screen: each viewport's fade of a car's lights starts from the true value.** The second viewport faded from the value the first had shown between physics steps, and left that as the light's true value.
- **An unwind through a race's physics step or task runner** (a guest thread's `longjmp`) no longer leaves the port at the game's frame rate, the task runner marked as running, or half-made records of the cars.

## [0.13.0] - 2026-12-10

### Improved

- `ftrv` (the 4x4 matrix times a vector the game transforms its vertices with, the hottest floating-point helper in a race: about 9% of the game thread's time in a sampled race) works out its four rows at once with SSE2 on x86-64 and NEON on ARM64 (GCC and Clang), in the same order and rounding as the scalar definition, which MSVC's ARM64 builds and the differential test's QEMU mode keep. `qilin_tests` compares the two on 400,000 random and special operand sets (zeros, denormals, infinities, NaNs, terms that cancel), rounded to nearest and toward zero: no difference.
- Windows: the game runs at above-normal priority, so other busy programs (a build, say) don't take the processor from its threads for long stretches (Grabbed by the Ghoulies--QilinRecomp's change: its worst frame under a background build went from 1.6 s to about 150 ms). `QILIN_PRIORITY=normal` keeps it normal.
- The sound CPU's thread (the lifted driver, `msr/src/sound_cpu.cpp`) spent most of its time on locks and the bus: each of its 40 million or so sound RAM accesses a second took the ARM's bus lock and the sound lock and went through the bus's device lookup. It now reads and writes sound RAM straight from the chip's array and keeps the sound lock from one access to the next, letting go at a register access (whose device functions take it themselves) and at an access or poll that finds another thread waiting, which then gets it first (`sound::lock_wanted`). A reset still can't fall between an access's check and the access: a reset write takes the sound lock as well as the ARM's bus lock, which is now a plain mutex. In sampled races the thread's time in locks went from 54% to 24% and in the bus from 20% to 3.5%, and the driver's main loop turns about 2.7 times as often on the same core (0.5 to 1.4 million polls a second); its timer interrupts stay at 1,002 a second, and the captured sound differs from the old build's no more than two runs of the old build differ. It still holds a core: Manatee's main loop never waits (every turn writes a chip register and a channel's record, a round of the 64 channels), its timer interrupt comes 1,000 times a second, and Windows' finest sleep that can be woken early ends 0.2 to 1 ms late (a condition variable's, about 15 ms), so a sleeping driver would take its interrupts and start its notes late. `QILIN_TRACE_BUS` keeps the old route, so the bus still lists the sound CPU's accesses.

### Added

- `QILIN_SOUND_STATS` also logs the sound CPU's polls, sound RAM and register accesses, FIQs and sleeps a second.
- `QILIN_RENDER_STATS=1` logs, every ten seconds, where the renderer's time goes: the scene built on the CPU, the wait for the last render's GPU work, the commands recorded and submitted, and that work's own time on the GPU (two timestamps around it), each a render on average and at worst.

## [0.12.0] - 2026-12-10

### Improved

- Let direct GPU frames use two window presentation slots, with independent Vulkan command buffers, descriptors and acquire semaphores.

- Batch equal-depth translucent triangles in the CPU sorter and write sorted indices directly to the mapped draw buffer.

- Build Vulkan vertices and indices directly in alternating mapped buffers and compute the depth range as vertices are emitted.

- Decode textures directly into alternating Vulkan staging buffers so uploads need no extra pixel copy after waiting for the GPU.

- Decode packed PowerVR colour textures eight pixels at a time on x64 and build Morton address tables with bit operations.

- Keep adjacent textures cached after unrelated video RAM writes and reuse texture bindings across strips in the same render.

- Advance muted and discarded PCM voices without decoding intermediate samples, and read and mix disc audio in contiguous batches.
- Match ordered scenery fields in one pass and prepare interpolation once per simulation step at high frame rates.
- Feed the audio device from a circular queue, with no queue compaction or intermediate callback buffer.

- Read ahead on a background thread for streamed disc-image DMA. Discard stale batches when a stream is replaced, aborted, or reset and use the normal disc path when a requested batch is unavailable.
- Read adjacent sectors from extracted disc folders in one host file read and zero-fill gaps in batches.
- Read CHD sectors directly from cached hunks and keep several recent hunks to speed up nearby seeks.
- Copy G2 sound RAM DMA in both directions under one mixer lock, including transfers across main RAM mirrors. Render elapsed audio before mirrored refills overwrite samples.
- Transfer geometry and textures in bulk over graphics DMA, including across RAM mirrors. Gather interleaved VRAM directly into RAM for readback.
- Decode complete tile-accelerator packets directly from DMA bursts, keeping only a split packet between transfers.
- Store polygon and modifier-volume strips in their hardware lists as they arrive, and reuse vertex indices through a three-corner window when drawing strips.

### Changed

- Renderer, on wide screens: a picture with a 2D panel against the screen's left or right edge, its full height, is shown at 4:3 (the game composed it for that frame), and a 2D sprite covering more than the whole screen (a fade) is spread with the scene to cover the wider picture. The HUD viewports take up to four centred rectangles: a piece wholly inside one stays where the game draws it and joins no group. Render and HUD tests cover each.
- Widescreen races: the HUD's corner pieces (This Lap, Target Time, the speedometer) move out to the wide screen's corners, keeping the game's own margins; pieces in the middle stay there. This is Toy Commander's HUD placement (`dreamcast/src/hud.cpp`), now shared: `msr/src/game.cpp`'s `hud_viewports` gives the race's 4:3 screen as one player. The renderer, the video code and the pixel shader are now the same in all three ports.
- Interrupts are delivered as in 18 Wheeler, through two game hooks (`dreamcast/src/game.hpp`): `graphics_interrupt` (level 6) and `system_bus_interrupt` (level 4). Level 4 now runs the game's handler while any event enabled in IML4 is pending (normal, external and error), instead of acknowledging and raising each normal or external event again for it; none is taken while SR.BL is set. The physics log of the documented race script is byte-identical before and after.
- The recompiler's sources (`recomp/src/`, `recomp/runtime/`) are 18 Wheeler's, byte for byte. This game's own builds and disc moved to `msr/recomp/known_builds.cpp`; fatal messages still start `msr:` (from `QILIN_APP`).
- The settings file and the F1 menu are the same code as Toy Commander's and 18 Wheeler's. From Toy Commander: `aspect` (auto, or width:height from 4:3 to 4:1) is read and written, and the Display page offers it with a sentence on what widens; Toy Commander's retired `hud_*` keys are read without complaint; the sound device list isn't shown on iPadOS, where the system chooses; anisotropy, msaa and language each give one sentence for a wrong value without the number's own.
- Scripted runs share one parser with Toy Commander and 18 Wheeler (`dreamcast/src/frame_tools.cpp`, from 18 Wheeler's, with Toy Commander's held repeats): `QILIN_PRESS` takes analogue values (`rt=210@1100+800`, `stick-x=90@1370+30`, 128 the stick's centre), a port in front (`2:a@500`), `QILIN_PRESS_2` to `_4` for ports 2 to 4, and a hold on a repeat (`a@100-400/40+5`); a script that is wrong anywhere is refused by event. `QILIN_SHOT` also takes just the pictures listed (`<folder>,@600,840`) and makes its folder; `QILIN_PICTURES=<n>` ends the run once picture n is shown and captured; `QILIN_WAV` is closed whole at the end; a capture reuses one readback buffer. `video_options.hpp` is gone; `dreamcast_frame_tools_test` tests the parser.
- `dreamcast/src/video.cpp` is one file in all three Dreamcast ports. New here from Toy Commander's: `QILIN_RESIZE` (headless: `<width>x<height>@<picture>,...`, the screen resized on the way) and `QILIN_SHOT_SCREEN=1` (each shot also as the screen shows it, `screen_<n>.ppm`); scripted ports are there for the driver's first look for controllers, before the window. The aspect ratio is offered in the F1 menu where a game's build defines `QILIN_ASPECT_NOTE`, and `screen_widening()` is no longer limited to 1 to 3 (a game's `widen_to` takes what its camera can).
- `dreamcast/src/pvr.cpp` is one file with 18 Wheeler's: the system bus revision (`SB_SBREV`, HOLLY 2.42) is read-only, and the empty modem slot and G2 expansion port read all ones and ignore writes, as on a console without them.
- `host/src/paths.cpp` is one file in all three. On Windows, a program started by itself from a launcher download's `work\` follows the kit's `data_folder` (game.txt, then `games\<game>.txt`): `beside` is `data\<game>` beside the download, `user` (the default, as before) `%LOCALAPPDATA%\qilin\<game>`. The launcher already passes the folder in `QILIN_SAVE_DIR`. New `qilin_portable_paths_test` (ctest, Windows) checks every layout.
- `fipr` and `ftrv` pin the same cases as Toy Commander's lifted tests, among them a matrix with distinct rows (a transposed one fails).
- Widening, in the renderer shared with 18 Wheeler: a picture with no world in it (every polygon flat, sprites included: menus, logos, loading screens) stays the game's 4:3 picture; in a widened picture the 2D overlays are kept to the game's own screen, so what a game parks past its edge stays out of sight.
- MSAA: only the sample counts the GPU takes are chosen and offered (Mesa's lavapipe has 1 and 4, not 2: 2x built an image the GPU doesn't support).
- Launcher 16 (`tools/player-kit/launcher/`): the same launcher folder as every sister project, the union of their copies, this project's bounded file reads and safer program swaps included. New from the sisters: several games in one download (Toy Commander), Dolphin disc images (Wii Play), and Road Rage's image extraction, shader preparation, disc library scan, crash report and parser tests, each a `game.txt` key that is off by default; ADOPTING.md lists them.

### Fixed

- Build and tools review: CMake stops on `-DQILIN_WATCH=ON` without `QILIN_GEN_DIR` (it was accepted and did nothing) and on a `QILIN_GEN_DIR` without the game's lift (`table.cpp`; the build failed at the link instead); `tools/build_shaders.py`, `fsr_spirv.sh` and `smaa_spirv.sh` show glslang's errors, no longer truncate the committed file when a shader fails, and write LF on Windows; `tools/check/verify_arm.py` fails when it has nothing to compare or no objdump; CI's macOS ARM64 job is pinned to `macos-15`, as the downloads' workflow.
- Documentation checked against the code: every runtime switch the code reads and the docs didn't name (`QILIN_SCREEN`, `QILIN_SCALE`, `QILIN_WAV`, `QILIN_PARTIAL_DISC`, `QILIN_DUMP_SCENE`, the `QILIN_TRACE_*` switches, `QILIN_INPUT_LOG`, `QILIN_SOUND_STATS`, `QILIN_SORT_BY_TRIANGLE`, `QILIN_NO_DYNAMIC_BLEND`, `QILIN_NO_PRESENT_WAIT`, `QILIN_LOG`) in `docs/runtime.md`, "Other switches"; the launcher's version (18) and the program's name (`msr`) corrected.
- Port review (`msr/`): the game's end (SYSTEM, and `main`'s return) no longer runs static destructors under the sound and interrupt threads, and guest memory stays mapped until the process ends; `QILIN_PHYSICS_LOG` that can't be written is an error; the clock's and on-chip registers' stops name the address and what was written; a wrong interrupt code or bus event stops instead of reading or raising a neighbour's; `MSR.BIN` and `IP.BIN` are found in a folder whatever their case; a damaged intro's far-off time stamp ends the intro instead of waiting; the read-ahead's failure to start is said; `QILIN_PARTIAL_DISC=0` and `QILIN_TRACE_FLASH=0` are off; crash-handler set-up failures are said.
- New `msr_port_test` (ctest): the clock's and on-chip registers, and Shinobi's language and sound-mode queries.
- Recompiler review (`recomp/`): a loop's interrupt poll before the first instruction naming r15 no longer reads a stale stack pointer; `ldc` to SR forgets r0-r7's constants (the bank may switch); a delay slot reached in two floating-point modes is lifted with the mode read at run time; a pool word read as both a longword and a word is claimed whole; known-build entries, callback tables and replaced or wrapped addresses that aren't in the program, or that conflict, are refused by name.
- ARM driver lifter: no read past the driver's end (a word, a pc-relative table, a dispatch table running past it, each an error naming it); `ldr`/`ldrb` into pc ends the flow; `ldm`/`stm` with no registers is lifted as a stop instead of a wrapped address.
- Disc reader and `qilin` commands: ISO 9660 files and roots with extended attribute records are refused; a CHD that fails to open at the first read gives libchdr's reason; boot-file reads outside the file name the address; options a command doesn't take, options given twice, `trial` without `--base`, `armdis` of a partial word, `--base` past 4 GiB and failed `-o` writes are all errors now.
- Runtime: a backtrace no longer reads past RAM's end; a POSIX fiber whose guard page can't be set fails instead of running without it; a device's stop during a store-queue flush names the `pref`. New tests cover the ARM shifter's edge cases, unaligned loads, mode banking and store-queue targets.
- Runtime review (shared `dreamcast/` and `host/` code): changing anisotropic filtering no longer frees a let-go texture's descriptor sets a second time (the pools' reset had taken them back already); every Vulkan enumeration's result is checked and a queue family whose presentation support can't be confirmed is no longer chosen; a refused fullscreen switch or window move is said in the log and under F1 → Display instead of nothing happening.
- F1 menu: a capture's time stamp no longer uses `localtime`'s shared buffer; a restore's failure note shows under the previous saves, not under the controls table; "Refresh previous saves" is drawn from the first frame; the sound devices are listed again each time the list opens (a headset plugged in since shows up); an anisotropy above the GPU's limit says what is used, as MSAA does.
- Clearer messages: the console flash, the memory card and the settings file are named, with their sizes, when they can't be read or are the wrong size; anisotropy has one sentence for every wrong value; a failed `.ini.bad` copy, an unwritable `QILIN_SHOT` file, a refused G2 DMA, an invalid sound buffer and unknown key names say what and why, in the log file too; the save folder's message names only what this system reads.
- Quitting from the F1 menu, or closing the window while the menu or the app was parked, keeps the pipelines made since the last save, as closing the window during play did.
- Faster: silent ADPCM voices are skipped as silent PCM ones were; YUV textures (movies) convert in whole numbers, bit for bit as before; capture PNGs build their rows in place; the sound driver stand-in brings the sound chip up to date once a frame instead of once per port read (Toy Commander's). New tests: YUV422 against the manual's conversion, the tile accelerator's sprites, user tile clips with modifier volumes and two-volume intensity colours, and settings, tar and file-store edges.
- **A box around the car with no lights or shadows in it** ([#6](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues/6)). The car's tail-light glare is two additive quads in front of the car that write depth, and the game sends them before the road's lights and the car's shadow. The translucent list is sorted for each pixel (auto-sort mode), so on the console no translucent polygon's depth write hides another one. The renderer drew them in the order sent, each with its own depth write, so the glare's rectangles hid every farther translucent polygon sent after it. Depth writes are now off for the translucent list when it is sorted; a presorted list keeps them. `dreamcast_render_test` checks both modes.
- Disc reader: a GD-ROM `.chd`'s track list is read as chdman writes it: FRAMES includes PAD, the unused gap between tracks, and each track is aligned to four frames on its own in the file. Reads past the image's logical end are refused. From 18 Wheeler (7e419db), checked there on chdman's images of a real disc; the synthetic CHD in `qilin_tests` now writes PAD as a gap, and a gapped image is tested.
- PowerVR: `PT_ALPHA_REF` starts at its reset value, 0xFF, so only opaque punch-through texels pass until the game sets its own threshold (18 Wheeler's fix 2ff3f5b).
- Sound: the chip's DAC18B mode (MVOL bit 8) scales the mix down by its two extra bits, and a soft limiter replaces the hard clip at full scale (18 Wheeler's 25196dd).
- SH-4: clearing SR.BL lets a waiting interrupt in at once, as lowering IMASK does (18 Wheeler's).
- File store: a path through a file (ENOTDIR on Linux and macOS) is a missing file, not an unreadable one, so a first start in a data folder that can't exist plays with the defaults (Toy Commander's c845bf7).
- Settings: a key whose name has a `#` or a `,` in it (`#` is a key on UK keyboards; also `,`, `Keypad #`, `Keypad ,`) is written in double quotes (`key:"#"`) and read back whole. It used to be cut at the `#` or the comma, so the next start threw away the control's bindings and kept `msr.ini.bad`.
- Controls: a key name SDL doesn't know (a typo in `msr.ini`) is reported on screen and in the log, where it used to leave that binding dead without a word.
- Controls: a pad trigger bound to any control (LT to A, say) no longer also drives its own Dreamcast trigger; before, only a binding to L or R took it off its native route.
- Settings: `internal_scale = Auto` is read in any letter case, as every other value is.
- Display: the window's pixel format is chosen even when the game starts minimised. The settings menu makes its pipeline for that format at start-up, and a minimised start left it undefined, so every later frame drew the menu into an image of another format. A surface that later changes format under the menu, or offers no pixel format, present mode or composite-alpha mode at all, now stops with the reason instead of waiting silently for ever.
- `QILIN_WAV` (the developer's sound recording) stops with a message at the WAV format's 4 GB limit (about 6.7 hours), where its header used to wrap, and on a failed write, where it used to carry on with a short file.
- Lifter: a register compared with itself (`cmp/eq r1,r1`, mostly data decoded as code) is written as its known result, as Toy Commander's lifter does: Clang refuses `r1 == r1` under `QILIN_WERROR`, which stopped 18 Wheeler's generated code building.
- Launcher 17 (`tools/player-kit/launcher/`, from a review of its update and build paths): updates are checked against GitHub's SHA-256 of the download and refuse links; the swap retries renames, keeps the folder without a launcher for one rename only and, if undoing a failed swap fails, says so and keeps the download; Linux and macOS downloads use a private temporary folder and refuse a redirect away from https; a compiler no longer holds another worker's exec-report pipe; a Mac update finds the new app when the title changes; the object cache's key includes the toolchain; the relaunched launcher waits for the old one to let go of the folder. `ADOPTING.md` has the details.
- Launcher 18 (`tools/player-kit/launcher/`, from a review of its build, process, update and window code): a Windows build tool that can't join the build's job or be resumed is ended with the reason; "Show build.log" says why it can't open the log instead of doing nothing; the update's download can be stopped; long paths and sentences wrap and buttons move to the next line instead of running off the window; a `build.log` that can't be written, a `work/obj` that can't be made or an unreadable lifted file is reported plainly; a Linux menu entry survives a `%` or backslash in the download's path and a Windows shortcut a `:` in the title; crash reports have dated names; `repo` is checked. `ADOPTING.md` has the details.
- Packaging: the scripts check their arguments and remove their staging folder however they end; the Linux smoke test no longer lets a failing zig, test program, `objdump` or `readelf` pass unnoticed, and reads game.txt as the launcher does; `check-macos.sh` cleans up after a failed mount and reads build-flags.txt as the launcher does; a title with `&`, `|` or `<` goes into the README and Info.plist as it is; the download workflows fail when there is no download to upload.
- VMU: a block read between a block write's parts and its write done returns the parts already written, as a VMU writes each part as it arrives; it returned the block as it was before the write.
- Recompiler, from 18 Wheeler's: code reached through its P0 or P2 alias (a call, a table of addresses, a longjmp's return) is found at its cached address; more switch forms are resolved (byte or word offsets through a separate index register, a table of branches); `ldtlb` and `rte` go through a port's hooks; and a program's entry in the known builds can name what 18 Wheeler needed (extra entries, callback tables, a floating-point bank read at run time, a section start-up copies below the load address, a sound driver it embeds and its command tables), all unused by this game. `qilin lift` and `qilin armlift` leave unchanged sources alone, so a rebuild reuses their objects, and a device's unsupported access is logged with its address.
- Host, kept in step with Toy Commander's: `qilin_padtest` takes the window's focus away and back with a controller held, checking that input is suppressed and then resumes; a failed start of the sound output names the sample rate. `host/` now differs from Toy Commander's only in the data folder (`paths.*` and its test).
- Sound (the native driver stand-in, unused by this game's lifted sound CPU): the driver's key-off of an ended channel strobes KYONEX again, so the channel is released and a later key-on reaches it.
- Disc reader: a raw sector past 99 minutes is read. A GD-ROM's high-density area runs to about 122 minutes, and past 99 the header's minute goes on with a hex tens digit (0xC1 is 121); the sector-header check refused it as invalid BCD. Found on 18 Wheeler's disc, whose boot file starts at sector 547,944; `qilin_tests` reads a track at sector 460,000.
- Disc reader: an ISO 9660 directory reached twice (a record pointing back up the tree) is refused as a loop. Depth alone bounded such an image at about 55^7 directory reads, so `qilin identify`, `msr` and `qilin extract` hung on it. Names Windows would change or open as a device (a trailing space or dot, `NUL`, `CON.BIN`, `COM1`…) are refused too: two disc names could otherwise extract to one file, or one into a device. `qilin_tests` checks both.
- An extracted disc folder that lacks a file its `disc.json` lists is refused with the file's name, where the game used to read that file's sectors as zeros. `QILIN_PARTIAL_DISC=1` still runs a partly staged folder (a test machine's upload limit), saying how many files are missing.
- PowerVR: the background plane's bounds check covers every word its vertices are read for (the ISP word decides them, whatever the skip), not only the skip's size.

### Added

- `QILIN_CLOCK=2000-11-30T12:00:00`: the console's clock starts at that local time and runs with guest time, so a scripted run sees the same time of day every time and two runs of one script compare byte for byte. With it, the documented race script gives identical physics logs at 1280x960 and 2560x1080 (1,457 world steps to picture 7,300), the widened HUD placement included.
- **Widescreen** to 21:9 and beyond (`aspect` in `msr.ini`, auto by default; F1 → Display offers it): races and the attract demo show more of the world across, never stretched. The game's view (`0x8C1AC3F0`) is widened after the camera's drawing sets it up each picture: the projection's x scale and the sides' culling plane, with the projection-times-camera matrix worked out again by the game's own functions. The HUD and captions stay 4:3 in the middle; menus, the title and other 2D screens stay 4:3. The physics is unchanged (`QILIN_PHYSICS_LOG` identical with and without). `QILIN_TRACE_WIDEN` logs it (docs/runtime.md, "Widescreen").
- **Stick dead zone** (F1 → Controls, or `stick_deadzone` in [controls]): 0 (the default: the game's own handling) to 50 percent of a pad's left stick's travel reads as the centre, the rest spread over the whole range (as Toy Commander's).

## [0.11.6] - 2026-12-08

### Shared Dreamcast fixes

- Match the SH-4's FTRC result for NaN and test single- and double-precision conversion boundaries and square root with subnormal inputs.
- Exercise virtual controllers and focus recovery without requiring the window manager to activate the test window.
- Keep depth-tested sample coverage when sorting translucent geometry with MSAA. Use triangle sorting where the required Vulkan support is unavailable.

### Additional reliability fixes

- **Disc images and extraction.** Bound CUE and GDI input sizes. Parse CUE keywords and arguments exactly. Reject quoted GDI filenames with unmatched quotes and enforce the 99-track limit. Parse 64-bit file offsets and size shared-file tracks from the next offset. Check disc extents, density-area overlaps, and CHD metadata and gap arithmetic. Reject case-folded ISO directory name collisions. Preflight multi-sector reads before writing output and validate extents before allocating complete files. Validate raw sector sync, mode, and BCD addresses consistently. Avoid formatting success-path sector messages and use the sorted track table for range lookups.
- **Bug-report captures.** Check PNG dimensions and buffer length, keep previous archives intact, distinguish capture names within a second, and remove incomplete archives. Reject member names with embedded NULs and sizes that do not fit the tar header. Stream log files into captures in fixed-size blocks and record when a log is unavailable.
- **Video and input.** Reject malformed RAM dump requests and use full-width frame numbers for scene dumps. Store repeated input as a range and avoid wraparound at the end of a hold. Reject reversed ranges and missing entries after a comma. Validate screenshot readback and check header writes. Honor digital stick mappings on ports B through D.
- **Launcher.** Bound package metadata and cached identity records. Reject empty executable and compiler paths, embedded NULs, noncanonical step numbers, and invalid version records. Read only the end of a large log and preserve its indentation. Ignore malformed cached hashes and surface filesystem errors while calculating build identities.
- **Playback.** Try the default audio device if the selected device fails to open, keep callback byte counts representable, reset rate correction at a sample-rate change, and read playback statistics consistently. Poll input once per intro frame, act on skip before waiting for presentation, recover the movie's audio device while it plays, and release decoder resources if playback exits early.

### Fixed

- Preserve the AICA loop flag until the sound driver reads the byte that contains it, and wrap playback at the programmed loop end. Both behaviors affect how the game tracks and refills streamed music ([issue #5](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues/5)).
- Render elapsed samples before DMA refills or changes to live mixer registers. Clear the key-execute strobe on write, and apply narrow register writes under the same lock as word writes.
- Serialize shared sound RAM access by both guest CPUs and the mixer. Honor RAM mirroring across the end of a bank and reject register accesses that overflow the address range.
- Return the addressed bytes of AICA timers, preserve the other timer byte on writes, and preserve unrelated interrupt-mask bits. Latch timer interrupts for both guest CPUs, deliver pre-existing interrupts when enabled, and wake the sound CPU when a write changes the interrupt state.
- Keep the CD audio repeat count at zero when playback finishes. Open SDL streams at the source sample rate, keep reopened devices paused when requested, and wait for a complete first callback buffer when the device requests more than the normal target.
- Reject empty ADX streams, unsupported rates, and out-of-range high-pass frequencies before playback. Clamp decoded samples before converting them to integers.
- Use the exact prescaled SH-4 timer periods. Preserve a running timer's phase when starting another timer or changing interrupt flags, apply new reload values to future wraps, and retain pending underflows on counter writes. Skip stale interrupt service ticks after host suspension.
- Parse extracted-disc manifests as JSON, including escaped names and UTF-8 paths on Windows. Bound reads of the manifest and boot sectors, report directory traversal errors, and reject duplicate ISO names or directories that exceed the format's limits.
- Write the disc manifest on full extraction so the game can open the resulting folder directly.
- Keep five usable save backups even when a damaged snapshot exists, reject missing VMU write buffers, and honor a later valid control binding when recovering a damaged settings file.
- Reject missing screenshot pixels and check texture dimensions before allocating a converted surface. Clear stale image errors on successful loads or saves.
- Keep assigned controllers connected when the game window loses focus and suppress their input until it returns. Fixed a signedness warning that blocked the Windows test build.

### Improved

- Keep already depth-ordered translucent triangles as submitted, use stable radix sorting for large lists, and run the CPU fallback before waiting for the previous frame when possible.
- Decode Morton-ordered textures in contiguous 4×4 tiles, expand VQ codebooks into raster rows, and move stride padding out of the per-texel loop.
- Mix AICA audio in cache-sized blocks and select each voice's PCM or ADPCM decoder outside the per-sample loop.
- Reuse texture palette hashes across draws and frames, and use 128 KiB VRAM summaries to check large texture ranges for writes.
- Reuse uploaded frames and completed SMAA and FSR passes when presenting the same picture. Sharpening changes rerun only the final pass.
- Give each pixel a reserved first transparency node, count only overlapping fragments against a shared pool, and blend single-layer pixels without sorting.
- Resolve textures only for strips that emit triangles, validate shared strip vertices once, and build translucent modifier-volume data directly in its upload buffer.
- Batch changed textures behind two Vulkan barriers per render and skip native texture decoding when a replacement is ready.
- Allocate transparency lists for the active render clip. Bound their GPU memory use and fall back to triangle sorting when a scene exceeds the device or memory budget.
- Sample host controls before Maple polls them, honor trigger remaps for every player, and preserve analogue pressure for trigger-to-trigger bindings.
- Use the race's elapsed simulation time for the lap clock and countdown at higher frame rates, including uneven or late frames.
- Batch GD-ROM sector reads and retain unread data between stream DMA calls. Let the drive own the image so moving the boot data cannot invalidate it.
- Commit console flash changes only after saving the new image. Report failed writes to the game and keep the previous flash contents.
- Validate Maple DMA descriptor chains before dispatch and check reply spans before writing them.
- Bound texture-pack decoding and discard obsolete requests on reload. Unreadable replacements fall back to the game's original texture.
- Decode intro ADX into a fixed-size playback buffer. Load the movie only for visible playback, play silently when its audio is damaged, and continue booting if the intro is unavailable.
- Vectorize interleaved VRAM reads and writes, and invalidate textures only for the VRAM pages they read.
- Drive guest interrupt wakeups from vertical blank and SH-4 timer deadlines. Park while guest time is paused and wake immediately for device events and mask changes.
- Keep the SH-4 timer's prescaler phase through reloads. Acknowledging an underflow clears that event until the next wrap, and stopping a timer preserves pending interrupts.
- Share one refresh-based wait budget across frame presentation. Retry the latest game frame after a timeout and record only accepted frames in the display's frame-time stats.
- Retire replaced render targets behind a submission fence instead of stopping the GPU. Resolve paused frames and captures by framebuffer address.
- Restart Manatee cleanly when the game holds and releases the AICA sound CPU's reset again.
- Stage the four VMU write phases in memory and atomically replace the card image on block completion. A failed commit preserves the last image and returns a Maple file error.
- Recover from transient Vulkan surface and swapchain changes during rebuild, and defer GPU waits while the window is minimised.
- Validate full graphics and audio DMA spans before writing, copy linear VRAM uploads in bulk, and invalidate every texture cache page a write touches.
- Keep the installed executable at its live path until its replacement is ready on Linux and macOS. Resolve launcher-folder aliases before taking the single-instance lock and use long Windows paths when installing a build.
- Advance AICA channel and CD playback state after long stalls without mixing obsolete audio. Bound the pending mixer buffer and log dropped time separately from audio device underruns.
- Report lifted sound-driver returns and bus faults through the runtime log and preserve diagnostic output when stopping.
- Use lookup tables for mixer gain and read loop registers once per render batch. Include device failures, recoveries, and audio lost during outages in the gameplay sound log.
- Exclude invalid samples from the frame-time overlay and sort only the slowest frames used by its low-FPS readings.
- Added a disc-free regression that checks the PCM from 64 DMA refills of an 8,192-sample music ring through the production AICA mixer.

## [0.11.5] - 2026-12-08

### Fixed

- Keep compiler cache entries separate when source paths, compiler arguments, or environment overrides differ.
- Preserve complete launcher records during concurrent writes. Keep both streams when child output and errors share a log.
- Validate update names and sizes, honor cancellation before unpacking, and preserve files when a new launcher name is already in use.
- Validate headless screen size, render scale, and screenshot intervals before using them.
- Require both endpoints when a screenshot range is set.

## [0.11.4] - 2026-12-07

### Fixed

- **ARM64 Linux startup compatibility (#4):** use the generic ARM64 CPU target when compiling the game and linking its C++ support libraries, avoiding optional instructions enabled by native CPU-model detection on Snapdragon systems. Release checks run the compiled program and linked runtime under an emulated Cortex-A53 without SVE/LSE, verify that unsupported SVE really faults, and check that CPU/link flag changes rebuild an existing installation safely.
- Thanks to **foldfree** for reporting the Snapdragon/ArmadaOS startup crash in [issue #4](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues/4).

## [0.11.3] - 2026-12-07

### Fixed

- **Street Racing no longer stops on a missing function:** function discovery now retries candidates after later discoveries change their boundaries or reveal their callees, recovering the menu callback missed by the original analysis.
- **Clock Settings adjusts correctly and starts at the computer's local time:** the clock accepts the game's low-half-first writes and updates both halves independently, instead of mixing in a stale high half. Previously, even a single adjustment could change the time by hours, and the initial clock used UTC.
- Fixes [issue #3](https://github.com/Qilin1066/MetropolisStreetRacer--QilinRecomp/issues/3). Thanks to **fransisigoswho** for the report and crash log.

## [0.11.2] - 2026-12-07

- Ported Road Rage cache-persistence handling: checked synced replacement preserves the previous cache on failure, pending writes retry without another pipeline, and shader compilation during a save remains pending.

### Changed

- Updated the project code and documentation notices to all rights reserved.

## [0.11.1] - 2026-12-05

### Fixed
- **The music plays through** where it stuttered, repeating its first fifth of a second, and changed track every few seconds: the game streams its music (CRI ADX) through a ring of about 186 ms in sound RAM and refills it as the sound driver reports the music channel moving on, which it reads from the sound chip's monitor registers (0x2810: the loop-end flag, cleared by the read, and the envelope; 0x2814: the position) for the channel 0x280C selects. They now report the live channel; before, they read back as last written, so the ring was never refilled.
- **No hitch as the game starts after the intro movie**: the chip's sound starts from its own start, where it first rendered the whole movie's length of silence at once (about 95 s) and then cut it as too far ahead.

### Added
- **The log says when the sound didn't flow evenly**: every 10 s in which the output ran dry or was cut for being too far ahead gets a line in `msr.log` (how much was queued, the playback speed, how often it ran dry, what was cut); `QILIN_SOUND_STATS=1` writes the line every 10 s regardless.

## [0.11.0] - 2026-12-04

### Added
- **F9 captures the next frames for a bug report**: the next four pictures shown as PNG (with the settings menu open, the paused one; with the game showing no new picture for a second after F9, the picture as it is, marked as stuck), the log so far, the settings and what the program knows of the machine, in one `.tar` in `captures` in the data folder; where it went is shown on screen and logged. F9 can no longer be bound to a control. From Mario Kart: Double Dash!!'s and Ridge Racer 7's, with their writers' test (`qilin_capture_test`).
- **The game keeps a log of its own**: `msr.log` in the data folder for this run and `msr.old.log` for the run before, so starting the game again after a crash keeps what the crash said, and a game started without the launcher leaves one too. It holds the log's lines, fatal errors, stop reports and crash lines, as stderr does (from Punch-Out's and Ridge Racer 7's). The iPad keeps its `log.txt`.
- **The pipelines are kept between runs** (`pipelines.bin` in the data folder), where each start compiled them again: Vulkan's pipeline cache, behind a header of the device and driver that wrote it, its length and hash (one from another device or driver, or a damaged one, is not given to the driver), read at the start, written by a thread of its own at a background priority a couple of seconds after new pipelines are made (never the drawing thread), and when the window is closed. `dreamcast_render_test` checks it: written, given back on the same device, refused when damaged or another device's. Toy Commander's, the code both share. (The sibling recomps' cache, as Ridge Racer 7 and Mario Kart Double Dash keep it.)
- **The iPad (and iPhone), from the Mac** (`docs/platforms.md`), as Toy Commander--QilinRecomp's: the macOS download's app now carries an iOS kit (`Contents/Resources/ios-kit`), so its launcher shows **Play on iPad**: it compiles the game lifted from your disc for iPadOS with Xcode, signs it with your Apple ID, installs it on your iPad and copies the disc image (with its tracks) into the app's folder there, where the game finds it. The runtime builds for iPadOS and iOS 16 or newer with `QILIN_IOS` (the desktops are unchanged): SDL3 for UIKit, MoltenVK linked in statically with volk given its loader, a Metal layer's Vulkan surface, the game on a 16 MB stack of its own, the data folder and log in the app's Documents, a message for a fatal error, the game paused in the background (the intro movie's clock too), the settings menu inside the safe area, a controller to play. Main RAM's sixteen views are Mach remaps of one block on iOS (`recomp/runtime/memory.cpp`), where the desktops use a shared memory object. `tools/player-kit/package-ios-kit.sh`, `ios.cmake` and the Xcode project in `tools/player-kit/ios/` (Toy Commander's) make the kit; CI builds it for a device and the Simulator, links the app from each, and runs it in an iPad Simulator in its self test (`QILIN_IOS_SELFTEST=1`: the no-disc message, the guest's memory, MoltenVK's device, frames drawn).
- **A crash in native code says something on Linux and macOS too**, and an exception nothing caught says what it was on every system. The game reported a native crash on Windows only; on Linux and macOS a fault ended it with at most the shell's "Segmentation fault". A signal handler now prints the kind of fault, its address and (bring-up builds) the game's last noted instruction, then lets the system's own action follow; `std::terminate` prints the exception's text (a `filesystem_error`, `bad_alloc`) instead of nothing (after Mario Kart: Double Dash's crash handler). The POSIX half is compiled and linked by CI but no crash was provoked to try it. On Windows the crash filter hands on to the C runtime's own, which is what brings an uncaught exception to that message (found by APB's crash test).

### Changed
- **The players' launcher is launcher 6** (copied from Toy Commander's): Play on iPad builds an app that asks for entitlements again without them when a free team can't sign them, and says what that may cost; this game's iPad app asks for none, so nothing changes for it.
- **`fipr` and `ftrv` sum their four products in double and round once**, Toy Commander's definitions, which its `tools/dcref` measured against Flycast over random operands (they agree on every input without a denormal). They had been the provisional model, single-precision multiplies and adds in sequence as QEMU's helpers do, which differs in the last bits and loses a small term beside two large ones that cancel. The game's transforms go through `ftrv`, so positions can differ in their last bits from earlier builds (a `QILIN_PHYSICS_LOG` taken before this is not comparable). Flycast is an emulator, not a console: still to confirm on the hardware.
- **A failed Vulkan call is named, and a lost graphics device says what to do.** The message was `VkResult -4`; it is now `vkQueueSubmit failed with VK_ERROR_DEVICE_LOST (-4)` with a sentence for a lost device (the driver stopped: start again, update the driver) and for running out of memory (lower the internal resolution). The host layer's fatal errors, the sound output's included, go through the game's own fatal path (`host::set_fatal_handler`, from Mario Kart: Double Dash) instead of two separate exits.
- Game → Previous saves shows each copy's time as the computer's own, not UTC (Mario Kart: Double Dash's).
- CI: every job has a time limit (a hung test or download no longer holds a runner for six hours); a newer push to a branch or pull request replaces the run before it (not on `main`, and never a tag's release run); the test workflow has read-only permissions and checks that nothing `.gitignore` names is tracked; the downloads' toolchain and licence fetches are retried; and a release tag that disagrees with `CMakeLists.txt`'s version is refused in all three download workflows (ApbArcade's check).
- **Textures that change cost less** (Toy Commander's): a texture is decoded straight into the frame's upload buffer instead of into a buffer of its own and copied; a paletted texture converts its 16 or 256 palette entries once instead of at every texel, and the 16-bit formats choose their conversion once a texture; the triangle sort's working lists are kept between frames; and the texture packs' folders are made into paths only when the setting changes, not at every vertical blank. The decoder's output is unchanged (`dreamcast_render_test`). Not timed, and not run with the game.
- The system's volume mixer (Windows, PipeWire) shows the game's sound under the game's name, not SDL's default (`SDL_HINT_APP_NAME`, as the Xbox projects set it); and a mouse click counts as the game's only while the pointer is over its window (Punch-Out's and Mario Kart: Double Dash's guard).

### Fixed
- **The SH-4 timers count every tick.** A timer's count was worked out from whole microseconds of guest time, so at the fastest setting (12.5 MHz) it moved 12 or 13 ticks at a time; it is now the exact number of ticks in the nanoseconds passed (Toy Commander's fix). The timer interrupts are raised from the same count.
- **macOS: the game starts with MoltenVK's own library and no Vulkan loader**, which is what the macOS download's app carries. The loader's `VK_KHR_portability_enumeration` extension was always asked for, and instance creation fails where it isn't offered; it is now asked for only where it is (Toy Commander's and Punch-Out's fix). Not run on a Mac here.
- **The window survives a lost surface, a display that stops taking pictures, and being minimised** (Mario Kart: Double Dash's present path). A lost Vulkan surface (a display driver restart, the window moved to a display another adapter drives) is made again instead of ending the game, up to five times in a row. Waiting for the next image is bounded at a quarter of a second, and a picture is dropped rather than the game stopping where a compositor stops releasing images. A swapchain that stays suboptimal is rebuilt three times and then used as it is, instead of once a picture with a wait for the GPU each time. A change of display, a restored window and a display mode change rebuild the swapchain. Minimised, a present waits one 59.94 Hz period instead of returning at once. Checked by the host's tests only: none of these cases can be made in CI.
- **Moving the window to another monitor while in full screen** chooses the full-screen mode on the display it moves to; with a mode of the old display still set, SDL took the window back there (Billy Hatcher's fix). And whole-multiple scaling no longer divides by zero for a picture too narrow to have a width.
- **Full screen chosen with F11 or Alt+Enter is remembered.** It was written to the settings only when the menu closed, so a player who never opened the menu started in a window again; it is now saved when it changes (Mario Kart: Double Dash's fix).
- **A sound device chosen by name that is unplugged no longer leaves the game silent.** An unplugged headset or a restarted driver makes no SDL call fail, so the recovery for failed calls never saw it and the game stayed silent until restarted. A device that stops asking for sound for a second is now left for the system's default, with a line saying so (Mario Kart: Double Dash's `keep_playing`, called from the sound mixer's thread). The setting is not changed: the next start asks for the named device again.
- **A mistake in `msr.ini` no longer stops the game at start.** A line that doesn't read (an edit, a setting from another version) goes back to its default and every other line is kept; the file as it was is copied to `msr.ini.bad`, a clean one is written, and up to three of the problems are shown in the window for 20 seconds and in the settings menu (Mario Kart: Double Dash's, as Punch-Out ported it). A refused value leaves nothing of itself behind (`anisotropy = 3` no longer stores 3, a control with one bad input keeps its default). A data folder that can't be written no longer stops the first start either: the defaults are used, and it says changes won't be kept.
- **A monitor, sound device or graphics device with a `#` in its name is kept.** `sound_device = Speakers #2` was cut at the `#` when read, so the device was lost at the next start. Such a value (and one with white space at its ends) is now written in double quotes, with a quote inside written twice.
- **The development switches that name a file or folder take any characters on Windows**: `QILIN_SHOT`, `QILIN_DUMP`, `QILIN_WAV` and `QILIN_PHYSICS_LOG` read their value and opened their files through the ANSI code page, so a folder named in Japanese (or with many accents on a Western system) failed. They now read the environment's UTF-16 value and open through it (`env_utf8` and `open_utf8` in `recomp/runtime/path.hpp`; the class of fault ApbArcade fixed in its 0.24.2). `qilin_paths_test` covers both.

### Tests
- `qilin_audio_callback_test` stops SDL's dummy device as an unplugged one stops, and checks that sound moves to the default and plays again, and that a playing device is not taken for lost; `qilin_vktest` checks a lost graphics device's message.
- `dreamcast_settings_test`: a file with five kinds of mistake read past them, `msr.ini.bad` and the clean rewrite, a folder that can't be written, quoted values and names that read back as written.
- **Lifted code is run in CI, with no game files, for both processors** (`qilin_lifted_test`). Small SH-4 and ARM programs written for the purpose (`recomp/tests/lift_programs.hpp`: loops, multiplies, the manual's `div1` division, shifts, loads and stores in several addressing forms, calls with delay slots and through the literal pool, the carry, single and double precision with the compiler's change of mode, `fmac`, `fipr`, `ftrv`, `fsca`, `fsrra`; on the ARM side the shifter and its carry, conditional execution, post- and pre-indexed memory, `stm`/`ldm`, `bl`, `mul` and `mla`) are lifted at build time by the build's own `qilin lift` and `qilin armlift`, compiled with the game's flags and our warnings, called, and their results compared with the same sums in plain C++. Until now nothing in CI executed either lifter's output: a fault in a helper, or one compiler's reading of the generated code, showed only with the disc (Toy Commander and ApbArcade both run lifted code in CI). `qilin lift --test-program` lifts a program that isn't the game. It is not a reference comparison: the differential test against QEMU (`tools/difftest`) remains the check of each instruction's meaning, and still needs the game.
- CI: sanitizer jobs. `linux-x64-asan-ubsan` builds everything with AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer (`-DQILIN_SANITIZE=address,undefined`, a new option) and runs every test, the lifted test programs and the graphical tests on lavapipe included; `linux-x64-tsan` runs the guest clock's test with ThreadSanitizer (Mario Kart: Double Dash's jobs, with its `tools/check/lsan.supp`). Until now a UBSan run was done by hand.

## [0.10.1] - 2026-11-29

### Added

- The launcher supports controller navigation. Use the D-pad or left stick to move and A/Cross to select Play, build options, or updates.

### Fixed
- **Messages about the data folder, texture packs and the disc folder work when your Windows user name has characters outside the system's code page** (Japanese or Cyrillic on an English Windows): the paths in the messages are written in UTF-8 instead of with question marks for those characters (an MSVC build stopped on them instead), and a texture pack file or a file in an extracted disc folder is matched by its name the same way. A test now saves and reads a memory card and a settings file in a data folder with a Japanese name.

## [0.10.0] - 2026-11-28

### Added
- **Downloads for players** (`tools/player-kit/`, as Toy Commander--QilinRecomp's): a Windows zip (cross-compiled with LLVM-MinGW, which it bundles), Linux tarballs for x86-64 and ARM64 (built with the zig they bundle, glibc 2.35 or later) and a universal macOS disk image (MoltenVK in the app, Apple's clang from the Command Line Tools), built by three new workflows on every push and attached to the release of a `vX.Y.Z` tag. Each holds the players' launcher, `Play Metropolis Street Racer` (Toy Commander's `tools/player-kit/launcher`, launcher 4, copied unchanged), the recompiler and the prebuilt rest of the game, and nothing from the game. The player chooses their disc, the launcher checks it, takes `MSR.BIN` and `SOUND/MANATEE.DRV` from the image (`qilin extract --file`), lifts both (`qilin lift`, `qilin armlift`) and compiles the result; the game then runs from the image itself. `kit/game.txt` is written by `tools/player-kit/games.sh`; `compile_memory_mb` is 1000 (the largest lifted file, `lifted_002.cpp`, peaked at 807 MB in zig's clang at `-O2`; the sound driver's at 332 MB).
- **The player kit** (`-DQILIN_PLAYER_KIT=ON`): `libmsr_kit.a`, everything but the lifted code in one archive, with the runtime's headers, `qilin` and `build-flags.txt` (the lifted code's flags, `QILIN_BRINGUP` included, so both sides of the link agree). The game's program without the lifted code is now a library, `msr_game`, which `msr` links; `msr_link_check` links it with empty function tables in every build, and `msr_kit_link_check` the kit's archive.
- **`qilin identify <disc image> --json [--build <title>]`**, the launcher's contract (`recomp/src/identify.cpp`, after Toy Commander's): one JSON object saying what the disc is, exit 0 for the supported disc (its `MSR.BIN` by SHA-256), 3 for another game or version (with what its IP.BIN says), 2 for what can't be read. Unit tests on the synthetic disc.
- **`.chd` disc images**, read with libchdr (BSD-3-Clause, pinned, as Toy Commander's reader does), in `qilin` and the game: the GD-ROM track list, raw data tracks placed by their sectors' addresses, CD audio's byte order.
- **`qilin extract --file <path>`**: only the files named.

### Changed
- **Paths with any characters on Windows**: `qilin` and `msr` read their arguments as UTF-8 from the UTF-16 command line (`recomp/runtime/command_line.hpp`, Toy Commander's), and the disc reader names files in UTF-8.
- **The guest's address space on Windows** finds `VirtualAlloc2`, `MapViewOfFile3` and `UnmapViewOfFile2` in `kernelbase.dll` at run time instead of linking `onecore` (MSVC's only: MinGW's toolchains name these import libraries differently, or not at all), and says plainly that Windows 10 version 1803 or later is needed where they are missing. `fiber.cpp`'s POSIX-only fields no longer warn under Clang for Windows.

### Fixed
- **Pictures drawn half built at high frame rates.** The game builds the next scene in a second parameter buffer while the last renders; at 144 a render was sometimes started after the next scene had begun, and the port, which kept one scene, drew that one without its trees, fences, shadows and HUD (29 of 40 pictures in one run). The tile accelerator now keeps the scene finished in each buffer, and a render draws the one PARAM_BASE names.
- **The scenery moved faster at higher frame rates.** Flags, birds, seagulls, boats, the train, traffic, the plane and helicopter, spray, sparks, particles, rain, cones, the animated text and the sky stepped once a picture, at 144 nearly five times their speed. These 17 tasks, which read none of the game's timing, now run on the game's timeline at its rate, and every picture shows them between their steps, as the cars are. Which fields each task's drawing reads, and how each moves (straight, round an angle or a closed path, or reset), was read from its code and is listed in the port; each picture shows them the right fraction of the way between their last two values, and the true ones are put back before the game's tasks run. The seagulls are drawn from the seconds the picture shows, the intro camera between its steps, the birds' wings between frames, and the rain's streaks keep a step's length. What the drawing itself does once a picture was measured (RAM before and after it, at 30 and 144): the camera's easing and the cars' lights' fade now move at the game's rate, and a picture drawn between steps leaves the random numbers as it found them.
- **Interrupt events raised from the sound threads could be lost.** The sound mixer's thread (the driver's messages) and the sound CPU's thread raise events in the system bus's interrupt status words while the game's thread acknowledges others; both read, changed and wrote the same plain word, so one could undo the other, losing an event (the game then waits for ever) or bringing back one already taken. External events raised from other threads now wait in an atomic mailbox that the game's thread takes in when it reads or acknowledges the status (Toy Commander's fix, from the merge below).
- **The renderer never let a texture go**: every texture any polygon had named kept its GPU image and descriptor sets for the whole session. One no render has used for 1,200 renders is now freed, and decoded again if it comes back (Toy Commander's, from the merge below).
- **A race stopped on a read of the boot ROM.** Accelerating away, the game reads a byte at address `0x5D` through a null pointer (`0x8C09C9E2`) and ignores it; on the console that's the boot ROM. The boot ROM's code area (below its font) is now mapped and reads as 0, logged once. The car now drives: 64 MPH in 3rd gear in eight seconds. (The "0 MPH" noted before was right: a pulsed trigger only made the car creep.)
- **The memory card's buzzer.** Once the player's name is confirmed, the game sends the Visual Memory a set-condition command for its clock function (the buzzer's tone), and the port stopped on it. The card now answers that it's done (the PC has no buzzer), and any other command for a function other than storage logs the function and its data before stopping. With it, a new game is saved to the card (`MSRSINGL.SAV`) and the menus go on to the garage, the showroom and the car's options.
- **The sound driver's jumps into straight-line code** (`add rP, pc, #0; add pc, rP, rI`, at `0x5ED4`, `0xA1C` and `0xA94` in `MANATEE.DRV`) were lifted as returns, and the driver stopped as soon as the game played its real sound archives. They are now `switch`es over the entries the index can reach: the offsets an `and` with a mask allows just before, or, for an index loaded from memory, every word to the block's end. Any other value stops. With the whole disc, the game now runs past Clock Settings to its title cards.
- **Functions called only from code found through data, and buried in other functions** (the game's `0x8C0AEA42`, `0x8C053106`): a call target inside a known function is an entry of its own when it follows a delayed return or jump and its slot, or an epilogue (`lds.l @r15+,pr` and pops). A candidate that runs into a known function with its epilogue done is kept (a tail call by falling through). 13 functions the analysis had missed (5,309 in all, 870 bytes left unknown, was 8,158), the code the game calls after its title screen: the attract demo now plays.

### Added
- **Races at any frame rate, with the original's physics** (`frame_rate = original | 31-1000 | display | unlimited`, the Display page's Frame rate: Original, 60, 120, 144, 165, 240, the display's, or unlimited, which with vsync is the display's; the desktop preset the display's; `docs/runtime.md`, "Frame rate"). The game draws 60 a second in its menus and 30 in a race, choosing with two setters that are now native. At a higher rate, the race's world step (every car's physics and collisions) still runs as the original did, at the game's own rate on a timeline of its pictures, and the pictures between show the cars on their way from one step to the next. The tasks that count pictures and reach the physics or the start (the cars' corners, the presentation and countdown, the picture count) run on that timeline too. Driven the same way, races at 60 and 144 log the player's car word for word as at 30 for every world step, and the lap clock is the same to the millisecond (its per-picture milliseconds, `trunc(1000 / rate)`, are shared out to add up to the game's 33 by `rt::frame_step`). The vertical blank follows the chosen rate in a race. A change of choice takes effect between pictures, never inside a game step; unlimited never falls back to the game's own 30 after a slow picture. Running the physics itself at 60 had made the cars pull away 0.4 s faster: its suspension, smoothing and thresholds work per picture. Lifter: `KnownBuild::frame_steps` (truncations lifted as `rt::frame_step`) and `KnownBuild::wrapped` (a function's lifted body handed to a wrapper of the port's, `rt::wrapped`).
- **Development:** `QILIN_PHYSICS_LOG=<file>` (a line for each world step: the player's throttle, a hash of the car, the picture count; the car itself in `<file>.bin`), `QILIN_SHOT`'s window of pictures (`<folder>,<every>,<from>-<to>`), and the CMake option `QILIN_WATCH`, with which `QILIN_WATCH=<from>-<to>` logs each instruction that stores into a range of guest memory.
- **Toy Commander's newer shared layers, merged** (`dreamcast/`, `host/`, to its `0c4789e`; `docs/runtime.md`, "The Dreamcast and host layers"): multisample anti-aliasing (MSAA, 2x to 8x) and texture packs (PNG replacements from `textures/load`, Reload, and dumping every texture to `textures/dump`) in the settings menu; a checked file store for the settings, the saves' history and flash memory (one history copy a save); CD audio read ahead from a file kept open; the next scene built while the GPU finishes the last; strips drawn by index. A three-way merge from the commit MSR's copy matched keeps this port's own changes (the sound CPU's hooks, the timer interrupts, the wait-loop wake, its disc reader, the changes below).
- **SMAA, AMD FSR 1, low latency and the sound device, from Grabbed by the Ghoulies' menu.** SMAA 1x on the picture before it is scaled; FSR 1 (EASU and RCAS, with a sharpness slider) where the picture is shown larger than it's drawn and not at whole multiples; low latency, on by default (with vsync, at most one finished picture waits for the display); and the playback device, by name. Their upstream files are fetched at configure time, pinned and hash-checked; their SPIR-V is committed with its generators (`tools/fsr_spirv.sh`, `tools/smaa_spirv.sh`). `qilin_vktest` checks both effects. Ghoulies' 5.1 output doesn't apply to this game (it mixes stereo); widescreen needs work on the game itself.
- **Wait loops don't burn a core.** The game waits in `0x8C12B980` through most of its menus, testing a flag only an interrupt can change. The known-build table now lists such loops, the lifter marks them, and the runtime waits there for the next interrupt (at most 1 ms) instead of spinning. Through the menus, `msr` uses 0.6 to 1 second of CPU every 5 seconds, down from 5; the game reaches the same screens at the same pictures.
- **Run switches:** `QILIN_PRESS` holds a button with `<button>@<first>+<pictures>`; `QILIN_DUMP=<folder>,<picture>[,...]` writes main RAM at those pictures.
- **The console's language and sound mode reach the game.** Shinobi's settings queries in `MSR.BIN` (the language `0x8C1304BC`, the sound mode `0x8C13043E`, and its setter `0x8C130408`, which the game's sound option calls) are native, answered from `msr.ini`'s `[console]` as in Toy Commander's port. The game's sound option is kept in `msr.ini`. Before this, `msr.ini`'s language and sound settings did nothing, and the game wrote its default sound mode to blank flash memory at every first start. `QILIN_TRACE_FLASH=1` logs the boot ROM's flash calls.
- **A font in place of the boot ROM's**, which Sega's is and can't be shipped: GNU Unifont 18.0.01's Japanese glyphs (GPL-2.0-or-later with the font embedding exception, and OFL-1.1), laid out as the game's font library reads the console's (12x24 Latin-1, 24x24 JIS X 0208) and scaled from 16 to 24 pixels with Scale3x. `tools/make_romfont.py` generates the committed glyph file from the pinned Unifont release. The game builds an atlas of its Japanese strings from it at start-up; its English text uses its own font.
- **The game reaches its first screen** (Clock Settings, drawn correctly; run headless on the extracted disc). What it took:
  - **GD-ROM streams**, answered the way the game's library reads them: call 7 gives the data left; call 1 answers "processing" between pieces; the DMA's end is raised at once for the interrupt system to deliver; call 5 calls the game's DMA-end callback; a request past the end fails.
  - **Folder disc layout:** an extracted folder's files sit at the disc's own sectors, read from `disc.json`. The game reads `IMAGES/LOADING.TGA` by sector number, not through the file system.
  - **Timer unit interrupts** (TUNI0-2, priorities from IPRA). The interrupt service now runs every millisecond.
  - **Interrupt handlers** are entered with the libraries' entry FPSCR (0x00040000) and FPUL 0.
  - **Cache arrays:** no caches, so reads find no valid line and writes do nothing. Area 7's reserved range ignores the game's stray writes (0x8C14655E).
  - **G2 DMA** starts by ST whatever TSEL allows (Kamui's sound library writes 5).
  - **Sound CPU:** byte and half-word access to the chip's registers.
  - **ARM lifter:** a function whose code reaches below its start is entered by a jump to the start. Before this, every such function stopped at once. Branch tables up to five instructions after their base.
  - **Boot ROM font:** a blank one, logged, until an openly licensed font is laid out in the same format.
- **The intro movie** (`MOVIES/MSR.SFD`) plays on a cold start, as the launcher played it. The video is decoded by pl_mpeg (MIT, pinned), and the sound by a new ADX decoder written from the format's public description. A, B, X, Y or Start skips it. It is shown through a new `video::show` and has its own sound stream. Written and compiled, not run.
- **The graphics pieces Kamui 2 uses** in `pvr.cpp`: PVR-DMA between RAM and video memory, G2 DMA to and from the sound chip, and the tile accelerator's texture path at `0x11000000`, including channel 2's DMA on the 32-bit path. The Maple bus was already in Toy Commander's layer, which this game shares through Shinobi. Written and compiled, not run.
- **The launcher's native replacement** (`msr/src/launcher.cpp`). The game's start-a-program (`0x8C02F68A`) is now native code, not lifted: a new `replaced` list in the known-build table makes `qilin lift` emit such functions as calls to the port (`rt::replaced`). When the game hands back to `1st_read.bin` for its attract loop, `msr` restarts it. The restart ends the guest threads (`rt::end_guest_threads`), clears the drive's state, reloads the image and RAM as on a first start, and writes `-DEMO=-1` plus the game's arguments into its argument block. A request for the browser's loader or any other program stops, saying what it was. The cold start's intro movie (`MSR.SFD`) is skipped with a message until there is a Sofdec decoder. Written and compiled, not run.
- **Toy Commander's `dreamcast/` and `host/` layers**, kept in step:
  - the PowerVR2 and system bus registers, video memory, the tile accelerator and the Vulkan renderer;
  - the SH-4's timer and DMA units, guest time, interrupt delivery and the Maple bus;
  - the sound chip's channels and CD audio, flash memory;
  - the settings, the menu and the saves' history;
  - the SDL3 window, Vulkan, audio and pads, with their tests (graphical ones under Xvfb in CI).
- **The boot ROM's GDROM calls**, after Toy Commander's (reads, table of contents, the drive's state). The drive is the disc image, or for development a folder of the extracted disc served as ISO 9660.
- **The sound CPU**: the lifted driver runs on its own thread from the reset vector, with the chip's timers, the sound CPU's interrupt controller (FIQ at loop heads, sleeping while it waits) and the interrupts between it and the SH-4; `aica.cpp` gained a hook for it. Written and compiled, not run.
- **The sound CPU's lifter**: `qilin armlift` turns the driver into C++ (186 functions, its jump and address tables resolved), over `arm_guest.hpp` (banked registers, the shifter, flags, status registers, FIQ polls). Compiles warning-free; not run yet.
- **The sound CPU's decoder** (ARM7DI, ARMv3; ARMv4 forms marked), the first step to lifting the game's sound driver, `MANATEE.DRV` (`docs/sound.md`): `qilin armdis`, checked against binutils over both drivers on the disc and 300,000 random words with 0 unexplained differences.
- **GD-ROM streaming reads** (command 28, calls 6 and 7), seek; the boot ROM's **FLASHROM** calls over the flash memory file; **ROMFONT** lock and unlock; **SYSTEM** ends the program. `msr` starts the window, renderer, menu and sound output, and maps the sound chip. Written without running (the author's instruction).
- **Interrupt delivery**: the lifter polls at loop heads, and the interrupt service calls the game's own handlers from its libraries' table (VBR + 0x200), as their entry at VBR + 0x600 would. The GD-ROM DMA's end and the vertical blank are delivered.
- **Entry stubs** (`bra common; mov #n,r4`, or a few instructions falling into a function) are functions: 5,296 functions, all lifted; the 52 new or resized pass the differential test.
- `msr` now runs the libraries' tasks as guest threads, reads files through the game's file system and runs deep into the game, to the GD-ROM's streaming read (command 28).
- **Jumps through tables of absolute addresses** (the C library's unrolled copies, entered part-way) are resolved: 25 jump tables, 5,249 functions, all lifted.
- **The real-time clock**, and MMUCR; `msr` starts with VBR where the boot ROM leaves it, and runs to the boot ROM's GD-ROM initialisation.
- **`msr`, the game's program** (bring-up stage):
  - reads `MSR.BIN` and IP.BIN from the player's disc image, checks the file is the one the build was lifted from, and loads both where the boot ROM would;
  - runs the lifted game until something isn't provided, then reports where, with the registers and a backtrace from the guest stack;
  - runs from the entry point to the Holly system bus registers (`docs/runtime.md`).
- **The bus**: release builds take RAM as the fast path and everything else through mapped devices; the store queues are sent where QACR0/1 say.
- **Native code at guest addresses**, used for the boot ROM's system calls: the vectors and SYSINFO so far.
- **The SH-4's control registers**, one table entry each: CCR, the video cable in PDTRA (VGA), and the interrupt controller.
- **`qilin hardware`**: the device addresses that code names, by function.
- **The guest address space** in the runtime: main RAM mapped at all sixteen of its addresses (the area and its mirrors, in P0 to P3), so an access needs no address arithmetic. Linux, macOS and Windows.
- **Fibers** for the guest's cooperative threads: switching in assembly on x86-64 and AArch64, the Windows fiber API on Windows; AddressSanitizer is told about each switch.
- **`longjmp` across lifted frames**: the functions that call the program's `setjmp` are lifted to be resumable after the call, and a return to an armed `setjmp` site unwinds the host stack to its frame. `setjmp`'s address is in the known-build table; `table.cpp` lists the sites.
- **Guest threads**: a `longjmp` to a site armed in a suspended thread switches to it; one to a `setjmp` site or a function that no frame holds starts a new thread there, on its own fiber (the libraries' tasks start so). A suspended thread whose guest stack a new one starts in is ended, its frames unwound; a stop on any thread reaches the thread that switched to it. Off in the differential test.

### Changed
- README rewritten to the layout shared by the QilinRecomp projects: what works and how to build and play it, without the development history.
- **Less work on the paths outside RAM** (`docs/runtime.md`, "Design"):
  - the disc: the drive kept no file open, so every 2 KB sector (streamed through loading and races) opened, positioned and closed the file; the folder drive and the disc image now keep the file read last open and positioned, and sectors go into RAM in one copy instead of 512 stores;
  - G2 DMA from RAM to the sound chip's memory (the game's samples) is one block under one lock, where each word was a bus lookup and a lock;
  - channel 2's DMA reads RAM as a block; video memory is read four bytes at a time for textures; `texture::twiddle` spreads bits instead of looping (the decoder itself uses Toy Commander's tables, from the merge);
  - the bus finds a device through a table of 64 KB pages instead of searching the list, and indirect calls find their function through a hash table instead of a binary search of the 5,309;
  - the renderer sets each piece of a draw's state (pipeline, depth, stencil, texture, push constants) only when it changes from the draw before.
  - over the race run (160 s, new game to 64 MPH in 3rd), `msr` used 26 seconds of CPU, down from 33, and the race's sky texture streams in about 200 pictures sooner; the race is otherwise the same (lap clock 5.958 at picture 6240).
- **`QILIN_PRESS` is stricter**: anything after a picture number (`a@300x`) stops with a message, where it was ignored. Screenshots and `QILIN_DUMP` are written with one call instead of one a pixel or byte, so taking them changes the run's timing less.

### Checked
- The generated code and the difftest harness build under MSVC 19.44 (Visual Studio 2022 Build Tools) with warnings as errors.
- The generated code under UBSan (GCC 14), full differential test with a second seed: no undefined behaviour, 0 failures. Over seeds 1 and 2, 5 functions have no conclusive trial.

### Fixed
- **Accesses through two views of the same RAM** at constant addresses could be reordered by the compiler; the access helpers now fold a constant address to its P1 view when compiled (GCC and Clang).
- The memory test on arm64: the compiler reordered accesses at two views of the same byte (now fenced; the hazard is documented).

## [0.9.4] - 2026-11-26

### Fixed
- A launcher restart clears the frame-rate timeline, cached car/scenery interpolation, pending visual writes and random-number bookkeeping before reloading the game. A previous race can no longer write stale poses or seeds into a fresh image. The player's frame-rate choice is retained.
- GD-ROM reads and streams validate sector ranges, 32-bit byte counts and destination address ranges before transferring data or replacing stream state. Oversized requests no longer wrap their counters or guest addresses.

### Tests
- Added byte-count, sector and address boundary cases and a game-free restart fixture that primes real frame-rate wrappers, simulates a fresh image and checks that old car poses and random seeds are not written back.

## [0.9.3] - 2026-11-26

### Fixed
- Pause and resume publish a coherent guest-clock state. Concurrent audio/timer readers can no longer combine an old pause timestamp with a new pause total and jump backwards or underflow. Concurrent pause/resume writers are serialised, while clock reads remain lock-free.
- Both audio clocks convert nanoseconds to samples without overflowing the intermediate product after roughly five days of uptime.
- The intro movie honours the selected audio device, saved volume and mute-when-unfocused setting. Its first batch now matches the playback queue's target instead of overflowing the default cap and losing initial samples.

### Tests
- Added concurrent pause/resume readers and writers, idempotent pause/resume checks and long-uptime audio sample conversion cases. The previous clock fails the concurrent test; the corrected clock passes.
- Movie and sound-CPU integration sources are now compiled in CI even without game-derived lifted code.

## [0.9.2] - 2026-11-26

### Fixed
- Disc layout numbers are checked without throwing or truncating oversized values. Missing fields cannot borrow values from a later file; duplicate file paths and malformed numeric suffixes are rejected.
- Folder-backed discs reject overlapping and overflowing file extents, rather than silently serving another file or wrapping the disc's end sector.
- Filenames too large for an ISO directory record are rejected before its one-byte length can wrap.
- Save restoration rejects memory-card and flash backups that are not complete 128 KB images, preserving the working save.

### Tests
- Added malformed layout, extent overlap and overflow cases, oversized ISO names on hosts that support the fixture, and truncated-backup restore requests.
- Save-history tests now use full-sized images matching the runtime's memory-card and flash formats.

## [0.9.1] - 2026-11-26

### Fixed
- ADX decoding checks the compressed payload before allocating PCM. Invalid streams preserve previous output; payloads overlapping the header are rejected and successful decoding clears stale errors.
- Folder-backed discs support multi-sector ISO path tables, preventing large directory trees from overflowing a 2 KB sector buffer.

### Tests
- Added malformed ADX and recovery cases, and a 200-directory fixture with buffer guards around path-table reads.

## [0.9.0] - 2026-11-22
Every function lifts (5,252 of 5,252), and every trial of the differential test ends in a comparison, at the end or where the lifted code stopped: 5,241 of 5,252 functions have a conclusive trial (4,431 to the end, 810 to a stop), with no failures. 11 remain: the SH-4 exception and interrupt machinery the runtime replaces, loops walking random data off the end of RAM, and start-up, which doesn't reach its stop in QEMU in time.

### Added
- **Privileged state** in the lifter and runtime: SR's MD, RB, BL, FD and IMASK, VBR, SSR, SPC, SGR, DBR, the second register bank, `stc`/`ldc` of all of them and `rte`. A change of RB swaps the banks; user mode or a disabled FPU stops. The libraries' interrupt masking (117 functions) lifts.
- **Exit modes** in the floating-point analysis: each function's mode on return, which its callers go on in, settled over the whole program. The C runtime's double helpers (entered in the program's mode, returning with PR = 1) are proven. `qilin fpmode --list` shows functions that return in another mode.
- **Functions lifted with the mode read at run time** (10, where the mode can't be proven: the libraries' exception entry, context switch and bank-swapping routines, and their callers): each mode-dependent instruction is a `switch` on FPSCR; calls out check the mode a callee was proven for; the function table says which functions take any mode and which may return in another (indirect calls check those).
- **Round to zero** (FPSCR.RM = 1), which the game uses: the host's rounding mode follows FPSCR; runtime code is built with `-frounding-math` (`fenv_access` on MSVC).
- **Branches into delay slots**, and **constant jumps to a function's own uncached alias** (start-up runs its cache set-up uncached; following that found 5 more functions and cut the unknown bytes from 10,024 to 8,306). Indirect calls to an uncached alias run the cached function.
- **Literal-pool words that are variables** (the libraries' exception entry keeps r0 in one; the handler table is written at start-up) are loaded from memory: those a `mova` points at or whose address is a constant somewhere (34). The literals compiled as constants are listed in the generated `literals.cpp`; checked builds stop on a store into one.
- **Differential test**: exact state wherever the lifted code stops (registers are context references in checked builds) and the original stopped at the same instruction and execution to compare (*pass to a stop*); hardware replay (the Dreamcast's registers, device memories, store queues and the SH-4's control registers and arrays: values from a seeded generator, every access logged and checked against the original's, which QEMU makes against a scratch word); polled words treated as hardware; clean stops for time (0.3 s, ticks at every label), host stack depth (4 MiB) and a full log (4,096 accesses); more repairs (wrapping pointers, indices, function pointers, popped return addresses, FPSCR words); `fipr`/`ftrv`/`fsca` done for QEMU 8.2 with the runtime's model, QEMU's own `fsrra` kept; varied FP modes and round to zero in trials; uncached aliases of code compared as equal; a per-function JSON report (`--report`), `--list`, and a per-case hardware-access limit for bisecting.

### Fixed
- The test's FPSCR stub loaded the default FPSCR, not the trial's (both banks' r0 came later in the debugger packet), so QEMU never ran a round-to-zero trial.
- QEMU 8.2 drops Q and M in `stc sr` (still in 11.1): the reference build does the same.

## [0.8.0] - 2026-11-21
The differential test now repairs its inputs: 3,456 of the 5,115 lifted functions pass (2,452 in v0.7.0), still with no failures, in 32 minutes instead of 85.

### Added
- **Input repair** (`tools/difftest/difftest.py`): the lifted code runs first, natively. When it faults on an address just above a value it loaded (the checked build now records its last 64 longword loads), or just above one of the inputs, that word becomes a pointer into the heap and the run repeats; an indirect call to an input value goes to a function that only returns. Up to 24 repairs a trial. The original runs under QEMU once, on the repaired inputs, and only if the lifted code returned to its caller.
- **Stores into the game's code stop** in checked builds (`rt::check_store`), so a pointer that aliases code is an inconclusive trial rather than a false failure.
- A harness crash (lifted code overflowing the host stack in runaway recursion) is an inconclusive trial; the test restarts the harness and names the functions.

### Changed
- The lifted code's time limit in the test is 0.5 s (was 5 s).
- A trial where the lifted code returns somewhere other than its caller (through a PR popped from the random stack) is inconclusive without running the original, which would run whatever is at that address.
- The reference machine undoes the previous trial's single-word repairs before the next trial.
- An exception in the original is reported with its address.

## [0.7.0] - 2026-11-21
Floating point: 5,115 of the game's 5,247 functions now lift, up from 3,614.

### Added
- **Lifter, slice 2** (`recomp/src/lifter.*`): every floating-point instruction, its meaning at each place (single or double, 32- or 64-bit `fmov`, which bank) taken from the mode the analysis proved there, so the generated code never tests the mode. Functions whose mode isn't proven aren't lifted, with the reason.
- **Floating-point helpers** (`recomp/runtime/guest.hpp`): the FPU as the game runs it. Round to nearest; denormalised inputs and results as zero; the default NaN; `fmac` rounded once; saturating `ftrc`; double registers as pairs; 64-bit `fmov` with the even register at the lower address, as the compiler's double constants show. Provisional models for `fipr`, `ftrv`, `fsrra` and `fsca` (the last deterministic on every host, without the C library). Loading an FPSCR that asks for another rounding mode or an FPU exception stops.
- **The differential test covers floating point:** FPUL, FPSCR and both register banks, realistic float inputs. QEMU 8.2's differences from the hardware were found by probing it and are handled: an `lds` stub per trial (debugger writes don't reach its FPU), a `QILIN_REFERENCE_QEMU` build for its two other behaviours (denormal inputs, 64-bit `fmov` order), and the four instructions it can't run counted as inconclusive. FPSCR's flag and cause bits, which the lifted code doesn't keep, are left out of the comparison.
- **Results:** the differential test over all 5,115 lifted functions, 3 trials each: **0 failures**; 2,452 pass (1,676 in v0.6.0), 2,663 without a conclusive trial yet. Breaking `fmul` on purpose makes it fail, as it should. The generated code compiles warning-free under Clang 19 as well as GCC 14.
- **Tests:** the helpers (flushing, NaNs, `fmac`, conversions, pair order against the compiler's own constant, `fipr`, `ftrv`, `fsca`, `fsrra`, FPSCR loads) and the lifter's floating-point output (single, the compiler's change to double and back, `fschg` pairs with DR and XD, `frchg` banks, the vector instructions, what it refuses).

## [0.6.0] - 2026-11-21
The first lifted code: 3,614 of the game's 5,247 functions as C++, and a differential test that runs each against the original instructions. No failures.

### Added
- **Lifter, slice 1** (`recomp/src/lifter.*`, `qilin lift <program> --out <dir>`): integer code with the T, S, Q and M bits, MACH/MACL, PR and GBR; every load and store form; branches with their delay slots in the CPU's order; direct and indirect calls with a check that the callee returned where it should; tail calls and fall-through; the compiler's jump tables as a `switch`; PC-relative loads as constants. Registers live in host locals and are synced to the context around calls and returns. A function with an instruction the slice doesn't cover isn't lifted, and the reason is reported.
- **Runtime header** (`recomp/runtime/guest.hpp`, `dispatch.cpp`): the register context, flat little-endian memory (checked, alignment included, in test builds), the arithmetic helpers (`addc`, `subc`, `addv`, `subv`, `div1`, `mac.l`, `mac.w`, `shad`, `shld`), what stops lifted code (`rt::Stop`), and the function-table lookup for indirect calls.
- **Differential test** (`tools/difftest/`): each lifted function and the original code from the same random state, comparing r0–r15, PR, GBR, MACH, MACL, the status bits and all 16 MiB of RAM. The original runs under `qemu-system-sh4`, driven through its debugger port; QEMU is run as a tool. Built with `-DQILIN_GEN_DIR`.
- **Results on the game** (`docs/recompiler-core.md`): 3,614 functions lifted (1,507 need floating point, 125 are privileged, 1 branches into a delay slot); the generated C++ compiles without warnings under GCC 14 with warnings as errors. Differential test, 3 trials each: **0 failures**, 1,676 pass, 1,938 without a conclusive trial yet. Breaking a helper on purpose makes it fail, as it should.
- **Tests:** the lifter's output for calls, delay slots, `bt.s`, `rts`, jump tables, tail calls and what it refuses; the runtime helpers, with the manual's 32 ÷ 16 division through `div1`.

### Changed
- **The repository is MetropolisStreetRacer--QilinRecomp** (renamed by the owner: the old name had a typo). README and `docs/naming.md` follow.

## [0.5.0] - 2026-11-21
The floating-point mode analysis: what the lifter needs to know before it can emit any floating-point code. Proven for 1,498 of the game's 1,507 functions that use floating point.

### Added
- **FPSCR's PR, SZ and FR followed through every function** (`recomp/src/cfg.*`), assuming each is entered with all three clear and checking that it calls, tail-calls and returns that way, so the proof is an induction over the program. Each mode-dependent instruction records the mode it runs in; unproven modes, instructions reached in a precision they aren't defined in, and leaks are listed.
- **The dataflow tracks registers bit by bit** (known bits and their values) instead of whole constants, which is what follows the compiler's `sts fpscr,rN; or/and mask,rN; lds rN,fpscr`. Delay-slot instructions go through the same transfer as any other, since the compiler puts `lds rN,fpscr` in call slots.
- **`qilin fpmode [--list]`** (exit 3 while anything is unproven), and a floating-point line in `qilin cfg`'s summary.
- **Results on the game** (`docs/recompiler-core.md`): 66,561 mode-dependent instructions, 128 unproven, 0 in the wrong precision, 10 leaks; nine functions left, which are double-precision runtime helpers, three bank-swapping library routines and the libraries' context switch.
- **Tests:** the compiler's change of precision, `fschg` pairs, single- and double-only instructions in the right and wrong mode, leaks at returns and calls, an unknown load of FPSCR, save and restore.

## [0.4.0] - 2026-11-21
Function discovery accounts for 99.2% of the game's bytes, up from 83%; and the launcher is to be replaced natively, so only the game is lifted.

### Changed
- **The launcher is replaced natively, not lifted** (`docs/roadmap-and-design-targets.md`). Only the game, `MSR.BIN`, is lifted.
- **The sister projects are mentioned by their new names** (GBTGhoulies--QilinRecomp, RhythmHeavenFever--QilinRecomp for Beat the Beat, ApbArcade--QilinRecomp: renamed by the owner; GitHub redirects the old names).

- **A forward `bra` right after PR is restored is a tail call.** Functions reached only that way were being merged into their caller; un-merging them also gave other callers a function to call.
- **Alignment padding** may be 32 bytes (hand-written library routines are aligned to 32 with nops).

### Added
- **Pointers in data as evidence for functions:** a longword in unclaimed bytes that points at the first unclaimed word after claimed ones, with a clean trial. 382 of the game's functions are found this way.
- **`coverage` counts data and dead bytes:** an unclaimed run that reached code's literal pools point into is data; an unclaimed run inside a function's extent that nothing refers to is dead.
- **`qilin trial <file> --base <address>`:** explores one address as a function start and says what it finds and why weak evidence would or wouldn't be enough.
- **Results on the game:** 5,247 functions, 22 of 22 jump tables, 10,024 bytes in 43 spans still unknown (`docs/recompiler-core.md` lists what they are).
- **Tests** for each of the above.
- **The hand-over between launcher and game** (`docs/disc-and-boot-analysis.md`), read from both programs: the argument block, the arguments the game takes, the attract loop that crosses programs, what the native replacement has to do, and what is still to confirm against the original running.
- **Licence: GPL-3.0** (`LICENSE`; the README's Licence section), as in all the QilinRecomp projects by the owner's choice. The project had none before, which left everyone without the right to use it.

## [0.3.0] - 2026-11-21
The game's disc is read. It boots a launcher that loads the game over itself; both are built on Sega's own libraries, the decoder agrees with binutils on every word of both, and function discovery finds 5,209 functions in the game.

### Added
- **The build, recorded** (`docs/disc-and-boot-analysis.md`): `MK-51012`, `V1.010`, 2000-11-30; three tracks, no CD audio; 777 files. Not Windows CE: Shinobi 1.68, Kamui 2, CRI's ADX and Sofdec.
- **Two programs, both recognised by `qilin info`:** `1ST_READ.BIN` (the launcher) and `MSR.BIN` (the game), with their SHA-256 in `bootfile.cpp`. `KnownBuild` now carries the program's file name.
- **A third shape of the Hitachi compiler's switch** in function discovery: a bound check whose default is out of `bra`'s reach (`bf L; mov.l default,r0; jmp @r0`). Found in the game; with it every reachable `braf` in both programs is a proven jump table.
- **Results on the game** (`docs/recompiler-core.md`): 5,209 functions, 21 jump tables, 467,382 instructions, 83% of the bytes accounted for, 10 suspects; the launcher: 2,676 functions, 0 suspects. Decoder cross-check on every word of both: 0 unexplained.

### Changed
- **Scope:** both programs go through the analysis. Whether the launcher is lifted or replaced natively is decided once the hand-over between the two is understood (roadmap). The web browser on the disc is out of scope.
- The docs and examples name `MSR.BIN` where they used to assume the boot file was the game.

## [0.2.0] - 2026-11-21
Function discovery and control flow for a flat SH-4 boot file. Tested on synthetic programs and on another retail Dreamcast game's boot file.

### Added
- **Function discovery and CFG** (`recomp/src/cfg.*`): recursive descent from the entry point, with a forward dataflow of constant registers so that calls and jumps through a register loaded from the literal pool have known targets; delayed branches and their slots as one unit, in the order the CPU runs them; PC-relative literals claimed as data; the Hitachi compiler's jump tables (`mova`/`mov.w`/`braf`, both shapes of the bound check), sized by the bound check. Functions nothing calls by a constant are found from pointers in literal pools and from the gap after each function, each explored on trial and kept only if clean.
- **`qilin cfg`** (summary, `--json`), **`qilin coverage`** (every byte from the first function to the last: code, literal, table, padding or unknown; exit 3 on unknown; `--list`), **`qilin suspects`**.
- **`sh4::gpr_writes`**: the general registers an instruction writes.
- **Tests:** a synthetic program whose five functions are each found a different way (entry, call, tail call, literal pointer, gap), with a jump table; constants where paths join and across calls; delay-slot rules; non-instructions and running off the image; `gpr_writes`.
- **`docs/recompiler-core.md`:** the method, the numbers from the stand-in boot file (4,243 functions, 14 of 14 jump tables, 87% of bytes accounted for, 12 suspects), what they do and don't show, and what's next (data regions, pointer tables in data).

## [0.1.0] - 2026-11-21
The project starts: the requirements and roadmap of the sister projects applied to the Dreamcast, a reader for GD-ROM images, and an SH-4 decoder that agrees with GNU binutils on every one of the 65,536 possible instruction words.

### Added
- **Roadmap and design targets** (`docs/roadmap-and-design-targets.md`): the same requirements and scope as GBTGhoulies-Qilincomp and BeatTheBeat-QilinComp (C++23, Vulkan 1.3 only, static recompilation with no interpreter or JIT, 64-bit Windows, Linux and macOS on x86-64 and ARM64, the Raspberry Pi 4 as the low-end reference, fail loudly), and how each rule applies to the Dreamcast: mixed code and literal pools, delay slots, FPSCR modes, the store queues and the Tile Accelerator, the sound chip's ARM7 driver, the Maple bus. What is still to confirm from the disc is marked.
- **GD-ROM image reader** (`recomp/src/gdrom.*`): Redump CUE sheets with a BIN per track (the density-area remarks are required) and GDI files; raw 2352-byte and cooked 2048-byte data tracks; the high-density area's ISO 9660 file system. Every raw sector read is checked for its sync pattern, Mode 1 and its own address, so a wrong track layout stops the read instead of returning the wrong data. File names that couldn't be written safely to a host folder are refused.
- **IP.BIN and the boot file** (`recomp/src/bootfile.*`): the disc's meta information (product number, version, date, boot file name, the Windows CE and VGA bits of the peripherals field); the boot file as a flat image at `0x8C010000`, with its SHA-256 and a table of supported builds (empty until the disc is read).
- **SH-4 decoder** (`recomp/src/decoder.*`): table-driven, 209 instruction forms of the SH7091 with `fsca` and `fsrra`, text in GNU objdump's syntax, and the properties the analysis needs (delayed branches, PC-relative literals, FPSCR-dependent floating point, privileged, illegal in a delay slot). The table checks itself when built: operand fields must be exactly the bits a form leaves free, and no word may match two forms.
- **`qilin`** (`recomp/src/main.cpp`): `disc` (tracks, IP.BIN, file list as JSON), `extract` (IP.BIN and every file into a folder), `info` (the boot file's hash and build), `insns`, `disasm`, `profile`.
- **Decoder cross-check** (`tools/check/verify_decoder.py`): against `objdump -m sh4` on all 65,536 words at both PC alignments (`--sweep`, in CI), or on every word of a boot file (`--bin`). Result: 0 unexplained differences; one reviewed class (binutils accepts the SH-4A's `ldc rN,sgr` and `ldc.l @rN+,sgr`, which the SH7091 doesn't have).
- **Tests** (`recomp/tests/tests.cpp`): SHA-256, the decoder, IP.BIN, the boot file, and the disc reader on a synthetic five-track GD-ROM written to a temporary folder, as CUE and as GDI, with the images that must be refused.
- **CI:** Linux x64 (GCC 14, Clang 19), Linux ARM64, macOS ARM64 and x64, Windows x64, warnings as errors, plus the decoder sweep. The Windows job uploads `qilin.exe`.
- **Docs:** `disc-and-boot-analysis.md` (the disc, IP.BIN, the boot file, and what to record from the game's disc first), `recompiler-core.md` (the decoder and its verification), `prior-art.md` (what exists for this game and for Dreamcast recompilation, to be reviewed), `naming.md`.
