// Textures from guest memory (texture.hpp).
//
// The formats, tiling and colour expansions are the hardware's, as YAGCD
// and Dolphin's TextureDecoder_Generic.cpp document them: 8x8, 8x4 or 4x4
// tiles of 32 bytes (RGBA8: 64, in two halves, AR then GB); 4-bit, 8-bit
// and 14-bit indices into a palette in TMEM; CMPR as 2x2 DXT1-like blocks
// with the console's own blends.
#include "texture.hpp"
#include "pack_format.hpp"
#include "recorder.hpp"

#include <algorithm>
#include <array>
#include <new>
#include <atomic>
#include <bit>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

#include "priority.hpp"
#include "qilin/host/image.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/memory_fault.hpp"
#include "qilin/rt/system.hpp"
#include "qilin/rt/needed_thread.hpp"

namespace rp::gx {
namespace rt = qilin::rt;

namespace {

uint8_t g_tmem[1024 * 1024];  // TMEM: palettes live here (offsets in 512-byte units)

constexpr uint8_t c3(unsigned v) { return static_cast<uint8_t>((v << 5) | (v << 2) | (v >> 1)); }
constexpr uint8_t c4(unsigned v) { return static_cast<uint8_t>(v * 17); }
constexpr uint8_t c5(unsigned v) { return static_cast<uint8_t>((v << 3) | (v >> 2)); }
constexpr uint8_t c6(unsigned v) { return static_cast<uint8_t>((v << 2) | (v >> 4)); }

void put(uint8_t* p, unsigned r, unsigned g, unsigned b, unsigned a) {
    p[0] = static_cast<uint8_t>(r);
    p[1] = static_cast<uint8_t>(g);
    p[2] = static_cast<uint8_t>(b);
    p[3] = static_cast<uint8_t>(a);
}
void rgb565(uint8_t* p, uint16_t v) { put(p, c5(v >> 11), c6((v >> 5) & 63), c5(v & 31), 255); }
void rgb5a3(uint8_t* p, uint16_t v) {
    if (v & 0x8000) put(p, c5((v >> 10) & 31), c5((v >> 5) & 31), c5(v & 31), 255);
    else put(p, c4((v >> 8) & 15), c4((v >> 4) & 15), c4(v & 15), c3((v >> 12) & 7));
}
void ia8(uint8_t* p, uint8_t a, uint8_t i) { put(p, i, i, i, a); }
void palette(uint8_t* p, const uint8_t* tlut, unsigned index, unsigned format) {
    const uint8_t* e = tlut + 2 * index;
    const uint16_t v = static_cast<uint16_t>((e[0] << 8) | e[1]);
    switch (format) {
        case 0: ia8(p, e[0], e[1]); break;
        case 1: rgb565(p, v); break;
        default: rgb5a3(p, v); break;
    }
}

// Expand the TLUT once, then write RGBA pixels with a single indexed copy.
// A clipped tile still advances by the full encoded row width.
template<bool FourBit>
void decode_indexed(const uint8_t* src, uint32_t w, uint32_t h, const uint8_t* tlut,
                    unsigned tf, uint8_t* out) {
    constexpr unsigned kEntries = FourBit ? 16 : 256;
    constexpr unsigned kTileHeight = FourBit ? 8 : 4;
    constexpr unsigned kSourcePitch = FourBit ? 4 : 8;
    uint8_t rgba[kEntries][4];
    for (unsigned i = 0; i < kEntries; ++i) palette(rgba[i], tlut, i, tf);

    uint8_t pairs[FourBit ? 256 : 1][8];
    const bool pair_table = FourBit && uint64_t(w) * h >= 1024;
    if constexpr (FourBit) {
        if (pair_table) {
            for (unsigned i = 0; i < 256; ++i) {
                std::memcpy(pairs[i], rgba[i >> 4], 4);
                std::memcpy(pairs[i] + 4, rgba[i & 15], 4);
            }
        }
    }
    const size_t pitch = size_t(w) * 4;
    for (uint32_t y0 = 0; y0 < h; y0 += kTileHeight) {
        const unsigned rows = std::min(h - y0, kTileHeight);
        for (uint32_t x0 = 0; x0 < w; x0 += 8, src += 32) {
            const unsigned columns = std::min(w - x0, 8u);
            for (unsigned y = 0; y < rows; ++y) {
                const uint8_t* row = src + y * kSourcePitch;
                uint8_t* dst = out + (size_t(y0) + y) * pitch + size_t(x0) * 4;
                if constexpr (FourBit) {
                    if (pair_table && columns == 8) {
                        std::memcpy(dst, pairs[row[0]], 8);
                        std::memcpy(dst + 8, pairs[row[1]], 8);
                        std::memcpy(dst + 16, pairs[row[2]], 8);
                        std::memcpy(dst + 24, pairs[row[3]], 8);
                        continue;
                    }
                    unsigned x = 0;
                    for (; x + 1 < columns; x += 2) {
                        const uint8_t pair = row[x / 2];
                        std::memcpy(dst + x * 4, rgba[pair >> 4], 4);
                        std::memcpy(dst + x * 4 + 4, rgba[pair & 15], 4);
                    }
                    if (x < columns) std::memcpy(dst + x * 4, rgba[row[x / 2] >> 4], 4);
                } else {
                    if (columns == 8) {
                        for (unsigned x = 0; x < 8; ++x) std::memcpy(dst + x * 4, rgba[row[x]], 4);
                    } else {
                        for (unsigned x = 0; x < columns; ++x) std::memcpy(dst + x * 4, rgba[row[x]], 4);
                    }
                }
            }
        }
    }
}

// C14X2 can address 16,384 entries, so convert only the colors actually read.
template<unsigned Format>
void decode_c14(const uint8_t* src, uint32_t w, uint32_t h, const uint8_t* tlut, uint8_t* out) {
    const size_t pitch = size_t(w) * 4;
    const auto write = [&](uint8_t* dst, const uint8_t* index) {
        const uint8_t* e = tlut + 2 * (((index[0] & 63) << 8) | index[1]);
        if constexpr (Format == 0) ia8(dst, e[0], e[1]);
        else if constexpr (Format == 1) rgb565(dst, uint16_t((e[0] << 8) | e[1]));
        else rgb5a3(dst, uint16_t((e[0] << 8) | e[1]));
    };
    for (uint32_t y0 = 0; y0 < h; y0 += 4) {
        const unsigned rows = std::min(h - y0, 4u);
        for (uint32_t x0 = 0; x0 < w; x0 += 4, src += 32) {
            const unsigned columns = std::min(w - x0, 4u);
            for (unsigned y = 0; y < rows; ++y) {
                const uint8_t* row = src + y * 8;
                uint8_t* dst = out + (size_t(y0) + y) * pitch + size_t(x0) * 4;
                if (columns == 4) {
                    for (unsigned x = 0; x < 4; ++x) write(dst + x * 4, row + x * 2);
                } else {
                    for (unsigned x = 0; x < columns; ++x) write(dst + x * 4, row + x * 2);
                }
            }
        }
    }
}

void decode_cmpr(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* out) {
    static_assert(std::endian::native == std::endian::little);
    constexpr uint32_t kAlpha = 0xFF000000u;
    const size_t pitch = size_t(w) * 4;
    // Each encoded byte contributes disjoint bits, including in the green channel.
    static constexpr auto expansion = [] {
        std::array<std::array<uint32_t, 256>, 2> table{};
        const auto expand = [](unsigned v) {
            return uint32_t(c5(v >> 11)) | (uint32_t(c6((v >> 5) & 63)) << 8) | (uint32_t(c5(v & 31)) << 16);
        };
        for (unsigned i = 0; i < 256; ++i) {
            table[0][i] = expand(i);
            table[1][i] = expand(i << 8);
        }
        return table;
    }();
    // Red and blue have room for their weighted sums in independent lanes.
    const auto mix = [](uint32_t a, uint32_t b, unsigned wa, unsigned wb, unsigned shift) {
        constexpr uint32_t kRB = 0x00FF00FFu, kG = 0x0000FF00u;
        const uint32_t rb = ((a & kRB) * wa + (b & kRB) * wb) >> shift;
        const uint32_t g = ((a & kG) * wa + (b & kG) * wb) >> shift;
        return (rb & kRB) | (g & kG);
    };
    const auto decode_block = [&]<bool Full>(const uint8_t* block, uint8_t* dst, unsigned rows, unsigned columns) {
        const unsigned v0 = (block[0] << 8) | block[1], v1 = (block[2] << 8) | block[3];
        const uint32_t a = expansion[1][block[0]] | expansion[0][block[1]],
                       c = expansion[1][block[2]] | expansion[0][block[3]];
        uint32_t colors[4] = {a | kAlpha, c | kAlpha, 0, 0};
        if (v0 > v1) {
            colors[2] = mix(a, c, 5, 3, 3) | kAlpha;
            colors[3] = mix(a, c, 3, 5, 3) | kAlpha;
        } else {
            colors[3] = mix(a, c, 1, 1, 1);  // transparent, with the same RGB as index 2
            colors[2] = colors[3] | kAlpha;
        }
        if constexpr (Full) rows = columns = 4;
        for (unsigned y = 0; y < rows; ++y) {
            uint8_t* row_dst = dst + y * pitch;
            const unsigned indices = block[4 + y];
            if (columns == 4) {
                const uint32_t row[] = {colors[indices >> 6], colors[(indices >> 4) & 3],
                                        colors[(indices >> 2) & 3], colors[indices & 3]};
                std::memcpy(row_dst, row, sizeof row);
            } else {
                for (unsigned x = 0; x < columns; ++x)
                    std::memcpy(row_dst + x * 4, &colors[(indices >> (6 - 2 * x)) & 3], 4);
            }
        }
    };
    for (uint32_t ty = 0; ty < h; ty += 8) {
        for (uint32_t tx = 0; tx < w; tx += 8, src += 32) {
            uint8_t* dst = out + size_t(ty) * pitch + size_t(tx) * 4;
            if (w - tx >= 8 && h - ty >= 8) {
                decode_block.operator()<true>(src, dst, 4, 4);
                decode_block.operator()<true>(src + 8, dst + 16, 4, 4);
                decode_block.operator()<true>(src + 16, dst + 4 * pitch, 4, 4);
                decode_block.operator()<true>(src + 24, dst + 4 * pitch + 16, 4, 4);
            } else {
                for (unsigned b = 0; b < 4; ++b) {
                    const uint32_t bx = tx + (b & 1) * 4, by = ty + (b >> 1) * 4;
                    if (bx >= w || by >= h) continue;
                    decode_block.operator()<false>(src + b * 8, out + size_t(by) * pitch + size_t(bx) * 4,
                                                   std::min(h - by, 4u), std::min(w - bx, 4u));
                }
            }
        }
    }
}

// A full RGBA8 tile stores the AR and GB byte pairs in separate planes.
// Interleave them in four-pixel rows, matching the host RGBA byte order.
void decode_rgba8_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
#if defined(__x86_64__) || defined(_M_X64)
    for (unsigned y = 0; y < 4; y += 2) {
        const __m128i ar = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * 8));
        const __m128i gb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 32 + y * 8));
        const __m128i rg = _mm_or_si128(_mm_srli_epi16(ar, 8), _mm_slli_epi16(gb, 8));
        const __m128i ba = _mm_or_si128(_mm_srli_epi16(gb, 8), _mm_slli_epi16(ar, 8));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch), _mm_unpacklo_epi16(rg, ba));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + (y + 1) * pitch), _mm_unpackhi_epi16(rg, ba));
    }
#elif defined(__aarch64__) || defined(_M_ARM64)
    static constexpr uint8_t kOrder[] = {1, 8, 9, 0, 3, 10, 11, 2, 5, 12, 13, 4, 7, 14, 15, 6};
    const uint8x16_t order = vld1q_u8(kOrder);
    for (unsigned y = 0; y < 4; ++y) {
        const uint8x16_t planes = vcombine_u8(vld1_u8(src + y * 8), vld1_u8(src + 32 + y * 8));
        vst1q_u8(dst + y * pitch, vqtbl1q_u8(planes, order));
    }
#else
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 4; ++x) {
            const unsigned i = y * 8 + x * 2;
            put(dst + y * pitch + x * 4, src[i + 1], src[32 + i], src[33 + i], src[i]);
        }
    }
#endif
}

#if defined(__x86_64__) || defined(_M_X64)
// Decode full I4, I8, IA4 and IA8 tiles into RGBA8.
template<unsigned Format>
void decode_intensity_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    const __m128i nibble = _mm_set1_epi8(15);
    const auto expand = [](__m128i x) { return _mm_or_si128(x, _mm_slli_epi16(x, 4)); };
    if constexpr (Format == 3) {
        // IA8 has alpha followed by intensity. Both output pairs are formed
        // directly from the words, with the second pair swapping the bytes.
        for (unsigned y = 0; y < 4; ++y) {
            const __m128i packed = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + y * 8));
            const __m128i i = _mm_srli_epi16(packed, 8);
            const __m128i ii = _mm_or_si128(i, _mm_slli_epi16(i, 8));
            const __m128i ia = _mm_or_si128(i, _mm_slli_epi16(packed, 8));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch), _mm_unpacklo_epi16(ii, ia));
        }
    } else {
        constexpr unsigned rows = Format == 0 ? 8 : 4;
        for (unsigned y = 0; y < rows; ++y) {
            __m128i i, a;
            if constexpr (Format == 0) {
                int32_t bytes;
                std::memcpy(&bytes, src + y * 4, sizeof bytes);
                const __m128i nibbles = _mm_cvtsi32_si128(bytes);
                const __m128i hi = _mm_and_si128(_mm_srli_epi16(nibbles, 4), nibble);
                const __m128i lo = _mm_and_si128(nibbles, nibble);
                i = a = expand(_mm_unpacklo_epi8(hi, lo));
            } else {
                const __m128i bytes = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + y * 8));
                if constexpr (Format == 2) {
                    i = expand(_mm_and_si128(bytes, nibble));
                    a = expand(_mm_and_si128(_mm_srli_epi16(bytes, 4), nibble));
                } else {
                    i = a = bytes;
                }
            }
            const __m128i rg = _mm_unpacklo_epi8(i, i);
            const __m128i ba = _mm_unpacklo_epi8(i, a);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch), _mm_unpacklo_epi16(rg, ba));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch + 16), _mm_unpackhi_epi16(rg, ba));
        }
    }
}

