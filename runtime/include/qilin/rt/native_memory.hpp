// Native versions of the RVL SDK's copy and fill loops for cached guest RAM.
// The lifter selects these by the original function's instruction fingerprint.
#pragma once

#include "qilin/rt/cpu.hpp"

namespace qilin::rt {

namespace native_memory_detail {

// Keep a native operation short so the lifted loop can deliver interrupts
// during larger transfers. Uncached aliases and devices use the lifted path.
constexpr uint32_t kMaxBytes = 256 * 1024;

inline bool cached_ram(uint32_t address, uint32_t size) {
    return address - 0x80000000u <= 0x01800000u - size || address - 0x90000000u <= 0x04000000u - size;
}

inline bool can_copy(uint32_t dst, uint32_t src, uint32_t size) {
    return size <= kMaxBytes && cached_ram(dst, size) && cached_ram(src, size) && !poll_due();
}

}  // namespace native_memory_detail

inline bool try_native_memcpy_2007(Cpu& c) {
    const uint32_t dst = c.r[3], src = c.r[4], size = c.r[5];
    if (size < 16 || !native_memory_detail::can_copy(dst, src, size)) return false;

    // The original copies backwards whenever the source is below the destination.
    const uint32_t last = src < dst ? 0 : size - 1;
    c.r[0] = c.mem[src + last];
    c.r[4] = src + last;
    c.r[5] = 0;
    c.r[6] = dst + last;
    c.cr = (c.cr & 0x0FFFFFFFu) | (record(0, c.xer_so) << 28);
    c.xer_ca = 1;
    std::memmove(c.mem + dst, c.mem + src, size);
    return true;
}

inline bool try_native_memcpy_2009(Cpu& c) {
    const uint32_t dst = c.r[3], src = c.r[4], size = c.r[5];
    if (size < 128 || dst == src || !native_memory_detail::can_copy(dst, src, size)) return false;

    const bool reverse = src < dst;
    const uint32_t dst_align = (dst + (reverse ? size : 0)) & 7u;
    const uint32_t src_align = (src + (reverse ? size : 0)) & 7u;
    const uint32_t mismatch = dst_align ^ src_align;
    uint32_t condition = mismatch;
    c.r[10] = dst_align;
    c.r[11] = mismatch;
    if (mismatch) {
        // Different alignments use the byte loop, with its original exit registers.
        c.r[6] = 128;
        if (reverse) {
            c.r[4] = src;
            c.r[12] = dst;
            c.r[9] = c.mem[src];
        } else {
            c.r[7] = src + size - 1;
            c.r[8] = dst + size - 1;
            c.r[9] = c.mem[src + size - 1];
        }
    } else {
        // Same alignment: the original peels bytes to align, copies groups of
        // four doubles, then handles the remainder. Keep its final FPR bits.
        const uint32_t peel = reverse ? dst_align : (8u - dst_align) & 7u;
        const uint32_t remaining = size - peel;
        const uint32_t tail = remaining & 31u;
        const uint32_t last_block = reverse ? src + tail : src + size - tail - 32;
        for (unsigned i = 0; i < 4; ++i) {
            const uint32_t address = last_block + 8 * (reverse ? 3 - i : i);
            c.ps0[1 + i] = std::bit_cast<double>(read64(c, address));
        }
        c.r[5] = remaining;
        c.r[6] = tail;
        c.r[9] = 0;
        if (tail) c.r[9] = c.mem[reverse ? src : src + size - 1];
        else if (peel) c.r[9] = c.mem[reverse ? src + size - peel : src + peel - 1];
        if (reverse) {
            c.r[4] = src;
            c.r[12] = dst;
        } else {
            c.r[4] = src + size - (tail != 0);
            c.r[8] = dst + size - (tail != 0);
        }
        condition = tail;
    }
    c.ctr = 0;
    c.cr = (c.cr & 0x00FFF0FFu) | (record(condition, c.xer_so) << 28) |
           (compare_unsigned(src, dst, c.xer_so) << 24) | (compare_unsigned(size, 128, c.xer_so) << 8);
    std::memmove(c.mem + dst, c.mem + src, size);
    return true;
}

inline bool try_native_fill_mem(Cpu& c) {
    const uint32_t dst = c.r[3], size = c.r[5];
    if (size < 32 || size > native_memory_detail::kMaxBytes ||
        !native_memory_detail::cached_ram(dst, size) || poll_due()) return false;

    const uint32_t value = c.r[4] & 0xFFu;
    const uint32_t end = dst + size;
    // The SDK's memset wrapper keeps its own return value. Reproduce the
    // fill helper's cursor, packed fill word, and condition state on exit.
    c.r[0] = 0;
    c.r[3] = (end & ~3u) - 4;
    if (value != 0) c.r[4] = value * 0x101u;
    c.r[5] = 0;
    c.r[6] = end - 1;
    c.r[7] = value * 0x01010101u;
    c.cr = (c.cr & 0x0FFFFFFFu) | (record(0, c.xer_so) << 28);
    c.xer_ca = 1;
    std::memset(c.mem + dst, static_cast<int>(value), size);
    return true;
}

}  // namespace qilin::rt
