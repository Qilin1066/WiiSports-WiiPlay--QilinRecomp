# main.dol: analysis

The three games' `main.dol`s run through every tool: hash, sections, what's linked in, instructions, functions and coverage. Where each library starts and ends, and what happens to it, is in `code-analysis.md`.

## Getting main.dol

The tools read `main.dol` from the game's data partition. Nothing from the games goes into git (`.gitignore` covers it). With Dolphin: right-click the game → **Properties** → **Filesystem** → right-click the disc → **Extract Entire Disc**. That writes `sys/main.dol` (with `sys/boot.bin`, `sys/fst.bin`, `sys/apploader.img`) and the `files/` the runtime reads; `qilin identify <folder> --json` says which game the folder is.

```sh
build/qilin info     path/to/main.dol                  # SHA-256, known build, entry point, sections, BSS (JSON)
build/qilin profile  path/to/main.dol                  # instruction profile of the text sections
build/qilin cfg      path/to/main.dol --json cfg.json  # functions, jump tables, summary
build/qilin coverage path/to/main.dol --list           # every word: code, padding, dead or unknown
build/qilin suspects path/to/main.dol                   # and the rejected starts
```

## The supported builds

All three are the USA release, disc revision 1 (`sys/boot.bin` and `disc/header.bin` both carry revision byte 1). `recomp/src/dol.cpp` knows them by `main.dol`'s SHA-256; the titles are what the launcher's `game.txt` names.