// Decode eight big-endian RGB565 or RGB5A3 texels into two RGBA8 rows.
template<bool HasAlpha>
void decode_rgb16_tile(const uint8_t* src, uint8_t* dst, size_t pitch) {
    const auto expand5 = [](__m128i v) {
        v = _mm_and_si128(v, _mm_set1_epi16(31));
        return _mm_or_si128(_mm_slli_epi16(v, 3), _mm_srli_epi16(v, 2));
    };
    const auto expand4 = [](__m128i v) {
        return _mm_mullo_epi16(_mm_and_si128(v, _mm_set1_epi16(15)), _mm_set1_epi16(17));
    };
    const auto pair = [](__m128i low, __m128i high) { return _mm_or_si128(low, _mm_slli_epi16(high, 8)); };
    const auto select = [](__m128i mask, __m128i a, __m128i b) {
        return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b));
    };
    const __m128i opaque = _mm_set1_epi16(255);
    for (unsigned y = 0; y < 4; y += 2) {
        const __m128i raw = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + y * 8));
        const __m128i v = _mm_or_si128(_mm_slli_epi16(raw, 8), _mm_srli_epi16(raw, 8));
        __m128i rg, ba;
        if constexpr (HasAlpha) {
            const __m128i rgb555 = _mm_srai_epi16(v, 15);
            const __m128i a3 = _mm_and_si128(_mm_srli_epi16(v, 12), _mm_set1_epi16(7));
            const __m128i alpha = _mm_or_si128(_mm_mullo_epi16(a3, _mm_set1_epi16(36)), _mm_srli_epi16(a3, 1));
            const __m128i rg5 = _mm_or_si128(_mm_and_si128(_mm_srli_epi16(v, 10), _mm_set1_epi16(31)),
                                             _mm_and_si128(_mm_slli_epi16(v, 3), _mm_set1_epi16(0x1F00)));
            const __m128i rg4 = _mm_or_si128(_mm_and_si128(_mm_srli_epi16(v, 8), _mm_set1_epi16(15)),
                                             _mm_and_si128(_mm_slli_epi16(v, 4), _mm_set1_epi16(0x0F00)));
            rg = select(rgb555, _mm_or_si128(_mm_slli_epi16(rg5, 3),
                                            _mm_and_si128(_mm_srli_epi16(rg5, 2), _mm_set1_epi16(0x0707))),
                        _mm_mullo_epi16(rg4, _mm_set1_epi16(17)));
            ba = select(rgb555, pair(expand5(v), opaque), pair(expand4(v), alpha));
        } else {
            const __m128i g6 = _mm_and_si128(_mm_srli_epi16(v, 5), _mm_set1_epi16(63));
            const __m128i green = _mm_or_si128(_mm_slli_epi16(g6, 2), _mm_srli_epi16(g6, 4));
            rg = pair(expand5(_mm_srli_epi16(v, 11)), green);
            ba = pair(expand5(v), opaque);
        }
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + y * pitch), _mm_unpacklo_epi16(rg, ba));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + (y + 1) * pitch), _mm_unpackhi_epi16(rg, ba));
    }
}
#endif

template<unsigned Format>
void decode_rgb_tiles(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* out) {
    if (w == 0 || h == 0) return;
    constexpr unsigned tile_bytes = Format == 6 ? 64 : 32;
    const size_t pitch = size_t(w) * 4;
    const unsigned full_columns = w / 4;
    const unsigned tail = w % 4;
    const auto clipped = [&](uint8_t* dst, unsigned cols, unsigned rows) {
        for (unsigned y = 0; y < rows; ++y) {
            for (unsigned x = 0; x < cols; ++x) {
                const unsigned i = y * 8 + x * 2;
                uint8_t* pixel = dst + y * pitch + x * 4;
                if constexpr (Format == 6) put(pixel, src[i + 1], src[32 + i], src[33 + i], src[i]);
                else if constexpr (Format == 4) rgb565(pixel, uint16_t((src[i] << 8) | src[i + 1]));
                else rgb5a3(pixel, uint16_t((src[i] << 8) | src[i + 1]));
            }
        }
        src += tile_bytes;
    };
    while (h >= 4) {
        uint8_t* dst = out;
        for (unsigned x = 0; x < full_columns; ++x, dst += 16) {
            if constexpr (Format == 6) {
                decode_rgba8_tile(src, dst, pitch);
                src += tile_bytes;
            }
#if defined(__x86_64__) || defined(_M_X64)
            else {
                decode_rgb16_tile<Format == 5>(src, dst, pitch);
                src += tile_bytes;
            }
#else
            else clipped(dst, 4, 4);
#endif
        }
        if (tail) clipped(dst, tail, 4);
        out += pitch * 4;
        h -= 4;
    }
    if (h) {
        for (unsigned x = 0; x < full_columns; ++x, out += 16) clipped(out, 4, h);
        if (tail) clipped(out, tail, h);
    }
}

template<unsigned Format>
void decode_intensity_tiles(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* out) {
    if (!w || !h) return;
    constexpr unsigned columns = Format == 3 ? 4 : 8;
    constexpr unsigned rows = Format == 0 ? 8 : 4;
    const size_t pitch = size_t(w) * 4;
    const unsigned full_columns = w / columns, tail = w % columns;
    const auto clipped = [&](uint8_t* dst, unsigned nx, unsigned ny) {
        for (unsigned y = 0; y < ny; ++y) {
            for (unsigned x = 0; x < nx; ++x) {
                const unsigned i = y * columns + x;
                uint8_t* pixel = dst + y * pitch + x * 4;
                if constexpr (Format == 0) {
                    const unsigned shift = (1 - (x & 1)) * 4;
                    const uint8_t v = c4((src[i / 2] >> shift) & 15);
                    put(pixel, v, v, v, v);
                } else if constexpr (Format == 1) {
                    const uint8_t v = src[i];
                    put(pixel, v, v, v, v);
                } else if constexpr (Format == 2) {
                    const uint8_t v = c4(src[i] & 15);
                    put(pixel, v, v, v, c4(src[i] >> 4));
                } else {
                    ia8(pixel, src[2 * i], src[2 * i + 1]);
                }
            }
        }
        src += 32;
    };
    while (h >= rows) {
        uint8_t* dst = out;
        for (unsigned x = 0; x < full_columns; ++x, dst += columns * 4) {
#if defined(__x86_64__) || defined(_M_X64)
            decode_intensity_tile<Format>(src, dst, pitch);
            src += 32;
#else
            clipped(dst, columns, rows);
#endif
        }
        if (tail) clipped(dst, tail, rows);
        out += pitch * rows;
        h -= rows;
    }
    if (h) {
        for (unsigned x = 0; x < full_columns; ++x, out += columns * 4) clipped(out, columns, h);
        if (tail) clipped(out, tail, h);
    }
}

struct Layout {
    unsigned bw, bh, block;  // tile size in pixels, bytes per tile
};
Layout layout(unsigned format) {
    switch (format) {
        case 0: case 8: case 14: return {8, 8, 32};  // I4, C4, CMPR
        case 1: case 2: case 9: return {8, 4, 32};   // I8, IA4, C8
        case 6: return {4, 4, 64};                   // RGBA8
        default: return {4, 4, 32};                  // IA8, RGB565, RGB5A3, C14X2
    }
}

}  // namespace

uint32_t texture_bytes(unsigned format, uint32_t w, uint32_t h) {
    const Layout l = layout(format);
    // GX tiles are 4 or 8 texels across each axis, with 32 or 64 bytes per tile.
    const uint32_t tiles_x = (w + l.bw - 1) >> (2u + (l.bw == 8));
    const uint32_t tiles_y = (h + l.bh - 1) >> (2u + (l.bh == 8));
    return (tiles_x * tiles_y) << (5u + (l.block == 64));
}

void decode_texture(unsigned format, const uint8_t* src, uint32_t w, uint32_t h, const uint8_t* tlut, unsigned tf,
                    uint8_t* out) {
    if (format == 14) return decode_cmpr(src, w, h, out);
    if (format == 4) return decode_rgb_tiles<4>(src, w, h, out);
    if (format == 5) return decode_rgb_tiles<5>(src, w, h, out);
    if (format == 6) return decode_rgb_tiles<6>(src, w, h, out);
    if (format == 0) return decode_intensity_tiles<0>(src, w, h, out);
    if (format == 1) return decode_intensity_tiles<1>(src, w, h, out);
    if (format == 2) return decode_intensity_tiles<2>(src, w, h, out);
    if (format == 3) return decode_intensity_tiles<3>(src, w, h, out);
    // Small mips can decode directly without paying to expand a whole palette.
    const uint64_t pixels = uint64_t(w) * h;
    if (format == 8 && pixels >= 64) return decode_indexed<true>(src, w, h, tlut, tf, out);
    if (format == 9 && pixels >= 1024) return decode_indexed<false>(src, w, h, tlut, tf, out);
    if (format == 10) {
        switch (tf) {
            case 0: return decode_c14<0>(src, w, h, tlut, out);
            case 1: return decode_c14<1>(src, w, h, tlut, out);
            default: return decode_c14<2>(src, w, h, tlut, out);
        }
    }
    const Layout l = layout(format);
    const uint32_t tiles_x = (w + l.bw - 1) / l.bw, tiles_y = (h + l.bh - 1) / l.bh;
    const auto px = [&](uint32_t x, uint32_t y) -> uint8_t* {
        static uint8_t sink[4];
        return (x < w && y < h) ? out + (size_t(y) * w + x) * 4 : sink;
    };
    for (uint32_t ty = 0; ty < tiles_y; ++ty)
        for (uint32_t tx = 0; tx < tiles_x; ++tx, src += l.block) {
            const uint32_t x0 = tx * l.bw, y0 = ty * l.bh;
            switch (format) {
                case 8:  // C4
                    for (unsigned i = 0; i < 64; ++i) palette(px(x0 + i % 8, y0 + i / 8), tlut, (src[i / 2] >> ((i & 1) ? 0 : 4)) & 15, tf);
                    break;
                case 9:  // C8
                    for (unsigned i = 0; i < 32; ++i) palette(px(x0 + i % 8, y0 + i / 8), tlut, src[i], tf);
                    break;
                default: rt::fatal(nullptr, "texture format %u: not a GX texture format", format);
            }
        }
}

// ---- texture memory watched for writes (texture.hpp's PageWatch; Billy Hatcher's)
//
// The fault handler finds the watch a faulting address is in among those started (a fixed table,
// read without locks: a handler may not allocate or block). For a write to a protected page it
// marks the page written, then makes it writable, both under the watch's spin lock, and the write
// is retried. Marking first means no write can land unseen: a write that doesn't fault comes after
// the mark. protect() takes the same lock, so a page is never protected between the two steps.
// The whole run of pages one protect() call protected (a texture) goes with its first fault, each
// page marked: a texture the CPU rewrites takes one fault, not one a page, and is made again as it
// would be for any one of them.
namespace {
constexpr unsigned kWatches = 4;
std::atomic<PageWatch*> g_watches[kWatches];

// Writes to watched pages, traced with RP_TEXTURE_TRACE (said at a frame's end): the address
// written and the run of pages it made writable again, the handler's part lock-free (a slot
// each, taken by a counter; a slot overwritten before it is read is counted as lost).
struct FaultSeen {
    std::atomic<uintptr_t> address{0}, first{0}, last{0};  // host addresses: the write, the run's first and last byte
};
constexpr uint32_t kFaultsSeen = 64;
FaultSeen g_faults_seen[kFaultsSeen];
std::atomic<uint32_t> g_faults_seen_next{0};
std::atomic<bool> g_trace_faults{false};

bool os_protect(uint8_t* p, size_t bytes, bool writable) {
#if defined(_WIN32)
    DWORD old;
    return VirtualProtect(p, bytes, writable ? PAGE_READWRITE : PAGE_READONLY, &old) != 0;
#else
    return mprotect(p, bytes, writable ? PROT_READ | PROT_WRITE : PROT_READ) == 0;
#endif
}

bool fault_ours(const void* address) {
    for (auto& w : g_watches)
        if (PageWatch* p = w.load(std::memory_order_acquire); p && p->fault(address)) return true;
    return false;
}

#if defined(_WIN32)
LONG CALLBACK on_access_violation(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD* r = e->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 && r->ExceptionInformation[0] == 1 &&
        fault_ours(reinterpret_cast<const void*>(r->ExceptionInformation[1])))
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;  // (report.cpp's crash report, in the end)
}
#else
struct sigaction g_old_segv, g_old_bus;
void on_fault(int sig, siginfo_t* info, void* context) {
    // (A store refused by a protected page only: a misaligned atomic, a jump there or a bus error was made again for ever.)
    if (rt::write_refused(sig, info, context) && fault_ours(info->si_addr)) return;
    // Not ours: whatever handled it before (report.cpp's crash report), or the default.
    const struct sigaction& old = sig == SIGBUS ? g_old_bus : g_old_segv;
    if ((old.sa_flags & SA_SIGINFO) && old.sa_sigaction) return old.sa_sigaction(sig, info, context);
    if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) return old.sa_handler(sig);
    signal(sig, SIG_DFL);  // (returning runs the access again, which now ends the program)
}
#endif

bool install_handler() {
    static const bool installed = [] {
#if defined(_WIN32)
        return AddVectoredExceptionHandler(1, on_access_violation) != nullptr;
#else
        struct sigaction sa;
        std::memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = on_fault;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        return sigaction(SIGSEGV, &sa, &g_old_segv) == 0 && sigaction(SIGBUS, &sa, &g_old_bus) == 0;
#endif
    }();
    return installed;
}

constexpr bool kSanitized =
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
    true;
#else
    false;
#endif
#else
    false;
#endif

// One page of its own, protected and written: whether the handler sees it and lets the write on.
bool self_test() {
    const size_t page = PageWatch::page_size();
#if defined(_WIN32)
    auto* p = static_cast<uint8_t*>(VirtualAlloc(nullptr, page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    void* m = mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    auto* p = m == MAP_FAILED ? nullptr : static_cast<uint8_t*>(m);
#endif
    if (!p) return false;
    bool ok = false;
    {
        PageWatch w;
        if (w.start(p, page)) {
            const uint64_t mark = w.protect(p, page);
            *reinterpret_cast<volatile uint8_t*>(p + 7) = 0x5A;
            ok = w.written_since(p, page, mark) && w.faults() == 1 && p[7] == 0x5A;
            w.stop();
        }
    }
#if defined(_WIN32)
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, page);
#endif
    return ok;
}
}  // namespace

size_t PageWatch::page_size() {
    static const size_t size = [] {
#if defined(_WIN32)
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        return size_t(si.dwPageSize);
#else
        return size_t(sysconf(_SC_PAGESIZE));
#endif
    }();
    return size;
}

bool PageWatch::start(uint8_t* base, size_t bytes) {
    const size_t page = page_size();
    if (on() || kSanitized || !base || page == 0 || bytes == 0 || reinterpret_cast<uintptr_t>(base) % page || bytes % page) return false;
    if (!install_handler()) return false;
    pages_ = bytes / page, page_ = page;
    written_ = std::make_unique<std::atomic<uint64_t>[]>(pages_);
    protected_ = std::make_unique<std::atomic<uint8_t>[]>(pages_);
    run_ = std::make_unique<Run[]>(pages_);
    for (size_t i = 0; i < pages_; ++i) written_[i].store(0), protected_[i].store(0), run_[i] = {uint32_t(i), uint32_t(i)};
    for (auto& w : g_watches) {
        PageWatch* none = nullptr;
        if (w.compare_exchange_strong(none, this)) {
            base_ = base;
            return true;
        }
    }
    return false;  // (all in use)
}

// The watch's lock is taken in the fault handler too, so it spins. The thread that holds it may have
// lost its processor meanwhile (few cores, a busy machine): after a while of spinning the processor is
// given up, where each waiter burned its whole time slice. (Both calls may be made in the handler.)
void PageWatch::take_lock() {
    for (unsigned spins = 0; lock_.test_and_set(std::memory_order_acquire); ++spins) {
        if (spins < 256) continue;
#if defined(_WIN32)
        SwitchToThread();
#else
        sched_yield();
#endif
    }
}

