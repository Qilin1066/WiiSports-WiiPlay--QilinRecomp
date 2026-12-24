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

**At lift time, by their shape.** The table is the supported builds'; any
build is matched again when it is lifted (`recomp/src/sdk_match.hpp`), so
another revision or region gets its own addresses.
`tools/analysis/sdk_fingerprints.py` turns the table into shapes
(`recomp/src/sdk_fingerprints.inc`): for each function of each supported
build, its length and a 64-bit hash of its code with the same fields masked
out, and for one whose shape isn't unique (a one-instruction stub, a function
linked twice), its distance from the nearest unique ones before and after it;
lengths, hashes and distances only, no code. `qilin lift` (and `qilin sdk
<main.dol>`, which prints the result) finds each in the main.dol by them, the
game's own builds' first: a shape found exactly once is that function; one
next to a found function is checked where the distance says; the variables
come from the functions that use them, as above. A supported build (by
SHA-256) must come out exactly as the table says; a described one (by SHA-1:
Wii Sports revision 0, from ogws `config/RSPE01_00`) must agree with its map
wherever the map names the function; any other build of the game is taken
unchecked. Lifting stops naming every function and variable the game needs
that wasn't found. On the three USA discs the lift's table is the committed
one, every row of every column (the `qilin_sdk_match_<game>` tests, with a
disc configured); Wii Sports' shapes alone find 243 of Wii Play's 245, and
Wii Play's 243 of Wii Sports' 244, every one where the table has it.

Guest structures the replacements touch (OSThread 0x318 bytes, OSAlarm,
OSMutex, OSMessageQueue, DVDCommandBlock/DVDFileInfo, NANDFileInfo,
NANDCommandBlock, NANDBanner) have the same layouts in the 2007 SDK as in the
2008 one the runtime was first written for.

## Sound

The games upload AX microcode the native mixer (`ax.cpp`) knows: Wii Sports and
Wii Play hash to 0x347112BA, Wii Sports Resort to 0x4CC52064 (the hash emulators
name microcode by, of the 8 KB at `axDspSlave`). Resort's other DSP image (at 0x8068FEA0) is the OS's
128-byte audio boot stub, which the native OSInit doesn't run.

## Miis

RFL reads `/shared2/menu/FaceLib/RFL_DB.dat` from the flash. Its face parts,
`RFL_Res.dat`, come from each game's own disc (`Common/Kokeshi/common.carc`,
the same 0xA7924 bytes in all three), passed to `RFLInitRes`, so RFL never
opens the console's copy.

One database serves all three games, as on a Wii: `qilin/miis/database/RFL_DB.dat`
beside the games' data folders (`<RP_SAVE_DIR>/miis` when that is set), copied
into the game's flash at each start (`mii_db.hpp`). The first start makes it
with eight starter Miis (originals, the same on every install), so nobody has
to bring Miis; a database left with none gets them back at the next start.
The games themselves change only its hidden part (Miis met on other players'
Wii Remotes): when RFL writes the file, that part is copied back to the shared
one, whose Miis stay as they are.

What the games keep per Mii: each save holds 100 player records, one per
database slot, tagged with the Mii's create ID (`RPSysPlayer`, the ogws
decompilation). Wii Sports keeps skill levels and their history, play counts,
training medals and best scores, handedness and the fitness test's history;
Wii Play each game's medal and five best scores. Guest Miis get records for
the session only. A Mii keeps its records while it keeps its slot and create
ID, so editing keeps them and deleting ends them.

The settings menu's Miis page (F1, `mii_editor.cpp`) is a Mii maker: it
lists the Miis; makes (a random face, as RFL's own random faces are made),
copies, deletes and gives a new face; and edits the name, creator, gender,
birthday, favourite colour, height, weight and every face part by number within
the ranges RFL accepts, saying whether the games take the Mii (the checks of
`RFLiGetCharData` and `RFLiCheckValidInfo`, the same instructions in all three
games). Saved changes reach a game the next time it starts: RFL reads the
database once, at start. Each save keeps the one before in
`qilin/miis/save-backups`.

To bring your own Miis, put an `RFL_DB.dat` (from a Wii's NAND backup, or
Dolphin's `%APPDATA%\Dolphin Emulator\Wii\shared2\menu\FaceLib\`) in
`qilin/miis` or the game's data folder: at the next start (or with Import now
on the Miis page) it is checked (RFL's CRC), replaces the shared Miis (the ones
before kept in the save history), and is renamed `RFL_DB.dat.imported`. Export
writes `qilin/miis/export/RFL_DB.dat`, a whole database a Wii or Dolphin takes.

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

## The system font

The console's boot ROM holds a font (OSInitFont); the RP engine loads it into
nw4r's RomFont at start-up and writes its "Now Loading" line with it
(RPSysSystem::loadFrameWork, through RPSysTextWriter). There is no boot ROM
here: OSInitFont fills the game's buffer with a font in the ROM's ANSI format
(an OSFontHeader, a width per character, one I4 sheet of 16x16 cells), made at
start-up from font8x8 (Daniel Hepper, public domain), drawn at twice its size
and spaced proportionally; Latin-1's accented small letters carry their accent
(`rom_font.hpp`). OSGetFontTexture and OSGetFontWidth answer from it.

## Wii Sports Resort's MotionPlus movie

Resort hands the console over to a second program on the disc,
`files/sys/mpls_movie/player.dol`, with `OSExecl`: the MotionPlus introduction
movie, which marks SYSCONF's `MPLS.MOVIE` and starts the game again. The movie
isn't lifted: `OSExecl` (`exec.cpp`) marks the setting (kept as
`mpls_movie_seen` in the data folder, `sc.hpp`) and starts the program again,
as the console does when the movie ends.

## WiiConnect24

The games post letters to the Wii Message Board (RPSysNWC24Manager). There is
no board here: each letter is accepted, written to the log and dropped
(`nwc24.cpp`), as a console with room on its board answers.

## Saves

The flash lives in the game's data folder (`qilin/<exe>/nand`); the game's own
files in `/title/00010000/<disc ID's first four letters in hex>/data`, written
safely and with the save history (`nand.cpp`, `save_history.cpp`).
