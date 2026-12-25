// Texture packs made for the common GameCube and Wii format of file names, so that a ready pack loads as
// it is: tex1_<width>x<height>[_m]_<hash>[_<palette hash or $>]_<format>.png. The hashes are XXH64 (its
// public description: github.com/Cyan4973/xxHash, doc/xxhash_spec.md), seed 0, of the texture's first
// level as the game holds it, and of the palette's entries from the least the texture uses to the most.
// $ takes any palette. _m marks a texture with smaller levels; those (_mip1 and on) are made from the
// first here, and an _arb file, whose levels differ on purpose, is taken as an ordinary one.
#pragma once

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <utility>

namespace rp::gx {

inline uint64_t xxh64(const uint8_t* p, size_t n) {
    constexpr uint64_t p1 = 0x9E3779B185EBCA87ull, p2 = 0xC2B2AE3D27D4EB4Full, p3 = 0x165667B19E3779F9ull, p4 = 0x85EBCA77C2B2AE63ull,
                       p5 = 0x27D4EB2F165667C5ull;
    const auto word = [](const uint8_t* at) {
        uint64_t v;
        std::memcpy(&v, at, 8);
        return v;
    };
    const auto round = [](uint64_t acc, uint64_t v) { return std::rotl(acc + v * p2, 31) * p1; };
    const uint8_t* const end = p + n;
    uint64_t h = p5;
    if (n >= 32) {
        uint64_t lane[4] = {p1 + p2, p2, 0, uint64_t{0} - p1};
        for (; end - p >= 32; p += 32)
            for (unsigned i = 0; i < 4; ++i) lane[i] = round(lane[i], word(p + 8 * i));
        h = std::rotl(lane[0], 1) + std::rotl(lane[1], 7) + std::rotl(lane[2], 12) + std::rotl(lane[3], 18);
        for (const uint64_t l : lane) h = (h ^ round(0, l)) * p1 + p4;
    }
    h += n;
    for (; end - p >= 8; p += 8) h = std::rotl(h ^ round(0, word(p)), 27) * p1 + p4;
    if (end - p >= 4) {
        uint32_t v;
        std::memcpy(&v, p, 4);
        h = std::rotl(h ^ v * p1, 23) * p2 + p3;
        p += 4;
    }
    for (; p < end; ++p) h = std::rotl(h ^ *p * p5, 11) * p1;
    h ^= h >> 33, h *= p2, h ^= h >> 29, h *= p3, h ^= h >> 32;
    return h;
}

// The least and the most palette entry a C4, C8 or C14X2 texture (formats 8 to 10) uses.
inline std::pair<uint32_t, uint32_t> palette_used(unsigned format, const uint8_t* data, size_t bytes) {
    uint32_t least = 0xFFFF, most = 0;
    const auto use = [&](uint32_t i) { least = std::min(least, i), most = std::max(most, i); };
    if (format == 8)
        for (size_t i = 0; i < bytes; ++i) use(data[i] >> 4), use(data[i] & 15u);
    else if (format == 9)
        for (size_t i = 0; i < bytes; ++i) use(data[i]);
    else
        for (size_t i = 0; i + 1 < bytes; i += 2) use((uint32_t(data[i]) << 8 | data[i + 1]) & 0x3FFFu);
    return {least > most ? 0 : least, most};
}

struct CommonPackName {
    unsigned format = 0, width = 0, height = 0;
    uint64_t texture = 0, palette = 0;
    bool any_palette = false;
};

// A file's name read. False: not one of these, or one of a texture's smaller levels.
inline bool parse_common_pack_name(std::string_view name, CommonPackName& out) {
    constexpr std::string_view kStart = "tex1_";
    if (!name.starts_with(kStart) || !name.ends_with(".png")) return false;
    name.remove_prefix(kStart.size()), name.remove_suffix(4);
    if (name.ends_with("_arb")) name.remove_suffix(4);
    const auto next = [&name] {
        const size_t at = name.find('_');
        const std::string_view part = name.substr(0, at);
        name = at == name.npos ? std::string_view{} : name.substr(at + 1);
        return part;
    };
    const auto number = [](std::string_view s, auto& to, int base) {
        const auto r = std::from_chars(s.data(), s.data() + s.size(), to, base);
        return !s.empty() && r.ec == std::errc{} && r.ptr == s.data() + s.size();
    };
    CommonPackName n;
    const std::string_view size = next();
    const size_t x = size.find('x');
    if (x == size.npos || !number(size.substr(0, x), n.width, 10) || !number(size.substr(x + 1), n.height, 10)) return false;
    if (!n.width || !n.height || n.width > 1024 || n.height > 1024) return false;
    std::string_view part = next();
    if (part == "m") part = next();
    if (part.size() != 16 || !number(part, n.texture, 16)) return false;
    std::string_view format = next();
    const bool palette = !name.empty();
    if (palette) {
        n.any_palette = format == "$";
        if (!n.any_palette && (format.size() != 16 || !number(format, n.palette, 16))) return false;
        format = next();
    }
    if (!name.empty() || !number(format, n.format, 10) || n.format > 14 || (n.format >= 8 && n.format <= 10) != palette) return false;
    out = n;
    return true;
}

}  // namespace rp::gx