void PageWatch::stop() {
    if (!on()) return;
    take_lock();
    os_protect(base_, pages_ * page_, true);
    for (size_t i = 0; i < pages_; ++i) protected_[i].store(0, std::memory_order_relaxed);
    lock_.clear(std::memory_order_release);
    for (auto& w : g_watches) {
        PageWatch* me = this;
        w.compare_exchange_strong(me, nullptr);
    }
    base_ = nullptr;
}

uint64_t PageWatch::protect(const uint8_t* p, size_t bytes) {
    const size_t first = size_t(p - base_) / page_, last = (size_t(p - base_) + std::max<size_t>(bytes, 1) - 1) / page_;
    take_lock();
    const uint64_t mark = ticks_.load(std::memory_order_relaxed);
    for (size_t i = first; i <= last && i < pages_;) {  // (runs of pages not yet protected, a call each)
        if (protected_[i].load(std::memory_order_relaxed)) {
            ++i;
            continue;
        }
        size_t end = i;
        const Run run{uint32_t(first), uint32_t(std::min(last, pages_ - 1))};
        while (end <= last && end < pages_ && !protected_[end].load(std::memory_order_relaxed))
            protected_[end].store(1, std::memory_order_relaxed), run_[end++] = run;
        if (!os_protect(base_ + i * page_, (end - i) * page_, false))
            rt::fatal(nullptr, "the texture cache can't write-protect guest memory (pages %zu-%zu): start the game with the environment "
                      "variable RP_TEXTURE_WATCH=0 set, and textures are hashed instead (docs/runtime.md)", i, end - 1);
        i = end;
    }
    lock_.clear(std::memory_order_release);
    return mark;
}

bool PageWatch::written_since(const uint8_t* p, size_t bytes, uint64_t mark) const {
    const size_t first = size_t(p - base_) / page_, last = (size_t(p - base_) + std::max<size_t>(bytes, 1) - 1) / page_;
    for (size_t i = first; i <= last && i < pages_; ++i)
        if (written_[i].load(std::memory_order_acquire) > mark) return true;
    return false;
}

bool PageWatch::fault(const void* address) {
    const auto* a = static_cast<const uint8_t*>(address);
    uint8_t* base = base_;
    if (!base || a < base || a >= base + pages_ * page_) return false;
    const size_t i = size_t(a - base) / page_;
    take_lock();
    if (protected_[i].load(std::memory_order_relaxed)) {
        // Marked first, then writable (see above): the page's run, each page of it still protected.
        const Run run = run_[i];
        const uint64_t tick = ticks_.fetch_add(1, std::memory_order_relaxed) + 1;
        for (size_t k = run.first; k <= run.last; ++k)
            if (protected_[k].load(std::memory_order_relaxed)) written_[k].store(tick, std::memory_order_release);
        faults_.fetch_add(1, std::memory_order_relaxed);
        seen_.fetch_add(1, std::memory_order_release);  // (after the marks, before the write can land)
        if (g_trace_faults.load(std::memory_order_relaxed)) [[unlikely]] {
            FaultSeen& f = g_faults_seen[g_faults_seen_next.fetch_add(1, std::memory_order_relaxed) % kFaultsSeen];
            f.address.store(reinterpret_cast<uintptr_t>(a), std::memory_order_relaxed);
            f.first.store(reinterpret_cast<uintptr_t>(base + run.first * page_), std::memory_order_relaxed);
            f.last.store(reinterpret_cast<uintptr_t>(base + (run.last + 1) * page_ - 1), std::memory_order_release);
        }
        for (size_t k = run.first; k <= run.last; ++k) protected_[k].store(0, std::memory_order_relaxed);
        if (!os_protect(base + run.first * page_, (run.last - run.first + 1) * page_, true)) {
            lock_.clear(std::memory_order_release);
            return false;  // (the crash report then says where)
        }
    }
    lock_.clear(std::memory_order_release);
    return true;  // (made writable here, or by another thread's fault just before: the write goes on)
}

namespace {
// The texture cache's watches over MEM1 and MEM2, started at its first use (RP_TEXTURE_WATCH=0: never).
PageWatch g_watch_mem1, g_watch_mem2;
bool watching() {
    static const bool on = [] {
        const char* e = std::getenv("RP_TEXTURE_WATCH");
        if ((e && *e == '0') || !rt::guest_base()) return false;
        if (!self_test()) {
            rt::log("textures: write protection can't be used here; textures are hashed again after each cache invalidation");
            return false;
        }
        if (!g_watch_mem1.start(rt::guest_ptr(0x80000000u), 0x01800000u) || !g_watch_mem2.start(rt::guest_ptr(0x90000000u), 0x04000000u)) {
            g_watch_mem1.stop(), g_watch_mem2.stop();
            rt::log("textures: guest memory can't be watched for writes; textures are hashed again after each cache invalidation");
            return false;
        }
        return true;
    }();
    return on;
}
// The watch over `p` (guest() keeps a texture inside MEM1 or MEM2).
PageWatch& watch_of(const uint8_t* p) { return g_watch_mem1.covers(p, 1) ? g_watch_mem1 : g_watch_mem2; }
}  // namespace

bool texture_watch_on() { return watching(); }
uint64_t texture_watch_faults() { return g_watch_mem1.faults() + g_watch_mem2.faults(); }
bool guest_watch_start() { return watching(); }
uint64_t guest_writes_seen() { return g_watch_mem1.writes_seen() + g_watch_mem2.writes_seen(); }
uint64_t guest_protect(const uint8_t* p, size_t bytes) { return watch_of(p).protect(p, bytes); }
bool guest_written_since(const uint8_t* p, size_t bytes, uint64_t mark) { return watch_of(p).written_since(p, bytes, mark); }

namespace {

// Whether texture data changed: four independent lanes of 8 bytes, so the
// multiplies overlap (about 3x a single chain); every single-bit change
// changes the result.
uint64_t hash_bytes(const uint8_t* p, size_t n) {
    constexpr uint64_t k = 0x9E3779B97F4A7C15ull, m = 0xFF51AFD7ED558CCDull;
    uint64_t a = k ^ n, b = ~k, c = k * 3, d = n;
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t v[4];
        std::memcpy(v, p + i, 32);
        a = (a ^ v[0]) * m;
        a ^= a >> 32;
        b = (b ^ v[1]) * m;
        b ^= b >> 32;
        c = (c ^ v[2]) * m;
        c ^= c >> 32;
        d = (d ^ v[3]) * m;
        d ^= d >> 32;
    }
    uint64_t h = a ^ (b * 31) ^ (c * 131) ^ (d * 1031);
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    h ^= h >> 33;
    h *= m;
    h ^= h >> 33;
    return h;
}

struct PaletteHash {
    uint32_t bytes = 0, offset = 0;
    uint64_t hash = 0;
};

// TMEM is written only by load_tlut. Reuse the raw hash across textures and
// sampler modes, and apply each texture's palette format at lookup time.
std::array<PaletteHash, 8> g_palette_hashes;
uint32_t g_palette_hash_valid = 0;

uint64_t palette_hash_for(const uint8_t* palette, uint32_t offset, uint32_t bytes) {
    const auto index = (offset >> 9) & (g_palette_hashes.size() - 1);
    const uint32_t bit = 1u << index;
    auto& recent = g_palette_hashes[index];
    if (!(g_palette_hash_valid & bit) || recent.offset != offset || recent.bytes != bytes) {
        recent = {bytes, offset, hash_bytes(palette, bytes)};
        g_palette_hash_valid |= bit;
    }
    return recent.hash;
}


// RP_TEXTURE_TRACE=<n>[@<frame>]: the first n textures decoded, and the first n writes to watched
// pages, from that frame on.
struct TraceSetting {
    long count = 0;
    unsigned long long from = 0;
};
const TraceSetting& trace_setting() {
    static const TraceSetting setting = [] {
        TraceSetting t;
        const char* e = std::getenv("RP_TEXTURE_TRACE");
        if (!e) return t;
        char* after = nullptr;
        t.count = std::strtol(e, &after, 10);
        if (after && *after == '@') t.from = std::strtoull(after + 1, nullptr, 10);
        return t;
    }();
    return setting;
}

// Texture data hashed, by address and length. Watching (PageWatch), a hash
// holds until a page under the data is written. Else it holds until the GPU's
// texture cache is invalidated (BP 0x66) or the frame ends: on the Wii the GPU
// keeps what it fetched until told to drop it, so a game that changes a texture
// in memory invalidates before drawing with it again, and until then the data
// the GPU would use is the data hashed.
//
// Watching, the data is hashed in up to three parts, each protected on its own (a run of pages of
// its own: PageWatch::protect): the part in a first page it shares with other data, the whole
// pages, and the part in a last page it shares. The game writing beside a texture, in a page they
// share (a heap block's header, the next object: Wii Sports Boxing writes 17 such places a frame,
// beside its Mii faces and the copies over them), so has that part, under a page, hashed again,
// not the whole texture (1.4 MB a frame there). The texture's hash is the parts' mixed.
//
// A part written in each of kHotFrames frames in a row (Boxing's ~20 places, each written every
// frame) is no longer protected: each write cost a fault and the page made writable and protected
// again (two system calls), more than hashing the part's few KB. It is hashed again instead when
// next looked at after the frame's end or a texture cache invalidation, as textures are without the
// watch (so a write by the CPU or DMA is seen as before); after kHotKeep frames it is protected
// again, to see whether the writes stopped.
constexpr uint32_t kHotFrames = 8, kHotKeep = 300;
struct Hashed {
    uint64_t hash;      // the whole's (the parts' mixed)
    uint64_t part[3];   // watching: each part's, and the watch's mark when it was hashed
    uint64_t mark[3];
    uint64_t frame;     // last used (watching: kept ten seconds unused)
    uint64_t written_in[3];  // the frame a part was last found written (g_hash_frame)
    uint64_t epoch[3];       // a hot part: g_hash_epoch when it was hashed
    uint32_t streak[3];      // frames in a row it was found written; kHotFrames or more: hot
    uint64_t traced[3];      // RP_TEXTURE_TRACE: a hot part's bytes' hash last said changed within an epoch
};
std::unordered_map<uint64_t, Hashed> g_hashed;
uint64_t g_hash_frame = 0;
uint64_t g_hash_epoch = 1;  // one more at each frame's end and texture cache invalidation
uint64_t g_frame_epoch = 1;  // g_hash_epoch as the frame began (another: invalidated within the frame)
uint32_t g_frame_invalidations = 0;  // texture cache invalidations in this frame

// RP_TEXTURE_TRACE: what a part hashed once a frame (hot, not watched) does: when it turns hot, when
// its bytes change within one epoch (no cache invalidation since it was hashed: the draws go on
// with the texture as hashed, as the console's texture cache keeps what it fetched), and when an
// invalidation within the frame finds it changed. (A CPU-made texture rewritten between draws.)
void trace_hot(const char* what, uint32_t address, uint32_t bytes, uint32_t from, uint32_t n) {
    static long left = trace_setting().count;
    if (left <= 0 || g_hash_frame < trace_setting().from) return;
    --left;
    rt::log("textures: frame %llu: %u bytes at %08X (of %u hashed at %08X) %s; %u cache invalidations so far this frame",
            static_cast<unsigned long long>(g_hash_frame), n, (address + from) | 0x80000000u, bytes, address | 0x80000000u, what,
            g_frame_invalidations);
}

// The parts [at[i], at[i + 1]) of n bytes from p: a first page shared, whole pages, a last page
// shared (empty parts where p or p + n is on a page's edge, or all in one part within one page).
std::array<uint32_t, 4> hash_parts(const uint8_t* p, uint32_t n) {
    const uintptr_t page = PageWatch::page_size(), a = reinterpret_cast<uintptr_t>(p), end = a + n;
    const uintptr_t head = std::min(end, (a + page - 1) / page * page), tail = std::max(head, end / page * page);
    if (end / page == a / page || (end - 1) / page == a / page) return {0, n, n, n};  // (within one page)
    return {0, uint32_t(head - a), uint32_t(tail - a), n};
}

// RP_TEXTURE_TRACE: a hot part, hashed in this epoch, whose bytes are now others (said once for each new
// content): the draws since go on with it as hashed.
void trace_held(Hashed& e, unsigned i, uint32_t address, uint32_t bytes, const uint8_t* p, uint32_t from, uint32_t n) {
    const uint64_t now = hash_bytes(p, n);
    if (now == e.part[i] || now == e.traced[i]) return;
    e.traced[i] = now;
    trace_hot("hot, written since it was hashed with no cache invalidation between: drawn as hashed", address, bytes, from, n);
}
// The same for a texture map's memo reused (no lookup, so no hash_texture): its hot parts looked at.
void trace_held_memo(uint32_t address, uint32_t bytes);

uint64_t hash_texture(uint32_t address, const uint8_t* src, uint32_t bytes) {
    const uint64_t key = uint64_t(address) << 32 | bytes;
    const bool watch = watching();
    RecorderStats& st = recorder_stats();
    if (!watch) {
        if (const auto it = g_hashed.find(key); it != g_hashed.end()) {
            it->second.frame = g_hash_frame;
            return it->second.hash;
        }
        const uint64_t t0 = now_ns();
        const uint64_t h = hash_bytes(src, bytes);
        g_hashed[key] = {h, {}, {}, g_hash_frame, {}, {}, {}, {}};
        st.hashed_bytes.fetch_add(bytes, std::memory_order_relaxed);
        st.rehash_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
        return h;
    }
    PageWatch& w = watch_of(src);
    const auto [it, fresh] = g_hashed.try_emplace(key);
    Hashed& e = it->second;
    e.frame = g_hash_frame;
    const std::array<uint32_t, 4> cut = hash_parts(src, bytes);
    bool changed = fresh;
    uint64_t t0 = 0, rehashed = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t n = cut[i + 1] - cut[i];
        if (n == 0) continue;
        if (e.streak[i] >= kHotFrames) {
            // (Hot since written_in.) Hashed once a frame, or again after an invalidation.
            if (g_hash_frame - e.written_in[i] < kHotKeep) {
                if (e.epoch[i] == g_hash_epoch) {
                    if (trace_setting().count > 0) [[unlikely]] trace_held(e, i, address, bytes, src + cut[i], cut[i], n);
                    continue;
                }
                if (!t0) t0 = now_ns();
                e.epoch[i] = g_hash_epoch;
                const uint64_t h = hash_bytes(src + cut[i], n);
                if (trace_setting().count > 0 && h != e.part[i] && g_hash_epoch != g_frame_epoch) [[unlikely]]
                    trace_hot("hot, changed and seen after a cache invalidation within the frame", address, bytes, cut[i], n);
                rehashed += n, changed |= h != e.part[i];
                e.part[i] = h;
                st.hot_bytes.fetch_add(n, std::memory_order_relaxed);
                continue;
            }
            e.streak[i] = 0;  // watched again: protected and hashed below
        } else if (!fresh && !w.written_since(src + cut[i], n, e.mark[i])) {
            continue;
        } else if (!fresh) {  // written since: in this frame again, the frame after the last, or after a pause
            const uint32_t streak = e.streak[i];
            e.streak[i] = e.written_in[i] == g_hash_frame ? e.streak[i] : e.written_in[i] + 1 == g_hash_frame ? e.streak[i] + 1 : 1;
            e.written_in[i] = g_hash_frame;
            if (trace_setting().count > 0 && streak < kHotFrames && e.streak[i] >= kHotFrames) [[unlikely]]
                trace_hot("written in 8 frames in a row: hashed once a frame (and after each cache invalidation) from now on", address, bytes,
                          cut[i], n);
        }
        if (!t0) t0 = now_ns();
        e.mark[i] = w.protect(src + cut[i], n);  // (before reading: a write from now on is seen)
        e.part[i] = hash_bytes(src + cut[i], n);
        e.epoch[i] = g_hash_epoch;
        rehashed += n, changed = true;
    }
    if (changed) e.hash = (e.part[0] ^ (e.part[1] * 0x9E3779B97F4A7C15ull) ^ (e.part[2] * 0xC2B2AE3D27D4EB4Full)) + cut[1] * 31 + cut[2];
    if (t0) {
        st.hashed_bytes.fetch_add(rehashed, std::memory_order_relaxed);
        st.rehash_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
    }
    return e.hash;
}

