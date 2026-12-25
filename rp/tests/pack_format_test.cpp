// Texture packs in the common format of names (pack_format.hpp): the hash against published values, the
// palette's entries in use, and the names.
#include <cstdio>
#include <cstring>

#include "pack_format.hpp"

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) std::fprintf(stderr, "FAIL: %s\n", what), ++failures;
}
uint64_t of(const char* s) { return rp::gx::xxh64(reinterpret_cast<const uint8_t*>(s), std::strlen(s)); }
}  // namespace

int main() {
    using namespace rp::gx;
    check(of("") == 0xEF46DB3751D8E999ull, "XXH64 of nothing");
    check(of("abc") == 0x44BC2CF5AD770999ull, "XXH64 of abc");
    check(of("Nobody inspects the spammish repetition") == 0xFBCEA83C8A378BF1ull, "XXH64 of 39 bytes (the four lanes, words and bytes)");

    const uint8_t c4[] = {0x23, 0x57}, c8[] = {9, 200, 30}, c14[] = {0xC1, 0x00, 0x00, 0x07};
    check(palette_used(8, c4, 2) == std::pair{2u, 7u}, "C4's entries in use");
    check(palette_used(9, c8, 3) == std::pair{9u, 200u}, "C8's");
    check(palette_used(10, c14, 4) == std::pair{7u, 0x100u}, "C14X2's, by their low 14 bits");

    CommonPackName n;
    check(parse_common_pack_name("tex1_64x32_0123456789abcdef_14.png", n) && n.format == 14 && n.width == 64 && n.height == 32 &&
              n.texture == 0x0123456789ABCDEFull, "a plain name");
    check(parse_common_pack_name("tex1_64x32_m_0123456789abcdef_fedcba9876543210_9.png", n) && n.palette == 0xFEDCBA9876543210ull && !n.any_palette,
          "with smaller levels and a palette");
    check(parse_common_pack_name("tex1_8x8_0123456789abcdef_$_8.png", n) && n.any_palette, "any palette");
    check(parse_common_pack_name("tex1_8x8_m_0123456789abcdef_6_arb.png", n) && n.format == 6, "levels of their own");
    for (const char* bad : {"tex1_64x32_m_0123456789abcdef_14_mip1.png", "tex1_64x32_0123456789abcdef_9.png", "tex1_64x32_0123456789abcdef_$_14.png",
                            "tex1_64x_0123456789abcdef_14.png", "tex1_0x32_0123456789abcdef_14.png", "tex1_64x32_0123_14.png", "tex1_64x32.png",
                            "tex1_.png", "d78e48d37721e809_I8_32x16.png", "tex1_64x32_0123456789abcdef_14.dds"})
        check(!parse_common_pack_name(bad, n), bad);
    if (!failures) std::puts("pack format test: passed");
    return failures ? 1 : 0;
}
