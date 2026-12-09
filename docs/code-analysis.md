# Code analysis: libraries and the lifted/replaced boundary

Which library every function of the three games belongs to, and whether it is lifted (recompiled with the game), replaced (native at the library's API, `rp/src`) or dropped (never runs). The plans are `data/RSPE01/plan.tsv` (Wii Sports), `data/RHAE01/plan.tsv` (Wii Play) and `data/RZTE01/plan.tsv` (Wii Sports Resort), read by `qilin lift --plan`; the narrowest range holding a function decides it.

## How the libraries are found

`tools/analysis/identify_libraries.py --game sports|play|resort` writes each plan:

```sh
python3 tools/analysis/game_symbols.py --qilin build/qilin --game sports --dol <disc>/sys/main.dol -o symbols-sports.txt [--ref symbols-play.txt=<play disc>/sys/main.dol]
python3 tools/analysis/identify_libraries.py --qilin build/qilin --game sports --dol <disc>/sys/main.dol --plan-out data/RSPE01/plan.tsv
python3 tools/analysis/identify_libraries.py --qilin build/qilin --game resort --dol <disc>/sys/main.dol \
    --ref symbols-sports.txt=<sports>/sys/main.dol symbols-play.txt=<play>/sys/main.dol --plan-out data/RZTE01/plan.tsv --names-out symbols-resort.txt
```

- **Wii Sports and Wii Play** have decompilations of exactly these builds: [ogws](https://github.com/kiwi515/ogws) (`RSPE01_01`) and [Rhae](https://github.com/akiramusic000/Rhae) (`RHAE01_01`), both CC0, their symbols and splits copied into `third_party/ogws` and `third_party/rhae`. A decomp symbol at a function's start names it; the splits (which source file each address range is) give its library. ogws' splits cover all of Wii Sports' text; Rhae's cover the libraries and the engine, and Wii Play's own code (from `801C28DC`) is the game. Each SDK version banner is checked against the library the splits give its function. Functions the decomps haven't named yet take the name of a function of the other game with the same size and code (`game_symbols.py --ref`: addresses, branch targets and memory offsets masked, 16 bytes or longer, one name only).
- **Wii Sports Resort** has no decomp. Its functions are labelled by evidence, then the text is cut into one run per library:
  1. **Code**: the same size and code as a Wii Sports or Wii Play function (2,307 functions; their names and libraries come with it).
  2. **Size sequences** against the Rhythm Heaven Fever decomp (`third_party/rhf`, 2008 SDK) first, then ogws and Rhae, library by library: runs of three equal sizes vote a window into place, `difflib` aligns inside it, each library keeps its largest cluster (3,265 more names; these end in `?` in the list: a guess to confirm by reading the code).
  3. **C++ RTTI** (only 25 classes have it: the HOME Button Menu's), **SDK banners** (`<< RVL_SDK - NCD …`) and **strings that name a library** (`arc.c`, `/shared2/test2/nanderr.log`, `BTA_HH` …).

  A run of three or fewer size or code labels inside another library's labels is dropped as a coincidence, and so is a run of up to eight SDK labels among the engine and the game (small functions that happen to match). Between two labelled functions of different libraries the boundary goes where the unlabelled functions' calls agree best. Wii Sports Resort links the libraries first (runtime, MSL, MetroTRK, then the SDK in nearly Wii Sports' order, the HOME Button Menu, KPAD, NCD, NWC24, VF, RFL) and NW4R, EGG, the RP engine and the game after them: everything from `8010B9E0` is lifted, so the cut between those four only names things, and it is rough (they share inline functions, and only the start of NW4R and EGG has dense evidence).

`.init` is split the same way in all three: the EABI runtime's `memcpy`, `__fill_mem` and `memset` at its start (lifted: the game calls them), MetroTRK's `TRK_memset`/`TRK_memcpy`, vectors and `__TRK_reset` (dropped), and the start-up code (replaced). Narrower exceptions, found by function name in each game (`EXCEPTIONS`), override the library they sit in: OSAlloc and OSArena, and `__init_user`/`__init_cpp`/`exit`, are lifted; MetroTRK's `__TRK_write_console` and `__read_console` (which MSL's console reaches) and GX's `GXLoadPosMtxImm` (native, for pictures between frames) are replaced; Wii Sports Resort's Balance Board dummy (`WBC*`, each `li r3,0; blr`, linked inside WPAD's range) is lifted.

The symbol lists (`ADDRESS SIZE NAME LIBRARY`, every function `qilin cfg` finds; libraries as `RVL/OS`, `MSL`, `Runtime`, `MetroTRK`, `NW4R/g3d`, `EGG/core`, `HBM`, `RFL`, `RP/Kernel`, `Game` …) are derived from the games and stay out of git: `game_symbols.py` writes Wii Sports' and Wii Play's, `identify_libraries.py --names-out` Wii Sports Resort's. Named functions: Wii Sports 7,777 of 14,172, Wii Play 7,409 of 13,120 (the SDK, MSL, NW4R, EGG and HBM nearly all), Wii Sports Resort 5,572 of 34,218.

## Wii Sports and Wii Play

The same layout in both (the SDK builds are the same; each links only the functions it uses). *Functions* and *Words* are Wii Sports / Wii Play.

| Library | Wii Sports | Wii Play | Functions | Words | Plan |
|---|---|---|---|---|---|
| .init: EABI runtime | `80004000`–`80004134` | `80004000`–`80004134` | 3 / 3 | 77 / 77 | lift |
| .init: debugger stub and interrupt vectors | `80004134`–`800060BC` | `80004134`–`800060BC` | 28 / 28 | 386 / 386 | drop |
| .init: OS start-up | `800060BC`–`80006420` | `800060BC`–`80006420` | 9 / 9 | 216 / 216 | replace |
| NW4R | `800076E0`–`800838A8` | `80007800`–`80083528` | 2,236 / 2,231 | 127,048 / 126,752 | lift |
| EGG | `800838A8`–`800B1750` | `80083528`–`800B1BD4` | 851 / 867 | 47,004 / 47,517 | lift |
| Runtime | `800B1750`–`800B2414` | `800B1BD4`–`800B2918` | 56 / 55 | 817 / 849 | lift |
| MSL | `800B2414`–`800C10D4` | `800B2918`–`800C15E4` | 123 / 121 | 15,151 / 15,154 | lift |
| MetroTRK | `800C10D4`–`800C6810` | `800C15E4`–`800C6D20` | 145 / 145 | 5,522 / 5,522 | drop |
| NdevExi2A | `800C6810`–`800C72D0` | `800C6D20`–`800C77E0` | 15 / 15 | 686 / 686 | drop |
| RVL/KPAD | `800C72D0`–`800CA374` | `800C77E0`–`800CA884` | 27 / 27 | 3,113 / 3,113 | lift |
| RVL/PAD | `800CA374`–`800CA3D0` | `800CA884`–`800CA998` | 1 / 2 | 23 / 69 | replace |
| RVL/WPAD | `800CA3D0`–`800D77AC` | `800CA998`–`800D7D74` | 97 / 97 | 13,557 / 13,557 | replace |
| RVL/EUART | `800D77AC`–`800D7B1C` | `800D7D74`–`800D80E4` | 3 / 3 | 220 / 220 | replace |
| RVL/EXI | `800D7B1C`–`800D9870` | `800D80E4`–`800D9E38` | 22 / 22 | 1,877 / 1,877 | replace |
| RVL/FS | `800D9870`–`800DAE80` | `800D9E38`–`800DB448` | 28 / 28 | 1,409 / 1,409 | replace |
| RVL/GX | `800DAE80`–`800E3F78` | `800DB448`–`800E3D00` | 199 / 198 | 9,278 / 8,750 | lift |
| RVL/IPC | `800E3F78`–`800E5DE4` | `800E3D00`–`800E5B6C` | 35 / 35 | 1,947 / 1,947 | replace |
| RVL/MEM | `800E5DE4`–`800E75F8` | `800E5B6C`–`800E7380` | 36 / 36 | 1,541 / 1,541 | lift |
| RVL/MTX | `800E75F8`–`800E8B10` | `800E7380`–`800E8798` | 36 / 33 | 1,350 / 1,286 | lift |
| RVL/NAND | `800E8B10`–`800EBD88` | `800E8798`–`800EBA10` | 71 / 71 | 3,230 / 3,230 | replace |
| RVL/OS | `800EBD88`–`800F7004` | `800EBA10`–`800F69EC` | 234 / 233 | 11,421 / 11,253 | replace |
| RVL/SC | `800F7004`–`800F8FC4` | `800F69EC`–`800F89AC` | 41 / 41 | 2,032 / 2,032 | replace |
| RVL/USB | `800F8FC4`–`800FA064` | `800F89AC`–`800F9A4C` | 13 / 13 | 1,064 / 1,064 | replace |
| RVL/VI | `800FA064`–`800FEA84` | `800F9A4C`–`800FE46C` | 42 / 42 | 4,744 / 4,744 | replace |
| RVL/WUD | `800FEA84`–`8010359C` | `800FE46C`–`80102F84` | 74 / 74 | 4,804 / 4,804 | replace |
| RVL/AI | `8010359C`–`80103AD0` | `80102F84`–`801034B8` | 8 / 8 | 333 / 333 | lift |
| RVL/ARC | `80103AD0`–`80104450` | `801034B8`–`80103E38` | 13 / 13 | 608 / 608 | lift |
| RVL/AX | `80104450`–`801075E8` | `80103E38`–`80106FD0` | 76 / 76 | 3,174 / 3,174 | lift |
| RVL/AXFX | `801075E8`–`8010AA18` | `80106FD0`–`8010A400` | 52 / 52 | 3,340 / 3,340 | lift |
| RVL/BASE | `8010AA18`–`8010AB88` | `8010A400`–`8010A570` | 24 / 24 | 92 / 92 | replace |
| RVL/BTE | `8010AB88`–`80138A18` | `8010A570`–`80138400` | 735 / 735 | 46,986 / 46,986 | replace |
| RVL/DB | `80138A18`–`80138B00` | `80138400`–`801384E8` | 5 / 5 | 58 / 58 | replace |
| RVL/DSP | `80138B00`–`80139620` | `801384E8`–`80139008` | 14 / 14 | 712 / 712 | lift |
| RVL/DVD | `80139620`–`80140554` | `80139008`–`80140178` | 99 / 100 | 7,112 / 7,255 | replace |
| RVL/SI | `80140554`–`8014163C` | `80140178`–`80141284` | 11 / 13 | 1,082 / 1,091 | replace |
| RVL/TPL | `8014163C`–`80141770` | `80141284`–`801413B8` | 2 / 2 | 77 / 77 | lift |
| RVL/WENC | `80141770`–`80141A48` | `801413B8`–`80141690` | 1 / 1 | 182 / 182 | lift |
| RVL/CNT | `80141A48`–`80141BF0` | `80141690`–`80141838` | 5 / 5 | 106 / 106 | lift |
| RVL/ESP | `80141BF0`–`80141D1C` | `80141838`–`80141964` | 2 / 2 | 75 / 75 | replace |
| RVL/NET | `80141D1C`–`80141E08` | `80141964`–`80141A50` | 2 / 2 | 59 / 59 | lift |
| RVL/NWC24 | `80141E08`–`8014AE44` | `80141A50`–`8014AA8C` | 131 / 131 | 9,230 / 9,230 | replace |
| RVL/VF | `8014AE44`–`80167B2C` | `8014AA8C`–`80167774` | 405 / 405 | 29,493 / 29,493 | lift |
| RFL | `80167B2C`–`801774DC` | `80167774`–`80177124` | 204 / 204 | 15,978 / 15,978 | lift |
| HBM | `801774DC`–`80182BAC` | `80177124`–`801827F4` | 132 / 132 | 11,695 / 11,695 | lift |
| RP | `80182BAC`–`80183EE4` | `801827F4`–`80183B1C` | 47 / 48 | 1,230 / 1,226 | lift |
| Game | `80183EE4`–`80183F68` | `80183B1C`–`80183BA0` | 2 / 2 | 33 / 33 | lift |
| RP | `80183F68`–`801A7894` | `80183BA0`–`801A567C` | 848 / 765 | 36,419 / 34,479 | lift |
| NW4R | `801A7894`–`801A8440` | `801A567C`–`801A6228` | 12 / 12 | 747 / 747 | lift |
| RP | `801A8440`–`801CCB70` | `801A6228`–`801C28DC` | 898 / 681 | 37,304 / 29,080 | lift |
| Game | `801CCB70`–`8035507C` | `801C28DC`–`802E9CAC` | 6,019 / 5,259 | 401,615 / 302,134 | lift |

Totals: Wii Sports lifts 748,484 words (86%), replaces 111,179 (13%), drops 6,594; Wii Play 638,495 (84%), 111,209 (15%), 6,594.

## Wii Sports Resort

| Library | Range | Functions | Named | Words | Plan |
|---|---|---|---|---|---|
| .init: EABI runtime | `80004000`–`80004380` | 3 | 1 | 224 | lift |
| .init: debugger stub and interrupt vectors | `80004480`–`800062B4` | 26 | 0 | 365 | drop |
| .init: OS start-up | `800062C0`–`80006624` | 8 | 5 | 205 | replace |
| Runtime | `800071C0`–`80007FF4` | 68 | 25 | 909 | lift |
| MSL | `80007FF4`–`80017118` | 132 | 96 | 15,431 | lift |
| MetroTRK | `80017118`–`8001C1E0` | 138 | 131 | 5,110 | drop |
| NdevExi2A | `8001C1E0`–`8001CCFC` | 16 | 15 | 709 | drop |
| RVL/WPAD | `8001CD00`–`8002DF0C` | 136 | 105 | 17,284 | replace |
| RVL/EXI | `8002DF10`–`80030058` | 25 | 22 | 2,092 | replace |
| RVL/FS | `80030060`–`80031A20` | 30 | 25 | 1,586 | replace |
| RVL/GX | `80031A20`–`8003A820` | 206 | 196 | 8,781 | lift |
| RVL/IPC | `8003A820`–`8003CA0C` | 37 | 29 | 2,124 | replace |
| RVL/MEM | `8003CA10`–`8003E730` | 46 | 35 | 1,814 | lift |
| RVL/MTX | `8003E730`–`8003FE1C` | 39 | 34 | 1,399 | lift |
| RVL/NAND | `8003FE20`–`80043508` | 75 | 61 | 3,382 | replace |
| RVL/OS | `80043510`–`800524AC` | 266 | 245 | 14,933 | replace |
| RVL/SC | `800524B0`–`800548D4` | 50 | 43 | 2,227 | replace |
| RVL/USB | `800548E0`–`80055E2C` | 14 | 14 | 1,338 | replace |
| RVL/VI | `80055E30`–`8005A8DC` | 46 | 43 | 4,707 | replace |
| RVL/WUD | `8005A8E0`–`80060CBC` | 82 | 19 | 6,262 | replace |
| RVL/BTE | `80060CC0`–`80061460` | 12 | 4 | 466 | replace |
| RVL/WUD | `80061460`–`800614C0` | 2 | 2 | 22 | replace |
| RVL/AI | `800614C0`–`80061A6C` | 11 | 11 | 347 | lift |
| RVL/ARC | `80061A70`–`80062458` | 13 | 12 | 619 | lift |
| RVL/AX | `80062460`–`80065830` | 79 | 78 | 3,202 | lift |
| RVL/AXFX | `80065830`–`8006BF94` | 77 | 30 | 6,486 | lift |
| RVL/BASE | `8006BFA0`–`8006C1C0` | 24 | 24 | 92 | replace |
| RVL/BTE | `8006C1C0`–`80099994` | 732 | 711 | 46,425 | replace |
| RVL/DB | `800999A0`–`80099AA0` | 5 | 5 | 58 | replace |
| RVL/DSP | `80099AA0`–`8009A5E8` | 14 | 14 | 708 | lift |
| RVL/DVD | `8009A5F0`–`800A108C` | 91 | 85 | 6,671 | replace |
| RVL/ESP | `800A1090`–`800A3728` | 31 | 31 | 2,429 | replace |
| RVL/DVD | `800A3730`–`800A3738` | 1 | 1 | 2 | replace |
| RVL/SI | `800A3740`–`800A4868` | 11 | 9 | 1,082 | replace |
| RVL/TPL | `800A4870`–`800A49B0` | 2 | 1 | 78 | lift |
| RVL/WENC | `800A49B0`–`800A4C88` | 1 | 1 | 182 | lift |
| RVL/ESP | `800A4C90`–`800A53C0` | 10 | 9 | 441 | replace |
| HBM (with its private nw4hbm copy) | `800A53C0`–`800C8808` | 534 | 490 | 35,302 | lift |
| RVL/KPAD | `800C8810`–`800D0B94` | 113 | 40 | 8,223 | lift |
| RVL/NCD | `800D0BA0`–`800D0FB0` | 3 | 0 | 256 | replace |
| RVL/NWC24 | `800D0FB0`–`800DE540` | 184 | 65 | 13,401 | replace |
| RVL/VF | `800DE540`–`800FECB4` | 434 | 154 | 32,585 | lift |
| RFL | `800FECB4`–`8010B9D4` | 163 | 147 | 13,127 | lift |
| NW4R, EGG, the RP engine and the game | `8010B9E0`–`80653FA0` | 30,228 | 2,504 | 1,380,369 | lift |

Totals: lifts 1,509,786 words (92%), replaces 127,485 (8%), drops 6,184. Where a library is in two pieces (WUD/BTE, DVD, ESP), the pieces are on the same side. The call evidence leaves two boundaries between sides open by one function: NdevExi2A/WPAD at `8001CD00` (dropped or replaced: the same for lifted code, which calls neither) and SI/TPL at `800A4870` (replaced or lifted).

## Checks of the boundary against the code

- **Every privileged instruction is on the replaced or dropped side** in all three games (`identify_libraries.py` checks it: none in lifted code).
- **No unknown word (`qilin coverage`) is in lifted code**: MetroTRK's name string and entries, `__init_data`'s tables and OS's `__OSDBJump` (`dol-analysis.md`).
- **The replacement checker** follows direct calls, tail calls and fall-throughs from lifted code. With `--dol`, it also checks statically identifiable pointers. Pass the output of `qilin coverage --list` with `--coverage` to check the remaining words against the plan and the embedded data ranges in [the DOL analysis](dol-analysis.md).
- **Every discovered function is assigned to lift, replace or drop**. `qilin lift --plan` lifts 100% of the instructions outside replacement and drop ranges with zero stubs. Wii Sports has 12,327 lifted functions, 1,659 in replacement ranges and 186 dropped. Wii Play has 11,272, 1,662 and 186. Wii Sports Resort has 32,190, 1,850 and 178. Replacement ranges cover the SDK hardware libraries. The runtime implements the guest-facing entry points used by lifted code.

## Why each library is lifted, replaced or dropped

The rules are the family's: a library that drives hardware registers or IOS directly is **replaced** at its API; software whose exact behaviour matters more than native speed, reaching the hardware only through a replaced API, is **lifted**; the debugger's code is **dropped**. **GX** is lifted whole and its command stream is the boundary (the runtime decodes the FIFO, as the engines also write it directly); **AI, AX and DSP** are lifted with the DSP emulated at a high level.

Replaced: OS, BASE, DB, DVD, ESP, EXI, FS, IPC, NAND, SC, SI, VI, PAD, WPAD and what's under it (WUD, the Bluetooth stack BTE, USB), and EUART. Lifted: MSL, the EABI runtime, ARC, AXFX, GX, KPAD, MEM, MTX, TPL, NW4R, EGG, the RP engine, the games.

The libraries these games have that Punch-Out!! (the base this runtime was seeded from) didn't, and Punch-Out's they don't:

- **NW4R** (NintendoWare: `ut`, `ef` particles, `math`, `snd` sound, `g3d` models, `lyt` layouts): lifted. It reaches the hardware through GX, AX, DVD and NAND, all handled below it. Its sound player drives AX the way Wwise did in Punch-Out!!, so the AX/DSP emulation is unchanged.
- **EGG** and the **RP engine** (RPKernel, RPSystem, RPGraphics, RPAudio, RPUtility): lifted. Scenes, heaps, post effects (`EGG::gfxe`), save data and Mii avatars, over the SDK.
- **RFL** (Miis): lifted, as in Punch-Out!!, but now central: the players' Miis and the crowds'. Its database is `/shared2/menu/FaceLib/RFL_DB.dat` in NAND, which the replaced NAND serves from the host.
- **The HOME Button Menu** (homebuttonMiniLib with its private nw4hbm; Wii Sports Resort's "HomeButton2"): lifted, as before.
- **NWC24** (WiiConnect24: the games post messages to the Wii Message Board, and read the console's user ID and clock): **replaced**. It is a client of IOS's `/dev/net/kd` services and NAND files under `/shared2/wc24`; answering at its API as a console with WiiConnect24 off is what the games already handle (it is optional on a Wii). Wii Sports and Wii Play call 16 of its functions (open and close the library, build and commit a message, the scheduler and the clock helpers), Wii Sports Resort 30.
- **NCD** (network configuration, Wii Sports Resort only: three functions over `/dev/net/ncd/manage`): **replaced**, offline.
- **VF** (a FAT file system kept in NAND files: Wii Sports' and Wii Play's 405 functions, Resort's 434): **lifted**. It is code over NAND, which is replaced; lifting keeps its on-disk format exactly.
- **CNT** (content files through ESP) and **NET** (two helpers): lifted, pure code over replaced APIs. **WENC** (the Wii Remote speaker's ADPCM encoder): lifted.
- **EUART** (the development kit's USB serial port, where MSL's console output goes): **replaced** by nothing.
- **WPAD with MotionPlus** (Wii Sports Resort): replaced, like all of WPAD, but the replacement now has to deliver MotionPlus (gyroscope) data in WPAD's own formats: the 2009 WPAD reads the extension through `WPADiControlMpls`, `WPADiGetMplsStatus` and `WPADiGetMplsCalibration`, and KPAD's lifted MotionPlus code (`KMPLSRead`, `read_mpls`, `calc_mpls_dir` …, by size) turns those samples into orientation. The Nunchuk (Wii Sports Boxing) and the pointer (IR) are needed in all three.
- **Not here**: Audiokinetic Wwise and its plug-in, THP (the 2007 games have no movies; Resort's movies are in its second program, `dol-analysis.md`), and a real Balance Board library (Resort links WBC's dummy, lifted).

## The runtime's replacements in these games

`tools/analysis/replacement_map.py --game … --symbols … --cfg … --dol … --base-dol <Punch-Out!! main.dol> --base-cfg …` lists, for each replacement `rp/src` registers (by Punch-Out!!'s address), the function of the same name in the game (or the same code), and whether the game's code is the same as Punch-Out!!'s (`same`: the same instructions with addresses masked; `layout`: the same instructions with other memory offsets; `differs`); then the replaced functions the game's lifted code calls that no entry covers. The output is derived from the games and stays out of git.