// The writes to watched pages since the last frame's end, said (RP_TEXTURE_TRACE): the guest
// address written and the guest range of the run of pages it made writable again (a hashed
// texture's, or several textures' protected together); the hashes over that run are taken again.
void trace_faults(uint64_t frame) {
    static long left = trace_setting().count;
    static uint32_t said_upto = 0;
    if (left <= 0) {
        g_trace_faults.store(false, std::memory_order_relaxed);
        return;
    }
    g_trace_faults.store(true, std::memory_order_relaxed);
    const uint32_t upto = g_faults_seen_next.load(std::memory_order_acquire);
    if (frame < trace_setting().from) {
        said_upto = upto;
        return;
    }
    if (upto - said_upto > kFaultsSeen) {
        rt::log("textures: frame %llu: %u writes to watched pages not said (more than %u in a frame)", static_cast<unsigned long long>(frame),
                upto - said_upto - kFaultsSeen, kFaultsSeen);
        said_upto = upto - kFaultsSeen;
    }
    const auto guest_of = [](uintptr_t host) { return uint32_t(host - reinterpret_cast<uintptr_t>(rt::guest_base())); };
    for (; said_upto != upto && left > 0; ++said_upto, --left) {
        const FaultSeen& f = g_faults_seen[said_upto % kFaultsSeen];
        const uintptr_t last = f.last.load(std::memory_order_acquire);
        const uint32_t where = guest_of(f.address.load(std::memory_order_relaxed));
        // Whether it was to data hashed (a texture's or a copy's memory) or beside it, in a page shared.
        uint32_t inside = 0, inside_bytes = 0;
        for (const auto& [k, h] : g_hashed)
            if (const uint32_t from = uint32_t(k >> 32) | 0x80000000u, n = uint32_t(k); where >= from && where - from < n) {
                inside = from, inside_bytes = n;
                break;
            }
        char what[64] = "beside the data hashed";
        if (inside) std::snprintf(what, sizeof what, "inside %u bytes hashed at %08X", inside_bytes, inside);
        rt::log("textures: frame %llu: a write to watched memory at %08X (%s): pages %08X-%08X to hash again",
                static_cast<unsigned long long>(frame), where, what, guest_of(f.first.load(std::memory_order_relaxed)), guest_of(last));
    }
    said_upto = upto;
}

const uint8_t* guest(uint32_t phys, uint32_t size) {
    const uint32_t a = phys & 0x1FFFFFFFu;
    if ((a < 0x01800000u && a + size <= 0x01800000u) || (a >= 0x10000000u && a + size <= 0x14000000u))
        return rt::guest_ptr(0x80000000u | a);
    rt::fatal(nullptr, "a texture of %u bytes at %08X is outside MEM1 and MEM2", size, phys);
}

void trace_held_memo(uint32_t address, uint32_t bytes) {
    if (bytes == 0 || !watching() || g_hash_frame < trace_setting().from) return;
    const auto it = g_hashed.find(uint64_t(address) << 32 | bytes);
    if (it == g_hashed.end()) return;
    Hashed& e = it->second;
    const uint8_t* src = guest(address, bytes);
    const std::array<uint32_t, 4> cut = hash_parts(src, bytes);
    for (unsigned i = 0; i < 3; ++i)
        if (const uint32_t n = cut[i + 1] - cut[i]; n && e.streak[i] >= kHotFrames && e.epoch[i] == g_hash_epoch)
            trace_held(e, i, address, bytes, src + cut[i], cut[i], n);
}

// Where a texture's patches lie (their rectangles, levels and formats), not which copies fill
// them: 0 for none.
uint64_t patch_layout(const std::vector<Patch>& patches) {
    if (patches.empty()) return 0;
    uint64_t h = 0xCBF29CE484222325ull;
    const auto mix = [&](uint64_t v) { h = (h ^ v) * 0x100000001B3ull; };
    for (const Patch& p : patches) {
        mix(uint64_t(p.src[0]) | uint64_t(p.src[1]) << 32), mix(uint64_t(p.src[2]) | uint64_t(p.src[3]) << 32);
        mix(uint64_t(p.dst[0]) | uint64_t(p.dst[1]) << 32), mix(uint64_t(p.from) | uint64_t(p.to) << 8 | uint64_t(p.level) << 16);
    }
    return h | 1;
}

using Key = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint64_t>;  // address, format, w, h, levels, palette
struct Entry {
    int32_t id;
    uint64_t hash;
    uint64_t used;
    uint64_t copies = 0;   // the mix of the EFB copies drawn over it (0: none)
    uint64_t layout = 0;   // where they are drawn over it (patch_layout; 0: no copies)
    PackId pack{};         // its identity, when texture packs are on
    bool waiting = false;  // its replacement is pending or deferred
    size_t bytes = 0;      // decoded (RGBA8, every level)
};
std::map<Key, Entry> g_cache;
size_t g_cache_bytes = 0;  // decoded bytes, including replacements

std::map<Key, Entry>::iterator release_cached_texture(Frame& frame, std::map<Key, Entry>::iterator it) {
    frame.released.push_back(it->second.id);
    g_cache_bytes -= it->second.bytes;
    return g_cache.erase(it);
}

void release_cached_textures(Frame& frame) {
    for (const auto& [key, e] : g_cache) frame.released.push_back(e.id);
    g_cache.clear();
    g_cache_bytes = 0;
}
// An EFB copy's texture (texture_from_copy): what it covers of memory, and the picture it is on
// the GPU. Several may be over one place (an atlas filled by a copy for each part; a copy made
// again smaller over the last): each is kept until a newer one covers all of its bytes.
struct CopyEntry {
    int32_t id;
    uint32_t address;  // physical (its key)
    uint32_t row, rows;  // bytes a tile row, tile rows
    uint32_t width, height;
    uint32_t bits;     // its texels' (copy_bits)
    uint32_t natural;  // the texture format it reads back as (copy_natural; kNoFormat: none)
    uint32_t stride;   // bytes from one row of its tiles to the next
    uint32_t span;     // bytes from its first to past its last
    uint64_t ram;      // a hash of the memory under it when it was made
    uint64_t used;
    uint64_t serial;   // the order copies were made in
};
std::multimap<uint32_t, CopyEntry> g_copies;  // by physical address
uint32_t g_copy_span_most = 0;                 // the largest span of any copy made (to find overlaps)
uint64_t g_copy_serial = 0;

// The last answer for each texture map: draws mostly reuse their textures,
// and the answer can only change with the map's registers, or when what
// texture_for reads may have changed: a cache invalidation (BP 0x66), a
// palette load, an EFB copy, a new frame. A cache invalidation or a new frame
// clears them all; an EFB copy only those whose memory (all their levels) it
// lies over, and a palette load only those whose palette it loads over: the
// copies a frame makes (shadows, the Mii faces, a bloom chain) and its palette
// loads had every map looked up again, its memory hashed again, after each.
struct Memo {
    uint32_t regs[5];  // mode0, mode1, image0, image3, tlut
    int32_t id;
    uint32_t w, h;
    uint32_t at, bytes;               // its memory (physical): bytes 0 where no copy can matter
    uint32_t palette_at, palette_end;  // its palette in TMEM (palette formats; else both 0)
    bool valid;
};
Memo g_memo[8];
void forget_memo() {
    for (Memo& m : g_memo) m.valid = false;
}
// The memory the last texture_lookup read the texture from, all its levels (0 bytes where it gave
// up before that: no copy could change its answer).
uint32_t g_lookup_bytes = 0;
int32_t g_next_id = 1;
uint64_t g_frame = 0;

// The bits a texel a copy of format `format` (Copy::format) writes to memory: R4 4; R8, RA4,
// A8, I8, G8, B8 8; RA8, RGB565, RGB5A3, RG8, GB8 16; RGBA8 32. 0: none known.
uint32_t copy_bits(uint32_t format) {
    switch (format & 0xFF) {
        case 0: return 4;
        case 1: case 2: case 7: case 8: case 9: case 10: return 8;
        case 3: case 4: case 5: case 11: case 12: return 16;
        case 6: return 32;
        default: return 0;
    }
}
constexpr uint32_t kNoFormat = 0xFF;
// The texture format a copy's texels are when read back as they were written: R4 as I4; R8, A8,
// G8, B8 (and depth's Z8, Z8M, Z8L) as I8; RA4 as IA4; RA8, RG8, GB8 (Z16, Z16L) as IA8; RGB565,
// RGB5A3 and RGBA8 (Z24X8) as themselves. The renderer's picture of the copy is that reading.
uint32_t copy_natural(uint32_t format) {
    static constexpr uint8_t kNatural[13] = {0, 1, 2, 3, 4, 5, 6, 1, 1, 1, 1, 3, 3};
    const uint32_t f = format & 0xFF;
    return f < 13 ? kNatural[f] : kNoFormat;
}
// The bits a texel of texture format `format` has in memory (0: not a format's).
uint32_t format_bits(unsigned format) {
    switch (format) {
        case 0: case 8: case 14: return 4;
        case 1: case 2: case 9: return 8;
        case 3: case 4: case 5: case 10: return 16;
        case 6: return 32;
        default: return 0;
    }
}
// GX's tiles for texels of `bits`: their width and height in texels, and their bytes.
struct TileShape {
    uint32_t w, h, bytes;
};
TileShape tile_shape(uint32_t bits) {
    switch (bits) {
        case 4: return {8, 8, 32};
        case 8: return {8, 4, 32};
        case 32: return {4, 4, 64};
        default: return {4, 4, 32};
    }
}

// How many of `bytes` from physical `a` lie in MEM1 or MEM2 (what of a copy's memory there is to
// look at: a copy's last rows may run past the end of its memory, which the hardware wraps).
uint32_t in_memory(uint32_t a, uint32_t bytes) {
    a &= 0x1FFFFFFFu;
    const uint32_t end = a < 0x01800000u ? 0x01800000u : (a >= 0x10000000u && a < 0x14000000u) ? 0x14000000u : a;
    return std::min(bytes, end - a);
}

// The memory under a copy, all of it: a write anywhere in it (the CPU's, a heap's reuse) is seen.
// Hashed as textures are (again after a cache invalidation or a frame's end, or once written).
uint64_t ram_hash(uint32_t address, uint32_t span) {
    const uint32_t n = in_memory(address, span);
    if (n == 0) return 0;
    RecorderStats& st = recorder_stats();
    const uint64_t before = st.hashed_bytes.load(std::memory_order_relaxed);
    const uint64_t h = hash_texture(address, guest(address, n), n);
    st.copy_hashed_bytes.fetch_add(st.hashed_bytes.load(std::memory_order_relaxed) - before, std::memory_order_relaxed);
    return h;
}

// The memory a copy wrote: its rows, `stride` apart. Rows back to back are one span; rows with
// room between them (a copy into part of an atlas) are hashed one by one, so the CPU writing the
// rest of the atlas (another part's texels) leaves the copy as it was, where the span's hash took
// that for the copy overwritten.
uint64_t copy_hash(uint32_t address, uint32_t row, uint32_t rows, uint32_t stride) {
    if (stride <= row || rows <= 1) return ram_hash(address, rows ? (rows - 1) * stride + row : 0);
    uint64_t h = 0;
    for (uint32_t r = 0; r < rows; ++r) h = (h ^ ram_hash(address + r * stride, row)) * 0x100000001B3ull + r;
    return h;
}

}  // namespace

// ---- texture packs (texture.hpp)
//
// The game's thread (the recorder's, which decodes) keeps what it knows of the packs in g_packs:
// the load folder's files by identity, what it has dumped, and the replacements read so far. The
// packs' thread (PackWorker) reads the load folder, reads and prepares replacements, and writes
// dumps; the two meet only under the worker's lock, at a decode that needs it and at a frame's end.

namespace {

static_assert(std::endian::native == std::endian::little, "pack_hash reads little-endian words: the names must be the same everywhere");

// The hash pack names are made of: their own, so that the cache's change check (hash_bytes) may change
// without renaming every pack's files. Four lanes of 8 bytes, as hash_bytes, then a full avalanche.
uint64_t pack_hash(const uint8_t* p, size_t n, uint64_t seed) {
    constexpr uint64_t m = 0x9FB21C651E98DF25ull;
    uint64_t a = seed ^ 0x243F6A8885A308D3ull, b = seed + 0x13198A2E03707344ull, c = ~seed ^ 0xA4093822299F31D0ull, d = seed * m + n;
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t v[4];
        std::memcpy(v, p + i, 32);
        a = (a ^ v[0]) * m, a ^= a >> 29;
        b = (b ^ v[1]) * m, b ^= b >> 29;
        c = (c ^ v[2]) * m, c ^= c >> 29;
        d = (d ^ v[3]) * m, d ^= d >> 29;
    }
    uint64_t h = a ^ std::rotl(b, 16) ^ std::rotl(c, 32) ^ std::rotl(d, 48) ^ n;
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    h ^= h >> 33, h *= 0xFF51AFD7ED558CCDull, h ^= h >> 33, h *= 0xC4CEB9FE1A85EC53ull, h ^= h >> 33;  // (MurmurHash3's finaliser)
    return h;
}

constexpr const char* kFormatNames[16] = {"I4", "I8", "IA4", "IA8", "RGB565", "RGB5A3", "RGBA8", nullptr,
                                          "C4", "C8", "C14X2", nullptr, nullptr, nullptr, "CMPR", nullptr};
constexpr bool has_palette(unsigned format) { return format >= 8 && format <= 10; }

struct PackIdHash {
    size_t operator()(const PackId& id) const { return size_t(id.texture ^ std::rotl(id.palette, 21)); }
};
// A file in the load folder, with what tells an edit of it (reading the folder again: packs_end_frame).
struct PackFile {
    std::filesystem::path path;
    std::filesystem::file_time_type time{};
    uintmax_t size = 0;
    bool operator==(const PackFile&) const = default;
};
using PackFiles = std::unordered_map<PackId, PackFile, PackIdHash>;

// The identity of a file named in the common format (pack_format.hpp), kept beside our own names' in
// PackFiles: the shape and the format are mixed in, so that neither can be taken for the other.
PackId common_id(const CommonPackName& n) {
    const uint64_t shape = 0x74657831ull << 32 | uint64_t(n.format) << 24 | uint64_t(n.width) << 12 | n.height;
    return {pack_hash(reinterpret_cast<const uint8_t*>(&n.texture), sizeof n.texture, shape),
            !has_palette(n.format) ? 0 : n.any_palette ? 0x24ull : std::max<uint64_t>(n.palette, 0x25ull)};
}

