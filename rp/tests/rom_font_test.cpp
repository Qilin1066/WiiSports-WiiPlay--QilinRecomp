// The system font made for OSInitFont (rom_font.hpp): the header nw4r's
// RomFont reads, the widths, and the ink in the sheet. With a file name, it
// also writes the sheet as a PGM picture.
#include "rom_font.hpp"

#include <cstdio>
#include <vector>

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++g_failures;
}
uint32_t get16(const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; }
uint32_t get32(const uint8_t* p) { return get16(p) << 16 | get16(p + 2); }
}  // namespace

int main(int argc, char** argv) {
    using namespace rp::rom_font;
    std::vector<uint8_t> buffer(0x20120, 0xCD);  // OS_FONT_SIZE_ANSI, as the game allocates
    write(buffer.data());
    const uint8_t* h = buffer.data();
    check(get16(h + 0x02) == 0x20 && get16(h + 0x04) == 0xFF && get16(h + 0x06) == '?', "characters 0x20 to 0xFF, '?' for the rest");
    check(get16(h + 0x10) == 16 && get16(h + 0x12) == 16, "16x16 cells");
    check(get16(h + 0x08) + get16(h + 0x0A) == 16, "ascent and descent fill the cell");
    const uint32_t width = get16(h + 0x1E), height = get16(h + 0x20);
    check(width == 256 && height == 224 && get16(h + 0x18) == 0, "one 256x224 I4 sheet");
    check(get32(h + 0x24) == kSheetImage && kSheetImage % 32 == 0 && get32(h + 0x14) == width * height / 2, "the sheet's place and size");
    check(buffer[kSize] == 0xCD, "nothing written past kSize");
    const auto texel = [&](uint32_t x, uint32_t y) {
        const uint8_t b = h[kSheetImage + ((y / 8) * (width / 8) + x / 8) * 32 + (y % 8) * 4 + (x % 8) / 2];
        return (x & 1) ? b & 15 : b >> 4;
    };
    const auto ink = [&](uint32_t code) {
        const uint32_t c = cell(code), x0 = c % kColumns * kCellWidth, y0 = c / kColumns * kCellHeight;
        int n = 0;
        for (uint32_t y = 0; y < kCellHeight; ++y)
            for (uint32_t x = 0; x < kCellWidth; ++x) n += texel(x0 + x, y0 + y) != 0;
        return n;
    };
    check(ink(' ') == 0 && h[kWidthTable] == 8, "a space: no ink, 8 wide");
    check(ink('A') > 0 && ink('W') > 0 && ink('g') > 0, "letters have ink");
    check(ink(0xE9) > ink('e'), "an e with an acute: the e and its accent");
    const auto top_ink = [&](uint32_t code) {  // ink in a cell's top two pixel rows
        const uint32_t c = cell(code), x0 = c % kColumns * kCellWidth, y0 = c / kColumns * kCellHeight;
        int n = 0;
        for (uint32_t y = 0; y < 2; ++y)
            for (uint32_t x = 0; x < kCellWidth; ++x) n += texel(x0 + x, y0 + y) != 0;
        return n;
    };
    check(ink(0xDC) != ink('U') && ink(0xC9) != ink('E') && ink(0xD1) != ink('N') && top_ink(0xDC) > 0 && top_ink(0xC9) > 0,
          "accented capitals (U with a diaeresis, E with an acute, N with a tilde) have their accents above");
    const auto same_cell = [&](uint32_t a, uint32_t b) {
        const uint32_t ca = cell(a), cb = cell(b);
        for (uint32_t y = 0; y < kCellHeight; ++y)
            for (uint32_t x = 0; x < kCellWidth; ++x)
                if (texel(ca % kColumns * kCellWidth + x, ca / kColumns * kCellHeight + y) != texel(cb % kColumns * kCellWidth + x, cb / kColumns * kCellHeight + y))
                    return false;
        return true;
    };
    check(!same_cell(0x8A, '?') && !same_cell(0x80, '?') && !same_cell(0xA3, '?') && !same_cell(0x9E, '?') && !same_cell(0xB2, '?') && same_cell(0xB2, '2') && same_cell(0x84, '"'),
          "Windows-1252's S and z with a caron and the signs drawn as their nearest, not as '?'");
    check(cell(0x10) == cell('?') && cell(0x100) == cell('?'), "codes outside the font: the invalid character");
    check(h[kWidthTable + 'i' - 0x20] < h[kWidthTable + 'm' - 0x20], "proportional widths");
    if (argc > 1) {
        if (FILE* f = std::fopen(argv[1], "wb")) {
            std::fprintf(f, "P5 %u %u 255\n", width, height);
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x) std::fputc(int(texel(x, y) * 17), f);
            std::fclose(f);
        }
    }
    return g_failures ? 1 : 0;
}
