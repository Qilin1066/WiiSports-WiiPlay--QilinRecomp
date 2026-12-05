// The console's system font (the boot ROM's, OSInitFont), made here from an
// open bitmap font: there is no boot ROM. The RP engine draws its "Now
// Loading" line with it (RPSysTextWriter over nw4r::ut::RomFont).
//
// The font is the SDK's ANSI ROM font format, as OSInitFont leaves it in the
// game's buffer: an OSFontHeader, a width per character, and one I4 sheet of
// 16x16 cells. The glyphs are font8x8 (Daniel Hepper, public domain, from
// the public-domain IBM PC fonts), drawn at twice their size; Latin-1's
// accented letters are their base letter with the accent drawn above.
#pragma once

#include <cstdint>

namespace wiiplay::rom_font {

// The bytes write() fills, from a 32-byte aligned buffer. Smaller than the
// buffer the SDK asks for (OS_FONT_SIZE_ANSI, 0x20120).
inline constexpr uint32_t kSize = 0x120 + 256 * 224 / 2;

// OSFontHeader's fields the readers use (offsets from its start).
inline constexpr uint32_t kFirstChar = 0x20, kLastChar = 0xFF, kInvalChar = '?';
inline constexpr uint32_t kCellWidth = 16, kCellHeight = 16, kColumns = 16;
inline constexpr uint32_t kWidthTable = 0x30, kSheetImage = 0x120;

// The whole font, big-endian, at `buffer` (host memory of the guest buffer).
void write(uint8_t* buffer);

// The cell a character (an ANSI code, Windows-1252) is drawn from: its own,
// or the invalid character's.
uint32_t cell(uint32_t code);

}  // namespace wiiplay::rom_font