// A replacement made ready: every level, the largest first.
struct Replacement {
    uint32_t width = 0, height = 0, levels = 1;
    int8_t lod_shift = 0;
    std::vector<uint8_t> rgba;
};

std::atomic<uint32_t> g_largest_texture{0};  // (set_largest_texture)

// For an odd extent, an output texel covers up to three input texels
// on each axis. Weigh fractional overlaps so the last row and column count.
void downsample_odd_level(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h, uint32_t nw, uint32_t nh) {
    const uint64_t area = uint64_t{w} * h;
    for (uint32_t y = 0; y < nh; ++y) {
        const uint32_t top = y * h, bottom = top + h;
        for (uint32_t x = 0; x < nw; ++x) {
            const uint32_t left = x * w, right = left + w;
            std::array<uint64_t, 4> rgba{};
            for (uint32_t sy = top / nh; sy <= (bottom - 1) / nh; ++sy) {
                const uint32_t height = std::min(bottom, (sy + 1) * nh) - std::max(top, sy * nh);
                for (uint32_t sx = left / nw; sx <= (right - 1) / nw; ++sx) {
                    const uint32_t width = std::min(right, (sx + 1) * nw) - std::max(left, sx * nw);
                    const uint64_t weight = uint64_t{width} * height;
                    const uint8_t* pixel = src + (size_t(sy) * w + sx) * 4;
                    for (size_t channel = 0; channel < rgba.size(); ++channel)
                        rgba[channel] += weight * pixel[channel];
                }
            }
            uint8_t* pixel = dst + (size_t(y) * nw + x) * 4;
            for (size_t channel = 0; channel < rgba.size(); ++channel)
                pixel[channel] = static_cast<uint8_t>((rgba[channel] + area / 2) / area);
        }
    }
}

// Each level is sized as the GPU expects, halving each extent down to one.
bool make_levels(Replacement& r) {
    size_t total = 0;
    for (uint32_t l = 0, w = r.width, h = r.height; l < r.levels; ++l, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) total += size_t(w) * h * 4;
    try {
        r.rgba.resize(total);
    } catch (const std::bad_alloc&) {
        return false;
    }
    size_t from = 0;
    for (uint32_t l = 1, w = r.width, h = r.height; l < r.levels; ++l) {
        const uint32_t nw = std::max(1u, w / 2), nh = std::max(1u, h / 2);
        const uint8_t* src = r.rgba.data() + from;
        uint8_t* dst = r.rgba.data() + from + size_t(w) * h * 4;
        if ((w > 1 && w % 2) || (h > 1 && h % 2)) {
            downsample_odd_level(src, dst, w, h, nw, nh);
        } else if (w > 1 && h > 1) {
            const size_t row_stride = size_t(w) * 4;
            for (uint32_t y = 0; y < nh; ++y) {
                const uint8_t* top = src + size_t(y) * 2 * row_stride;
                const uint8_t* bottom = top + row_stride;
                uint8_t* output = dst + size_t(y) * nw * 4;
                for (uint32_t x = 0; x < nw; ++x, output += 4) {
                    const uint8_t* a = top + size_t(x) * 8;
                    const uint8_t* b = bottom + size_t(x) * 8;
                    for (unsigned k = 0; k < 4; ++k) {
                        const unsigned sum = a[k] + a[4 + k] + b[k] + b[4 + k];
                        output[k] = uint8_t((sum + 2) / 4);
                    }
                }
            }
        } else {
            for (uint32_t y = 0; y < nh; ++y)
                for (uint32_t x = 0; x < nw; ++x) {
                    const uint32_t x0 = std::min(2 * x, w - 1), x1 = std::min(2 * x + 1, w - 1);
                    const uint32_t y0 = std::min(2 * y, h - 1), y1 = std::min(2 * y + 1, h - 1);
                    for (unsigned k = 0; k < 4; ++k) {
                        const unsigned sum = src[(size_t(y0) * w + x0) * 4 + k] + src[(size_t(y0) * w + x1) * 4 + k] +
                                             src[(size_t(y1) * w + x0) * 4 + k] + src[(size_t(y1) * w + x1) * 4 + k];
                        dst[(size_t(y) * nw + x) * 4 + k] = uint8_t((sum + 2) / 4);
                    }
                }
        }
        from += size_t(w) * h * 4;
        w = nw, h = nh;
    }
    return true;
}

std::string utf8(const std::filesystem::path& p) { return qilin::utf8_path(p); }  // (never throws: odd Windows names)

// The packs' thread. Never destroyed (a dump still queued at exit is lost; the game's thread may
// be using it as static destructors run).
class PackWorker {
public:
    // What the game's thread takes at a frame's end once the load folder has been read.
    struct Config {
        uint64_t generation = 0;
        uint64_t dump_generation = 0;
        std::shared_ptr<const PackFiles> files;  // null: loading off
        bool common_names = false;               // some named in the common format (pack_format.hpp)
        std::filesystem::path load;              // the folder they were read from
        std::filesystem::path dump;              // empty: dumping off
        std::vector<PackId> failed_dumps;
    };
    struct Loaded {
        uint64_t generation;
        PackId id;
        Replacement r;
    };

    PackWorker() { qilin::rt::needed_thread([this] { run(); }).detach(); }

    void configure(const std::filesystem::path& load, const std::filesystem::path& dump) {
        std::lock_guard l(lock_);
        if (dump != wanted_dump_) {
            ++dump_generation_;
            failed_dumps_.clear();
            for (const Dump& job : dumps_) dump_bytes_ -= job.rgba.capacity();
            dumps_.clear();
        }
        wanted_load_ = load, wanted_dump_ = dump, ++wanted_;
        loads_.clear();
        loaded_.clear();
        loaded_pending_.store(false, std::memory_order_release);
        cv_.notify_all();
    }
    // The configuration, if it is newer than `have`.
    bool take_config(uint64_t have, Config& out) {
        if (published_generation_.load(std::memory_order_acquire) == have) return false;
        std::lock_guard l(lock_);
        if (config_.generation == have) return false;
        out = config_;
        if (out.dump_generation == dump_generation_) out.failed_dumps.swap(failed_dumps_);
        return true;
    }
    // A replacement wanted: the original's size and levels. False if it must be retried later.
    bool request(uint64_t generation, const PackId& id, const std::filesystem::path& file, uint32_t width, uint32_t height, uint32_t levels) {
        std::lock_guard l(lock_);
        if (!can_request_locked(generation)) return false;
        loads_.push_back({generation, id, file, width, height, levels});
        cv_.notify_all();
        return true;
    }
    // Whether the dump backlog is under half full: dropped dumps are tried again then.
    bool dump_room() {
        std::lock_guard l(lock_);
        return dump_bytes_ < kDumpBacklog / 2;
    }
    bool can_request(uint64_t generation) {
        std::lock_guard l(lock_);
        return can_request_locked(generation);
    }
    std::vector<Loaded> take_loaded() {
        if (!loaded_pending_.load(std::memory_order_acquire)) return {};
        std::lock_guard l(lock_);
        std::vector<Loaded> out;
        out.swap(loaded_);
        loaded_pending_.store(false, std::memory_order_release);
        return out;
    }
    // A texture to write (its first level). False if 64 MB are already waiting to be written.
    bool dump(uint64_t generation, const PackId& id, std::filesystem::path file, uint32_t width, uint32_t height, std::vector<uint8_t> rgba) {
        if (!width || !height || rgba.size() % 4 || uint64_t(width) * height != rgba.size() / 4) return false;
        std::lock_guard l(lock_);
        const size_t bytes = rgba.capacity();
        if (generation != dump_generation_ || wanted_dump_.empty() || bytes > kDumpBacklog - dump_bytes_) return false;
        dumps_.push_back({id, std::move(file), width, height, std::move(rgba)});
        dump_bytes_ += bytes;
        cv_.notify_all();
        return true;
    }
    void wait_idle() {
        std::unique_lock l(lock_);
        idle_cv_.wait(l, [&] { return !busy_ && wanted_ == config_.generation && loads_.empty() && dumps_.empty(); });
    }

private:
    static constexpr size_t kDumpBacklog = size_t{64} << 20;
    static constexpr size_t kPendingLoads = 8;
    static constexpr unsigned kLoadsBeforeDump = 4;

    bool can_request_locked(uint64_t generation) const {
        return generation == wanted_ && loads_.size() + loaded_.size() + size_t(loading_) < kPendingLoads;
    }

    struct Load {
        uint64_t generation;
        PackId id;
        std::filesystem::path file;
        uint32_t width, height, levels;
    };
    struct Dump {
        PackId id;
        std::filesystem::path file;
        uint32_t width, height;
        std::vector<uint8_t> rgba;
    };

    void run() {
        set_this_thread_priority(Priority::background);  // (never ahead of a frame)
        unsigned loads_before_dump = 0;
        std::unique_lock l(lock_);
        for (;;) {
            idle_cv_.notify_all();
            cv_.wait(l, [&] { return wanted_ != config_.generation || !loads_.empty() || !dumps_.empty(); });
            busy_ = true;
            if (wanted_ != config_.generation) {  // first: what the rest is for
                const uint64_t generation = wanted_, dump_generation = dump_generation_;
                const std::filesystem::path load = wanted_load_, dump = wanted_dump_;
                l.unlock();
                Config c = scan(load, dump);
                c.generation = generation, c.dump_generation = dump_generation;
                l.lock();
                if (generation == wanted_) {
                    g_pack_files.store(c.files ? c.files->size() : 0, std::memory_order_relaxed);
                    config_ = std::move(c);
                    published_generation_.store(generation, std::memory_order_release);
                }
            } else if (!loads_.empty() && (dumps_.empty() || loads_before_dump < kLoadsBeforeDump)) {
                if (!dumps_.empty()) ++loads_before_dump;
                const Load job = std::move(loads_.front());
                loads_.pop_front();
                loading_ = true;
                l.unlock();
                Loaded done{job.generation, job.id, prepare(job)};
                l.lock();
                loading_ = false;
                if (job.generation == wanted_) {
                    loaded_.push_back(std::move(done));
                    loaded_pending_.store(true, std::memory_order_release);
                }
            } else {
                loads_before_dump = 0;
                Dump job = std::move(dumps_.front());
                dumps_.pop_front();
                const uint64_t generation = dump_generation_;
                l.unlock();
                const bool saved = write(job);
                l.lock();
                if (!saved && generation == dump_generation_) failed_dumps_.push_back(job.id);
                dump_bytes_ -= job.rgba.capacity();
            }
            busy_ = false;
        }
    }

