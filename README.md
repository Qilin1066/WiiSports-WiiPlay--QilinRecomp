# WiiSports-WiiPlay--QilinRecomp: Wii Sports, Wii Play and Wii Sports Resort

A static recompilation of three Wii games, in one project:

- **Wii Sports** (Nintendo, 2006), disc `RSPE01`
- **Wii Play** (Nintendo, 2007), disc `RHAE01`
- **Wii Sports Resort** (Nintendo, 2009), disc `RZTE01`, which needs **Wii MotionPlus**

Each is turned into portable C++23 with a Vulkan 1.3 renderer, for 64-bit Windows, Linux and macOS on x86-64 or ARM64, and for the iPad through the Mac download. The three games are built on the same in-house engine (RP, on EGG and the Revolution SDK), so they share one runtime (`rp/`) and come out as three executables: `wiisports`, `wiiplay` and `wiisportsresort`. Any GPU with a Vulkan 1.3 driver is in scope, down to the Raspberry Pi 4 and 5 at the games' native resolution (Mesa 24.3+). Macs run it through MoltenVK.

> **No game data is included, and none ever will be.** You need your own copy of each game you want to play: the USA release, **revision 1** (Wii Sports and Wii Sports Resort: or the European one), as a disc image (`.rvz`, `.wia`, `.wbfs`, `.iso`, `.gcz`, `.ciso`) or extracted from your disc. The tools read `main.dol` and the disc's files from a path you give them; the launcher has your own Dolphin unpack a disc image, and nothing here decrypts a disc itself.

## Your disc

**Expanded disc inputs.** RVZ and WIA support bzip2 compression. You can choose the extracted game's `DATA` folder or its `sys/main.dol`. Another revision of a supported disc ID can reuse its build when `main.dol` matches exactly. A different executable needs its own library plan.

WIA and RVZ images support bzip2 compression.

Point the launcher at the extracted folder with `sys/` and either `files/` or `root/`, or its enclosing folder if the data is in `DATA/`.

Another revision of a supported disc ID can use the existing build if its `main.dol` matches exactly. This verifies the executable. Other disc files in that revision may differ. For a different executable, the plan generator accepts the extracted release with `identify_libraries.py --alternate`. It records that executable's hash in the plan, which the lifter checks before using it.

