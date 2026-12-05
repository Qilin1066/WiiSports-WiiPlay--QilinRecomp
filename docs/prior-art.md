# Prior art: Wii and PowerPC recompilation, and these games (researched 2026-11-18, updated for the three-game project)

What exists, what each project chose, and what it means for this one (C++23, Vulkan 1.3, cross-platform including low-end ARM boards, efficiency and reliability first, the same targets as the owner's other QilinRecomp projects). Sections 4-9 are RhythmHeavenFever--QilinRecomp's survey, which applies to every Wii game, carried over unchanged.

## 1. Sibling projects
- **GBTGhoulies--QilinRecomp** (Grabbed by the Ghoulies, Xbox) set the requirements and scope this project shares: static recompilation to C++, the platform's system libraries replaced natively, Vulkan 1.3 only, a Raspberry Pi 4-class board as the low-end reference.
- **RhythmHeavenFever--QilinRecomp** (Beat the Beat: Rhythm Paradise, Wii) applied them to the Wii, and wrote the recompiler core this project's tools descend from: the DOL loader, the Broadway decoder and its binutils cross-check, function discovery and CFG, coverage, the CLI, the tests and CI.
- **Mario Kart: Double Dash!!, Billy Hatcher and Ridge Racer 7** carried the lifter and the runtime further (whole-program lifting, single mode, frame interpolation, ultrawide, texture packs); this project takes them from the family's Wii recompilation it starts from.
- **Toy Commander** ships two games from one repository, which is the model for shipping three here: one launcher program, one `game.txt` and one download per game.

**Takeaways:** the core is game-independent apart from the supported build's hash; the games here add their own switch rules and library plans where analysis finds them, and what is general goes back to the shared core.

## 2. These games: the ogws decompilation, and no symbols for the rest
- **ogws** (https://github.com/kiwi515/ogws, a fork of doldecomp/ogws) is a work-in-progress decompilation of Wii Sports, licensed CC0-1.0. Its only supported version is the US revision 1, which is the `RSPE01` build this project targets. It is the main source of names for Wii Sports: the Pack Project engine (RP) and the libraries around it. Wii Play and Wii Sports Resort are built on the same engine, so its names carry over where the code matches; a name is always confirmed against the function's own code before use.
- There is no public decompilation of Wii Play or Wii Sports Resort, and none of the public Wii symbol collections has their game IDs. The discs ship no linker map or ELF.
- What the games do give: the SDK's build banners (Wii Sports and Wii Play carry the same 2007 SDK build; Wii Sports Resort the 2009 one), MSL's and MetroTRK's strings, C++ class names in `.rodata`, and discs whose file names are readable (`Common/<Xxx>Scene` per sport or game).
- The libraries they share with other games have names elsewhere: the Revolution SDK, MSL, the EABI runtime and MetroTRK are named by the Rhythm Heaven Fever decomp (CC0, vendored in `third_party/rhf`) and other Wii decomps; the HOME Button Menu and `nw4hbm` by the decomps that link it.

**Takeaways:** names for the libraries come from matching against those decomps by function size sequences and strings; the SDK of Wii Sports Resort is two years newer than the other two games', so a replaced SDK function is checked against each game's own code. The game and engine code keep address names, with class names where vtables give them.

## 3. Wii MotionPlus and the motion controls
- Wii Sports Resort requires the MotionPlus gyroscope: the remote's orientation drives every sport, and its disc carries a separate `player.dol` (the MotionPlus introduction movie), a second program the game hands over to.
- Wii Sports and Wii Play read the accelerometer and the pointer (IR), and Wii Sports Boxing the Nunchuk.

**Takeaways:** the input layer maps pointer, acceleration and orientation from the devices a player has; Dolphin's WPAD and MotionPlus handling is the reference for what the game expects.

## 4. DolRecomp, ModernGekko, RecompCore (ExpansionPak)
- **DolRecomp:** a static recompiler for GameCube and Wii DOLs and RELs (and early Wii U), with C and LLVM back ends. It handles the CPU side only; the README leaves graphics, audio, input and the platform to the host.
- **ModernGekko:** "a runtime for GameCube/Wii recomps", crediting the Dolphin team as its foundation, with a code-mod ABI. **RecompCore** is the Dolphin-derived runtime underneath it (per-file GPL-2.0-or-later). Games in its hall of fame include Super Mario Sunshine, Brawl, Melee, Luigi's Mansion and Kirby Wii.

**Takeaways:** proof that CodeWarrior-compiled Wii code recompiles statically. The model (C output, guest registers in a context struct, an interpreter for whatever the translator doesn't cover, Dolphin's hardware emulation as the runtime) is what we're avoiding, for the same reasons Ghoulies avoided xboxrecomp's.

## 5. CastawayRecomp and BlackKnightRecomp (yunophilia) — Wii, static, C++
- *The Sims 2: Castaway* statically recompiled to C++ for Windows x64 and Linux x64; the recompiler and most of the runtime come from the same author's BlackKnightRecomp. Function names and starts come from a linker ELF the disc happens to ship.
- The recompiler decodes every Gekko/Broadway instruction, paired singles and quantised loads and stores included, and emits one C++ function per guest function.
- **The game's own Revolution OS runs recompiled; guest threads are host fibers.** VI, PI, CP/PE, DSP/AI, EXI, SI and IPC are emulated at a high level, IOS's `/dev/di` and `/dev/fs` are served from the installed disc files and a `nand/` folder. GX renders through Direct3D 11 (DXVK on Linux); audio goes through an AX HLE to SDL3. GPL-2.0-only, with Dolphin-derived runtime code.
- Testing: an end-to-end TAS script that plays from first boot, saves, quits and reloads, checking game memory at each step; headless on Linux.

**Takeaways:** a working Wii static recompilation with the same CPU decisions as ours. Its system boundary is lower than ours (the SDK runs recompiled on emulated hardware registers); ours replaces the SDK's hardware-facing libraries, as Ghoulies replaces the kernel and D3D, so no hardware register emulation is needed beyond the write-gather pipe. Fibers for guest threads are a data point for the scheduler decision. The TAS-style end-to-end test is worth copying at step 5.

## 6. NWiiRecomp (BlackLineInteractive) and Mario Kart Wiicompiled (patchzy)
- **NWiiRecomp:** a static recompiler and runtime for GameCube and Wii, PowerPC → C++, stating no instruction-level emulation and no Dolphin code; it implements the time base and decrementer, and paired singles with GQR-based quantisation.
- **Mario Kart Wiicompiled:** announced in July 2026 as the first static recompilation of a Wii game, in public beta since August, with Windows and x86-64 builds and, since September, an aarch64 one.

**Takeaways:** Wii static recompilation is now practical and done more than one way; none of these targets Vulkan 1.3 with an ARM board as the low-end reference.

## 7. XenonRecomp and ReXGlue (Xbox 360) — the most mature PowerPC → C++ lifters
- **XenonRecomp** (hedge-dev; Unleashed Recompiled) converts Xbox 360 executables into C++ that compiles for any platform; jump tables and other details come from configuration. Exceptions aren't supported. **ReXGlue** builds on it with a Xenia-based runtime and C++23 output, tracks which registers it can keep as locals, models CR fields for branches, and implements the MSR's interrupt-enable bit as a global lock.

**Takeaways:** a different CPU (64-bit, VMX, no paired singles) but the same instruction-set family; their CR handling and register-as-local tracking are the nearest prior art for our lifter's register model.

## 8. Dolphin
- The reference emulator, GPL-2.0-or-later. Its CPU interpreter documents Broadway's corner cases from hardware tests (paired-single rounding, the estimate tables, quantisation), and its GX and AX code define what correct output looks like.

**Takeaways:** ground truth for behaviour; we don't copy its code. Where we need a hardware fact that only Dolphin's source records (the `fres`/`frsqrte` tables, for instance), we derive it from hardware documentation or measurement and check it against Dolphin's results, and note the source here.

**Used so far** (v0.5.0, from a checkout of `master` at `438b557`, 2026-11-18): `divw`'s results where the architecture leaves them undefined (`Interpreter_Integer.cpp`), and for floating point the NaN rules, NI flushing, single rounding with frC rounded to 25 bits, the single multiply-add's one rounding, `fctiw`'s result pattern, the bitwise `lfs`/`stfs` conversions and the `fres`/`frsqrte` tables (`Interpreter_FPUtils.h`, `Interpreter_FloatingPoint.cpp`, `Common/FloatUtils.cpp`), plus 57 `frsqrte` input/result pairs from its unit tests as known answers. The tables and test values are numbers measured from the hardware; the code in `runtime/include/qilin/rt/cpu.hpp` is written from these rules, not copied.

## 9. GNU binutils' `broadway` disassembler
- `objdump -M broadway,raw` decodes the 750CL's instructions with the paired singles, without simplified mnemonics. It is our decoder's cross-check (`tools/check/verify_decoder.py`). It differs from Broadway in reviewed ways: it leaves out `mftb`, accepts `fsqrt`, `fsqrts`, `tlbia`, `tlbld` and `tlbli` (not on the 750CL), accepts later ISAs' hint fields that are reserved on Broadway, and doesn't check several invalid forms. The full list is in the script.

## Decisions changed or added
1. **Core:** the family's recompiler core, extended where these games need it; the extensions go back to it.
2. **Decoder:** our own, cross-checked against binutils on every word, in CI over a sweep of the encoding space (unchanged).
3. **Names:** ogws (CC0) names much of Wii Sports; libraries are named by matching against it, the CC0 Rhythm Heaven Fever decomp and other Wii decomps; the rest keeps address names, with class names from vtables.
4. **System boundary:** replace the SDK's hardware-facing libraries at their API (no hardware register emulation beyond the write-gather pipe); lift the C/C++ runtime, the pure-software SDK libraries, THP, RFL, the HOME Button Menu and the RP and EGG engine code. Confirm per library in analysis.
5. **References:** Dolphin for behaviour and timing; CastawayRecomp's TAS test as the model for our end-to-end test.
