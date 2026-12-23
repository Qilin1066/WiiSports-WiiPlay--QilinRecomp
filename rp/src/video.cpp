// Frames from the guest to the window (video.hpp).
//
// VI names an external frame buffer; the renderer's EFB copy to that address
// is shown (main.cpp). Without one (no renderer, or a frame buffer the CPU
// wrote), the frame buffer in guest memory is converted on the CPU: YUV
// 4:2:2 (Y0 U Y1 V per pair of pixels, BT.601 studio range).
#include "video.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif

#include "gx.hpp"
#include "qilin/rt/system.hpp"

namespace rp {
namespace rt = qilin::rt;

namespace {
std::mutex g_lock;
std::condition_variable g_cv;
uint64_t g_sequence = 0;
std::atomic<uint64_t> g_sequence_seen{0};  // g_sequence, for xfb_sequence
uint32_t g_xfb = 0, g_width = 0, g_height = 0;

uint8_t clamp(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }
}  // namespace

void show_frame(uint32_t xfb, uint32_t width, uint32_t height) {
    {
        std::lock_guard l(g_lock);
        g_xfb = xfb;
        g_width = width;
        g_height = height;
        ++g_sequence;
        g_sequence_seen.store(g_sequence, std::memory_order_release);
    }
    g_cv.notify_one();
    // The main thread may be waiting for the renderer's next frame, not for this (main.cpp): it
    // shows this picture now, not when a frame comes or its wait ends (up to 4 ms later).
    gx::wake_frame_waiter();
}

uint64_t xfb_sequence() { return g_sequence_seen.load(std::memory_order_acquire); }

bool take_xfb(uint64_t* sequence, unsigned timeout_ms, uint32_t& xfb, uint32_t& width, uint32_t& height) {
    // A nonblocking poll with no new publication needs no mutex. A changed
    // sequence still takes the lock for a consistent frame and its metadata.
    if (!timeout_ms && g_sequence_seen.load(std::memory_order_acquire) == *sequence) return false;
    std::unique_lock l(g_lock);
    if (g_sequence == *sequence &&
        (!timeout_ms || !g_cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return g_sequence != *sequence; })))
        return false;
    *sequence = g_sequence;
    xfb = g_xfb;
    width = g_width;
    height = g_height;
    return true;
}

bool take_frame(uint64_t* sequence, unsigned timeout_ms, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    uint32_t xfb;
    if (!take_xfb(sequence, timeout_ms, xfb, width, height)) return false;
    const uint32_t va = (xfb & 0x3FFFFFFFu) | 0x80000000u;  // physical or uncached: the cached view
    // (The size is the game's render mode's, up to 65535 each way: read only inside MEM1 or MEM2.
    // One past the end, VI set part way through a change of mode, is shown black and said once;
    // it stopped the game.)
    const uint64_t end = uint64_t{va} + uint64_t{width} * height * 2;
    const bool inside = end <= 0x81800000u || (va >= 0x90000000u && end <= 0x94000000u);
    if (xfb != 0 && !inside) {
        static bool said = false;
        if (!said) rt::log("video: VI shows a %ux%u frame buffer at %08X, past the end of the console's memory: shown black", width, height, xfb);
        said = true;
    }
    if (xfb == 0 || width == 0 || height == 0 || width % 2 || !inside) {  // black
        width = width ? width : 640;
        height = height ? height : 480;
        rgba.resize(size_t{width} * height * 4);
        constexpr auto opaque_black = [] {
            std::array<uint8_t, 32> pixels{};
            for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
            return pixels;
        }();
        size_t i = 0;
        for (; rgba.size() - i >= opaque_black.size(); i += opaque_black.size())
            std::memcpy(rgba.data() + i, opaque_black.data(), opaque_black.size());
        for (; i < rgba.size(); i += 4)
            std::memcpy(rgba.data() + i, opaque_black.data(), 4);
        return true;
    }
    rgba.resize(size_t{width} * height * 4);
    const uint8_t* src = rt::guest_ptr(va);
    uint8_t* out = rgba.data();
    size_t remaining = size_t{width} * height;
#if defined(__x86_64__) || defined(_M_X64)
    const __m128i y_mask = _mm_set1_epi16(0xff);
    const __m128i y_bias = _mm_set1_epi16(16);
    const __m128i uv_bias = _mm_set1_epi16(128);
    const __m128i y_mul = _mm_set1_epi32(298);
    const __m128i r_mul = _mm_setr_epi16(0, 409, 0, 409, 0, 409, 0, 409);
    const __m128i g_mul = _mm_setr_epi16(-100, -208, -100, -208, -100, -208, -100, -208);
    const __m128i b_mul = _mm_setr_epi16(516, 0, 516, 0, 516, 0, 516, 0);
    const __m128i round = _mm_set1_epi32(128);
    const __m128i zero = _mm_setzero_si128();
    for (; remaining >= 8; remaining -= 8, src += 16, out += 32) {
        const __m128i packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
        const __m128i y = _mm_sub_epi16(_mm_and_si128(packed, y_mask), y_bias);
        const __m128i uv = _mm_sub_epi16(_mm_srli_epi16(packed, 8), uv_bias);
        // Each chroma pair applies to two luma samples.
        const __m128i uv0 = _mm_unpacklo_epi32(uv, uv);
        const __m128i uv1 = _mm_unpackhi_epi32(uv, uv);
        const __m128i y0 = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(y, zero), y_mul), round);
        const __m128i y1 = _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(y, zero), y_mul), round);
        const auto channel = [&](const __m128i coefficients) {
            const __m128i low = _mm_srai_epi32(_mm_add_epi32(y0, _mm_madd_epi16(uv0, coefficients)), 8);
            const __m128i high = _mm_srai_epi32(_mm_add_epi32(y1, _mm_madd_epi16(uv1, coefficients)), 8);
            return _mm_packus_epi16(_mm_packs_epi32(low, high), zero);
        };
        const __m128i rg = _mm_unpacklo_epi8(channel(r_mul), channel(g_mul));
        const __m128i ba = _mm_unpacklo_epi8(channel(b_mul), _mm_set1_epi32(-1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out), _mm_unpacklo_epi16(rg, ba));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 16), _mm_unpackhi_epi16(rg, ba));
    }
#endif
    for (; remaining; remaining -= 2, src += 4, out += 8) {
        const int u = src[1] - 128, v = src[3] - 128;
        for (int k = 0; k < 2; ++k) {
            const int y = 298 * (src[2 * k] - 16);  // 1.164 in 8.8
            out[4 * k] = clamp((y + 409 * v + 128) >> 8);
            out[4 * k + 1] = clamp((y - 100 * u - 208 * v + 128) >> 8);
            out[4 * k + 2] = clamp((y + 516 * u + 128) >> 8);
            out[4 * k + 3] = 255;
        }
    }
    return true;
}

}  // namespace rp