    static Config scan(const std::filesystem::path& load, const std::filesystem::path& dump) {
        Config c;
        std::error_code ec;
        if (!dump.empty()) {
            std::filesystem::create_directories(dump, ec);
            if (ec) {  // (a player's folder: said, and the game goes on without dumping)
                rt::log("texture packs: cannot make the dump folder %s: %s; not dumping", utf8(dump).c_str(), ec.message().c_str());
            } else {
                c.dump = dump;
                rt::log("texture packs: dumping textures to %s", utf8(dump).c_str());
            }
        }
        if (load.empty()) return c;
        auto files = std::make_shared<PackFiles>();
        std::filesystem::create_directories(load, ec);  // (there to be found; nothing in it costs nothing)
        unsigned others = 0;
        const auto options = std::filesystem::directory_options::follow_directory_symlink |
                             std::filesystem::directory_options::skip_permission_denied;
        for (auto it = std::filesystem::recursive_directory_iterator(load, options, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code entry_error;
            if (it->is_directory(entry_error)) {
                // Directory links may point outside the pack, but revisiting
                // an ancestor here would recurse into the same tree again.
                auto parent = it->path().parent_path();
                for (int depth = it.depth(); depth >= 0; --depth, parent = parent.parent_path()) {
                    if (std::filesystem::equivalent(it->path(), parent, entry_error)) {
                        it.disable_recursion_pending();
                        break;
                    }
                }
                continue;
            }
            if (!it->is_regular_file(entry_error)) continue;
            PackId id;
            if (const std::string name = utf8(it->path().filename()); !parse_pack_name(name, id)) {
                CommonPackName common;
                if (!parse_common_pack_name(name, common)) {
                    ++others;
                    continue;
                }
                id = common_id(common);
                c.common_names = true;
            }
            const auto stamp = it->last_write_time(entry_error);
            if (entry_error) continue;
            const auto size = it->file_size(entry_error);
            if (entry_error) continue;
            PackFile candidate{it->path(), stamp, size};
            const auto [at, added] = files->try_emplace(id, std::move(candidate));
            if (!added) {
                if (utf8(candidate.path.lexically_relative(load)) < utf8(at->second.path.lexically_relative(load)))
                    std::swap(candidate, at->second);
                rt::log("texture packs: using %s; ignoring duplicate %s", utf8(at->second.path).c_str(), utf8(candidate.path).c_str());
            }
        }
        if (ec) rt::log("texture packs: cannot read all of the folder %s: %s", utf8(load).c_str(), ec.message().c_str());
        if (!files->empty() || others)
            rt::log("texture packs: %zu replacements in %s%s", files->size(), utf8(load).c_str(),
                    others ? (", " + std::to_string(others) + " other files there ignored (not named as a texture's)").c_str() : "");
        c.files = std::move(files), c.load = load;
        return c;
    }

    static Replacement prepare(const Load& job) {
        Replacement r;
        std::string error;
        if (!qilin::host::load_png(job.file, r.width, r.height, r.rgba, error) || r.rgba.empty()) {
            // (No pixels: the game's own texture is drawn; see replace.)
            rt::log("texture packs: cannot read %s: %s; the game's own texture is drawn", utf8(job.file).c_str(), error.c_str());
            return {};
        }
        // Larger than the GPU's textures may be: halved (as its next level would be) until it fits.
        for (const uint32_t most = g_largest_texture.load(std::memory_order_relaxed); most && (r.width > most || r.height > most);) {
            r.levels = 2;
            if (!make_levels(r)) {
                rt::log("texture packs: cannot shrink %s in memory; the game's own texture is drawn", utf8(job.file).c_str());
                return {};
            }
            r.rgba.erase(r.rgba.begin(), r.rgba.begin() + std::ptrdiff_t(size_t(r.width) * r.height * 4));
            r.width = std::max(1u, r.width / 2), r.height = std::max(1u, r.height / 2), r.levels = 1;
        }
        // Its size against the original's in powers of 2 (by area: a replacement of another shape too).
        const double ratio = (double(r.width) * r.height) / (double(job.width) * job.height);
        const int shift = int(std::lround(std::log2(ratio) / 2.0));
        if (job.levels > 1) {
            const int most = int(std::bit_width(std::max(r.width, r.height)));
            r.levels = uint32_t(std::clamp(int(job.levels) + shift, 1, most));
            r.lod_shift = int8_t(std::clamp(shift, -15, 15));
            if (!make_levels(r)) {
                r.levels = 1;
                r.lod_shift = 0;
            }
        }
        return r;
    }

    static bool write(const Dump& job) {
        std::string error;
        const auto result = qilin::host::save_new_png(job.file, job.width, job.height, job.rgba.data(), error);
        if (result == qilin::host::NewPng::kept) {
            g_pack_kept.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        if (result == qilin::host::NewPng::failed) {
            static std::atomic<unsigned> said{0};  // (a full disk would say it for every texture: the first few)
            if (said.fetch_add(1, std::memory_order_relaxed) < 5) rt::log("texture packs: cannot write %s: %s", utf8(job.file).c_str(), error.c_str());
            return false;
        }
        g_pack_dumped.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

public:
    static inline std::atomic<uint64_t> g_pack_files{0}, g_pack_dumped{0}, g_pack_kept{0};

private:
    std::mutex lock_;
    std::condition_variable cv_, idle_cv_;
    uint64_t wanted_ = 0;  // configure's count; config_.generation: the one read
    uint64_t dump_generation_ = 0;
    std::filesystem::path wanted_load_, wanted_dump_;
    Config config_;
    // Publication hints let the frame thread skip the lock when its mailboxes are empty.
    // All changes to the stored configuration and replacement list still take lock_.
    std::atomic<uint64_t> published_generation_{0};
    std::atomic<bool> loaded_pending_{false};
    std::deque<Load> loads_;
    std::deque<Dump> dumps_;
    std::vector<PackId> failed_dumps_;
    size_t dump_bytes_ = 0;
    std::vector<Loaded> loaded_;
    bool busy_ = false;
    bool loading_ = false;
};

std::atomic<PackWorker*> g_worker{nullptr};
std::mutex& g_worker_lock = *new std::mutex;  // (never destroyed, as the worker)

// The game's thread's side.
struct Packs {
    uint64_t generation = 0, dump_generation = 0;
    std::shared_ptr<const PackFiles> files;
    bool common_names = false;  // some of them named in the common format
    std::filesystem::path load, dump;
    bool active = false;  // files to replace, or dumping: textures are hashed for their identity
    std::unordered_set<PackId, PackIdHash> dumped, requested;
    // Dumps dropped while 64 MB waited to be written: "the next decode tries again", but a texture
    // stays in the cache, so it was never decoded again and never dumped. Their cache entries are let
    // go once the backlog has room (packs_end_frame), so the next draw decodes and dumps them.
    std::unordered_set<PackId, PackIdHash> dropped;
    bool deferred_loads = false;
    // The replacements read, up to kReady bytes (the oldest let go first, read again if wanted again).
    static constexpr size_t kReady = size_t{256} << 20;
    std::unordered_map<PackId, Replacement, PackIdHash> ready;
    std::deque<PackId> order;
    size_t ready_bytes = 0;
    // Places in memory (address, format, size) a texture was dumped from: when, and how many times
    // running the one before was less than kQuick frames earlier.
    struct Place {
        uint64_t frame;
        uint32_t quick;
    };
    static constexpr uint64_t kQuick = 30;
    static constexpr uint32_t kQuickMost = 3;
    std::unordered_map<uint64_t, Place> places;
};
Packs g_packs;
std::atomic<uint64_t> g_pack_hashed{0}, g_pack_hash_ns{0}, g_pack_replaced{0}, g_pack_skipped{0}, g_pack_dropped{0};

void dump_texture(const Texture& t, const PackId& id, unsigned format, uint32_t address) {
    if (g_packs.dumped.contains(id)) return;
    const uint64_t key = (uint64_t(address) << 32 | uint64_t(format) << 24 | uint64_t(t.width) << 12 | t.height) * 0x9E3779B97F4A7C15ull;
    const auto [it, first] = g_packs.places.try_emplace(key, Packs::Place{g_frame, 0});
    if (!first) {
        Packs::Place& p = it->second;
        p.quick = g_frame - p.frame < Packs::kQuick ? p.quick + 1 : 0;
        p.frame = g_frame;
        if (p.quick >= Packs::kQuickMost) {
            if (g_pack_skipped.fetch_add(1, std::memory_order_relaxed) == 0)
                rt::log("texture packs: the %s %ux%u texture at %08X changes every few frames: not dumped while it does", kFormatNames[format],
                        t.width, t.height, address);
            return;
        }
    }
    std::vector<uint8_t> base(t.rgba.begin(), t.rgba.begin() + ptrdiff_t(size_t(t.width) * t.height * 4));
    if (!g_worker.load(std::memory_order_acquire)->dump(g_packs.dump_generation, id, g_packs.dump / pack_name(id, format, t.width, t.height), t.width, t.height, std::move(base))) {
        g_pack_dropped.fetch_add(1, std::memory_order_relaxed);  // (not marked dumped: the next decode tries again)
        g_packs.dropped.insert(id);
        return;
    }
    g_packs.dumped.insert(id);
}

// A texture just decoded (t, from `data`): dumped if dumping, its replacement put in its place if
// one is ready. True if one is pending or deferred: the cache entry is removed when it arrives.
bool pack_texture(Texture& t, PackId& id, unsigned format, uint32_t address, const uint8_t* data, size_t bytes, const uint8_t* palette,
                  size_t palette_bytes, unsigned palette_format) {
    const uint64_t t0 = now_ns();
    // The texture's own identity: its first level, whatever the sampler reaches. The levels it
    // reaches come from the draw's filter and LOD clamp, and hashed in they made one texture two
    // (mipmapped in one draw, not in another): dumped twice, and a replacement made from one dump
    // missing the other's draws. A pack named the old way for a mipmapped texture still matches.
    const size_t first_level = std::min<size_t>(bytes, texture_bytes(format, t.width, t.height));
    id = pack_id(format, t.width, t.height, 1, data, first_level, palette, palette_bytes, palette_format);
    if (g_packs.files && t.levels > 1 && !g_packs.files->contains(id)) {
        const PackId old_id = pack_id(format, t.width, t.height, t.levels, data, bytes, palette, palette_bytes, palette_format);
        if (g_packs.files->contains(old_id)) id = old_id;
    }
    if (g_packs.files && g_packs.common_names && !g_packs.files->contains(id)) {  // a ready pack's name for it
        CommonPackName n;
        n.format = format, n.width = t.width, n.height = t.height, n.texture = xxh64(data, first_level);
        if (has_palette(format) && palette) {
            const auto [least, most] = palette_used(format, data, first_level);
            const size_t from = std::min(size_t(least) * 2, palette_bytes), to = std::min((size_t(most) + 1) * 2, palette_bytes);
            n.palette = xxh64(palette + from, to - from);
        }
        PackId common = common_id(n);
        if (has_palette(format) && !g_packs.files->contains(common)) n.any_palette = true, common = common_id(n);
        if (g_packs.files->contains(common)) id = common;
    }
    g_pack_hashed.fetch_add(1, std::memory_order_relaxed);
    g_pack_hash_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
    if (!g_packs.dump.empty() && kFormatNames[format]) dump_texture(t, id, format, address);
    if (!g_packs.files) return false;
    const auto file = g_packs.files->find(id);
    if (file == g_packs.files->end()) return false;
    if (const auto r = g_packs.ready.find(id); r != g_packs.ready.end()) {
        if (r->second.rgba.empty()) return false;  // (its file couldn't be read: the game's own)
        t.width = r->second.width, t.height = r->second.height, t.levels = r->second.levels, t.lod_shift = r->second.lod_shift;
        t.rgba = r->second.rgba;
        g_pack_replaced.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (!g_packs.requested.contains(id)) {
        auto* worker = g_worker.load(std::memory_order_acquire);
        if (worker->request(g_packs.generation, id, file->second.path, t.width, t.height, t.levels))
            g_packs.requested.insert(id);
        else
            g_packs.deferred_loads = true;
    }
    return true;
}

}  // namespace

PackId pack_id(unsigned format, uint32_t width, uint32_t height, uint32_t levels, const uint8_t* data, size_t bytes, const uint8_t* palette,
               size_t palette_bytes, unsigned palette_format) {
    PackId id;
    const uint64_t shape = uint64_t(format) << 56 | uint64_t(levels) << 48 | uint64_t(width) << 24 | height;
    id.texture = pack_hash(data, bytes, shape);
    if (has_palette(format) && palette) id.palette = pack_hash(palette, palette_bytes, 0x50414C00u | palette_format);
    return id;
}

std::string texture_format_name(unsigned format) {
    return format < 16 && kFormatNames[format] ? kFormatNames[format] : "F" + std::to_string(format);
}

std::string pack_name(const PackId& id, unsigned format, uint32_t width, uint32_t height) {
    char name[96];
    if (has_palette(format))
        std::snprintf(name, sizeof name, "%016llx_%s_%ux%u_%016llx.png", static_cast<unsigned long long>(id.texture),
                      texture_format_name(format).c_str(), width, height, static_cast<unsigned long long>(id.palette));
    else
        std::snprintf(name, sizeof name, "%016llx_%s_%ux%u.png", static_cast<unsigned long long>(id.texture), texture_format_name(format).c_str(),
                      width, height);
    return name;
}

bool parse_pack_name(std::string_view name, PackId& id) {
    std::string s(name);
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (!s.ends_with(".png")) return false;
    s.resize(s.size() - 4);
    std::array<std::string_view, 4> parts;
    size_t part_count = 0;
    for (size_t at = 0;;) {
        if (part_count == parts.size()) return false;
        const size_t end = s.find('_', at);
        parts[part_count++] = std::string_view(s).substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (end == std::string::npos) break;
        at = end + 1;
    }
    const auto hex = [](std::string_view v, uint64_t& out) {
        if (v.size() != 16) return false;
        out = 0;
        for (char c : v) {
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (d < 0) return false;
            out = out << 4 | unsigned(d);
        }
        return true;
    };
    if (part_count != 3 && part_count != 4) return false;
    unsigned format = 16;
    for (unsigned f = 0; f < 16; ++f)
        if (kFormatNames[f] && std::string_view(kFormatNames[f]).size() == parts[1].size() &&
            std::equal(parts[1].begin(), parts[1].end(), kFormatNames[f], [](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); }))
            format = f;
    if (format == 16 || (part_count == 4) != has_palette(format)) return false;
    const auto dimension = [](std::string_view text) {
        const char* end = text.data() + text.size();
        unsigned value = 0;
        const auto parsed = std::from_chars(text.data(), end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end && value > 0 && value <= 1024;
    };
    const std::string_view size = parts[2];
    const auto x = size.find('x');
    if (x == size.npos || !dimension(size.substr(0, x)) || !dimension(size.substr(x + 1))) return false;
    PackId parsed;
    if (!hex(parts[0], parsed.texture) || (part_count == 4 && !hex(parts[3], parsed.palette))) return false;
    id = parsed;
    return true;
}

void set_texture_packs(const std::filesystem::path& load, const std::filesystem::path& dump) {
    std::lock_guard l(g_worker_lock);
    PackWorker* w = g_worker.load(std::memory_order_acquire);
    if (!w) {
        if (load.empty() && dump.empty()) return;  // (nothing yet, nothing wanted)
        w = new PackWorker;
        g_worker.store(w, std::memory_order_release);
    }
    w->configure(load, dump);
}

void set_largest_texture(uint32_t pixels) { g_largest_texture.store(pixels, std::memory_order_relaxed); }

std::span<const uint8_t> tmem() { return {g_tmem, sizeof g_tmem}; }

void wait_texture_packs() {
    if (PackWorker* w = g_worker.load(std::memory_order_acquire)) w->wait_idle();
}

PackStats texture_pack_stats() {
    PackStats s;
    s.files = PackWorker::g_pack_files.load(std::memory_order_relaxed);
    s.hashed = g_pack_hashed.load(std::memory_order_relaxed), s.hash_ns = g_pack_hash_ns.load(std::memory_order_relaxed);
    s.replaced = g_pack_replaced.load(std::memory_order_relaxed);
    s.dumped = PackWorker::g_pack_dumped.load(std::memory_order_relaxed), s.kept = PackWorker::g_pack_kept.load(std::memory_order_relaxed);
    s.skipped = g_pack_skipped.load(std::memory_order_relaxed), s.dropped = g_pack_dropped.load(std::memory_order_relaxed);
    return s;
}

namespace {
void packs_take_loaded(PackWorker* w, Frame& frame);

void packs_retry_deferred(PackWorker* w) {
    if (!g_packs.deferred_loads || !g_packs.files || !w->can_request(g_packs.generation)) return;
    g_packs.deferred_loads = false;
    // The original remains cached while the worker is full. Reuse its recorded dimensions and pack ID.
    for (const auto& [key, entry] : g_cache) {
        if (!entry.waiting || g_packs.requested.contains(entry.pack)) continue;
        const auto file = g_packs.files->find(entry.pack);
        if (file == g_packs.files->end()) continue;
        const auto& [address, format, width, height, levels, palette] = key;
        if (!w->request(g_packs.generation, entry.pack, file->second.path, width, height, levels)) {
            g_packs.deferred_loads = true;
            return;
        }
        g_packs.requested.insert(entry.pack);
    }
}

// The same folders read again (the menu's Reload): only the textures whose file is new, edited or
// gone are made again, and those whose replacement was still being read (asked again under the new
// generation); the replacements read and the textures drawn from them stay.
// `common_names`: files named in the common format are or were in it.
void packs_reread(const PackFiles& now, bool common_names, const std::vector<PackId>& failed_dumps, Frame& frame) {
    std::unordered_set<PackId, PackIdHash> changed;
    size_t gone = 0;
    for (const auto& [id, file] : now)
        if (const auto o = g_packs.files->find(id); o == g_packs.files->end() || !(o->second == file)) changed.insert(id);
    for (const auto& [id, file] : *g_packs.files)
        if (!now.contains(id)) changed.insert(id), ++gone;
    rt::log("texture packs: the folder read again: %zu replacements new or edited, %zu gone", changed.size() - gone, gone);
    for (const PackId& id : g_packs.requested)
        if (!g_packs.ready.contains(id)) changed.insert(id);
    for (const PackId& id : changed) {
        g_packs.requested.erase(id);
        if (const auto r = g_packs.ready.find(id); r != g_packs.ready.end()) {
            g_packs.ready_bytes -= r->second.rgba.size();
            g_packs.ready.erase(r);
        }
    }
    std::erase_if(g_packs.order, [](const PackId& id) { return !g_packs.ready.contains(id); });
    // The next draw decodes failed dumps again. Keep successful dumps and unchanged replacements.
    for (const PackId& id : failed_dumps) {
        g_packs.dumped.erase(id);
        changed.insert(id);
    }
    // (A texture without a replacement is kept under its own identity, not a foreign name's: with such files new,
    // edited or gone, each of those is looked for again.)
    const bool look_again = common_names && !changed.empty();
    for (auto it = g_cache.begin(); it != g_cache.end();)
        if (changed.contains(it->second.pack) || (look_again && !now.contains(it->second.pack))) {
            it = release_cached_texture(frame, it);
        } else {
            ++it;
        }
}

// At a frame's end (the game's thread): a new configuration taken (every texture decoded again, to be
// dumped or replaced as it now says; the same folders again, only what changed: packs_reread), and
// replacements that have arrived put in the cache's way.
void packs_end_frame(Frame& frame) {
    PackWorker* w = g_worker.load(std::memory_order_acquire);
    if (!w) return;
    PackWorker::Config c;
    if (w->take_config(g_packs.generation, c)) {
        const bool was = g_packs.active;
        if (was && g_packs.files && c.files && c.load == g_packs.load &&
            c.dump_generation == g_packs.dump_generation && c.dump == g_packs.dump) {
            packs_reread(*c.files, c.common_names || g_packs.common_names, c.failed_dumps, frame);
            g_packs.generation = c.generation, g_packs.files = std::move(c.files), g_packs.common_names = c.common_names;
            g_packs.active = !g_packs.files->empty() || !g_packs.dump.empty();
            if (!g_packs.active) {  // (nothing left to replace: textures are no longer hashed)
                release_cached_textures(frame);
            }
            packs_take_loaded(w, frame);
            packs_retry_deferred(w);
            return;
        }
        g_packs.generation = c.generation, g_packs.dump_generation = c.dump_generation;
        g_packs.common_names = c.common_names;
        g_packs.files = std::move(c.files), g_packs.load = std::move(c.load), g_packs.dump = std::move(c.dump);
        g_packs.active = (g_packs.files && !g_packs.files->empty()) || !g_packs.dump.empty();
        g_packs.dumped.clear(), g_packs.requested.clear(), g_packs.ready.clear(), g_packs.order.clear(), g_packs.places.clear();
        g_packs.dropped.clear();
        g_packs.ready_bytes = 0;
        g_packs.deferred_loads = false;
        if (was || g_packs.active) {
            release_cached_textures(frame);
        }
    }
    packs_take_loaded(w, frame);
    packs_retry_deferred(w);
    if (!g_packs.dropped.empty() && !g_packs.dump.empty() && w->dump_room()) {
        for (auto it = g_cache.begin(); it != g_cache.end();)
            if (g_packs.dropped.contains(it->second.pack) && !g_packs.dumped.contains(it->second.pack)) {
                it = release_cached_texture(frame, it);
            } else {
                ++it;
            }
        g_packs.dropped.clear();
    }
}

// Replacements that have arrived put in the cache's way (packs_end_frame).
void packs_take_loaded(PackWorker* w, Frame& frame) {
    auto got = w->take_loaded();
    if (got.empty()) return;
    std::unordered_set<PackId, PackIdHash> completed;
    completed.reserve(got.size());
    for (PackWorker::Loaded& d : got) {
        if (d.generation != g_packs.generation) continue;  // (asked for before the folders changed)
        g_packs.ready_bytes += d.r.rgba.size();
        g_packs.order.push_back(d.id);
        g_packs.ready[d.id] = std::move(d.r);
        completed.insert(d.id);
    }
    if (!completed.empty()) {
        for (auto it = g_cache.begin(); it != g_cache.end();)
            if (it->second.waiting && completed.contains(it->second.pack)) {
                it = release_cached_texture(frame, it);
            } else {
                ++it;
            }
    }
    while (g_packs.ready_bytes > Packs::kReady && g_packs.order.size() > 1) {
        const PackId oldest = g_packs.order.front();
        g_packs.order.pop_front();
        if (const auto it = g_packs.ready.find(oldest); it != g_packs.ready.end()) {
            g_packs.ready_bytes -= it->second.rgba.size();
            g_packs.ready.erase(it);
        }
        g_packs.requested.erase(oldest);  // (read again if a texture wants it again)
    }
}
}  // namespace

namespace {
struct PatchesDrawn {
    Frame& frame;
    const std::vector<Patch>& patches;
    const uint8_t* palette;
    uint32_t palette_bytes;
    unsigned tlut_format;
    uint32_t width, height, levels;
    void over(int32_t id) const;
};
}  // namespace

static int32_t texture_lookup(const uint32_t* bp, unsigned map, Frame& frame, uint32_t& w, uint32_t& h, uint32_t mode0,
                              uint32_t mode1, uint32_t image0, uint32_t image3, uint32_t tlut);

void load_tlut(uint32_t source, uint32_t tmem_address, uint32_t bytes) {
    // A load running past TMEM's end, or from where no memory is (a stale pointer): left out, said
    // once, where it stopped the game.
    if (uint64_t{tmem_address} + bytes > sizeof g_tmem || in_memory(source, bytes) < bytes) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true, std::memory_order_relaxed))
            rt::log("textures: a palette load of %u bytes from %08X to TMEM %X runs outside memory: left out", bytes, source, tmem_address);
        return;
    }
    std::memcpy(g_tmem + tmem_address, guest(source, bytes), bytes);
    g_palette_hash_valid = 0;
    for (Memo& m : g_memo)
        if (m.palette_at < tmem_address + bytes && tmem_address < m.palette_end) m.valid = false;
    if (g_dff_use) [[unlikely]] dff_use_memory(source, bytes);
}