| Game | Release | Disc ID | Revision | `main.dol` | Standing |
|---|---|---|---|---|---|
| Wii Sports | USA | `RSPE01` | 1 | SHA-256 `dd68fe55d6c3d558ecb5a648457ca050dda9c1f6e403c02626017c729a575354` | supported: played and checked here |
| Wii Play | USA | `RHAE01` | 1 | SHA-256 `ef8a9e3069168ac2f6f664ab5258a320dd4b748ff46d0f6142435801c1d49447` | supported |
| Wii Sports Resort | USA | `RZTE01` | 1 | SHA-256 `95d273a31ebe1ef50fd1a1b847f75082525db970195126305dc967c119d8890e` | supported |
| Wii Sports | Europe, Australia | `RSPP01` | 1 | SHA-256 `8c07719eda7765dafbd04c0a289b46e01eb89ca1abf0b7b88ee611ebfc9fc15b` (SHA-1 `0328a87d999995f95592f91c8d948d9995bb06bd`) | supported: played here (in all five languages), its own plan (`data/RSPP01`) |
| Wii Sports Resort | Europe | `RZTP01` | 1 | SHA-256 `855e4ffe4f8d69d172c44b05ec3a4ddb89645bebfadca41c98effab69111d448` | supported, less tried than the USA disc: its first start, menus and Swordplay were played here (on a Mac), in English; its own plan (`data/RZTP01`) |
| Wii Sports | USA | `RSPE01` | 0 | SHA-1 `affe3e260e4ebf99f13ef291c9504de1bd0bb7ec` | described from the [ogws](https://github.com/kiwi515/ogws) decompilation; not buildable yet: it needs a library plan of its own |
| Other builds with different executables | Europe, Japan, Korea (`RHAP01`, `RZTJ01`, `RSPJ01`, ...) | | any | | not officially supported, and not buildable yet: each needs a library plan of its own; please report yours with its SHA-256 |

The supported releases are the ones played and checked here. Another region or revision of the same game is not refused from its image's header: it is unpacked, and `qilin identify` then names it with its `main.dol`'s SHA-256 and says whether every SDK function the game needs was found in it by its shape. It can't be built until it has a library plan of its own (`data/RSPE01_00/plan.tsv` for Wii Sports revision 0, `data/RHAP01_01/plan.tsv` for a European Wii Play revision 1); with one it would be an **experimental** build: the game's description with that build's own addresses, and what is known only of the supported build (control and engine addresses found by hand) off until found. Please report such a disc, with the SHA-256 identify gives, in an issue. Once a plan for it is in `data/<ID>_<revision>/`, `qilin identify` accepts that disc (`"checked": false`), and the downloads lift it with it: their lift step takes the plan of `main.dol`'s own build from the kit's plans (`qilin lift --plans`), and `qilin lift` refuses the supported build's plan for any other build.

- **Wii Sports from Europe:** the European disc (`RSPP01` revision 1) is the right disc for the Wii Sports download too (`--build "Wii Sports (USA)"` takes it), built with its own plan. It offers English, German, French, Spanish and Italian (the console's language in the settings). Its console is a European one at 60 Hz (EuRGB60, product area 2); `[console] eurgb60 = false` (the settings menu's Console page, "TV: 50 Hz / EuRGB60 (60 Hz)") gives the Wii's 50 Hz mode instead, the game keeping its speed and sound. Other regions' discs run at 60 Hz either way.
- **Wii Sports Resort from Europe:** the European disc (`RZTP01` revision 1) is likewise the right disc for the Wii Sports Resort download, built with its own plan.
- **Saves:** one folder per game whatever the disc's region, in the game's data folder (below, "Settings"): `nand/title/00010000/52535045` (Wii Sports), `52484145` (Wii Play), `525a5445` (Wii Sports Resort). A European, Japanese or Korean disc's own folder (`/title/00010000/` with `RSPP`, `RSPJ` or `RSPK` in hex) is kept there, so a save carries over between regions; the game is still told its own home. The European Wii Sports opens a USA-made save, Miis included, and the USA game a European-made one (both write the same save file); for the other games and regions this is still to confirm.
- **Another region's console:** the console the game sees follows its disc's region: the product area (Japan 0, USA 1, Europe 2, Korea 7), and on a European disc a EuRGB60 console (`SCGetEuRgb60Mode` 1, `VIGetTvFormat` EuRGB60), so it runs at 60 Hz like the others. The languages offered are the game's description's (USA: English, French, Spanish); a disc of another region gets its region's (Europe: English, German, French, Spanish, Italian, Dutch; Japan: Japanese; Korea: Korean).
- **File types:** a disc image (`.rvz`, `.wia`, `.wbfs`, `.iso`, `.gcz` or `.ciso`), or the folder you extracted the disc into with Dolphin (the one holding `sys` and `files`). Nothing to install, and nothing is uploaded.
- **How they are read:** `.rvz` and `.wia` images keep the game's data unencrypted, and this download reads them itself; for the encrypted ones (`.wbfs`, `.iso`, `.gcz`, `.ciso`), which this project never decrypts, the launcher downloads Dolphin's disc tool once (Dolphin 2609 from dolphin-emu.org, checked against its SHA-256 and kept in `qilin/tools` in your data folder for every QilinRecomp game) and runs it in the background, Dolphin being free software under the [GPL, version 2 or later](https://github.com/dolphin-emu/dolphin/blob/master/COPYING) ([source](https://github.com/dolphin-emu/dolphin)) and no part of this download. That is on Windows. On Linux, which has no Dolphin download to fetch, those four need an installed Dolphin (Flatpak or your distribution's package). On a Mac, whose Dolphin comes without the disc tool, convert the image to `.rvz` once (Dolphin: right-click the game, Convert File), or extract the disc in Dolphin; both work on Linux too.
- **From your own console:** dump your disc with your Wii as in [Dolphin's guide to ripping games](https://dolphin-emu.org/docs/guides/ripping-games/) (Dolphin's Properties, Info tab, shows the disc's ID and revision).
- **Checking a dump:** the launcher checks it when you choose it, and so can you, in the download folder: `kit\qilin.exe identify <image or folder> --json --build "Wii Sports (USA)"` (`kit/qilin` on Linux and macOS). An image is checked by its disc header (ID and revision), the unpacked disc by `sys/main.dol`'s SHA-256 (above). The right disc says `This is Wii Sports (USA), disc RSPE01 revision 1: the right disc.`, and the European Wii Sports says `This is Wii Sports (Europe, Australia), disc RSPP01 revision 1: the right disc.`; anything else says what it is and what is needed, for example a European Wii Play disc's folder says `This is Wii Play (Europe and Australia), disc RHAP01 revision 1, main.dol SHA-256 … (SHA-1 …): a build that isn't officially supported (this project supports Wii Play (USA), disc RHAE01 revision 1).`, then whether its SDK was found and the library plan it needs

## Status

Wii Sports plays Bowling, Wii Play plays Find Mii, and Wii Sports Resort reaches interactive Swordplay Duel practice with simulated MotionPlus. The player downloads below describe the planned release.

| Part | State |
|---|---|
| Recompiler: Broadway decoder, function discovery, lifter and its differential test | ✅ the family's Wii tools, shared by the three games |
| GX front end and Vulkan renderer, OS, DVD, NAND, VI, AX/DSP sound, input, settings menu | ✅ in the runtime, from the family's Wii recompilations |
| Wii Sports (`RSPE01`) | Boots and loads sports. The runtime simulates swings, throws, bowling, and Wii Remote and Nunchuk motion for Boxing. |
| Wii Play (`RHAE01`) | Boots and loads minigames. The runtime provides pointer, twist, sideways steering, Fishing, and Billiards input. |
| Wii Sports Resort (`RZTE01`, `RZTP01`) | Boots through the skydive and plays Swordplay Duel practice with simulated MotionPlus. |
| Input: pointer, twist, motion (real from motion-sensing pads, or made from buttons, sticks and the mouse), Nunchuk, MotionPlus, four players | ✅ in the runtime; 🔧 tuning to each sport |
| Miis: one collection for the three games with eight starter Miis, a Mii maker in the menu, import and export | ✅ |
| Player downloads: launcher, Windows, Linux (x86-64, ARM64), macOS, iPad | ✅ packaging: one download per system, the three games in it |
| CI | ✅ Linux x64 (GCC 14, Clang 19), Linux ARM64, macOS ARM64 and x64, Windows x64, warnings as errors |

## Features

What the runtime offers, for every game in the project:

**Picture**

- **Ultrawide:** the game's own 16:9 and beyond it, 21:9, 32:9 or the screen's own, with the HUD at the edges, in the middle or stretched, and moved in from the screen's edges by up to a quarter each way if you like.
- **Higher resolution:** the game drawn at 1x to 8x the Wii's native size, or at whatever fills the screen line for line.
- **Anti-aliasing and upscaling:** multisample anti-aliasing (MSAA, 2x, 4x or 8x: polygons' and alpha-tested cut-outs' edges smoothed), SMAA, AMD FSR 1 upscaling with adjustable sharpening, and AMD FSR 3 (temporal anti-aliasing and upscaling of the 3D scene, and its frame generation for the pictures between frames) at internal resolutions of 2x and up.
- **Sharper textures and colour:** anisotropic filtering up to 16x, and 24-bit colour in place of the console's 18-bit dither.
- **Texture packs:** replacement textures as PNG files at any size, with a dump of the game's own to start from.
- **Picture size and look:** whole multiples for the sharpest picture, fit or fill, and an optional CRT look.

**Performance**

- **High frame rates:** your display's own refresh (120, 144 Hz and above) or unlimited, with pictures drawn between the game's frames; the game's timing stays its own 60 steps a second.
- **Low-end hardware:** a Raspberry Pi 4 or 5 is the reference, at the console's own picture size.

**Play**

- **Controls:** the Wii Remote's pointer and motion (and the Nunchuk, and for Wii Sports Resort the MotionPlus gyroscope) from a mouse, a keyboard and any gamepad, including its motion sensors where it has them, or a real Wii Remote. Virtual inputs are rebound by pressing them in the settings menu.
- **Players:** two or more, as the game allows, each on a controller of their own.
- **Sound device:** the output chosen in the menu.
- **Save protection:** up to five earlier copies of each changed save, restored from the menu.
- **Settings menu:** in the game (F1 or Esc), pausing it, for every option above.
- **Platforms:** Windows, Linux on x86-64 and ARM64, macOS on Apple silicon and Intel, iPad through the Mac download, and experimental Android (ARM64): an APK that builds the game on the phone, or (the older way) a personal APK built on your PC.

In F1, tick **Original** to compare the original picture with your current display settings. Untick it to restore your settings.

## Playing

On a gamepad, the right stick turns the virtual Wii Remote and supplies its MotionPlus gyro. The left stick controls the Nunchuk. The Recentre binding resets the remote's direction and can be assigned to a controller button in F1. The Nunchuk checkbox plugs or unplugs the virtual attachment when the menu closes. Wii Sports plugs it in for Boxing by itself, and Wii Sports Resort plugs it in for Archery, Cycling and Power Cruising when they ask for it.

In Bowling (Wii Sports and Resort), press the right stick in or tap **I** to bowl with automatic grip and release. Hold Wii Remote B before starting the swing if you want to release it yourself. In Golf (both games), hold the right stick in or hold **I** to draw the club back, then let go to swing. The right stick click uses the rebindable **Thrust** control.

In Tennis, Baseball, Swordplay, Table Tennis, Frisbee, Basketball and Canoeing, the right stick swings the remote instead of turning it: hold it out to draw back, let go to swing the other way. Where the remote is held sideways (Charge!, Wakeboarding), pushing it up jumps. The **Sticks** setting on the Controls page (or the **Next stick style** control, M) changes what the sticks do. After pressing HOME, the right stick points in the HOME Button Menu; press HOME again for the game's controls.

For a real Wii Remote on desktop, connect it through the operating system's Bluetooth settings, then press a button to join. F1 shows the controller and whether MotionPlus is detected. Pointing uses a powered sensor bar. Wii Sports Resort requires MotionPlus or a Wii Remote Plus. The remote's own buttons, infrared dots, motion and physical Nunchuk feed the game directly, and rumble goes back to the remote.

Use your computer's Bluetooth adapter for the full motion and pointer input described here. DolphinBar modes 1 and 2 act as a keyboard and mouse, and mode 3 acts as a regular gamepad. DolphinBar's emulator mode (LED 4) requires Dolphin's own Wii Remote driver. [Mayflash mode guide](https://www.mayflash.com/product/W010.html) · [SDL Wii Remote driver](https://wiki.libsdl.org/SDL3/SDL_HINT_JOYSTICK_HIDAPI_WII)

### The downloads

Each release will have one download per system, all three games in it, `WiiSports-WiiPlay--QilinRecomp-<version>-<system>`, on the [releases page](https://github.com/Qilin1066/WiiSports-WiiPlay--QilinRecomp/releases):

| System | Download | Then |
|---|---|---|
| Windows 10 or 11, 64-bit | `...-windows-x64.zip` | unzip it, double-click **`Play Wii Sports and Wii Play.exe`** |
| Linux on x86-64 (glibc 2.35 or later) | `...-linux-x86_64.tar.gz` | unpack it, double-click **`Play Wii Sports and Wii Play`** |
| Linux on ARM64: Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS, Trixie or later) | `...-linux-arm64.tar.gz` | unpack it, double-click **`Play Wii Sports and Wii Play`** |
| macOS 14.5 or newer, Apple silicon or Intel | `...-macos.dmg` | drag **Wii Sports and Wii Play** onto Applications and open it (the first time: System Settings, Privacy & Security, *Open Anyway*) |
| iPad, iOS 16 or newer, with a controller | through the Mac download | build a game on the Mac, then **Play on iPad** beside it (needs Xcode and your Apple ID; a free one works): each game is an app of its own on the iPad |
| Android 13 or newer, ARM64 (experimental) | `...-android.apk` on the phone; the older way, `...-android-setup-windows-x64.zip` on a Windows PC or `...-android-arm64.zip` for manual builds | see [Android](#android) below |

The launcher lists the three games, each with its state (not set up, building, ready), and builds only the ones you have. Click a game's **Choose your disc** and pick its disc image (`.rvz`, `.wia`, `.wbfs`, `.iso`, `.gcz` or `.ciso`): the launcher reads an `.rvz` or `.wia` itself, and has Dolphin's disc tool (on Windows, downloaded once from dolphin-emu.org; Linux and Mac: "Your disc" above) unpack the others into its data folder; nothing to install, nothing uploaded ("Your disc" above). Or extract the disc yourself in Dolphin (right-click the game, *Properties*, the *Filesystem* tab, right-click the disc, *Extract Entire Disc*) and choose that folder, the one holding `sys` and `files` (or the `DATA` folder inside it). You can also choose `sys/main.dol` inside the extracted folder. Drop the image, folder or boot file onto the window and the launcher finds which game it is, sets that one up, and says at once if it is none of the three, or another region or revision, and what is needed. Each game is then built from its folder with the compiler the download carries (LLVM-MinGW on Windows, zig on Linux; on a Mac, Apple's command line tools, which the launcher offers to install), which takes a few minutes on a PC and longer on a Raspberry Pi; one builds at a time. After that, a game's **Play** starts it at once, and a game's shortcut (Windows desktop, Linux menu) starts it straight away. **Remove** frees a game's build and keeps its saves and settings. The launcher remembers each game's folder, checks GitHub for updates when asked, and after an update rebuilds only the games set up, and only what changed. Each download's `README.txt` has the details.

The downloads hold everything prebuilt except the games' own code, which is made on your computer from your copy and never distributed: the runtime the three share once (`kit/lib/libwii_kit.a`), each game's own small part, plan and description (`kit/games/<game>.txt`). `tools/player-kit/` builds them (`package.sh`, `package-linux.sh`, `package-macos.sh`, with `games.sh` naming the three games), and `tools/player-kit/launcher/` is the launcher, the same files as in the other QilinRecomp projects (Toy Commander's copy is the master: `ADOPTING.md` there, which describes a download with several games).

### Android

**On Android, on the phone itself** (experimental; Android 13 or newer, an ARM64 phone or tablet with a Vulkan 1.3 driver): no PC build is needed. Download `WiiSports-WiiPlay--QilinRecomp-<version>-android.apk` from the release and open it on the phone to install it (Android asks you to allow installs from your browser or file manager). It is one app for the three games, as the desktop download is: in the app, choose your extracted disc's folder, the one holding `sys` and `files`; it is copied into the app and the app tells which game it is (as the desktop launcher does, with `qilin identify`). Then tap that game's button, **Build Wii Sports** say: the phone recompiles that game from your disc and compiles it with the compiler the app carries, which takes a while and needs several GB of free space. Then tap **Play Wii Sports**. It also takes a `.rvz` or `.wia` image (**Choose a disc image**), which it unpacks on the phone itself. An encrypted `.wbfs` or `.iso` can't be read there: extract the whole disc with Dolphin on a computer (right-click the game, *Properties*, the *Filesystem* tab, right-click the disc, *Extract Entire Disc*) and copy that folder to the phone, or convert it to `.rvz`. The APK is signed with the project's own key, the same in every release, so a newer release installs over it and keeps your saves. If you installed the earlier on-device preview APK (the `android-on-device-preview.1` release), uninstall it first: it was signed with another key, and Android won't install over it.

The app holds all three games at once: for another game, tap **Add or change a game folder** and choose that game's disc folder; it gets its own copy, build, button and saves beside the others', and the games already there are kept. Choosing a game's disc again replaces only that game's copy (and that game is built again). Each game's saves and settings stay in the app, apart from the others'.

**If you installed 0.3.0's per-game APKs:** release 0.3.0 had one app per game (`...-wiisports-android.apk`, `...-wiiplay-android.apk`, `...-wiisportsresort-android.apk`). The new APK updates the **Wii Sports** one in place (it has its id, `io.github.qilin1066.wiisports.device`): its disc copy becomes that game's and its saves are kept, and the app asks you to tap **Build Wii Sports** once (if you had already put another game's disc in the app since, that game's instead). The **Wii Play** and **Wii Sports Resort** apps are separate apps, and their saves live in each app's own private storage, which another app can't read (and Android's backup is off for them): installing the new APK doesn't touch them, and they keep working. Uninstalling one of them deletes its saves, so keep it installed for as long as you want to play from those saves; in the new app, that game starts with a new save.

**The older way, with a PC:** an experimental Android download (as Mario Kart: Double Dash!! QilinRecomp's) builds a personal app for one game from your own extracted disc on a Windows PC: extract `...-android-setup-windows-x64.zip`, open **Set up Wii Sports and Wii Play for Android.exe**, choose the disc's folder (the one holding `sys` and `files`) and click **Create Android app**. The setup downloads Python, Java and the Android build tools it needs from their official sources. Save the app (`WiiSports-Android.apk`, `WiiPlay-Android.apk` or `WiiSportsResort-Android.apk`), copy it and the disc's folder to the phone, install it, choose that folder in the app and tap **Play**. Each game is its own app. `...-android-arm64.zip` builds the same on Windows, Linux or macOS by hand ([Android instructions](tools/player-kit/android/README.txt)). No game code or playable app is in the downloads.

**Android disclaimer:** the phone needs a GPU driver with **Vulkan 1.3**. This ARM64 build is experimental. The touch controls can be switched off in the app, for a controller. A touch on the picture points the Wii Remote there and presses A (the overlay's **Tap** switches to pointing only). The overlay has the remote's A, B, 1, 2, −, Home and +, a stick that is the Nunchuk's when one is plugged in (with C, Z and its thrust) and the cross pad otherwise, and the desktop's motion keys: **Swing** (drag the way to swing, let go to strike), **Tilt** (hold to twist or tilt), Thrust, Flick, Shake, Sideways and Recentre. **Settings** opens the settings menu, which takes touch. The game's reset and restoring a save end the game and bring you back to the app's screen: tap **Play** again.

### Controls

The Wii Remote's pointer and motion are mapped to what you have: the mouse and keyboard, a gamepad's sticks, buttons and motion sensors, or a real Wii Remote. The settings menu's Controls page lists every input and rebinds each by pressing it; the tables of the default inputs for each game will be listed here. A gamepad's A, B, X and Y are the buttons printed with those letters, so on a Switch Pro Controller, Joy-Cons or a GameCube-style pad the Wii Remote's A is the button marked A; a PlayStation pad uses an Xbox pad's places (cross is A, circle B, square X, triangle Y).

### Settings

F1 or Esc (on a controller, Back and Start together) opens the settings menu over the paused game; closing it saves.

- **Controls:** every input of the Wii Remote and Nunchuk, rebound by pressing it; controller assignments per player; stick and trigger thresholds, pointer dead zone, rumble strength, volume and background muting, and the sound device (from the next start).
- **Display:** full screen (also F11 or Alt+Enter) and which display; picture size, smooth or sharp, SMAA, AMD FSR 1 with its sharpness, plain or a CRT look; vsync; internal resolution, anisotropic filtering, MSAA anti-aliasing (off, 2x, 4x or 8x); the graphics device; texture packs. F3 shows the frame rate, F9 captures the next frames for a bug report. 24-bit colour is enabled by default.
- **Game:** the Wii settings the game reads (language, widescreen or 4:3, mono or stereo). Previous saves lists up to five earlier copies of each changed save file ([recovery details](docs/reliability-and-recovery.md)).

The settings (`<game>.ini`, editable by hand), the saves (`nand/`), the pipeline cache and the log live in `qilin/<game>` in your per-user application data (Windows: `%LOCALAPPDATA%\qilin\<game>`), with `<game>` one of `wiisports`, `wiiplay`, `wiisportsresort`, or in `RP_SAVE_DIR` when it is set, or `QILIN_SAVE_DIR` (the launcher's): the download's launcher gives each game `<its folder>/<game>`, with the Miis the three games share in `<its folder>/miis`. Send a capture (F9) or `<game>.log` with any bug report.

If something doesn't work: [docs/troubleshooting.md](docs/troubleshooting.md).

### Texture packs

Replacement textures, as PNG files, drawn in place of the game's own at any size. To make a pack, set `texture_dump = true` in `<game>.ini` (or tick **Dump textures** on the menu's Display page), play the parts you want to change, copy the files you want from `textures/dump` to `textures/load` in the data folder, edit them keeping their names, and start the game. A file's name is the texture's identity, `<hash>_<format>_<width>x<height>.png`, the same scheme as Billy Hatcher QilinRecomp's. **Reload texture pack** on the Display page reads the folder again while the game runs.

## Building

The whole project (recompiler, runtime and generated code) is C++23. You need CMake 3.25 or newer and one of:

| Compiler | Minimum | Notes |
|---|---|---|
| GCC | 14 | Debian 13 / Raspberry Pi OS (Trixie) and Ubuntu 24.04 (`g++-14`) have it |
| Clang | 19 | Older Clang can't use libstdc++'s `std::expected` |
| Apple Clang | Xcode 16 | |
| MSVC | Visual Studio 2022 17.10 | or Visual Studio 2026 |

CMake stops with a message if the compiler is older or the target is 32-bit. It fetches the rest at pinned versions and builds it in: SDL3, the Vulkan headers, volk, Dear ImGui, and the few source files of SMAA and AMD FSR 1 that the picture's passes are built from (pinned in `host/shaders/post/third_party.txt`). Running needs a Vulkan 1.3 driver.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

That builds the recompiler, the runtime and the tests, which need no game files. To build a game, extract its disc first (Dolphin: *Extract Entire Disc*) and give CMake the `main.dol`; each game has its own option, and they can be combined:

```sh
cmake -S . -B build-game -DCMAKE_BUILD_TYPE=Release \
      -DQILIN_SPORTS_DOL="<Wii Sports disc>/sys/main.dol" \
      -DQILIN_PLAY_DOL="<Wii Play disc>/sys/main.dol" \
      -DQILIN_RESORT_DOL="<Wii Sports Resort disc>/sys/main.dol"
cmake --build build-game --parallel --target wiisports   # or wiiplay, wiisportsresort
build-game/wiisports "<Wii Sports disc>"
```

With Visual Studio's generator (Windows) add `--config Release` to the build, and the programs are in `build-game\Release\`. Or let a script do all of it: on Windows double-click `Play Wii Sports.bat`, `Play Wii Play.bat` or `Play Wii Sports Resort.bat` (it asks for the extracted disc's folder the first time, builds, and starts the game; `Update.bat` gets the latest code and rebuilds the games built before), and on Linux or macOS run `./rp.sh sports|play|resort` (`./rp.sh --help` for its options). Each remembers its game's disc, and each takes another region's disc of the game that has a library plan of its own (the European Wii Sports).

`-DQILIN_SANITIZE=address,undefined` builds with the sanitizers (GCC, Clang). CI builds and tests on every platform in the Status table (graphics tests under Xvfb and Mesa on Linux), runs the scheduler, save and audio tests under ASan/UBSan and the decoder sweep, and checks the committed SPIR-V shaders against their sources.

**Raspberry Pi 4** (4 GB or more, 64-bit Raspberry Pi OS based on Debian 13 "Trixie"):

```sh
sudo apt install git cmake make g++-14 libx11-dev libxext-dev libwayland-dev libxkbcommon-dev libegl-dev \
                 libasound2-dev libpulse-dev libudev-dev libdbus-1-dev
git clone https://github.com/Qilin1066/WiiSports-WiiPlay--QilinRecomp && cd WiiSports-WiiPlay--QilinRecomp
```

then build as above. Set the internal resolution to 1x (Display page of the settings menu), keep vsync on, and play full screen (F11). `tools/check/arm64_build.sh` cross-builds everything for the Pi's Cortex-A72.

## Using the recompiler

Extract `main.dol` from your disc first (`docs/dol-analysis.md` says how).

```sh
build/qilin info     path/to/main.dol [--json info.json]   # SHA-256, supported build, entry point, sections, BSS
build/qilin insns    path/to/main.dol [-o listing.txt]     # every word of the code, decoded
build/qilin cfg      path/to/main.dol [--json cfg.json]    # function discovery and control flow, summary
build/qilin coverage path/to/main.dol [--list]             # every word: code, padding, dead or unknown (exit 3 if any unknown)
build/qilin suspects path/to/main.dol                      # functions with problems, and rejected starts, for review
build/qilin lift     path/to/main.dol -o generated         # every function as C++ (or a stub saying why not); keep out of git
build/qilin --version
```

`python3 tools/analysis/identify_libraries.py` and `hardware_access.py` list the libraries in a `main.dol` and every hardware access, `tools/check/verify_decoder.py` compares the decoder with GNU objdump over the game's code (or `--sweep` over the encoding space, which CI runs). Their output is derived from the games: don't commit it.

## Layout

| Path | What |
|---|---|
| `recomp/src/` | Recompiler: `dol` loader, `sha256`, `decoder` (Broadway), `cfg` (function discovery and control flow), `lift` (the lifter), `main` (the `qilin` CLI) |
| `recomp/tests/` | Unit tests on synthetic inputs; `difftest/`: the lifter's differential test |
| `runtime/` | The guest CPU state, the 4 GB guest address space, system and error reporting for lifted code |
| `host/` | The platform layer: window, Vulkan, audio, paths, shaders |
| `rp/` | The runtime the three games share: boot, OS, DVD, VI, NAND, WPAD, GX front end and renderer, sound, settings and the menu |
| `data/<disc ID>/` | `plan.tsv`: the lift / replace / drop plan for each library range, per game |
| `tools/check/` | Decoder, picture and timing checks; the ARM64 cross-build |
| `tools/analysis/` | Library identification, hardware access, replacement checks, profiling and FIFO-log tools |
| `tools/player-kit/` | The Windows, Linux and macOS downloads, the iOS kit the Mac download carries, and the experimental Android kit (`android/`, `android-builder/`): packaging, checks, README templates; `launcher/` is the players' launcher |
| `third_party/fsr3/` | AMD FidelityFX SDK v2.4.0's licence (MIT), for FSR 3's passes compiled into `host/src/fsr3/` |
| `third_party/rhf/` | The Rhythm Heaven Fever decomp's symbols and splits (CC0), for the libraries the games share with it |
| `docs/` | Roadmap and design targets, prior art, naming, analysis and status notes |

## Versions and changes

Releases are tagged `vX.Y.Z` on GitHub, one release for the three games, and every release is recorded in [`CHANGELOG.md`](CHANGELOG.md). The version lives in one place, `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it. A minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays all three games.

## Licence

All rights reserved. No licence is granted for this project's own code or documentation: nobody may use, copy, change or distribute it without the owner's explicit written permission ([LICENSE](LICENSE)). Previously released versions remain subject to the licenses under which they were distributed. `third_party/ogws/`, `third_party/rhae/` and `third_party/rhf/` (symbols and splits from the Wii Sports, Wii Play and Rhythm Heaven Fever decompilations) keep their own licence, CC0 1.0 (the `LICENSE` in each). The glyphs of the system font the runtime makes for the games (`rp/src/rom_font.cpp`, standing in for the console's boot ROM font) are Daniel Hepper's font8x8, public domain. The dependencies CMake fetches keep theirs: SDL3 (zlib), the Vulkan headers (Apache-2.0 or MIT), volk (MIT), Dear ImGui (MIT), SMAA (MIT) and AMD FidelityFX FSR 1 (MIT); each download carries them under `LICENSES/`, with its compiler's (llvm-mingw, zig) and, on macOS, MoltenVK's. AMD FSR 3's passes in `host/src/fsr3/` keep their licence, MIT (`third_party/fsr3/LICENSE.txt`).

Wii Sports, Wii Play and Wii Sports Resort, their code and data, belong to Nintendo and are not covered by anything here: you need your own copy, and nothing built from it may be shared.

This is an unofficial fan project, not affiliated with or endorsed by Nintendo. Nintendo, Wii, Wii Sports, Wii Play, Wii Sports Resort and Wii MotionPlus are trademarks of Nintendo; they are used here only to name the games this project works with. The repository and its downloads carry no Nintendo artwork, logos, code or data.

## Design targets

- **Efficiency and reliability come first.** Every choice is judged by whether it makes the games cheaper to run on low-end hardware, with a Raspberry Pi 4-class board as the reference, and whether it fails loudly instead of misbehaving quietly.
- **Static recompilation, PowerPC to C++, compiled ahead of time.** No interpreter and no JIT. Hand-written C++ can override any lifted function.
- **Vulkan 1.3 only**, with a small baseline feature set, so one render path runs everywhere. GX is translated at API level.
- **One runtime for three games:** what the games share (the RP engine, EGG, the SDK) is written once in `rp/`; what differs is data (`data/<disc ID>/`) and small per-game parts.
- **Ground truth is Dolphin** running the original game.

See [`docs/`](docs/) for the roadmap and the analysis notes. Before changing anything, read [docs/shared-lessons.md](docs/shared-lessons.md): how faults are found, how improvements are judged, and what each fault taught, for all 18 sister ports.