| | Wii Sports | Wii Play | Wii Sports Resort |
|---|---|---|---|
| Disc | `RSPE01` rev 1 ("SPORTS PACK for REVOLUTION") | `RHAE01` rev 1 ("PARTY PACK for REVOLUTION") | `RZTE01` rev 1 ("WSP2 US(P)") |
| `main.dol` SHA-256 | `dd68fe55…a575354` | `ef8a9e30…1d49447` | `95d273a3…c119d8890e` |
| `main.dol` SHA-1 (the decomps' check) | `8bb42297…7b46637` | `0da5e7e5…83569bb9` | — |
| Size | 3,995,168 bytes | 3,544,832 bytes | 7,336,576 bytes |
| Entry point (`__start`) | `0x80006124` | `0x80006124` | `0x80006310` |
| Decompilation of this build | [ogws](https://github.com/kiwi515/ogws) `RSPE01_01` | [Rhae](https://github.com/akiramusic000/Rhae) `RHAE01_01` | none |

The full hashes are in `dol.cpp`; the decomps' symbols and splits are in `third_party/ogws` and `third_party/rhae` (CC0, with the commit they were taken at).

## Sections

From `qilin info`. CodeWarrior's usual layout, as the decomps name it: `.init`, `extab`, `extabindex`, `.text`, `.ctors`, `.dtors`, `.rodata`, `.data`, `.sdata`, `.sdata2` (data6 to data8 hold `.data`, `.sdata` and `.sdata2`), and BSS from the header's range, which spans `.bss`, `.sbss` and `.sbss2` with the small-data sections inside it.

| Slot | Wii Sports | Wii Play | Wii Sports Resort |
|---|---|---|---|
| text0 `.init` | `80004000` + 9,440 | `80004000` + 9,440 | `80004000` + 9,952 |
| data0 `extab` | `800064E0` + 1,856 | `800064E0` + 1,984 | `800066E0` + 1,120 |
| data1 `extabindex` | `80006C20` + 2,752 | `80006CA0` + 2,912 | `80006B40` + 1,664 |
| text1 `.text` | `800076E0` + 3,463,584 | `80007800` + 3,024,064 | `800071C0` + 6,606,304 |
| data2 `.ctors` | `80355080` + 480 | `802E9CC0` + 384 | `80653FA0` + 1,440 |
| data3 `.dtors` | `80355260` + 32 | `802E9E40` + 32 | `80654540` + 32 |
| data4 | `80355280` + 132,352 | `802E9E60` + 132,352 | `80654560` + 4,384 |
| data5 `.rodata` | `80375780` + 123,648 | `8030A380` + 127,328 | `80655680` + 225,984 |
| data6 `.data` | `80393A80` + 226,432 | `803294E0` + 222,272 | `8068C940` + 407,520 |
| data7 `.sdata` | `804BD380` + 5,728 | `8043AAC0` + 3,744 | `806F0120` + 15,584 |
| data8 `.sdata2` | `804BFA20` + 28,608 | `8043CB00` + 20,064 | `806F6080` + 62,336 |
| BSS (header) | `803CAF00` + 1,030,940 | `8035F980` + 925,868 | `806F3E00` + 928,632 |

Wii Sports and Wii Play both carry a 132,352-byte data4 (`.BINARY` in the decomps: data linked into the executable, such as Wii Sports' static sound archive `rp_Static_sound.brsar`).

## What's linked in

The SDK libraries print their build banners into `.rodata`. **Wii Sports and Wii Play link the same SDK builds, byte for byte** (code compared with addresses masked: every SDK function the two share is the same), SDK revision `0x4199_60831`:

| Library | Built | | Library | Built |
|---|---|---|---|---|
| AI, DSP, EXI, GX, NAND, SC, SI, VI | 30 Nov 2006 | | OS, DVD | 24 Apr 2007 |
| AX | 18 Dec 2006 | | WPAD | 17 May 2007 |
| KPAD | 5 Jun 2007 | | NWC24 | 10 May 2007 |
| RFL (Miis) | 9 Jun 2007 | | HBM (HOME Button Menu) | 7 May 2007 (`0x4199_60726`) |

**Wii Sports Resort's SDK is from 2009** (revision `0x4302_145`): AI, AX, DSP, DVD, EXI, GX, NAND, OS, SI, VI 27 Feb 2009; WPAD and KPAD 25 Mar 2009 (with MotionPlus); SC 19 Mar 2009; NCD and NWC24 20 Feb 2009 (NWC24 twice, one "UNOFFICIAL"); HBM 3 Mar 2009 (`0x4201_142`); RFL 10 Nov 2008. Its IOS interface is "RevoEX-2.3" (the 2007 games': "RevoEX-1.0plus2").

Other code (the decomps' source files, and strings): MSL and the PowerPC EABI runtime; MetroTRK, the debugger stub, with the development kit's EXI link (NdevExi2A); **NintendoWare for Revolution** (`nw4r::ut`, `ef`, `math`, `snd`, `g3d`, `lyt`); **EGG** (Nintendo's framework: `EGG::Heap`, `Scene`, the `gfxe` post effects, audio); the **RP engine** both 2007 games share (`RPKernel`, `RPSystem`, `RPGraphics`, `RPAudio`, `RPUtility`: scenes, Mii avatars, layouts, sound, save data); and each game's own code (`RPSports` in Wii Sports; Wii Play's after the engine). Wii Sports Resort has the same parts, newer and larger, in another order (the libraries first, the engine and the game last).

## Instructions

`qilin profile`:

| | Wii Sports | Wii Play | Wii Sports Resort |
|---|---|---|---|
| Words in the text sections | 868,256 | 758,376 | 1,654,064 |
| Distinct instructions | 169 | 167 | 174 |
| `psq_l` / `psq_st` | 6,548 / 5,078 | 3,877 / 3,084 | 26,750 / 19,086 |

The most common are `addi`, `lwz`, `b`, `stw`, `bc`. Wii Sports Resort uses paired singles four times as much per word as Wii Sports. Every instruction of all three is in the lifter's slice (`qilin lift` reports no stubs), and `qilin_difftest` and `qilin_seqtest` cover that slice (`recompiler-core.md`).

## Functions and coverage

`qilin cfg`:

| | Wii Sports | Wii Play | Wii Sports Resort |
|---|---|---|---|
| Functions | 14,172 | 13,120 | 34,218 |
| … called / tail-called only | 8,527 / 379 | 7,810 / 310 | 20,631 / 991 |
| … through `lis`/`addi` / through data only | 553 / 4,664 | 494 / 4,456 | 676 / 11,685 |
| … found in gaps | 48 | 49 | 234 |
| Reachable instructions | 865,972 | 756,116 | 1,643,036 |
| Jump tables (all proven by their bound check) | 213 | 168 | 203 |
| Indirect calls / indirect tail calls | 5,862 / 260 | 6,504 / 297 | 8,811 / 799 |

Against the decomps' function lists: of Wii Sports' 14,122 decomp functions, qilin finds all but 11 starts (functions entered only by falling through from the one before, merged with it, and MetroTRK entries), and finds 61 more (the register save/restore chains' entries, the debugger stub's vectors). 273 functions are 4 bytes shorter than the decomp has them: the `blr` CodeWarrior leaves after a final tail call, which qilin counts as dead code. Wii Play: 9 and 62, the same kinds.

Two switch shapes in these games needed CFG work (`recompiler-core.md`): two switches in one loop of `nw4r::ef::ParticleManager::Calc` (880 words unknown without it), and a bound check scheduled 35 instructions above its `bctr` (Wii Sports, `802FD318`).

**One suspect in each**: MetroTRK's `InitMetroTRK_BBA` reaches its hand-written register restore (`lmw r0`, an invalid form). MetroTRK is dropped. **Rejected starts**: `__init_data`'s two tables and MetroTRK's first exception entry (and in Wii Sports Resort, OS's `__OSDBJump` template and one more word of it).

`qilin coverage`, by word:

| | Code | Padding | Dead | Unknown |
|---|---|---|---|---|
| Wii Sports `.init` (2,360) | 679 | 1,629 | 1 | 51 |
| Wii Sports `.text` (865,896) | 865,293 (99.93%) | 4 | 546 | 53 |
| Wii Play `.init` (2,360) | 679 | 1,629 | 1 | 51 |
| Wii Play `.text` (756,016) | 755,437 (99.92%) | 8 | 518 | 53 |
| Wii Sports Resort `.init` (2,488) | 794 | 1,642 | 1 | 51 |
| Wii Sports Resort `.text` (1,651,576) | 1,642,242 (99.44%) | 8,612 | 668 | 54 |

Wii Sports Resort's padding is its compiler aligning every function to 16 bytes. **The unknown words are all identified, and none of them is lifted code:**

| Where (Sports / Play / Resort) | Words | What |
|---|---|---|
| `80004188` / `80004188` / `80004380` | 12 | The string "Metrowerks Target Resident Kernel for PowerPC" (the debugger stub) |
| `80006420` / `80006420` / `80006624` | 33 | `__init_data`'s ROM copy table |
| `800064B0` / `800064B0` / `800066B4` | 6 | `__init_data`'s BSS table |
| `800C59D8` / `800C5EE8` / `80017B0C` | 53 | MetroTRK's `InitMetroTRK` and `InitMetroTRK_BBA` (dropped) |
| — / — / `80044C70` | 1 | OS's `__OSDBJump` (`bla 0x60`), a template copied to low memory for the debugger |

`qilin coverage` exits with status 3 while any word is unknown, and these keep it there by design: they're data and debugger code, accounted for here rather than hidden by the tool.

## Wii Sports Resort's second program: the MotionPlus movie player

`files/sys/mpls_movie/player.dol` (1,674,752 bytes, SHA-256 `ae64a564…f9fb57`, entry `0x80004050`, text `80006780` + 1,313,120 bytes, 6,266 functions) is a separate program: the Wii MotionPlus introduction movies. Resort starts it with the SDK's `OSExecl("sys/mpls_movie/player.dol", "", "", "ASPECT_RATIO_AUTO", NULL)` (the call at `802378A0`, in `fn_80237764`; `OSExecl` is `80048DF0`), which reboots into the other DOL from the disc. The player has `OSExecl` too, called from `80008F90`. It has:

- the same 2009 SDK as Resort (but WPAD and KPAD built 30 Apr 2010, and an older SC), NW4R, EGG, the HOME Button Menu (`HomeButton2`, its own icon), and a sound archive (`Sound/MotionPlusMovieSound.brsar`): about half its functions are the same code as Resort's;
- a movie decoder of its own (`MOOpen`, `MOGetYUVImage`, `MOGetAudioPacket` …: the movies are `dat/movie1-4_{us,fu,su}.dat`, 5–21 MB each), not THP;
- a small scene framework that loads seven REL modules (`rels/d_s_bootNP.rel`, `d_s_selectNP`, `d_s_stageNP`, `d_profileNP`, `d_roomNP`, `d_cameraNP`, `d_a_sampleNP`: `%s/%sNP.rel`, 0.8–2.5 KB each, relocation format version 3).

Lifting it would take: `qilin` support for a second DOL per game (its own plan, its own `gen` namespace so its functions don't collide with Resort's at the same addresses), REL loading and relocation (lifted ahead of time against the addresses the runtime would place them at, as the RELs are tiny), the movie decoder lifted (it is CPU code) with its file and audio paths on the replaced DVD and AX, and the runtime switching programs on `OSExecl` (a fresh guest memory and boot, keeping the host side). A cheaper choice is to answer the `OSExecl` as if the movie had been watched (the player's only job is the introduction), which needs none of this.