int32_t texture_for(const uint32_t* bp, unsigned map, Frame& frame, uint32_t& w, uint32_t& h) {
    const unsigned set = map / 4, i = map % 4;
    const uint32_t mode0 = bp[(set ? 0xA0 : 0x80) + i], mode1 = bp[(set ? 0xA4 : 0x84) + i];
    const uint32_t image0 = bp[(set ? 0xA8 : 0x88) + i], image3 = bp[(set ? 0xB4 : 0x94) + i];
    const uint32_t tlut = bp[(set ? 0xB8 : 0x98) + i];
    const uint32_t regs[5] = {mode0, mode1, image0, image3, tlut};
    Memo& memo = g_memo[map & 7];
    if (memo.valid && std::memcmp(memo.regs, regs, sizeof regs) == 0) {
        w = memo.w, h = memo.h;
        if (trace_setting().count > 0) [[unlikely]] trace_held_memo(memo.at, memo.bytes);
        return memo.id;
    }
    g_lookup_bytes = 0;
    const int32_t id = texture_lookup(bp, map, frame, w, h, mode0, mode1, image0, image3, tlut);
    std::memcpy(memo.regs, regs, sizeof regs);
    memo.id = id, memo.w = w, memo.h = h, memo.valid = true;
    memo.at = (image3 & 0xFFFFFF) << 5, memo.bytes = g_lookup_bytes;
    const unsigned format = (image0 >> 20) & 15;
    memo.palette_at = memo.palette_end = 0;
    if (format >= 8 && format <= 10) {  // (C4 16 entries, C8 256, C14X2 16384, two bytes each)
        memo.palette_at = (tlut & 0x3FF) << 9;
        memo.palette_end = memo.palette_at + (format == 8 ? 16u : format == 9 ? 256u : 16384u) * 2;
    }
    return id;
}

static int32_t texture_lookup(const uint32_t*, unsigned, Frame& frame, uint32_t& w, uint32_t& h, uint32_t mode0, uint32_t mode1,
                       uint32_t image0, uint32_t image3, uint32_t tlut) {
    const uint32_t address = (image3 & 0xFFFFFF) << 5;
    w = (image0 & 0x3FF) + 1;
    h = ((image0 >> 10) & 0x3FF) + 1;
    const unsigned format = (image0 >> 20) & 15;
    if (address == 0) return -1;

    // Formats 7, 11-13 and 15 aren't GX's: such a texture (a register left wild) is drawn as none,
    // where decoding it stopped the game.
    if (format_bits(format) == 0) {
        static bool said = false;
        if (!said) rt::log("textures: a texture at %08X has format %u, which isn't one of GX's: drawn as none", address, format);
        said = true;
        return -1;
    }
    // The texture's first level must be in memory (a level past the end of MEM1 or MEM2 stopped the
    // game; the levels after the first are cut where memory ends, below).
    const uint32_t base_bytes = texture_bytes(format, w, h);
    if (in_memory(address, base_bytes) < base_bytes) {
        static bool said = false;
        if (!said) rt::log("textures: a %ux%u texture at %08X runs past the end of its memory: drawn as none", w, h, address);
        said = true;
        return -1;
    }

    // Mip levels: as many as the sampler can reach, each where it starts in memory (texels back
    // to back, the largest first).
    uint32_t levels = 1;
    if (((mode0 >> 5) & 3) != 0) {
        const uint32_t max_lod = (mode1 >> 8) & 0xFF;
        levels = std::min<uint32_t>((max_lod + 15) / 16 + 1, std::bit_width(std::max(w, h)));  // (3.5: blends levels 3 and 4)
    }
    constexpr uint32_t kMostLevels = 11;  // (1024 a side: 11 levels)
    uint32_t level_at[kMostLevels] = {0};
    uint32_t bytes = base_bytes;
    for (uint32_t l = 1, lw = w, lh = h; l < levels; ++l) {
        lw = std::max(1u, lw / 2);
        lh = std::max(1u, lh / 2);
        const uint32_t more = texture_bytes(format, lw, lh);
        if (in_memory(address, bytes + more) < bytes + more) {
            levels = l;  // (the rest would be past the end of memory)
            break;
        }
        level_at[l] = bytes;
        bytes += more;
    }
    g_lookup_bytes = bytes;

    // EFB copies over the texture's memory (any of its levels), while memory holds what each left
    // there, oldest first.
    thread_local std::vector<CopyEntry*> over;
    over.clear();
    CopyEntry* same_place = nullptr;  // the newest copy of the texture's size at its address (of any format)
    if (!g_copies.empty()) {
        const uint32_t from = address > g_copy_span_most ? address - g_copy_span_most : 0;
        for (auto it = g_copies.lower_bound(from), end = g_copies.lower_bound(address + bytes); it != end; ++it) {
            CopyEntry& c = it->second;
            if (it->first + c.span <= address || c.ram != copy_hash(it->first, c.row, c.rows, c.stride)) continue;
            over.push_back(&c);
            if (it->first == address && c.width == w && c.height == h && (!same_place || c.serial > same_place->serial)) same_place = &c;
        }
        std::sort(over.begin(), over.end(), [](const CopyEntry* a, const CopyEntry* b) { return a->serial < b->serial; });
    }
    // The newest copy that is the texture itself (its address, size, format and rows): drawn as it
    // is, unless a newer copy lies over part of it; what is older than it is wholly under it.
    const uint32_t bits = format_bits(format);
    const TileShape tiles = tile_shape(bits);
    const uint32_t row_bytes = (w + tiles.w - 1) / tiles.w * tiles.bytes;
    size_t first_seen = 0;
    for (size_t i = over.size(); i-- > 0;) {
        CopyEntry& c = *over[i];
        if (c.address == address && c.natural == format && c.width == w && c.height == h && c.stride == row_bytes) {
            // An EFB copy has one image level. Assemble it with the remaining levels in RAM
            // when the sampler can see more than level zero.
            if (levels == 1 && i + 1 == over.size()) {
                c.used = g_frame;
                return c.id;
            }
            first_seen = i;
            break;
        }
    }
    // The patches: each copy whose texels are the texture's size in memory, read as the texture's
    // format (a palette format's through its palette; not CMPR), as rectangles of its picture over
    // the texture's level the copy's memory starts in, tile row by tile row where its rows land.
    thread_local std::vector<Patch> patches;
    patches.clear();
    uint64_t copies_mix = 0;
    if (format <= 10 && bits != 0) {
        constexpr size_t kMostPatches = 1024;
        for (size_t i = first_seen; i < over.size() && patches.size() < kMostPatches; ++i) {
            CopyEntry& c = *over[i];
            int64_t delta = int64_t(c.address) - int64_t(address);
            if (c.bits != bits || c.natural > 6 || delta % tiles.bytes != 0 || c.stride % tiles.bytes != 0) continue;
            // The level the copy starts in (one starting before the texture: the first).
            uint32_t level = 0;
            while (level + 1 < levels && delta >= int64_t(level_at[level + 1])) ++level;
            delta -= int64_t(level_at[level]);
            const uint32_t lw = std::max(1u, w >> level), lh = std::max(1u, h >> level);
            const uint32_t tw = (lw + tiles.w - 1) / tiles.w, th = (lh + tiles.h - 1) / tiles.h;
            const int64_t total_tiles = int64_t(tw) * th;
            const uint32_t cw = (c.width + tiles.w - 1) / tiles.w, ch = (c.height + tiles.h - 1) / tiles.h;
            const size_t before = patches.size();
            for (uint32_t ty = 0; ty < ch && patches.size() < kMostPatches; ++ty) {
                const int64_t j0 = (delta + int64_t(ty) * c.stride) / tiles.bytes;  // the level's tile the row starts at
                for (uint32_t tx = j0 < 0 ? uint32_t(std::min<int64_t>(cw, -j0)) : 0; tx < cw && patches.size() < kMostPatches;) {
                    const int64_t j = j0 + tx;
                    if (j >= total_tiles) break;
                    const uint32_t col = uint32_t(j % tw), row = uint32_t(j / tw);
                    const uint32_t n = std::min(cw - tx, tw - col);
                    Patch p{};
                    p.copy = c.id;
                    p.src[0] = tx * tiles.w, p.src[1] = ty * tiles.h;
                    p.dst[0] = col * tiles.w, p.dst[1] = row * tiles.h;
                    p.src[2] = std::min({n * tiles.w, c.width - p.src[0], lw - p.dst[0]});
                    p.src[3] = std::min({tiles.h, c.height - p.src[1], lh - p.dst[1]});
                    p.from = uint8_t(c.natural), p.to = uint8_t(format);
                    p.level = uint8_t(level);
                    tx += n;
                    // (The same columns a tile row on in both: the rectangle above made taller.)
                    if (patches.size() > before) {
                        Patch& last = patches.back();
                        if (last.copy == p.copy && last.src[0] == p.src[0] && last.src[2] == p.src[2] && last.dst[0] == p.dst[0] &&
                            last.src[3] % tiles.h == 0 && last.src[1] + last.src[3] == p.src[1] && last.dst[1] + last.src[3] == p.dst[1]) {
                            last.src[3] += p.src[3];
                            continue;
                        }
                    }
                    patches.push_back(p);
                }
            }
            if (patches.size() > before) {
                c.used = g_frame;
                copies_mix = (copies_mix ^ (uint64_t(uint32_t(c.id)) | c.serial << 32)) * 0x9E3779B97F4A7C15ull + 1;
            }
            if (patches.size() >= kMostPatches) {
                static bool said = false;
                if (!said) rt::log("textures: EFB copies over a %ux%u texture at %08X make over %zu rectangles: the rest left out", w, h, address, kMostPatches);
                said = true;
            }
        }
    }
    // A copy of the texture's size at its address that no patch could use (another texel size):
    // drawn as the copy's picture, as before, rather than memory the copy never wrote.
    if (patches.empty() && same_place) {
        same_place->used = g_frame;
        return same_place->id;
    }
    const uint8_t* src = guest(address, bytes);
    if (g_dff_use) [[unlikely]] dff_use_memory(address, bytes);
    const uint8_t* palette = nullptr;
    uint32_t palette_bytes = 0;
    uint64_t palette_hash = 0;
    const unsigned tf = (tlut >> 10) & 3;
    if (format >= 8 && format <= 10) {
        const uint32_t offset = (tlut & 0x3FF) << 9;
        const uint32_t entries = format == 8 ? 16 : format == 9 ? 256 : 16384;
        palette_bytes = entries * 2;
        if (offset + palette_bytes > sizeof g_tmem) {  // (drawn as none: it stopped the game)
            static std::atomic<bool> said{false};
            if (!said.exchange(true, std::memory_order_relaxed))
                rt::log("textures: the palette of a texture at %08X runs past TMEM's end: drawn as none", address);
            return -1;
        }
        palette = g_tmem + offset;
        palette_hash = (format == 8 ? hash_bytes(palette, palette_bytes) : palette_hash_for(palette, offset, palette_bytes)) ^ tf;
    }
    RecorderStats& st = recorder_stats();
    st.texture_lookups.fetch_add(1, std::memory_order_relaxed);
    const uint64_t h0 = now_ns();
    // (With copies drawn over it, the copies are part of what it is: another copy, another texture.)
    const uint64_t hash = hash_texture(address, src, bytes);
    st.hash_ns.fetch_add(now_ns() - h0, std::memory_order_relaxed);
    const Key key{address, format, w, h, levels, palette_hash};
    // Keep the insertion point if this texture is missing.
    auto it = g_cache.lower_bound(key);
    const bool found = it != g_cache.end() && !(key < it->first);
    if (found && it->second.hash == hash && it->second.copies == copies_mix) {
        it->second.used = g_frame;
        return it->second.id;
    }
    // Copies drawn over a texture (shadows, a Mii's face parts in Boxing) are mostly made again each
    // frame, in the same places, over memory that hasn't changed: each one was a new texture,
    // decoded and uploaded again from memory (Boxing: 14 a frame, 460 KB), only for the copies to be
    // drawn over it. Its picture on the GPU is already that memory with the last frame's copies over
    // the same rectangles, which the new copies cover wholly: they are drawn over it again instead.
    const uint64_t layout = patch_layout(patches);
    PatchesDrawn drawn{frame, patches, palette, palette_bytes, tf, w, h, levels};
    if (found && it->second.hash == hash && layout != 0 && it->second.layout == layout) {
        it->second.used = g_frame, it->second.copies = copies_mix;
        st.recomposed.fetch_add(1, std::memory_order_relaxed);
        drawn.over(it->second.id);
        return it->second.id;
    }
    // Why it is decoded, counted for the stats line (and said for the first n decoded from frame f on,
    // RP_TEXTURE_TRACE=<n>[@<f>]: what the game changes each frame).
    const char* why = !found ? "new" : it->second.hash != hash ? "its memory written" : "the EFB copies over it changed";
    (!found ? st.decoded_new : it->second.hash != hash ? st.decoded_written : st.decoded_copies).fetch_add(1, std::memory_order_relaxed);
    static long trace_left = trace_setting().count;
    if (trace_left > 0 && g_frame >= trace_setting().from) [[unlikely]] {
        --trace_left;
        rt::log("textures: frame %llu: decoding %ux%u format %u (%u levels, %u bytes, palette %016llx) at %08X: %s, %zu copies over it",
                static_cast<unsigned long long>(g_frame), w, h, format, levels, bytes, static_cast<unsigned long long>(palette_hash), address, why,
                patches.empty() ? size_t{0} : over.size() - first_seen);
    }
    Texture t;
    t.id = g_next_id++;
    t.width = w;
    t.height = h;
    t.levels = levels;
    const size_t base_rgba_bytes = size_t(w) * h * 4;
    size_t total = base_rgba_bytes;
    for (uint32_t l = 1, lw = w, lh = h; l < levels; ++l) {
        lw = std::max(1u, lw / 2);
        lh = std::max(1u, lh / 2);
        total += size_t(lw) * lh * 4;
    }
    t.rgba.resize(total);
    const uint8_t* const data = src;
    const uint64_t d0 = now_ns();
    decode_texture(format, src, w, h, palette, tf, t.rgba.data());
    size_t at = base_rgba_bytes;
    for (uint32_t l = 1, lw = w, lh = h; l < levels; ++l) {
        src += texture_bytes(format, lw, lh);
        lw = std::max(1u, lw / 2);
        lh = std::max(1u, lh / 2);
        decode_texture(format, src, lw, lh, palette, tf, t.rgba.data() + at);
        at += size_t(lw) * lh * 4;
    }
    st.decode_ns.fetch_add(now_ns() - d0, std::memory_order_relaxed);
    st.textures_decoded.fetch_add(1, std::memory_order_relaxed);
    st.texture_bytes.fetch_add(bytes, std::memory_order_relaxed);
    PackId pack;
    bool waiting = false;
    // (Not one with copies over it: its memory isn't the picture drawn.)
    if (g_packs.active && patches.empty()) [[unlikely]] waiting = pack_texture(t, pack, format, address, data, bytes, palette, palette_bytes, tf);
    // Count the bytes actually held, including a texture pack's replacement.
    const int32_t id = t.id;
    const Entry entry{id, hash, g_frame, copies_mix, layout, pack, waiting, std::max(total, t.rgba.size())};
    if (found) {
        frame.released.push_back(it->second.id);
        g_cache_bytes -= it->second.bytes;
        it->second = entry;
    } else {
        g_cache.emplace_hint(it, key, entry);
    }
    g_cache_bytes += entry.bytes;
    frame.textures.push_back(std::move(t));
    drawn.over(id);
    return id;
}

