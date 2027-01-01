# Changelog

All notable changes to this project are recorded here, newest first. Past entries are never rewritten.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html):

- **0.x.y** while the recompilation is being built. A **minor** bump (0.**x**) is a milestone, for example a game starting. A **patch** bump (0.x.**y**) is a fix.
- **1.0.0** will be the first build that plays all three games end to end.

Each release is a git tag (`vX.Y.Z`) with a matching GitHub release, which carries the downloads of all three games. The version is set once, in `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it.

## [Unreleased]

- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.
- Windows: saving works in a data folder with a long path; every save after the first was refused there.
- "Restore and restart" while the game is in the middle of a save lets it finish the save first.
- Closing the window while the game is paused in the background lets it power off properly.
- Android: uninstalling the app offers to keep its saves.
- A settings file found empty or cut short is brought back from its last good copy.
- The game waits for the disc's folder when its drive goes away, and goes on once it is back.
- A moment without free graphics memory while a screenshot is taken no longer ends the game.
- A short lack of memory while the compiled shaders are saved no longer ends the game.
- A button or stick that hangs when the menu closes no longer blocks every other input.
- A controller that goes away while it rumbles is still when it comes back, and very short rumbles are felt.
- Sound below full volume is a little cleaner: every sample was rounded down.
- The presets leave vsync as you set it.
- Android: the Settings button in the game is in your language.
- Compiled shaders of earlier versions no longer pile up on your disk and in every start.
- Pictures between the game's frames come evenly at every refresh rate, 90, 144 and 165 Hz too. A graphics card that can't draw them all draws every second or third, and all of them again when it can.
- Phones and tablets: while the device is hot or saves its battery (on an iPad: Low Power Mode), the pictures between the game's frames are left out.
- Sound off and on: a box beside the volume, and a key or button of your choice (Controls page, "Sound off and on"). The volume stays as it is.
- Sound: mono, a left and right balance, and a night mode that makes loud moments quieter and quiet ones louder.
- The picture's brightness, contrast, gamma and saturation can be set, and colours that red-weak, green-weak or blue-weak eyes confuse moved apart ("Colours" on the Display page). As it comes, the picture is the game's own.
- "Test the controllers" on the Controls page shows each controller's sticks, triggers, buttons and battery as they arrive. Every button can be tried there; hold B (Circle) for a second to end it.
- "Least delay" on the Display page sets the shortest way from a press to the picture.
- F3's frame times say when the graphics card or the processor is the limit, and what helps.
- Android: choose where each touch control sits before playing.
- Android: the phone itself can rumble while you play by touch, and "Feel each press" in the app gives a short vibration as a finger reaches a touch button. Both are off unless you choose them.
- The window closes at once when you quit; what is still to be saved is saved behind it. Compiled shaders are saved less often while you play.
- The settings menu asks little of the computer while you leave it open and touch nothing.
- PNG textures of a pack load faster, and screenshots are saved without holding up the game.
- docs/troubleshooting.md: what the messages mean and what helps.
- Linux and Steam Deck: the downloads read Nintendo's Switch 2 controllers by USB cable, with their motion (they need the system's libusb, and leave to open the controller, which the `steam-devices` rules give). A Switch 2 controller that can't be read (by Bluetooth, or on Windows or a Mac) is named on the Controls page, with what works; on Linux, with what it still needs.
- Recomp Launcher: Wii Sports and Wii Sports Resort say that the European disc is right too.
- Some rarer kinds of broken data from the game (a stale address of a palette, a vertex format without a position) no longer end it.
- Android: changing the system's font weight or grammatical gender while playing no longer closes the game.
- Android: with another window in front (a handheld's floating panel, a game sidebar, a chat bubble, split screen), a touch on the picture goes on with the game; it stood still until that window was closed. While the game waits, the picture says why, on a computer too.
- Android: after a quick switch to another app and back, the picture goes to the window's new surface at once.
- Android: the phone's status and navigation bars no longer lie over the game.
- Phones and tablets short of memory get back what the game only keeps for later, so the system is less quick to end it.
- When the graphics driver stops, the log says what the driver reports of it, where it can.
- Setting the game up in Recomp Launcher, or with `--setup`, says before the disc is unpacked, not minutes later, that Vulkan 1.3 or room on the drive is missing. A folder with too long a path is named as the reason when a build fails.
- Recomp Launcher no longer asks for another disc when the drive is too full to unpack the one you chose, or when Dolphin's disc tool couldn't be downloaded: it says so.
- Linux: started by a program that is an AppImage, the launcher no longer takes that program's libraries for a missing graphics driver.
- Linux: the game is compiled for one C library version (2.35) instead of your system's own. It keeps starting after Bazzite, Silverblue or SteamOS go back to an earlier image, and inside a Flatpak's or Steam's container.
- Linux on ARM64: the game is compiled for every ARM64 processor, not for the one yours is known as. Where the system doesn't offer all that processor's instructions (some Snapdragons), such a game ends with "illegal instruction".
- The launcher says where the unpacked disc and the compiled files go as you choose your disc, and lets you pick another folder there.
- Reports leave out your account name in Windows' short form (`ALICES~1`), where the home folder is reached by a link, and where the name has accents, too.
- When the game froze and Windows closed it, the launcher says so.
- "This download is incomplete" is said only when a file is gone. A file that an antivirus holds for a moment is waited for.
- The launcher starts faster from FAT and exFAT drives (many USB sticks and cards): the game's files are no longer read whole each time.
- Files that Finder or Explorer leave in the download's folder no longer have the game built again.
- Sound: when the system changes to another playback device (a Bluetooth headset connecting), the game no longer stands still until that one is open.
- Steam Deck: in game mode the full screen box in the menu is the desktop's setting only, F11 leaves the game over the whole screen, and the screen's refresh rate is left to game mode.
- The first press of Enter, or of a controller's A, does what the menu's highlighted button says, in its questions too, and a key held since the game answers nothing. It did nothing where a mouse or the program itself had opened the question. The same goes for the launcher.
- Deleting a Mii on the Miis page: "Keep it" comes first and is the highlighted answer, so a second press by mistake keeps the Mii.
- A real Wii Remote's pointer moves up when you point up. In all three games the hand went down instead, with the sensor bar above or below the screen; the mouse and other controllers were right.
- In a picture wider than the game's own, the hand is drawn where a real Wii Remote points when it is held upside down too, and no longer jumps when the remote loses sight of one of the sensor bar's two lights.
- In a picture wider than the game's own, the hand no longer flickers between two places when it is moved quickly.
- In a picture wider than the game's own, a menu's buttons and panels are where you point at them, and have their own shape. Buttons at the sides were drawn away from where the game has them, the frame around a chosen Mii came apart, and the panels where you choose a Mii were stretched. The hand is where you point with a controller's stick too.
- The Miis' eyes are always their own. Now and then a Mii or two had grey scribbles for eyes, others each time the game was started.
- Launcher 48: moving the files folder, or unpacked discs, to another place no longer loses the rest of a file the drive couldn't read to its end. Such a file stays where it is, and the launcher names it.

## [0.5.0] - 2026-12-27

- Scenes with many objects ask less of the processor and the graphics card, with the same pictures: what the objects of a picture have in common (lights, matrices, colours) is sent to the graphics card once instead of once for each.
- The settings menu and the hint at the start call Back and Start by the names on your controller: View and Menu, or Create and Options, instead of an Xbox 360 controller's.
- Android: the app speaks German, French, Spanish and Italian as well as English: your phone's language, or the one chosen for the app in Android's settings.
- The settings menu, its notices and its questions speak German, French, Spanish and Italian as well as English: your system's language, or the one you choose under "The menu's language" on the Game page. If a wording reads wrong in your language, tell us and it is corrected.
- Long texts and buttons in the settings menu stay inside the window, on small screens too.
- Phones and tablets: the settings menu leaves out what only a computer has (full screen, the choice of display, refresh rates of monitors, other windows).
- When the graphics driver stops or restarts (a driver update, a graphics card overheating, the PC woken from sleep), the game goes on where it was, each player with the same controller. It ended, and what wasn't saved was lost. While the driver is away (an update can take a minute), the window waits for it and can be closed. If it happens three times within two minutes, the game ends and says why.
- Windows: a texture pack's picture in a folder with half a character in its name (rare) is passed over; it ended the game.
- The three games need less of the processor, with the same pictures and sound: models that don't change are prepared once and kept, and the console's matrix routines run faster. In Wii Sports Resort, from the title through its first scenes, the game's own work for a picture took about a sixth less time (5 to 8.1 ms, where it was 5.6 to 10.6 ms). The games' drawing commands also take a shorter way to the graphics processor. That code is shared with our other Wii games, which send more of them; here it saves only a little.
- The games' own small, often called functions run in place, without a call. In Wii Sports Resort's opening the game's main work takes about 2% less processor time.
- The European Wii Sports Resort (disc RZTP01, revision 1) can be set up and played like the USA one.
- The first time you start the game, its language is your system's, if your disc has it. It was always English. A language you have chosen stays.
- Android: a new installation pauses the game while another app is in front: in split screen, under the notifications, on a call's screen. It goes on when you are back. "Pause when another app is in front" in the menu turns this on or off.
- Steam Deck: in game mode the game starts full screen. Its small window was enlarged and blurred.
- When the game stops with an error, the launcher offers "Save crash report": one file with the logs and your newest F9 capture, to send with a report. Nothing is sent by itself.
- Android: another game's disc image (.iso, .rvz) is refused after its first bytes, with the code on its disc. It was copied whole first.
- Android: "Remove a game from this device" frees the space of the disc's copy and the build. Your saves stay.
- Sound: on a Bluetooth headset whose microphone is in use, and other devices of a low sample rate, music and voices no longer have a harsh hiss or ringing over them. Every other device sounds exactly as before.
- "Previous saves" lists each copy under the date it was made on, also after your computer's clock was ahead and then set right.
- When another program (a virus scanner, a cloud folder, a backup) holds several of your saves, the message names them, those very deep in folders too. Of more than three it names two and says how many more there are.
- An extracted disc whose sys/boot.bin another program (a virus scanner, a cloud folder) holds is named as that. The file was called missing or damaged.
- A disc image that is empty, or that another program (a virus scanner, a download still running) has open, is named as that. It was called no Wii disc image. If main.dol can't be read, the message says why.
- After later updates the game is built again only when its code has changed. This update builds it once more.
- The launcher's download line and building time are wholly in German, French, Spanish and Italian. The time left was in English.
- The launcher calls a disc image damaged only when it is. A full drive or a folder that can't be written to is named for what it is.
- Windows: a download or update in the launcher that breaks off goes on where it stopped. It began again from the start.
- The launcher finishes an update that was cut off (a power cut, say) the next time you start it, and its leftover folder of over 1 GB is removed. A "Play ..." file to start is always there.
- The launcher waits longer for an antivirus that is still reading the game it has just built, and tries once more when one is in the way, where the build used to fail.
- The launcher says so when its folder is on a drive that was taken out during a build, or when the drive with the temporary files is the full one.
- Linux, Steam Deck, Mac and Android: on a device busy with other programs the game's work goes first, as it already did on Windows. On Android the system is also told how much time the game's pictures need, so that it gives them fast enough processor cores.
- Building leaves less on the disk: the recompiled code goes once the game is built (not on a Mac), and on Linux no second copy of it stays in your home folder.
- "Room on the disk" in the launcher also shows the download itself and what updates that didn't finish left beside it, which can be removed there.
- The launcher's line on which file to choose is in German, French, Spanish and Italian too.
- Windows: the game starts a little sooner.
- Windows: a disc in a very deep folder (paths of more than 260 characters) can be built and played, an .rvz or .wia image too. The launcher finds its files there, on a network drive too.
- Windows: a file with half a character in its name (rare) no longer ends the program when it lies beside a disc, and one in the data folder's old place no longer keeps the saves from being taken over.
- Linux: building the game takes less time and much less room.
- Mac: Apple's Metal accepts the game's shader again. It had refused it, and nothing was drawn.
- Mac: textures seen from far away have the detail the game asks for, and the texture LOD bias setting works. Metal ignored both.
- A picture the game draws first and then lays over the scene, such as a shadow, can no longer go missing on an NVIDIA graphics card.
- Android: a phone that goes off just after copying or building no longer leaves half a game that counts as ready. A game that isn't whole is built again, and the old copy goes only once the new one is safely stored.
- Android: when memory is short and Android ends a part of the build, that part is started again, up to twice, instead of the whole build stopping.
- Android: in split screen or an upright window the touch buttons are as wide as a thumb, at the size you chose. They had shrunk to half of that. Tilt, Tap, Thrust, Flick, Shake, Sideways and Recentre are behind a More button there.
- Android: a second tap on Play while the game opens no longer closes it.
- Android: plain messages, with what to do, when the game has to be built first, when an SD card or USB drive is taken out during a copy, and when the phone doesn't give the app its storage. In that case the app asked for the game again; it now says that your game is still there.
- Android: a saves file that was cut off while it was copied is always refused, and your saves stay as they are. One cut exactly between two files was taken for whole, and only the saves before the cut came back.
- Android: up to four of the game's files are compiled at once, as far as the phone's memory allows. Many phones compiled only one or two at a time.
- Android: the screen is asked for the rate of the game's pictures. A 90 Hz screen can then show each for the same time.
- Android: graphics work that can wait stays off the phone's fastest cores, which are left to the game.
- The download has the full licence texts of the Vulkan headers.
- The screen may turn off, as in other programs, once the game has been paused and untouched for a minute: its menu is open or it waits behind another window. The game kept it lit, on a phone until the battery was empty. The game and its sound wait where they were.
- Mac: for a `.wbfs`, `.iso`, `.gcz` or `.ciso` image the launcher says what works: convert it to `.rvz` in Dolphin, or extract the disc there. It downloaded Dolphin for its disc tool, which the Mac version doesn't have, and then blamed the internet connection.
- The launcher's Update button finishes (launcher 43): the new version was put in place, but the launcher then stayed at "Unpacking and installing..." for good. 0.4.0 still does that when it updates to this version: end it (on Windows with Task Manager; restarting the computer does it too), then start the launcher again, and the new version is there.
- Saves: a save that a virus scanner, a cloud program or a backup has open is waited for (two seconds at most). If it is still held then, the game says on screen which file it is, and nothing writes over it, moves it or deletes it before the game has read it: your save stays as it is, and is there again at the next start. Before, a game could take it for damaged and make a new one over it.
- Miis: the Mii collection the games share is no longer set aside as damaged, with starter Miis put in its place, because another program had it open as the game started.
- Phones, tablets and iPads: leaving the game for another app or the home screen stops it properly again. The picture, the sound and the game's time stand still, after a save under way is finished (three seconds at most), your settings are written at once, and the game goes on where it was when you come back. The system's message that the app is leaving didn't reach the game before.
- Android: closing the app from the list of recent apps gives the game up to five seconds to finish what it is writing, also a save it was in the middle of.
- The launcher (now version 42), on Linux: started from another launcher that is an AppImage, the build and the game no longer get that program's own libraries; the bundled compiler ignores a developer's include and library settings; when the system's security rules (SELinux, AppArmor) refuse to start the compiler, the message says so; on Bazzite and Fedora Atomic it suggests rpm-ostree for Vulkan, and a disc kept in the download folder is found again after the folder is moved.
- Plainer words for discs of another region or revision: they aren't officially supported, and the message says what is known of them.
- RecompLauncher shows a plain disc image (.iso) of Wii Sports, Wii Play or Wii Sports Resort that matches Redump's record as verified, and keeps all three games' saves for its save backups and cloud saves.

## [0.4.0] - 2026-12-25

Carried over from the sister projects, for all three games:

- Closing the window, the menu's Quit and Ctrl+C can no longer end in a crash report when a game's own shut-down cancels its main thread first (from Wii Party).
- Android: importing saves is all or nothing. If the phone runs full or a file can't be replaced half-way, the saves you had are put back, and a folder where a save belongs is left alone.
- A frame no longer hangs now and then when the game changes a texture while it is being read.
- Starting the game again (a reset, a change of settings) also works from a long path on a network folder, and where the console window's output can't be handed on.
- Texture packs: Reload also finds newly added files with the common names (`tex1_...`).
- A copied disc image without its file ending is recognised by its contents.
- Short timed waits of the game are no longer mistaken for idling. (It takes effect when the game is built again.)
- A sound device chosen by name and unplugged no longer leaves the game silent: the system's own device takes over, and the chosen one again when it is back.
- Sound that keeps running dry on a busy computer holds a little more, and goes back to less once it has been quiet for a while.
- A Bluetooth headset waking up no longer holds the picture.
- No click or gap where sound is dropped, resumed or changes rate.
- Two sound devices of one name are listed apart.
- Back+Start opens the menu without Back or Start reaching the game first.
- Alt+Enter works with the keypad's Enter too.
- Paddles, the Share button and the touchpad's button can be bound as controls.
- "Pause when another window has the focus", "Pause when a playing controller is disconnected" (both off unless chosen) and "Pause when the computer has slept" (on) in the settings menu.
- F12 saves a screenshot to the data folder's `screenshots` (unless F12 is a control); on a phone or tablet the button is under About.
- "Open the data folder" and "Copy details for a report" under About.
- The hint that says how to open the settings menu is shown at the first start only.
- "Each remote from its side": each Wii Remote's speaker from its own side of the room, off unless chosen.
- Linux: a controller that is connected but may not be read is named in the log and the menu, with the package that allows it.
- Android: Export saves and Import saves on the app's start screen.
- A crash is told to the player in a message (Windows), not only in the log.
- Short of memory, the program waits a moment for some instead of ending at once; a thread the system refuses no longer ends the game.
- Linux and macOS: the game goes on when the program reading its log goes away.
- After starts that never showed a picture, the next one tries safer picture settings, and says so.
- The settings file isn't written when nothing changed, and one that is a link stays a link.
- The log's lines are written by threads of their own, so a console that takes no text no longer holds the game (`QILIN_LOG_DIRECT=1` writes them as before).
- The log says what the computer is, which settings differ from the defaults, the graphics driver's name and version, and other programs' overlays.
- Windows: `avrt.dll` is loaded from the system's folder only.
- A picture or texture the graphics memory has no room for is made smaller instead of ending the game.
- An internal resolution above the window's is averaged down, not skipped over.
- Windows: the game goes on while its window is moved or resized.
- A GPU that stops answering is named in the log, with what it was asked to do.
- A device below Vulkan 1.3 is told what it has and what it lacks.
- When the best graphics card's driver won't start, the next card is tried; a software renderer comes last.
- Vsync off keeps G-Sync and FreeSync working.
- Uploads, SMAA and FSR no longer wait for the display to give an image back.
- A window whose surface is gone for up to half a minute (a driver update, a locked screen) is waited out.
- The first window fits the screen.
- Android: a landscape window whose surface reports portrait size is drawn the right way round.
- FSR 3 is off, with the reason, on hardware its passes don't fit.
- The pipeline cache carries its length and hash, so a damaged one is never given to the driver, and each graphics card keeps its own.
- The log says when no frame reaches the window, why, and when they do again.
- New textures' images are made ahead of the drawing thread (`RP_TEXTURES_AHEAD=0` turns it off).
- A game that reads the depth of a point in the picture gets it from the frames drawn, not a fixed answer.
- A thread queue or message queue made again where an old one was no longer wakes the old one's threads or uses its size.
- The recompiler: switch tables with their registers the other way round or a masked index are read; a loop that polls the time base isn't taken for one that waits on memory; the overflow bit and the small-data registers are treated as fixed where the whole program shows they are.
- A damaged GCZ, WIA, RVZ or CISO image, or file table, is refused in words, not with a hang or no memory.
- `profile_report.py` names the right function for lifted code.
- The launcher is new (40): the big files can go to another folder or drive, split disc images are joined, the window speaks German, French, Spanish and Italian, and a stopped download goes on where it was. The first start after this update compiles the games once in full; later updates recompile only what changed.
- A save needs no second try: a full disk is told to the game as one (it was "not allowed"), and the oldest kept copy makes room first.
- Save history: besides the last five copies of each save, the last one of each of the seven days before is kept.
- Signing out of Windows or shutting it down closes the game the ordinary way, its saves and settings written first.
- A crash waits up to two seconds for a save or the settings being written at that moment.
- A bad address the game hands to the console's functions is refused as the console refuses it, instead of writing into the game's or the program's memory.
- A game thread stopped from an interrupt, a mutex made again while held, an interrupt nobody handles and a video or sound interrupt that was waiting are treated as on the console.
- The game's clock catches up after the computer slept or the game was paused for a minute or more.
- A window that can't be given its images for a moment (a driver restarting, a full screen program, full graphics memory) is tried again for ten seconds instead of ending the game.
- Anti-aliasing the graphics memory had no room for can be chosen again without a restart.
- The log says when a software renderer draws the game and that the graphics driver is probably missing.
- The picture shown at exactly its own size is copied pixel for pixel on every graphics card.
- "Try it" beside the rumble's strength, "Menu size" (75 to 200 percent), and "A number of my own" for the pictures a second (61 to 500).
- "Picture back to the defaults" leaves the window, the display, the graphics device and the texture packs alone; it and the controls' "Back to the defaults" ask first.
- Texture packs named the common way for GameCube and Wii games (`tex1_64x64_..._14.png`) load as they are, beside the program's own names.
- Two graphics cards of one name are told apart, and the menu says why the one chosen isn't in use.
- "Pause when the computer has slept" also takes a screen that went dark (Windows); phones and tablets leave it to the system's own pause.
- A camera that cuts by zooming or by its depth is no longer blended across the cut, with pictures between frames.
- A picture that changes its pixel format and back, or to the depth format, keeps its colours.
- Windows: a restart from the menu starts the new game from the program's own file and hands it nothing but its input and output.
- The log's line about a game that draws no picture, or a program that stands still, says what the program was doing.
- The recompiler: more loops that wait on memory rest the processor between looks: one with a time-out, and one whose way out holds an error message.
- Windows: building the game takes as many compilers at once as the computer's memory holds.
- Android: the touch controls' size and strength are set on the app's start screen.
- Android: an import of saves that fails half-way puts the old ones back, and the ones it replaced are kept beside (`qilin.before-import`).
- Android: an update of the app compiles only what changed.
- Android 15: the app's start screen keeps clear of the status and navigation bars.
- The Android download is attached to a release that takes up to three hours to appear.
- Android: a compiler the system ended for want of memory is said as that, and the rest is compiled one file at a time; space that Android can free counts as free; a disc in an online folder is waited for, and a file cut short is refused; how the last game stopped is said; the device's Vulkan version is named.
- Downloads made while building are tried again when a server refuses them; the kits are checked for completeness, the Windows download on Windows, the Android libraries for 16 KB pages; CI builds the Android runtime on every push and names the tests that failed.
- The licence says that nobody may use the work without the owner's written permission.

- Pictures between frames: a model stretched at an angle to its own axes keeps its size as it turns. Its matrix was blended number by number, which shrinks what turns between two of the game's frames (by 1% at 16 degrees, by half at 120); it is now split into a rotation and a stretch, as in Mario Kart: Double Dash, where players saw it on the karts' wheels. Not seen in these games here.
- The mouse cursor hides after three seconds without the mouse over the game's window, and comes back when it moves, clicks or scrolls, or leaves the window.
- A draw that names a texture the renderer doesn't have (drawn without it, as a light map so lost leaves what it lights unlit) is now said once in the log, with why: its image given to a later copy of the frame while the draw still samples it, the copy that makes it coming later in the frame, or neither. The stats count such draws. Image memory given back twice to the shared blocks is said once and kept out of use, so two images can't be handed the same memory. A render test makes two light maps again from themselves over 24 frames in flight, with images of other sizes coming and going around them.
- The GPU now decodes the common vertex layouts by default (`RP_GPU_VERTICES=0` turns it off). On a discrete GPU the frame's vertices it decodes stay in the GPU's own memory, where the draws read them, in place of being copied back across. On the three captured frames (GTX 1080 Ti, fastest of three rounds):
  - The decode pass takes 0.28–0.38 ms of GPU time in place of 0.90–2.25 ms with the previous build in the same rounds.
  - The frame's GPU time is 1.42 / 1.72 / 2.00 ms (Baseball / Bowling / Resort's title) with it, against 1.81 / 2.08 / 2.40 ms without, and 2.72 / 5.18 / 3.52 ms with the previous build's pass.
  - Recording takes 6–17% less CPU time with it than without, and the renderer's uploads 0.38–0.67 ms in place of 0.91–1.49 ms.
  - The pictures are byte for byte the same.
- A page of vertex data the game writes while the frame is being recorded no longer sends every later draw reading it to the CPU: draws whose own bytes in the page are unchanged (the write was beside them) stay on the GPU. A page written every frame is no longer handed to the CPU for 300 frames; it is copied once a frame and each draw's bytes in it compared.
- `RP_GPU_PAGE_TRACE=<n>` (development) logs which pages those are, the array that reads them, and the draws whose bytes changed.

- Recording is 2–7% faster in Wii Sports and Wii Sports Resort, with `RP_GPU_VERTICES` off or on. A vertex format's plan is kept and reused when the game switches back to it, and a change of only the default matrix indices no longer rebuilds the plan. Captured frames, fastest CPU time over 3 rounds, against the previous build:
  - Baseball: 5.11–5.38 M cycles in place of 5.31–5.51 M (switch off), 4.70–4.75 M in place of 4.83–4.87 M (on).
  - Bowling: 6.80–6.95 M in place of 7.09–7.29 M (off), 5.31–5.49 M in place of 5.64–5.69 M (on).
  - Resort's title: 7.02–7.19 M in place of 7.23–7.44 M (off), 6.16–6.21 M in place of 6.32–6.40 M (on).
  - The pictures are byte for byte the same.
- `RP_GPU_VERTICES`: the GPU's vertex decode pass took 9–11 ms of GPU time a frame on a discrete GPU, because it wrote its vertices word by word into memory on the host's side of the bus. It now writes them into the GPU's own memory and copies them across in bulk: 0.9–1.5 ms on the three captured frames (GTX 1080 Ti). It reads its inputs from copies in the GPU's own memory too. Where the mapped memory is the GPU's own (phones, integrated GPUs) nothing is copied.
- `--render-dff` and the five-second log give the renderer's side of `RP_GPU_VERTICES=1`: the decode pass's upload time on the CPU and its own time on the GPU (timestamps).
- `RP_GPU_VERTICES_FROM=<frames>` (development) turns the switch on after that many frames, to compare off and on in one run.

- `RP_GPU_VERTICES` now covers Wii Sports Resort:
  - The GPU decodes every layout made of the attribute formats it knows, not only the ones the CPU has a decoder of its own for. Attributes sent as direct data in the vertex (not by an index) are decoded on the GPU too.
  - Resort's title flyover: 85% of its vertices go to the GPU in place of 14%. A captured frame records in 6.30–6.61 M cycles in place of 12.05–12.28 M (fastest CPU time, 3 rounds).
  - The pictures are byte for byte the same.
- Wii Sports Resort records faster without the switch too: twelve of its common vertex layouts got decoders of their own. The title flyover's captured frame: 7.22–7.59 M cycles in place of 12.06–12.37 M.
- `--bench-record` also lists the vertex layouts the GPU decode can't take.

- `RP_GPU_VERTICES`:
  - Baseball now records about 8% faster with it than before: fastest CPU time 4.79–4.87 M cycles in place of 5.19–5.31 M, and 10–11% under the switch off (5.34–5.44 M), 3 rounds on captured frames. Bowling stays about 20% faster (5.53–5.56 M against 6.94–7.25 M).
  - What changed:
    - a display list's index ranges are worked out once while its bytes stay the same (its pages are write-protected; a write starts them again);
    - the normal carried on to the next primitive is worked out only when something reads it.
  - The pictures are byte for byte the same.
  - On a device whose limits can't take the decode pass, the CPU decodes the vertices:
    - five storage buffers a stage, where Vulkan only promises four (some phones);
    - a frame past `maxStorageBufferRange` or the dispatch limit.
  - The widescreen HUD placement decodes on the CPU any GPU-decoded vertices it measures, so a missed case can't misplace it.
  - The five-second log says, per frame, what the GPU took, what it couldn't and why, the pages copied and the main thread's upload time.

- `RP_GPU_VERTICES`: the GPU decodes the vertices of the common layouts.
  - The CPU copies each primitive's raw vertex bytes and the 4 KB pages of guest memory its arrays lie in. A page is copied only when the game has written it since.
  - A compute pass then writes the same compact vertices, word for word, before the frame draws.
  - On captured Wii Sports frames, fastest CPU time over 3 rounds:
    - Bowling records about 19% faster: 5.59–5.69 M cycles in place of 6.96–7.10 M. 97% of its vertices go to the GPU.
    - Baseball records 1–4% faster: 5.18–5.53 M in place of 5.22–5.73 M. 92% of its vertices go to the GPU; its primitives are small, and each still pays for its index scan.
  - The pictures are byte for byte the same.
  - The CPU still decodes:
    - a page the game rewrites during the frame, or in every frame;
    - an index outside memory;
    - the rare layouts;
    - the draws the widescreen HUD placement reads.

- The graphics shaders, the recorder's lights, viewport, depth range and fog terms, and the table that makes logic operations by blending are now the author's own code, from Billy Hatcher QilinRecomp and AV-Flipper QilinRecomp, in place of versions that may have been adapted from Dolphin's (GPL-2.0-or-later; `docs/prior-art.md`). Releases before this one contain the old code. The render test checks them case by case.
- Pictures that may change with it:
  - Indirect textures in the 5-, 4- and 3-bit formats take the offset from the high bits of each byte and the bump alpha from the low ones, as the console's library documents them.
  - A Z texture is the last texture stage's.
  - A mirrored viewport (a negative width or height) lands exactly where the plain one does, no longer a sixth of a console pixel off.
  - 16-bit depth copies put their two bytes where a texture of the kind reads them.
  - A copy of the frame buffer in RGB565 or RGB5A3 has exactly the colours of a texture with the same bits: the top bits repeated below, no longer the nearest fraction of 31 or 63 (one step of 255 in some values).
  - A half-size copy with the vertical filter on keeps each line it reads inside the copied area, so its first and last rows are filtered as the rest. The box of four pixels could reach a line too far there.
  - On graphics cards without logic operations, those made by blending are right for black and white in all but two cases (or-reverse and nand).
- Gamma applies to copies to the frame buffer alone. A copy into a texture took the same bits of its command as a gamma, and came out brighter if a game set them.
- The floating-point estimates (`fres`, `frsqrte`, `ps_res`, `ps_rsqrte`), `stfs` and `psq_st`'s conversions, `lfs` of a NaN, the 25-bit rounding and the single multiply-add's one rounding are now the author's own code, from AV-Flipper QilinRecomp, in place of code adapted from Dolphin (GPL-2.0-or-later); the `frsqrte` test values from Dolphin's unit tests are replaced by Andrew Church's, on which no copyright is claimed (`docs/prior-art.md`). Compared bit for bit with the old code, everything gives the same results but one case, where the old one was wrong: a single multiply-add with a double operand whose terms nearly cancel and leave a result exactly half way between two singles was sometimes rounded to the wrong neighbour. Releases before this one contain the old code.
- The sound mixer (`rp/src/ax.cpp`) is new: written on 24 December 2026 from a specification grounded in the games' own sound microcode, by an author who hadn't seen the old file, which followed Dolphin's (`docs/prior-art.md`). On made-up sounds and lists it gives the microcode's output bit for bit. What can sound different, mostly slightly:
  - the Wii Remotes' speakers: their sound is always converted with the first of the DSP's three filters, as the microcode does, not with the one the voice chose;
  - a voice's time delay between left and right (up to 1 ms) is played, where it was left out;
  - a voice louder than full volume is no longer clipped by itself, only in the final mix;
  - volume changes of the whole mix and of the effects step as the microcode's do (a unit or two of the output), and the compressor starts at its threshold, not just above it;
  - without a `dsp_coef.bin`, the built-in resampling filter is rounded a little differently.

  The microcodes of Wii Sports (USA, revision 1), Wii Play and Wii Sports Resort are known. The one listed for Wii Sports' European disc (`FA450138`) is played as the USA's, and the log says so: it hasn't been compared with it. Three older ones, which no supported release is known to use, are dropped, and any other stops the game with its hash. New test `rp_ax_test`. Releases before this one contain the old mixer.
- The DSP's mailboxes, the ROM's loader and the control register (`rp/src/dsp.cpp`) are new too, written the same way from libogc's facts; nothing should sound different. New test `rp_dsp_control_test`.
- F9's capture no longer stops the picture for about a second: its four PNGs are encoded and the archive written and synced on a file thread of its own, and the banner saying where it went comes when it is done. The ways out (closing the window, the game powering off or restarting, a fatal error) wait for it.
- Pressing F3 or F11 (or Alt+Enter) in play, and closing the settings menu, no longer stall the picture while the settings file is synced to the disk: it is written on the same file thread, in the order asked, so the newest settings are the ones kept, and a failed write is still said on screen.
- The HOME Button Menu's speaker volume and rumble are written to wii-remote.txt on the file thread too, not on the game's thread.
- Recording a frame costs about 8% less again on Baseball and 4% on Bowling: a common vertex layout whose arrays are large enough for any index skips the per-vertex index checks, a model's new arrays in the same vertex format no longer rebuild the whole decoder, and each primitive takes one call into the recorder in place of two. Captured Wii Sports frames, fastest CPU time (3 rounds): Baseball 5.13–5.27 M cycles in place of 5.72–5.77 M; Bowling 6.76–7.06 M in place of 7.08–8.21 M. The pictures are byte for byte the same.
- Recording a frame costs about 8% less again: display lists have a command loop of their own, the recorder calls the vertex layout's own decoder straight, and the indices and the frame's arrays make room inline. Captured Wii Sports frames, fastest of 300 in CPU cycles: Baseball 5.71–5.81 M in place of 6.25–6.41 M; Bowling 6.90–7.13 M in place of 7.54–7.69 M. The pictures are byte for byte the same.
- Recording a frame costs less for each primitive: about 11% less time on captured frames of Wii Sports' Baseball (1.69–1.80 ms in place of 1.92–1.98, median) and Bowling (2.01–2.04 ms in place of 2.24–2.34). The frame's vertex and index arrays make room without a call, the vertex decoder is kept while no CP register changes, and the checking code no longer sits in the path of every primitive. The pictures are unchanged, byte for byte.
- `--bench-record` also gives the recording thread's CPU time, which a busy machine moves less than the clock's times.
- The log's audio skip line counts the CPU time of all the game's threads, not just the one that reached the safe point: when the safe point after a stall came on another thread than the one before it, the line compared two threads' clocks and could put a stall in the game's own code down to the system.
- Wii Play and Wii Sports Resort now carry their own pipeline lists too (Wii Play: 262, from its menus to the Shooting Range; Resort: 445, from its menus, the Mii select and Swordplay), compiled in the background as the game starts, so a first session doesn't begin those scenes on the slower general shader. Wii Sports' list adds Golf (1,068 pipelines in place of 753): Golf's first hole began with 137 pipelines still compiling and 22% of its draws specialised.
- The pipeline lists are kept in the source as text, one line a pipeline, and embedded by the build: Wii Sports' was 1.36 MB of generated C++ for 753 pipelines, and is now 196 KB for 1,068; a change to it shows as the lines added or dropped. A damaged list is refused as the game starts (its count and checksum are checked), and the game runs without one.
- Wii Sports Baseball: recording a frame takes about 17% less time (1.9 ms in place of 2.3 on a captured frame). 38% of its vertices were read by the general vertex decoder, in four layouts no specialised decoder had; they now have one, as do four more of Bowling's.
- `--bench-record` lists the vertex layouts that took the general decoder, with their share of the frame's vertices; `tools/analysis/profile_report.py --lines <function>` counts a profile's samples by source line.

- Wii Sports: a first session's sports no longer start on the slower general shader. The game now carries its own list of the pipelines its menus and sports use (753, from runs to Tennis, Baseball, Bowling and Boxing), compiled in the background during the title screen, as a returning player's are. Tennis's start, first session: 1% low 53 fps in place of 40, worst frame 29 ms in place of 50. Wii Play and Resort have no list yet.
- Pipelines first used in the last 20 s before the program ended (a sport started just before quitting) were not remembered, so the next start compiled them again as the sport began; they are now written as the program ends.

- Wii Sports Boxing: faster frames again. The game writes about 17 places a frame next to the Miis' face textures, in memory pages they share, and each write had the whole texture (or the memory under a copy) hashed again: 1.4 MB a frame, and a fault and two system calls per write. Now only the part of a texture in a page shared is hashed again, and a page written every frame is hashed once a frame instead of being protected. About 80 KB a frame hashed in 0.01–0.02 ms (was 0.18 ms) and under one fault a frame (was 17).
- `RP_TEXTURE_TRACE` also says where the game writes to watched texture memory, and whether inside a texture or beside it; the stats line gives the bytes hashed again and the time that took.

- Disc reads: the reader serves waiting reads by the game's priority, as the console's drive queue does, so a music stream's next block (which the sound library asks for first) no longer waits behind archives or sound banks queued before it; the read under way still finishes first, as on the console. It also keeps the files it is reading from open while it is busy, where a stream was opened again for every 16 KB block. A slow read's log line now says how its time went: waiting for other reads, opening the file, reading it.
- Wii Sports Boxing: faster frames. The Miis' faces are drawn with copies made again every frame, and each time the face texture under them was decoded and uploaded again (about 460 KB a frame); now the new copies are drawn over the picture already there. Recording a frame takes about 3.3 ms in place of 4.9.
- The log's audio skip line says how long the game's thread ran on a CPU meanwhile, so a stall from the system (paging, a busy machine) can be told from one in the game's code.

- With pictures between frames on, each picture makes the EFB copies it needs again into images of its own, with descriptor sets of its own, and no longer into the frame's images; so a copy the frame keeps can now reuse an image too. Wii Sports Resort's Swordplay start makes about 25 fewer images (about 890 in place of 915).
- FSR 3: its pipelines (and frame generation's) are made on a thread of their own from the first frame, so the first 3D scene no longer waits for them; the Wii Sports menu's first 3D frame took up to 177 ms with frame generation on, now under 80 ms.
- Graphics, with FSR 3 on: three errors the Vulkan validation layers reported are fixed. A view was made of an image only ever copied (not allowed); the motion pass stored the depth buffer with nothing ordering it after the copy and the compute pass that read it; and the upscaler cleared some of its images twice in a row on a reset frame with nothing between.
- Graphics: an indirect texture stage with utc_lod set (GXSetTevIndirect) takes its texture's level of detail from the stage's own coordinate, not the offset one; and an indirect matrix scaled by 2^24 or more gives no offset, where the shift wrapped and 2^32 and up were applied as 2^0 and up.
- The log's slow-frame line (a frame taking 100 ms or more to draw) is now also written with pictures between frames on, where frames were drawn untimed; and `RP_EXIT_AFTER=<seconds>` ends a test run by itself, so what a Vulkan layer prints is kept.
- Faster scene starts with pictures between frames on (frame_rate display or unlimited): an EFB copy the frame gives up gives its image to a later copy of its size here too, also when a draw reads it, and each picture between frames makes such a copy again where the frame made it. Before, those copies each kept an image of their own in that mode: Wii Sports Resort's Swordplay made about 1,260 images in its first frame, which took 125 ms to draw; now about 940, under 100 ms.
- Graphics: the vertex and pixel shaders no longer give local arrays the state block's array types, which carry a stride SPIR-V allows only in blocks; the Khronos validation layers rejected every shader module (VUID-StandaloneSpirv-None-10684), and a strict driver could refuse them.
- Graphics: an indirect texture matrix's scale is read with all six bits of its exponent (two in each of its three registers). The top bit was lost, so a matrix scaled by 2^15 or more was applied 2^32 times too small.
- Faster scene starts again: an EFB copy the frame gives up gives its image to a later copy of its size in the same frame, once the draws that read it are done. Wii Sports Resort's Swordplay copies over 1,300 small Mii pictures as it begins, most drawn by nothing, and made an image for each: its first frame took 0.23 to 0.37 s, now under 0.09 s.
- The log's slow-frame line splits image making into the driver's image, its memory and its view, and counts the memory, spares of another size, and images destroyed.
- Saves: NANDCheck (whether a save would fit) asks the disk on the NAND thread, after the writes queued before it, instead of on the game's thread; and a NAND call that has to be made on the game's thread during play (from an interrupt, or with interrupts or the scheduler off) is logged with its time and caller.
- Faster scene starts: textures and the game's EFB copies now take their memory from shared blocks instead of an allocation each. Wii Sports Resort's Swordplay made about 1,950 images as it began, and its first frame took 1.2 s to draw, then 0.6 to 0.7 s more giving the memory back; now 0.24 s and 0.1 s. `QILIN_NO_IMAGE_POOL=1` turns it off.
- The log's slow-frame line says how long making images took, and how many of them were textures.
- Saves no longer make the sound skip: the files' work (opening, writing, flushing, keeping the copy before, renaming) runs on a thread of its own, in the order the game asked, while the game and its sound go on. A save's close held the game for 110 to 183 ms on a busy drive, and the sound skipped ahead (Wii Sports Resort, from the Mii select into Swordplay). A save is still on the disk before the game is told it is closed, and the program waits for any save in progress before it ends.
- Graphics: a vertex format or attribute table set through one of the command processor's other addresses for it (0x58 for 0x50, 0x7B for 0x73, as the hardware reads them) is no longer lost. The draws after it were read with the old format, and the decoder lost its place in the commands.
- Graphics: each display list is copied as the game sends the call to it, and the GPU thread draws the copy. The GPU thread can be a frame behind the game, and a list the game had freed or cleared by then was read as whatever its memory held, which stopped Wii Fit's Step Class with "unknown command" and could do the same here. `RP_GPU_COPY_LISTS=0` reads lists from memory as before.
- Wii Sports Resort Bowling on a pad: the assisted delivery (the right stick's click) is now a bowler's unhurried arm, drawn back further and swung through in about half a second. The game refused Wii Sports' full-speed swing every time with "Try not to swing the ball too abruptly."
- Wii Sports Resort on a pad: Archery, Cycling and Power Cruising no longer stop at their player select asking for the Nunchuk. It is plugged in as one of them is chosen in the menu, read from the game, where before it came only with the sport's own scene, after the check that asked for it.
- Wii Sports Resort Cycling can be pedalled on a pad: the right stick pushed forward swings the remote and the Nunchuk down in turn, faster the further it is pushed. Before, the bike never moved without the keyboard's swing keys.
- Wii Sports Resort's HOME Button Menu is followed from the game's own manager, as in Wii Sports and Wii Play: closed with its own Close or B, the sticks are the game's again at once.
- Wii Sports Resort's Swordplay no longer stops as it starts with "GX command stream: unknown command": a display list whose bytes stop being commands part way is passed over from there, said once in the log.
- Wii Sports Resort's Skydiving (and the first start's skydive to the island) is steered with the left stick on a pad, as the plane is; it was the one sport without a preset.
- Wii Play's Tanks! gets the Nunchuk on a pad, as the game wants, so the left stick drives the tank; before, the Nunchuk was never plugged in for Wii Play unless the settings forced it.
- On a pad, the HOME Button Menu's pointer now follows the menu itself in Wii Sports and Wii Play (read from the game): closing it with its own Close or B, or a HOME the game refuses, gives the sticks back at once, where before they stayed pointing until HOME was pressed again.
- Pictures between frames: skinned models (Miis' bodies, players and animals drawn from a matrix array) are blended under their scene's camera, each bone paired with itself, in Wii Sports, Wii Play and Resort.
- With pictures between frames on, a frame where nothing moved (a paused scene, a still menu over a 3D backdrop, a results screen) is shown again instead of being drawn again for each picture between: the same picture at a fraction of the GPU's work.
- Disc reads now run beside the game, as the console's drive does: a scene's start no longer holds every game thread up for the read (60 to 160 ms each for Wii Play's and Wii Sports' archives and sound banks), so the music and sound no longer skip as a sport or minigame loads. Disc files are opened shared, so a launcher or backup program can replace or move them while the game reads.

- Closing the window, choosing Quit, Ctrl+C or a system shut-down now powers the game off as the console's POWER button does, so a save in progress finishes first (at most 10 s; close again to quit at once). A new settings button presses the console's RESET button.
- Wii Sports Resort on a standard controller: Archery and Canoeing hold the remote upright (Z draws the bow, the sticks lean and stroke the paddle), Golf and Bowling have the assisted swing and delivery, Cycling and Power Cruising steer like handlebars, Table Tennis angles the paddle, Basketball and Frisbee have presets, and pushing the right stick up jumps in Charge! and Wakeboarding.
- On a pad, the right stick swings the remote in Tennis, Baseball, Swordplay, Table Tennis, Frisbee, Basketball and Canoeing, in eight directions; a new Sticks setting and a Next stick style control (M) change what the sticks do. After HOME, the right stick points in the HOME Button Menu in every sport; a settings button opens it for pads whose Guide button the system keeps.
- Settings: sensor bar position and IR sensitivity entries; Resort keeps the HOME Button Menu's volume and rumble too.
- Pictures between frames now blend models, Miis, particles, shadows and the sports' own drawing under each game's real camera (Wii Sports, also Europe, Wii Play and Resort), and keep blending when a player joins or leaves.
- Constant destination alpha works with blending on GPUs with dual-source blending; palette textures show what the game draws into EFB copies; copied textures keep their mipmaps; fog thickens towards the sides as on the console; textures drawn smaller use the game's minification filter.
- Less CPU per frame: commands decoded in place, texture lookups kept across unrelated copies, fewer state changes, and no memory allocation on interrupts, thread switches and waits; with vsync off, pacing spins less.
- Sound: pitched voices are resampled with a built-in 4-tap filter when there is no dsp_coef.bin; a bad voice or voice list no longer ends or freezes the game.
- Wii Message Board letters from the games are kept in the data folder with their Mii; the games' own console messages appear in the log; Resort no longer restarts on first start for the MotionPlus movie.
- Crash reports cover Apple Silicon Macs, 32-bit ARM, traps and, on Windows, abort, bad C-library arguments and pure virtual calls; two errors at once give one report.
- Vsync can be switched without blanking the picture where the driver allows; full screen follows a change of display or refresh rate; a window moved to a smaller display is resized to fit.
- Saves and settings written through a symbolic link update their target and keep their permissions; on a nearly full disk the oldest save backup makes room; the data folder is found without LOCALAPPDATA or HOME.
- Miis: create-ID twins in an imported database are told apart, empty-slot .mii files are refused, a looping hidden list is repaired, and the Miis page can restore earlier copies and picks up changes made elsewhere.
- F9 captures are compressed PNGs (a few tens of KB a frame instead of megabytes); the system font draws accented capitals, € and £.
- Android: choose a .rvz or .wia disc image directly; folders that aren't discs and encrypted images are refused before copying; the touch stick is labelled Steer or Angle; touch controls hide while a controller is used and are off without a touchscreen; a build Android stopped is reported.
- Windows and Linux/macOS scripts take .rvz and .wia images (or sys/main.dol), check free space, re-run themselves after an update, clear stale git locks, and refuse a too-old compiler or a game that is still running.
- Draw Mii faces and other textures the games build from several EFB copies (face atlases, partial copies, copies read as another format), and honour each copy's stride.
- Fix indirect texturing with 5-, 4- and 3-bit offsets, TEV alpha rounding, Z16 depth copies, depth writes of alpha-tested cut-outs, and cleared backgrounds in the six-bit EFB format.
- Pass over bad textures, frame buffers, display lists, vertex arrays and TMEM preloads with a log line instead of stopping the game.
- Widescreen: aiming with the mouse, touch, a motion controller or a real Wii Remote lands under the cursor, markers over players line up, and menus with Mii portraits keep the console's shape.
- Offer pictures between frames (display or unlimited frame rate) in every game.
- Add Low-end and Desktop preset buttons, which now also set the shape, frame rate, FSR 3 and draw distance.
- Pace pictures better on Linux, macOS and variable-refresh displays, keep widescreen F9 captures in shape, and fix FSR 1's dark edge line and some displays' colours or failed start.
- Wii Sports Resort plugs in the Nunchuk for Archery, Power Cruising and Cycling, and holds the remote sideways for Wakeboarding; the left stick tilts and twists the remote in Air Sports, Swordplay, Laser Hockey and Pose Mii.
- Motion controllers: the gyro pointer follows however the pad is held and no longer drifts at rest; battery bars match the Wii's.
- Read GameCube CISO images directly; catch damaged GCZ blocks, cut-short RVZ/WIA/ISO images and half-extracted folders with a clear message.
- Set the sensor bar, IR sensitivity, rumble and speaker volume in wii-remote.txt (or take them from a console's SYSCONF); the HOME Button Menu's volume and rumble are kept.
- Import single .mii files, repair Miis the games would skip, keep hidden Miis' data when shared, and export each Mii as a .mii file.
- Crash reports now show the full OSPanic text, all registers, the game's threads and what each waits on, stack overflows, and guest function names.
- Android: builds and disc copies run in a foreground service with a progress notification and Cancel, resume where they stopped, and compile several files at once; Back opens the settings menu, and buttons work while another finger points.
- Windows scripts pick a CMake that knows your Visual Studio (2026 and Preview too) and work from network folders; Update no longer pulls during another build.
- Make swings, throws and punches on a standard controller smoother: a stroke asked for during another is thrown after it, the wind-up eases back instead of snapping, and sticks use a round dead zone.
- Fix Mii faces stretched by widescreen, Mii creation dates off by the time zone, and the Mii editor's name limit not showing while typing.
- Keep the Mii database the game wrote when the shared one is older, and stop Wii Sports Resort restarting forever when its MotionPlus movie mark can't be written.
- Allow every disc language in the settings (Japanese, Dutch and Korean were refused), and keep vsync with the unlimited frame rate.
- Improve frame pacing for 30-frame-a-second games and 50 Hz discs.
- Add NAND file type and status calls and the screen-saver and idle-mode settings some titles ask for.
- Read disc file names with accented characters.
- Android: keep a disc chosen while the app was restarting, check for free space before building, and stop a second finger on a held pad from pressing A.

## [0.3.5] - 2026-12-21

- Expand Wii disc inputs and graphics controls for the supported games.
- Improve ARM64 and sanitizer build reliability.
- Redact local profile paths in crash reports and GPU captures.

## [0.3.4] - 2026-12-19

- Fix a Vulkan descriptor initialization error that could crash the game the first time MSAA was used.
- Reduce CPU work in graphics command recording, texture management and rendering.
- Improve presentation timing and reduce work in the audio path.
- Use the desktop display mode for borderless fullscreen and remove the Match game refresh option.

## [0.3.3] - 2026-12-18

- Fix compiler compatibility for the Windows UTF-16 path fallback.
- Preserve Windows save-file replacement when building with LLVM-MinGW.

## [0.3.2] - 2026-12-18

- Launcher: choosing or dropping the disc's `sys` folder or its `sys/main.dol` is taken for the disc's folder (`input_inside` in `kit/game.txt`); it was refused with "That's a file, not a folder".
- Tests: `qilin_padtest` runs on SDL's offscreen video driver by default, so a plain `ctest` on a desktop shows no window and takes no focus (skipped, exit 77, where Vulkan has no `VK_EXT_headless_surface`, as with most Windows drivers); a real window only with `QILIN_WINDOW_TESTS=1` or `QILIN_REQUIRE_GRAPHICS`, which CI's Test steps set.
- **A save that a sync, backup or antivirus program is reading no longer fails on Windows** (after a second's retries, "replacing it failed"): saves are opened shared for deletion and replaced with a rename that takes an open file, as the console's does. A save the game moves home over an older one replaces it as on a Wii (it said "exists" and the new save never arrived), the older one kept in **Previous saves** first. A file name longer than the console's 12 characters is refused as on a Wii. Choosing a save to restore and a new save's tidying of old copies no longer race (the copy chosen could be deleted under the request). `rp_nand_test`.
- **A synchronous save write takes the time the console's flash would** (a millisecond and 2 MB a second), its thread sleeping meanwhile so the game's other threads run: written at once, a save finished within one retrace could leave a thread waiting for a "busy" flag to come and go waiting for good (Wii Party, from this runtime, hung that way at its first save). `rp_nand_test`.
- **A disc file named with a letter outside ASCII is found** (the disc's Windows-1252, as Dolphin writes it in Unicode): the name was given to the system as bytes, so on Linux and macOS, or on Windows with another code page, it "wasn't there". These games' own names are all ASCII. `rp_dvd_fst_test`.
- **Texture dumps dropped while the writer was 64 MB behind are written once it catches up**; they stayed in the texture cache and never were. **The texture upload buffer** (hundreds of MB with a large texture pack) **is given back** after ten seconds of frames needing under a quarter of it, and **FSR 3's GPU memory** after it has been off for five seconds (made again when it's turned on). `rp_pack_test`, `rp_render_test_fsr3`.
- Developer tools: a shader header `tools/build_shaders.py` writes for the first time gets an ordinary file's mode (the umask's), not 0600, and its messages and header name the script that is running. `tools/tests/shader_build_test.py` checks it.
- **Wii Sports no longer sits on a black screen for seconds as it starts** (5 to 40 s on a busy computer, the log stopping after "audio: DMA rate 48000 Hz"): the SDK's sound start-up times one step of the audio interface's sample counter to within microseconds and tries again until it is, and every try waited a millisecond's sleep past the step, so it went on only when a wake came early by chance. A loop waiting for that counter now goes round at once when its next step is microseconds away.
- **Wii Sports no longer crashes now and then as it starts** ("an access violation" under `RPSysCoreControllerMgr::create`, before the strap screen; seen once in about a dozen starts here, on a busy computer): the Wii Remote's connection, queued as an interrupt when the game sets its connect callback, waited for the next tick of the clock that lets the game take interrupts, nearly always taken at once, but now and then only after the game had set its own handler up and not yet created the sound manager the handler reads. It is now taken at the game's next chance, as a raised interrupt line is (in every start tried since: in the controller manager's constructor, before the handler is set). `rp_wpad_test` checks it.
- The log no longer says "the host's clock moved 2.5 s with nothing of the game running (the PC asleep, or the program stopped)" at a start that merely took a few seconds (settings, Miis and shaders loading on a busy computer); a real stop is still reported.
- **Wii Sports Resort no longer stops for good at its first start**, at "Disconnect the extension controller from the Wii MotionPlus accessory" just after the new save is made: with the settings as they come (`nunchuk = game`) every remote had a Nunchuk plugged in, which Resort refuses everywhere but Archery, Cycling and Power Cruising. Resort now starts with the Nunchuk unplugged and goes on through the skydive to its title; for those three, tick **Nunchuk connected** in the settings menu (F1, Controls) when the game asks for it, and untick it (or **As the game has it**) after. The settings file's and the menu's descriptions of `nunchuk = game` say so.
- **Android: the game's ending is waited for, and the app stays open after it**: closing a game waits up to 5 s for its own ending (its last saves written) instead of SDL's 1 s, then ends the game's process; starting the next game waits longer than that for it. A PC-built APK's game runs in a process of its own too, as the phone-built app's does, so the game's reset, restoring a save or a second **Play** bring you back to the app's screen instead of closing the app. The touch-controls switch reaches the game with it, never through a file both processes kept. Copies left from an interrupted import of an earlier one-game version (`disc.importing`, an empty `.qilin-alternate`) are cleared at the app's start.
- **A save restore that fails no longer stops the game at every start**: the error is shown on screen and in the log, and the game starts with the save as it was. A restored Mii database is now the one the games share, not overwritten by the shared copy at the next start.
- **A real Wii Remote's battery is shown as it is** (the game's battery bars and low-battery warning), from SDL's reading of it, where every remote was full.
- **A real Nunchuk at rest reads 1 g, not free fall**, so a Nunchuk sport no longer sees it falling before it moves; a swing straight sideways no longer reads as nothing.
- **The settings file is read when an editor saved it as UTF-16 (Notepad's "Unicode") or with old Mac line ends**, where every line was refused; an unreadable old `settings.ini` no longer stops the game (it is said, and the defaults are used).
- **Controller places the Second player setting doesn't use no longer block anything**: the settings file isn't refused because an unused place names a used place's controller, and the menu shows only the places in use. Two controllers with the same name are numbered in the lists.
- With one player and a chosen controller that is unplugged, every controller plays (as with none chosen) instead of none until it comes back.
- Rumble stops when the game closes itself (its HOME menu or a reset) and when the game disconnects a remote; some pads kept buzzing.
- The menu's Close button says Start closes it too; Quit the game asks first; a key kept for the program says so when you try to bind it; a long notice wraps; the texture LOD bias slider moves with a controller or the keys (quarter steps); the sound devices are read again each time the list opens; a frame capture says when Original was ticked; Original says its 1x resolution comes at the next start; aspect ratios narrower than the console's say so; "Auto" is the window's shape.
- The language list shows the language the game uses, and Restore and restart works when the settings can't be saved. Settings changed in the open menu are saved when the window is closed.
- A disc file cut short (an extraction or copy interrupted) fails at once with its sizes and "extract the disc again", instead of waiting and blaming the drive; a missing or short `fst.bin` says the same.
- Saves: a file the game left in the flash's `/tmp` is removed at start (as the console does), so the next one can be made there; `/tmp` files and empty new files no longer take places in the save history; a read error on one file no longer fails every later read; a create, folder or write that fails is reported; a read-only save can be replaced and restored; save names Windows reads as devices (CON, NUL, COM1) or that end in a dot or space are refused as on any malformed path.
- Robustness: a `dsp_coef.bin` of the wrong size is said and not used as filter taps; a Mii file over 4 MB isn't read whole; the guest time base no longer overflows after about 900 days of uptime; a main thread cancelling itself is reported rather than ending the program unexplained; the poll clock idles while the game is paused in the menu; long debug output is logged in pieces; an idle timer's handle is closed; a texture pack's replacement counts against the texture cache at its real size and is limited to 8192 a side; FSR 3's frame generation no longer shows a stale picture between frames after it stops making its own; a non-number speed from the frame pacing no longer upsets the retrace clock; a file name Windows can't give in UTF-8 no longer stops texture dumping or logging.
- Unknown command-line options are named instead of silently ignored, and `qilin` says which command or option it didn't know; `qilin --help` exits 0; `qilin identify` without `--json` prints plain text; extracting to a folder given with a trailing slash works; extraction errors give the real reason; a worker thread's failure is reported instead of ending the program; a command line Windows can't pass as UTF-8 is said; `qilin lift` refuses to write over its input and says what is wrong with a short `boot.bin` or bad plan line.
- Building: `rp.sh` is executable, checks for git, make and a clone before updating, takes a European disc that has a plan, and two builds at once wait for each other; `tools/build-rp.ps1` asks again when the remembered disc has moved, finds Visual Studio 2026 and needs VC tools 17.10 or later, and locks its build folder too. The README lists `make` among the Linux packages and says where the Release build lands.
- Packages: the Mac app's minimum macOS is 14.5, as the README says; the licence list calls this project's licence what it is now; Android tag builds check the tag matches the version.
- Android: adding a disc is done off the screen's thread (no "not responding" with a large disc), checks the free space first, says which game was added, and clears a copy an earlier import left half made; the touch controls pass a second finger to the game; the "tap for A" setting is kept per game.

## [0.3.1] - 2026-12-18

- The swing button bowls with automatic grip and release. In Golf, hold the swing button to draw the club back and release it to take the shot.
- Pick up left- and right-specific accelerometer and gyroscope readings from single Joy-Cons.
- Keep Wii Remote motion and pointer readings when the connected extension cannot be identified. Native Wii Remote input uses a Bluetooth connection. The DolphinBar can provide infrared light in that setup.

- **Android: one APK for the three games**, `WiiSports-WiiPlay--QilinRecomp-<version>-android.apk`, instead of one per game: as the desktop downloads, the app tells which game the disc you choose is (each game's `qilin identify --build`, as the launcher asks it) and builds that game on the phone. It holds the three games at once, as the Toy Commander and Tokyo Bus Guide apps do: each disc added is kept as its game's, with its own copy, build, **Build**/**Play** button and saves, the compiler kit shared; choosing a game's disc again replaces that game's copy only. Starting a game first ends the last game's process if it is still closing, so a game always starts in a process of its own. One build per release instead of three, and one download.
- **If you installed 0.3.0's per-game APKs:** the new app's id is the Wii Sports app's (`io.github.qilin1066.wiisports.device`), so it updates that app in place, its disc copy (taken as Wii Sports', or as the game this app recorded for it) and saves kept (tap **Build Wii Sports** once). The Wii Play and Wii Sports Resort apps (`io.github.qilin1066.wiiplay.device`, `...wiisportsresort.device`) are left as they are and keep working; their saves are in each app's private storage, which the new app can't read, and uninstalling one deletes them: keep it installed while you want those saves.

## [0.3.0] - 2026-12-17

- **Wii Sports' European disc** (RSPP01 revision 1, "Wii Sports (Europe, Australia) (En,Fr,De,Es,It) (Rev 1)", main.dol SHA-256 `8c07719eda7765dafbd04c0a289b46e01eb89ca1abf0b7b88ee611ebfc9fc15b`) is supported: its own library plan (`data/RSPP01/plan.tsv`), its description (`rp/games/RSPP01.cpp`: start-up, GXLoadPosMtxImm, the scene manager, queued scene, sport choice, Golf's manager and KPAD's channels, each found from the USA build's by the code's shape), and its 244 SDK places pinned. It plays from start-up through the strap screen, the save, the main menu and Tennis, Bowling and Golf in all five of its languages (English, German, French, Spanish, Italian), with the Miis' faces and Golf's shadows right. The build takes the disc's own plan from the `sys/boot.bin` beside the main.dol. `identify_libraries.py --like-dol` makes such a plan by aligning another build's functions with a decompiled one's; `sdk_fingerprints.py`'s `PINNED` pins a build without adding shapes, so no other build's match changes (the USA discs' lifts and `qilin sdk` tables are byte for byte the same).
- A European disc can run as the Wii's 50 Hz console as well as EuRGB60 (60 Hz, still the default): `[console] eurgb60 = false`, or *TV* on the settings menu's Console page. The game is told PAL (`VIGetTvFormat`, `SCGetEuRgb60Mode` 0, no progressive scan), the retraces come 50 times a second (locked to a 50 Hz display or a multiple of it), and the scripts' game time, the five-second report and pictures between frames count in 50ths. Wii Sports keeps its speed (each screen comes at the same second as at 60 Hz) and its sound (nothing dropped or run dry). The console's settings are now read before the disc is loaded, so the low memory's TV format is the one chosen.
- A USA save and a European save of Wii Sports are one: the European game reads the USA game's save as its own and the other way round (checked on both discs).

- Tests no longer fail only because other builds are loading the computer: the guest clock's four-reader test waits with atomic wait/notify instead of spinning with yields (10 to 80 s under load, past its 30 s limit; now about 1 s); the thread model's safe-point checks loop until the alarm's thread has run (up to 30 s) instead of a fixed 100 ms; the periodic-backlog check bounds the next firing by times read before and after it instead of one read late; the thread tests' limit is 300 s (0.3 s idle, 107 s measured with every core busy); the GPU test waits up to 30 s for the renderer thread instead of 200 tries of 10 ms (limit 120 s).
- The games keep their saves and settings where the launcher says: with the launcher's `QILIN_SAVE_DIR` set (its data folder moved), each game used it for nothing and still wrote `nand`, the settings and the log to `%LOCALAPPDATA%\qilin\<game>`. The game's own `RP_SAVE_DIR` comes first, then `QILIN_SAVE_DIR` (the folder the launcher passes, `<its folder>/<game>`), then the usual place, as Punch-Out!!, Mario Kart: Double Dash!! and Billy Hatcher have it; the shared Miis stay beside the games' folders (`<its folder>/miis`). `qilin_paths_launcher_test` checks it.
- The download is called "Wii Sports, Wii Play and Wii Sports Resort" where it is read (the launcher's window and messages, from `game.txt`'s title, and the Mac app's shown name): "Wii Sports and Wii Play" left out the third game it builds. The file names (`Play Wii Sports and Wii Play.exe`, the `.app`) stay, so updates and shortcuts find them; the first releases' `.bat` is still tidied (`old_files`).
- Settings menu: the "Second player" list is as wide as its longest choice; "None: every controller is player one's" was cut off.
- Groundwork for other regions and revisions of the games, as in Ridge Racer 7: `qilin lift` now finds the SDK functions and variables the runtime uses in the main.dol it is given by their shape (`recomp/src/sdk_match.hpp`; `qilin sdk <main.dol>` prints what it finds), so a build this project has never seen gets its own addresses rather than the USA discs'. The shapes are lengths, hashes of masked code and distances, made from the committed table by `tools/analysis/sdk_fingerprints.py`; no code is copied. On the three USA discs what the lift finds is the committed table exactly, every row of every column. A build that isn't one of them is taken unchecked, and lifting stops naming every function the game needs that wasn't found. `__start`'s shape gives such a build's start-up addresses too.
- The program records the build it was lifted from (`build_record.cpp`), and the runtime chooses its description by it: by main.dol's SHA-256 (the supported USA discs, unchanged), then its SHA-1 or the disc's ID and revision (a build described without its disc), else the game's own description with the build's own addresses, taken unchecked. Start-up says which. Wii Sports revision 0 (`RSPE01` rev 0) is described from the ogws decompilation's map of it (`rp/games/RSPE01_00.cpp`, each value marked with its source); it still needs its own library plan before it can be built: `qilin lift` says so rather than lifting another build with revision 1's plan.
- The game-specific places the controls and the Wii Remote read (the scene manager, Wii Sports' sport choice, queued scene and Golf club, KPAD's channels) are in each build's description, and the runtime asks which game it is, never which disc.
- A save carries over between regions: the NAND title folders of a game's American, European, Japanese and Korean discs are one folder in the data folder, the USA disc's (`docs/runtime.md`).
- The console's region is the disc's: product area, and on a European disc a 60 Hz EuRGB60 console; a disc of another region gets that region's languages when its description doesn't list its own.
- The European Wii Sports disc (RSPP01 revision 1, main.dol SHA-256 `8c07719e...`) is supported: `qilin identify` calls it the right disc, for the Wii Sports download too (it takes a supported disc of the same game from another region), the downloads lift it with its own plan (`kit/plans/RSPP01.tsv`), and the launcher manifest takes its ID. The README's "Your disc" has its row, its languages, its 50 Hz setting and the saves shared with the USA disc.
- `qilin identify` names another region or revision instead of refusing it outright: Wii Sports USA revision 0 (main.dol SHA-1 `affe3e26...`) is named as described from the ogws decompilation, and any other disc of Wii Sports, Wii Play or Wii Sports Resort as unchecked, with its main.dol's SHA-256 and whether every SDK function and variable the game needs was found in it by its shape (`qilin sdk`'s match). Each needs a library plan of its own (`data/<ID>_<revision>/plan.tsv`): until it has one it can't be built yet (exit 3); with one, and its SDK found, it is accepted unchecked (`"checked": false` and its `"plan"` in the JSON). A disc image of the same game in another region or revision is no longer refused before it is unpacked, so its folder is checked and its SHA-256 can be reported.
- The downloads lift each build with its own library plan: `qilin lift --plans <folder>` (and `lift-rel`) takes the plan of `main.dol`'s own build, `<ID>.tsv` for a supported disc or `<ID>_<revision>.tsv` for another region's or revision's (the plan `qilin identify` names), the kits carry every plan of their games, and the Android builds (on the PC and on the phone) do the same. A build lifted with a plan of its own is no longer refused as if it had been given the supported build's. `qilin identify` names an unknown `main.dol` by its SHA-1 as well as its SHA-256. A supported disc of the same game from another region is the right disc for that game's download (`--build` names the USA one), lifted with its own plan.
- The README's title names Wii Sports Resort too, and its "Settings" says where the launcher keeps each game's data (`QILIN_SAVE_DIR`, `<its folder>/<game>`, the Miis the three games share in `<its folder>/miis`).
- The README's "Your disc" says what other releases get: the supported, described and unchecked releases, the save folder for every region, and the console another region's disc gets (product area, EuRGB60 at 60 Hz, its region's languages); `third_party/ogws/README.md` lists `RSPE01_00/` (same commit, CC0).

- Disc images need nothing installed. `qilin extract` reads `.rvz` and `.wia` images itself, into the same folder Dolphin's Extract Entire Disc makes (checked byte for byte on Wii Sports: 121 files). For `.wbfs`, `.iso`, `.gcz` and `.ciso`, whose game data is encrypted (this project still decrypts nothing), the launcher downloads Dolphin's disc tool once, Dolphin 2609 from dolphin-emu.org checked against its SHA-256 and kept in `qilin/tools` for every QilinRecomp game, and runs it in the background. A Dolphin you show it or have installed is still used (offline, and on Linux, which has no Dolphin download to fetch); it is also found in a Dolphin folder unzipped into Downloads, the Desktop or Documents, and in winget's packages. The first screen no longer warns about Dolphin, and `qilin identify` says how each format is read. In RecompLauncher a new optional Dolphin row passes an installed Dolphin (`--dolphin=`), for an offline computer or Linux: before, a disc image there failed whenever Dolphin wasn't in one of a few fixed places, with advice to drag Dolphin onto a window RecompLauncher doesn't show.
- `qilin identify` reads a disc image's header (ISO, WBFS, CISO, WIA and RVZ) and names what it is: the right disc, another revision, another region or another game, with its disc ID, revision and format; a folder holding an image says to choose the image or extract it. The launcher's font no longer falls back to a clipped one when started from Git Bash (Windows' folder is asked of Windows). Dolphin's `.wia`, `.gcz` and `.ciso` images are named in the hints, READMEs and RecompLauncher manifest with `.wbfs`, `.iso` and `.rvz`.
- The launcher says plainly which discs work and what they need: an unsupported disc image or file is named with its game, disc ID, region, revision and format before anything is unpacked or built, a wrong file type says which types this download reads, and the identify answer for an unchanged file is kept, so a restart doesn't check the disc again.
- The README has a "Your disc" section near the top: the exact release, disc ID and revision, the file types and what each needs, how to dump your own disc, and how a dump is checked.
- Android: after each rotation, resize or return to the app the swapchain is no longer rebuilt three more times (each with a wait for the GPU, a visible hitch): with the identity pre-transform Android calls every frame suboptimal, which is what is wanted.
- On Windows the game runs at above-normal priority, so another program's busy threads (a build, a download) don't take the cores the game's threads and its drawing wait for. `RP_PRIORITY=normal` leaves it normal. From Mario Kart: Double Dash!! QilinRecomp.
- Spend less of each frame preparing what the GPU draws: the vertex layouts Wii Sports draws most (its Miis, courts and lanes) now have their own fast decoders, which roughly halves the time spent on drawing commands in Tennis, Golf and Bowling.
- Smoother when the GPU is slow for a frame: three frames can be in flight instead of two, so one slow frame no longer holds up the game (`RP_GPU_SLOTS=2` for the old two). From Punch-Out!! QilinRecomp.
- Frames are shown at the retrace they are ready for: a retrace that came while the main thread waited for the next frame used to be shown up to 5 ms late.
- With vsync on Windows, pictures between frames (`frame_rate`) are no longer one refresh late when the display reports its next vblank early.
- The shader cache is kept when it grew while being saved, instead of being compiled again at the next start.
- A save that can't be written (a full disk, a read-only or locked folder) is said on screen, with the file and what to do, and so are settings that can't be saved; on Windows a fatal error is also shown in a message box when the game was started without a console (from Explorer, a shortcut or the Play .bat). From Wii Fit QilinRecomp.
- The launcher's Volume slider works: it wrote the volume where the game doesn't read it.
- Leftover temporary copies of the shader cache, left by a game closed while saving it (each as large as the cache), are removed at start-up once an hour old.
- Clearer messages: the texture cache's error says how to set `RP_TEXTURE_WATCH=0`, and the clock no longer fails on a system time the C library can't convert.
- The launcher: a build that fails because the drive filled up says so, naming the drive and its free space (it said only "failed (exit code 1)", with "No space left on device" in build.log), and its text wraps only between words (a file type such as `.wbfs` was split as "(." and "wbfs").
- Windows: the data folder's `.lock` file is no longer left behind after the game closes. It is deleted when it is let go, by the game or by Windows however the game ends, as in Billy Hatcher; a player took the one left there for a sign the game hadn't closed properly.
- Choosing the folder Dolphin's Extract Entire Disc was given (the one holding `DATA`) works: the launcher uses the `DATA` folder in it, rather than asking for it.
- Android: the setup program and its guide are named for all three games: "Set up Wii Sports, Wii Play and Wii Sports Resort for Android".
- Android: every release now has an APK for each game (`-<game>-android.apk`) that builds the game on the phone from your own extracted disc, with no PC needed. They're signed with the same key every release, so updates install over them; the earlier on-device preview APKs must be uninstalled first. CI builds the APKs and runs their on-device toolchain (the recompiler on a tiny program, then zig's compiler and linker with the game's runtime) in an Android emulator before each release. The PC-assisted Android setup stays, as the older way.

## [0.2.13] - 2026-12-16

- The build's version and platform are now the first line of every log and crash report, and of what is printed before a game starts (a mistake on the command line, or the game already running).
- The settings menu now takes controller and keyboard input every time it is opened, not only the first time (Toy Commander QilinRecomp issue #11, the same menu).
- Fix A and B (and X and Y) swapped on a Switch Pro Controller or Joy-Cons, and B and X on a GameCube-style pad: a gamepad's A, B, X and Y now mean the buttons printed with those letters, not an Xbox pad's places. Xbox and PlayStation pads are unchanged. Settings are not migrated: anyone who swapped A and B back by hand in the settings file should reset them (settings menu, Controls page, back to the defaults).
- Find the disc folder in more cases: at a drive's root, with `[ ]` in its name, or given as the disc's `DATA` partition folder. A disc folder that is missing, moved, not a disc or incomplete gets a clear message saying so.
- Check the disc's ID before building (the Windows build script and `rp.sh`, a build of up to an hour), and ask again instead of building the wrong disc.
- Report a controller that can't be opened once, not over and over (and again once it is plugged back in), and stop a chosen sound device that is busy or falls quiet from swapping with the default every couple of seconds: it is tried again less and less often.
- Fix the Linux and Raspberry Pi README naming graphics presets that no longer exist, and the Raspberry Pi advice reading "Set the internal resolution to 1?".
- Log more clearly: Wii Message Board letters in their real characters instead of `?`, a chosen language that isn't on the disc, a failed write of the MotionPlus movie's "seen" mark, and why a reset failed on Linux and macOS.

## [0.2.12] - 2026-12-15

- Include the runtime and player-kit fixes integrated on main since the last release candidate.

## [0.2.7] - 2026-12-14

- Fix Windows launchers reporting a complete player kit as incomplete
- Fix a compiler error in the desktop launcher build
- Keep guest clock readings consistent across pauses
- Preserve Wii audio DMA timing across rate changes
- Keep Wii Remote speaker playback synchronized
- Guard deferred Wii Remote interrupts across disconnects
- Keep Nintendo save restores verifiable and retryable
- Handle long Windows launcher input and tool paths
- Fix Windows launcher reopening player kit files
- Publish display state only after a successful present
- Recover playback across audio device and queue changes
- Keep Nintendo save restores from replaying after a committed replacement
- Keep the active Android game intact until its replacement is ready
- Recover Android on-device builds and serialize game imports
- Preserve offscreen frame dump runs and validate capture output
- Record diagnostics only for successfully presented frames
- Preserve pending F9 reports on exit and track accepted presents
- Finish F9 reports with the readable frames collected
- Keep settings navigation in focus and consume picture preview presses
- Route Escape to active settings widgets and reset menu state between visits
- Track settings shortcuts in event order and honor binding deadlines
- Keep settings menus usable after resizing, reopening and controller changes
- Fix Vulkan settings menu initialization and format recovery
- Select a compute-capable Vulkan queue from complete device lists
- Use FSR only for supported viewport upscaling

## [0.2.6] - 2026-12-14

### Fixed

- Fixed Windows launchers reporting a complete player kit as incomplete when opening the icon object or another file with an extended-length path.

## [0.2.5] - 2026-12-13

### Added

- **AMD FSR 3** (FidelityFX Super Resolution 3.1.6, from AMD's FidelityFX SDK v2.4.0, MIT; `third_party/fsr3`): temporal anti-aliasing and upscaling of the 3D scene, in MSAA's place, before the HUD and the EFB copies that read it (`[display] fsr3 = off | native | quality | balanced | performance`, and the settings menu's AMD FSR 3 list; off by default). Each mode is offered only where what FSR 3 is given is at least twice the console's 640x528: `internal_scale` 2 for native, 3 for quality, 4 for balanced and performance; below that the menu greys it with the scale to raise to, and MSAA is used. The scene's draws are jittered by AMD's Halton sequence (and, upscaling, drawn smaller into the EFB's corner); the lens comes from the XF projection, and the motion vectors from every 3D draw drawn again with its position matrices as the frame before had them (the camera is in each one), paired as the pictures between frames pair them. Frame generation (`fsr3_frame_generation`) gives FSR 3's made frames as the pictures between frames, with `frame_rate = display` or `unlimited`. `docs/enhancements.md`, C. AMD's passes are compiled once with DXC by `tools/fsr3_sdk.py` (pinned files and SHA-256s), and the motion shader by `tools/build_shaders.py`.
- **Experimental Android (ARM64) download** (Mario Kart: Double Dash!! QilinRecomp's design): `...-android-arm64.zip`, the three games' runtime (`lib/libwii_android_kit.a`, each game's `lib/<game>.a`) with an SDL3 Gradle app, and `...-android-setup-windows-x64.zip`, a Windows setup (**Set up Wii Sports and Wii Play for Android.exe**) that downloads the build tools, recognises the game from the player's extracted disc with `qilin identify`, lifts it with the game's plan and builds a personal APK for that game (`build-apk.py`), saves it or installs it over USB. Android 13+, ARM64 and Vulkan 1.3; each game is its own app (`io.github.qilin1066.<game>`), which copies the disc's folder in from the phone's storage. Touch controls on SDL's touch pointer: a touch points and presses A (or only points), the remote's buttons, a stick that is the Nunchuk's when one is plugged in and the cross pad otherwise, and the desktop's motion keys as buttons (Swing, Tilt, Thrust, Flick, Shake, Sideways, Recentre); a Settings button opens the settings menu, which takes touch. The download carries no game code. `rp_touch_test`, `rp_android_builder_test`, `rp_android_touch_layout_test` (with a JDK), and CI's cross-build, link checks and synthetic APK (`player-kit-android.yml`).
- **Multisample anti-aliasing** (Billy Hatcher's design, renderer, shaders and setting): `[display] msaa = off, 2, 4 or 8` and *Anti-aliasing (MSAA)* on the Display page, at most what the GPU has, changed while a game runs (from the next frame); off by default and in the original and low-end presets, 4x in `desktop`. The draws go into multisampled twins of the EFB's colour and depth; each pass that a copy or a pixel-format conversion follows resolves into the EFB at its end (colour averaged, depth from sample 0), so the games' copies (the frame buffer, effect and shadow textures, depth copies) read the picture as without. Cut-outs' edges are smoothed too: a draw whose alpha test can drop pixels makes the test for each sample (`gx.frag`'s COVERAGE modules, no device feature needed). Pipelines carry the sample count in their keys (`pipelines.keys` and its header are unchanged). Pictures between frames draw into twins of their own, and the EFB kept as a frame starts is kept as samples. Off draws exactly as before (the plain shader modules are byte for byte the same). `rp_render_test` checks a diagonal edge and an alpha-test edge (hard at 1x, mixed at 4x) and the picture carried over a change both ways; `RP_MSAA=n` runs the whole suite multisampled.
- **SMAA and AMD FSR 1** (Billy Hatcher's and Mario Kart's passes, `host/src/post.cpp`): `[display] smaa`, `fsr` and `sharpness` (0-100), and the Display page's *SMAA anti-aliasing*, *AMD FSR 1 upscaling* and *FSR sharpness*. SMAA runs at the picture's own size; FSR scales it up to the size it is shown at where that is larger (not at whole multiples), and is greyed out on a graphics device whose queue has no compute shaders. Both are off by default and in the original and low-end presets. Their authors' sources are fetched pinned at configure time (`host/shaders/post/third_party.txt`) and their licences go into every download's `LICENSES/`.
- **The HUD moved in from the screen's edges** (Simpsons Road Rage's design, on the GameCube/Wii family's HUD placement): `[display] hud_placement = original|custom` with `hud_inset_x` and `hud_inset_y` (0-25 percent), and the Display page's *HUD placement* with its two sliders and *Reset to original*. Parts at the sides of the view move in by the horizontal inset, those also at the top or bottom by the vertical one; the middle stays. It works at the console's own shape as well as on a wider picture.
- **The sound device** (Billy Hatcher's): `[controls] sound_device`, a playback device by its name, and the Controls page's *Sound device* list, from the next start. One that isn't connected, or won't open, plays on the system's default, as before. `qilin_audio_callback_test` plays through a named device and a missing one.
- **Deterministic replays** (Wii Fit QilinRecomp's, first Wii Party QilinRecomp's): `RP_REPLAY=1` runs a scripted game the same way every time on the guest's own clock, the scripted input sampled at each retrace; `RP_PICTURE_HASHES` hashes every frame and every retrace's sound; `RP_REPLAY_RETRACES` ends the run. `tools/check/replay_check.py` with `replay_scenes.json` (Wii Play's first run from a new save into the Shooting Range, 5,400 retraces): two runs gave the same hashes, all 5,396 pictures and the sound. The running thread's description in the replay's watchdog lines is `snprintf`, not `std::format` (macOS 10.15).

### Changed

- Launcher 16 (`tools/player-kit/launcher/`): the same launcher folder as every sister project, the union of their copies. Wii Play's DolphinTool unpacking (`dolphin_images`) is kept as it was; new from the sisters: Metropolis Street Racer's bounded file reads and safer program swaps, Road Rage's parser tests, and optional `game.txt` features (image extraction by the kit, shader preparation, a disc library scan, a crash report, Windows data beside the launcher), all off here. ADOPTING.md lists the keys.
- **Performance: primitives of one state joined into one draw** (`recorder.cpp`, from Mario Kart: Double Dash!! QilinRecomp): a primitive straight after a draw with nothing written meanwhile that the state reads, the same vertex layout and the same matrix row is added to that draw as an indexed triangle list instead of making a draw of its own. A pipe flush, a palette load, an EFB copy or a primitive with nothing to draw ends the join; `RP_JOIN=0` draws each alone. A frame of the Shooting Range (`RP_DFF`, `rp_gpu_test --bench-dff`, ten alternated rounds on a machine busy with other builds): 1,522 draws become 216, recording 1.22 ms a frame becomes 0.89 ms (median of the rounds' medians), and recording and drawing it 400 times 7.6 ms a loop becomes 6.3 ms. The pictures are the same byte for byte at 1x and 3x, and a 5,400-retrace replay gives the same hashes with joining on and off.
- **Performance: a frame's draw states kept in shared blocks** (`gx::States`, from Mario Kart: Double Dash!! QilinRecomp): each state is 256-byte blocks, and a new one shares every block of the state before that nothing was written to, copying only the matrix words and BP registers written, instead of a whole ~5 KB state per change. The Shooting Range frame's 216 states take 238 KB; recording it 0.64 ms becomes 0.52 ms (twelve alternated rounds against joining alone), drawing unchanged and the pictures the same. `RP_CHECK_DECODE=1` checks the shared states against states built whole.

### Fixed

- **Two copies of the game on one data folder** (as Mario Kart: Double Dash and Billy Hatcher QilinRecomp): they overwrote each other's saves, settings, pipeline cache and log. A lock file in the data folder is taken at start; a second copy says so and closes (exit code 3). The game's reset starts the new copy after letting go of it. Not on iPadOS/iOS. `qilin_folder_lock_test`.
- **An unplugged sound device is noticed** (as Billy Hatcher QilinRecomp's): a device chosen by name that was unplugged went quiet with no error, and the game stayed silent until it restarted. When its callback has been silent for a second while the game kept playing, the system's default device is opened through the existing retry. `qilin_audio_callback_test` stops a device and checks it recovers.
- **No click when the sound runs dry or its queue is trimmed** (Mario Kart: Double Dash's and Billy Hatcher's `AudioTransitions`): the device is given everything it asks for, what the queue lacks as silence, and each such edge is ramped over 2 ms; continuous sound passes through bit for bit. `qilin_audio_transition_test`.
- **The pipeline cache is written safely and a failed save is retried** (Punch-Out!! QilinRecomp's `host/cache_file`): it was written through a fixed `.tmp` file with no sync before the rename, so a crash or power cut mid-save could leave a broken cache. `qilin_cache_file_test`.
- **A D-pad press could be taken for another controller's stick** when one player reads every controller: the directions the stick alone presses were worked out from the sums, where the test was always true, so a press under a Nunchuk was dropped.
- **Even frames on 300, 360 and 480 Hz displays** (Billy Hatcher's and Mario Kart's `host/pacing.hpp`): fullscreen could pick such a mode as one that shows the game's frames evenly, but the retraces locked only to multiples of 60 Hz up to 4, so they ran free on it and frames landed unevenly. Both now use the same test, multiples up to 8 of 59.94 or 60 Hz within half a percent. Away from such a display the game still runs at its free 60 Hz. `qilin_frame_times_test` checks the rates.
- **Guest memory on 16 KB pages** (from Mario Kart: Double Dash QilinRecomp): the ranges made usable are aligned to the system's page size, not 4 KB, as `mprotect` needs on Apple silicon and some Android devices.
- **`rt::fatal`'s message callback is read once, atomically** (from Mario Kart: Double Dash and Billy Hatcher QilinRecomp): a fatal error can happen on any thread, and the plain pointer was read twice.
- **A signalling NaN keeps its bits when a single becomes a double** (from Billy Hatcher QilinRecomp): `to_d` tests the bits for a NaN instead of comparing the float with itself, which can quiet it.
- **With MSAA on, dots of the wrong colour along texture seams** (from Mario Kart: Double Dash QilinRecomp). A partly covered pixel was shaded at its centre, which can lie past the triangle's edge, so its texture coordinates ran past the edge. Multisampled draws now interpolate their colours and texture coordinates at the centroid (a SPIR-V decoration added as the shader modules are made); with MSAA off the shaders are byte for byte as before. `rp_render_test` checks a texture seam (196 wrong pixels at 4x without the fix, none with).

## [0.2.4] - 2026-12-08

### Fixed

- Keep compiler cache entries separate when source paths, compiler arguments, or environment overrides differ.
- Preserve complete launcher records during concurrent writes. Keep both streams when child output and errors share a log.
- Validate update names and sizes, honor cancellation before unpacking, and preserve files when a new launcher name is already in use.

## [0.2.3] - 2026-12-07

### Fixed

- Corrected function-pointer discovery for loop-invariant register bases.
- Fixed controller hot swapping, native Wii input handling, and enhanced rendering.

### Changed

- Updated the project code and documentation notices to all rights reserved.

## [0.2.2] - 2026-12-06

### Fixed
- **Disc images unpacked onto a full drive**: DolphinTool reports success even when its writes fail, so a nearly full drive gave empty `sys/main.dol` and missing game files, which 0.2.1 blamed on Dolphin. The launcher now checks for room before unpacking (about the image's size), uses a `QilinRecomp discs` folder beside the image when the data folder's drive is too full, says so plainly if the drive fills up anyway, and tries once more when an unpacking is incomplete for another reason.

## [0.2.1] - 2026-12-06

### Fixed
- **A disc image that Dolphin's DolphinTool unpacks wrongly** (some Dolphin builds leave a WBFS's `sys` files empty and miss game files, yet report success) is now named as that, with what to do: update Dolphin, or extract the disc in Dolphin itself (*Extract Entire Disc*) and choose that folder. An empty `sys/main.dol` is caught too.

## [0.2.0] - 2026-12-06

### Added
- **Disc images in the launcher**: choose or drop a `.wbfs`, `.iso`, `.rvz`, `.wia`, `.gcz` or `.ciso` instead of an extracted folder. The player's own Dolphin unpacks it (`DolphinTool extract`, the game partition) into the launcher's data folder, once per image, and every file is checked against the disc's file table; the launcher finds Dolphin where it installs, on PATH or as a Flatpak, or is shown it once (`Dolphin.exe`, its folder, `Dolphin.app`). No disc reader or console key is in the downloads: reading the disc stays Dolphin's. Extracted folders are taken as before.

## [0.1.0] - 2026-12-06

### Added
- **The project**: Wii Sports (`RSPE01`), Wii Play (`RHAE01`) and Wii Sports Resort (`RZTE01`), USA, revision 1, recompiled into portable C++23 with a Vulkan 1.3 renderer, as three executables (`wiisports`, `wiiplay`, `wiisportsresort`) on one shared runtime (`rp/`), for the engine they share (RP, on EGG and the Revolution SDK).
- **The recompiler and runtime of the family's Wii recompilations**: the Broadway decoder, function discovery, the lifter and its differential and sequence tests; the GX front end and Vulkan renderer, OS, DVD, VI, NAND, AX/DSP sound, input, the settings menu with its display options, texture packs, save protection and frame pacing.
- **Player downloads for all three games**, each its own download for Windows, Linux (x86-64 and ARM64) and macOS (with the iPad kit), built by `tools/player-kit` and attached to one release; the players' launcher (copied from Toy Commander's) identifies the disc with `qilin identify` before building.
- **CI** for Linux (GCC 14, Clang 19, x86-64 and ARM64), macOS (Apple silicon and Intel) and Windows, with sanitizer, ThreadSanitizer and AVX2 lifted-code jobs, and workflows for the downloads.
- **Analysis under way** of the three `main.dol` files: Wii Sports and Wii Play share one Revolution SDK build (2007), Wii Sports Resort's is the 2009 one and needs Wii MotionPlus.
