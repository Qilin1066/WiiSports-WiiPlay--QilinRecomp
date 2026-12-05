# The Wii's system side: what the runtime answers for the console

The SDK libraries that talk to the console (OS, threads, DVD, NAND, SC, VI,
WiiConnect24) are replaced by native code in `rp/src`, written once by the
SDK's function names. Each game's addresses come from `rp/src/sdk_symbols.inc`
(one column per game), which `tools/analysis/sdk_symbols.py` writes:

- Wii Sports from the ogws decompilation's symbol map for this exact main.dol
  (github.com/kiwi515/ogws, `config/RSPE01_01`, CC0).
- Wii Play by matching each of Wii Sports' SDK functions against its code with
  relocated fields masked out: the two link byte-for-byte the same SDK builds.
- Wii Sports Resort the same way; its 2009 SDK changed most of the OS, so only
  the functions that didn't change are found there so far. A Resort symbol
  map fills the rest of its column.

Variables the runtime sets (the arenas, the default thread, the main stack)
are read out of the code that uses them (`VARIABLES` in the script).

Guest structures the replacements touch (OSThread 0x318 bytes, OSAlarm,
OSMutex, OSMessageQueue, DVDCommandBlock/DVDFileInfo, NANDFileInfo,
NANDCommandBlock, NANDBanner) have the same layouts in the 2007 SDK as in the
2008 one the runtime was first written for.

## Sound

The games upload AX microcode the DSP HLE (`ax.cpp`) knows: Wii Sports and Wii
Play hash to 0x347112BA, Wii Sports Resort to 0x4CC52064 (Dolphin's hash,
8 KB at `axDspSlave`). Resort's other DSP image (at 0x8068FEA0) is the OS's
128-byte audio boot stub, which the native OSInit doesn't run.

## Miis

RFL reads `/shared2/menu/FaceLib/RFL_DB.dat` from the flash. Its face parts,
`RFL_Res.dat`, come from each game's own disc (`Common/Kokeshi/common.carc`,
the same 0xA7924 bytes in all three), passed to `RFLInitRes`, so RFL never
opens the console's copy. With no database the games offer their guest Miis;
the runtime writes a valid empty one at the first start, as the Wii Menu would
(`mii_db.hpp`). To bring your own Miis, copy an `RFL_DB.dat` (from a Wii's NAND
backup, or Dolphin's `%APPDATA%\Dolphin Emulator\Wii\shared2\menu\FaceLib\`)
into the game's data folder: at the next start it is checked (RFL's CRC),
imported (the database before kept in the save history), and renamed
`RFL_DB.dat.imported`.

## Console settings

SC answers as a USA console's SYSCONF: NTSC 60 Hz, progressive scan on with a
component cable connected (VI says the same), 16:9 or 4:3 and the sound mode
from the settings file, the language from the settings file if the disc has
it, and the Wii Remote's sensor bar position, IR sensitivity (3), speaker
volume (0x58) and rumble (`sc.hpp`).

## HOME Button Menu

Its layouts and sounds are on each disc: `homeBtn_ENG/FRA/SPA.arc` in the
static `local.carc` archives, `HomeButtonSe` and `homeBtnIcon.bti` in the
static `common.carc`.

## WiiConnect24

The games post letters to the Wii Message Board (RPSysNWC24Manager). There is
no board here: each letter is accepted, written to the log and dropped
(`nwc24.cpp`), as a console with room on its board answers.

## Saves

The flash lives in the game's data folder (`qilin/<exe>/nand`); the game's own
files in `/title/00010000/<disc ID's first four letters in hex>/data`, written
safely and with the save history (`nand.cpp`, `save_history.cpp`).