// The patches drawn over texture `id` (a composite): a palette format's colours for the patches'
// indices (copy.frag), 256 a row, made as a texture of this frame, released with it (the
// composite keeps none of it). Nothing without patches.
void PatchesDrawn::over(int32_t id) const {
    if (patches.empty()) return;
    int32_t palette_id = -1;
    if (palette) {
        Texture pal;
        pal.id = palette_id = g_next_id++;
        const uint32_t entries = palette_bytes / 2;
        pal.width = std::min(entries, 256u);
        pal.height = (entries + 255) / 256;
        pal.levels = 1;
        pal.rgba.resize(size_t(pal.width) * pal.height * 4);
        for (uint32_t i = 0; i < entries; ++i) gx::palette(pal.rgba.data() + size_t(i) * 4, palette, i, tlut_format);
        frame.textures.push_back(std::move(pal));
        frame.released.push_back(palette_id);
    }
    Composite comp{id, width, height, uint32_t(frame.patches.size()), uint32_t(patches.size())};
    comp.levels = levels;
    comp.palette = palette_id;
    frame.composites.push_back(comp);
    frame.patches.insert(frame.patches.end(), patches.begin(), patches.end());
    frame.packets.push_back({Packet::kCompose, uint32_t(frame.composites.size() - 1)});
}

int32_t texture_from_copy(uint32_t address, uint32_t w, uint32_t h, uint32_t format, Frame& frame, uint32_t stride) {
    address &= 0x1FFFFFFFu;
    const uint32_t bits = copy_bits(format);
    const TileShape tiles = tile_shape(bits ? bits : 32);
    const uint32_t row = (w + tiles.w - 1) / tiles.w * tiles.bytes, rows = (h + tiles.h - 1) / tiles.h;
    // (A stride under the copy's own row, 0 when the game never set one: its rows back to back.)
    if (stride < row) stride = row;
    const uint32_t span = rows ? (rows - 1) * stride + row : 0;
    // The maps whose memory it lies over look again (the copies it removes below are at its
    // address, so under it too); the others' answers stand.
    for (Memo& m : g_memo)
        if (m.bytes && m.at < address + span && address < m.at + m.bytes) m.valid = false;
    // Copies this one writes over wholly go: at its address, its rows apart, none wider or taller.
    for (auto [it, end] = g_copies.equal_range(address); it != end;) {
        const CopyEntry& c = it->second;
        if (c.stride == stride && c.row <= row && c.rows <= rows) {
            frame.released.push_back(c.id);
            it = g_copies.erase(it);
        } else {
            ++it;
        }
    }
    // (At most eight at one address, the oldest going first: copies made smaller and smaller there,
    // none covering the one before, would otherwise pile up while memory stays as it is.)
    constexpr size_t kMostAtOnePlace = 8;
    if (g_copies.count(address) >= kMostAtOnePlace) {
        auto [it, end] = g_copies.equal_range(address);
        auto oldest = it;
        for (; it != end; ++it)
            if (it->second.serial < oldest->second.serial) oldest = it;
        frame.released.push_back(oldest->second.id);
        g_copies.erase(oldest);
    }
    CopyEntry e{g_next_id++, address, row, rows, w, h, bits, copy_natural(format), stride, span, copy_hash(address, row, rows, stride), g_frame, ++g_copy_serial};
    g_copy_span_most = std::max(g_copy_span_most, span);
    g_copies.emplace(address, e);
    return e.id;
}

void textures_invalidated() {
    if (!watching()) g_hashed.clear();  // (watching: a hash holds until its pages are written, or a hot part's until now)
    ++g_hash_epoch, ++g_frame_invalidations;
    forget_memo();
}

// The cache's bound besides time (kCacheEntries, kCacheBytes): past either, the textures least
// recently drawn go until a quarter of the room is free again, never one the frame just ended drew
// (a scene that draws more than that keeps them all, as before).
void bound_cache(Frame& frame) {
    if (g_cache.size() <= 64) return;  // (64 of GX's largest are under kCacheBytes)
    if (g_cache.size() <= kCacheEntries && g_cache_bytes <= kCacheBytes) return;
    std::vector<std::map<Key, Entry>::iterator> old;
    for (auto it = g_cache.begin(); it != g_cache.end(); ++it)
        if (it->second.used + 1 < g_frame) old.push_back(it);
    std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a->second.used < b->second.used; });
    for (const auto& it : old) {
        if (g_cache.size() <= kCacheEntries / 4 * 3 && g_cache_bytes <= kCacheBytes / 4 * 3) break;
        release_cached_texture(frame, it);
    }
}

// textures_lost: how often it was asked, and how often the recorder's thread has done it.
namespace {
std::atomic<uint32_t> g_age_asked{0};
uint32_t g_age = 0;
// keep_copy's, by the copy's id, and those the next frame brings.
struct KeptCopy {
    uint32_t w, h;
    std::vector<uint8_t> rgba;
};
std::mutex g_kept_lock;
std::unordered_map<int32_t, KeptCopy> g_kept;
std::atomic<size_t> g_kept_bytes{0};
std::vector<int32_t> g_to_bring;
}  // namespace
void keep_copy(int32_t id, uint32_t w, uint32_t h, std::vector<uint8_t> rgba, size_t most) {
    std::lock_guard lock(g_kept_lock);
    if (g_kept_bytes + rgba.size() > most) return;
    if (const size_t bytes = rgba.size(); g_kept.try_emplace(id, KeptCopy{w, h, std::move(rgba)}).second) g_kept_bytes += bytes;
}
void copy_gone(int32_t id) {
    if (g_kept_bytes == 0) return;
    std::lock_guard lock(g_kept_lock);
    if (const auto it = g_kept.find(id); it != g_kept.end()) g_kept_bytes -= it->second.rgba.size(), g_kept.erase(it);
}
void textures_begin_frame(Frame& frame) {
    if (g_to_bring.empty()) return;
    std::lock_guard lock(g_kept_lock);
    for (const int32_t id : g_to_bring)
        if (const auto it = g_kept.find(id); it != g_kept.end()) {
            const KeptCopy& k = it->second;
            Texture t{};
            t.id = id, t.width = k.w, t.height = k.h, t.levels = 1, t.rgba = k.rgba;
            frame.textures.push_back(std::move(t));
        }
    g_to_bring.clear();
}
uint32_t textures_age() { return g_age_asked.load(std::memory_order_acquire); }
void textures_lost() { g_age_asked.fetch_add(1, std::memory_order_release); }

uint64_t texture_content(int32_t id) {
    for (const auto& [key, e] : g_cache) {
        if (e.id != id) continue;
        const auto& [address, format, w, h, levels, palette] = key;
        const uint64_t shape = uint64_t{format} << 32 | uint64_t{levels} << 24 | uint64_t{w} << 12 | h;
        return (e.hash ^ palette * 31 ^ shape * 0x9E3779B97F4A7C15ull) | 1;
    }
    return 0;
}

void textures_end_frame(Frame& frame) {
    frame.textures_age = g_age;
    if (const uint32_t asked = textures_age(); asked != g_age) [[unlikely]] {
        g_age = asked;
        g_cache.clear();
        g_cache_bytes = 0;
        // (The renderer is gone, and with it every copy but those kept.)
        std::lock_guard lock(g_kept_lock);
        std::erase_if(g_copies, [](const auto& c) { return !g_kept.contains(c.second.id); });
        g_to_bring.clear();
        for (const auto& [address, c] : g_copies) g_to_bring.push_back(c.id);
        std::erase_if(g_kept, [](const auto& k) {  // (released in a frame that was dropped)
            if (std::find(g_to_bring.begin(), g_to_bring.end(), k.first) != g_to_bring.end()) return false;
            g_kept_bytes -= k.second.rgba.size();
            return true;
        });
    }
    packs_end_frame(frame);
    // Dump places not seen for kQuick frames count as new when seen again: kept, they grew by one for
    // every place ever dumped from (a long dumping session's slow leak). Forgotten every ten seconds.
    if (g_frame % 600 == 0 && !g_packs.places.empty())
        std::erase_if(g_packs.places, [](const auto& e) { return g_frame - e.second.frame >= Packs::kQuick; });
    if (trace_setting().count > 0 && watching()) [[unlikely]] trace_faults(g_frame);
    ++g_frame;
    if (!watching()) {
        g_hashed.clear();
    } else {
        // Hits only postpone expiry. Skip scanning until an existing hash could expire.
        constexpr unsigned kHashKeep = 600;
        static unsigned until_hash_sweep = kHashKeep + 1;
        if (--until_hash_sweep == 0) {
            until_hash_sweep = kHashKeep + 1;
            for (auto it = g_hashed.begin(); it != g_hashed.end();) {
                const uint64_t age = g_hash_frame - it->second.frame;
                if (age > kHashKeep) {
                    it = g_hashed.erase(it);
                } else {
                    until_hash_sweep = std::min(until_hash_sweep, static_cast<unsigned>(kHashKeep + 1 - age));
                    ++it;
                }
            }
        }
    }
    ++g_hash_frame, ++g_hash_epoch;
    g_frame_epoch = g_hash_epoch, g_frame_invalidations = 0;
    forget_memo();
    bound_cache(frame);
    constexpr uint64_t kKeep = 600;  // ten seconds unused
    static uint64_t until_sweep = kKeep + 1;
    if (--until_sweep != 0) return;

    // The next possible expiry is set by the oldest surviving entry. A new
    // entry or a cache hit can only move its own deadline later.
    until_sweep = kKeep + 1;
    for (auto it = g_cache.begin(); it != g_cache.end();) {
        const uint64_t age = g_frame - it->second.used;
        if (age > kKeep) {
            it = release_cached_texture(frame, it);
        } else {
            until_sweep = std::min(until_sweep, kKeep + 1 - age);
            ++it;
        }
    }
    // An EFB copy is only on the GPU: its memory never got what the console's copy writes, so once
    // dropped it can't be decoded again (a blank texture, or whatever the memory held before). So,
    // as Dolphin's texture cache, a copy unused that long goes only when its memory no longer holds
    // what it did (the game wrote over it: it can never be found again); otherwise it stays, and is
    // looked at again a sweep later. Wii Sports makes each player's Mii face (eyes, eyebrows and
    // mouth: a copy) as the game starts, then shows it at "Play with this Mii" a minute later.
    // (The largest span is found again from those that stay: it only grew, so one large copy made
    // once, a full-screen one, had every lookup after it search that far below each texture.)
    uint32_t span_most = 0;
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        const uint64_t age = g_frame - it->second.used;
        if (age <= kKeep) {
            until_sweep = std::min(until_sweep, kKeep + 1 - age);
            span_most = std::max(span_most, it->second.span);
            ++it;
        } else if (it->second.ram != copy_hash(it->first, it->second.row, it->second.rows, it->second.stride)) {
            frame.released.push_back(it->second.id);
            it = g_copies.erase(it);
        } else {
            span_most = std::max(span_most, it->second.span);
            ++it;  // (checked again at the next sweep, at most kKeep + 1 frames on)
        }
    }
    g_copy_span_most = span_most;
}

}  // namespace rp::gx
