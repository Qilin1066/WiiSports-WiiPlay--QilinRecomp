# Changelog

All notable changes to this project are recorded here, newest first. Past entries are never rewritten.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html):

- **0.x.y** while the recompilation is being built. A **minor** bump (0.**x**) is a milestone, for example a game starting. A **patch** bump (0.x.**y**) is a fix.
- **1.0.0** will be the first build that plays all three games end to end.

Each release is a git tag (`vX.Y.Z`) with a matching GitHub release, which carries the downloads of all three games. The version is set once, in `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it.

## [Unreleased]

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
- **Experimental Android (ARM64) download** (Mario Kart: Double Dash!! QilinRecomp's design): `...-android-arm64.zip`, the three games' runtime (`lib/libwii_android_kit.a`, each game's `lib/<game>.a`) with an SDL3 Gradle app, and `...-android-setup-windows-x64.zip`, a Windows setup (**Set up Wii Sports and Wii Play for Android.exe**) that downloads the build tools, recognises the game from the player's extracted disc with `qilin identify`, lifts it with the game's plan and builds a personal APK for that game (`build-apk.py`), saves it or installs it over USB. Android 13+, ARM64 and Vulkan 1.3; each game is its own app (`io.github.qilin1066.<game>`), which copies the disc's folder in from the phone's storage. Touch controls on SDL's touch pointer: a touch points and presses A (or only points), the remote's buttons, a stick that is the Nunchuk's when one is plugged in and the cross pad otherwise, and the desktop's motion keys as buttons (Swing, Tilt, Thrust, Flick, Shake, Sideways, Recentre); a Settings button opens the settings menu, which takes touch. The download carries no game code. Not yet tested on a physical device. `rp_touch_test`, `rp_android_builder_test`, `rp_android_touch_layout_test` (with a JDK), and CI's cross-build, link checks and synthetic APK (`player-kit-android.yml`).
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
