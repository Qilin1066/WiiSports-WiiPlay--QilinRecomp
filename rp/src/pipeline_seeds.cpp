// Each game's pipeline seed (game.hpp's pipeline_seed): the pipelines its test runs used, so a
// first session compiles a sport's pipelines as the game starts, not as the sport begins. One file
// a game: a seed in the shared renderer had every game compile the others' pipelines too. The keys
// hold no sample count (the renderer compiles them at the MSAA setting in use), so one seed serves
// every setting.
//
// A seed is text, rp/src/pipeline_seed_<game>.txt, one line a pipeline (pipeline state only: blend,
// vertex layout and the shape words of gx.hpp), which the build embeds as it is
// (cmake/embed_bytes.cmake) and which is decoded here the first time it is asked for. To make one
// again: play (or script) the game's scenes from an empty user folder, then
// python tools/make_pipeline_seed.py rp/src/pipeline_seed_<game>.txt <user folder>/pipelines.keys ...
// (--from-seed rp/src/pipeline_seed_<game>.txt keeps the pipelines it has).
#include <algorithm>
#include <charconv>
#include <string>
#include <vector>

#include "game.hpp"
#include "qilin/rt/system.hpp"

namespace rp {
namespace {
namespace seed_wii_sports {
#include "pipeline_seed_wii_sports.inc"  // kSeedText (the build's, from pipeline_seed_wii_sports.txt)
}  // namespace seed_wii_sports
namespace seed_wii_play {
#include "pipeline_seed_wii_play.inc"
}  // namespace seed_wii_play
namespace seed_wii_sports_resort {
#include "pipeline_seed_wii_sports_resort.inc"
}  // namespace seed_wii_sports_resort

uint64_t fnv64(const std::vector<uint8_t>& bytes, size_t from) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = from; i < bytes.size(); ++i) h = (h ^ bytes[i]) * 0x100000001B3ull;
    return h;
}

template <typename T>
bool parse_number(std::string_view s, T& out, int base) {
    if (s.empty()) return false;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return ec == std::errc() && end == s.data() + s.size();
}

bool hex_bytes(std::string_view s, size_t count, std::vector<uint8_t>& out) {
    if (s.size() != count * 2) return false;
    for (size_t i = 0; i < count; ++i) {
        uint8_t b;
        if (!parse_number(s.substr(i * 2, 2), b, 16)) return false;
        out.push_back(b);
    }
    return true;
}

// The next field of a line (separated by spaces or tabs), taken off it.
std::string_view next_field(std::string_view& line) {
    const size_t start = line.find_first_not_of(" \t");
    if (start == std::string_view::npos) return line = {}, std::string_view{};
    line.remove_prefix(start);
    const size_t end = std::min(line.find_first_of(" \t"), line.size());
    const std::string_view field = line.substr(0, end);
    line.remove_prefix(end);
    return field;
}

void put_word(std::vector<uint8_t>& out, uint32_t w) {
    for (int i = 0; i < 4; ++i) out.push_back(uint8_t(w >> (8 * i)));
}

std::vector<uint8_t> decoded(const unsigned char* text, size_t size, const char* name) {
    if (size == 0) return {};
    std::string error;
    static_assert(sizeof(unsigned char) == sizeof(char));
    std::vector<uint8_t> bytes = decode_pipeline_seed({reinterpret_cast<const char*>(text), size}, &error);
    if (bytes.empty()) qilin::rt::log("pipeline seed (%s): %s; none is used", name, error.c_str());
    return bytes;
}

}  // namespace

std::vector<uint8_t> decode_pipeline_seed(std::string_view text, std::string* error) {
    std::vector<uint8_t> out;
    auto fail = [&](size_t line_number, const char* what) {
        if (error) *error = "line " + std::to_string(line_number) + ": " + what;
        return std::vector<uint8_t>{};
    };
    uint32_t key_bytes = 0, words = 0;
    uint64_t pipelines = 0, checksum = 0, seen = 0;
    bool header = false;
    size_t number = 0;
    while (!text.empty()) {
        const size_t eol = std::min(text.find('\n'), text.size());
        std::string_view line = text.substr(0, eol);
        text.remove_prefix(std::min(eol + 1, text.size()));
        ++number;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        std::string_view rest = line;
        const std::string_view kind = next_field(rest);
        if (kind.empty() || kind.front() == '#') continue;
        if (!header) {
            if (kind != "POPKEYS1" || !parse_number(next_field(rest), key_bytes, 10) || !parse_number(next_field(rest), words, 10) ||
                !parse_number(next_field(rest), pipelines, 10) || !parse_number(next_field(rest), checksum, 16) ||
                !next_field(rest).empty() || key_bytes == 0 || key_bytes > 256 || words > 1024)
                return fail(number, "not POPKEYS1 <key bytes> <words> <pipelines> <checksum>");
            out.insert(out.end(), {'P', 'O', 'P', 'K', 'E', 'Y', 'S', '1'});
            put_word(out, key_bytes);
            put_word(out, words);
            header = true;
            continue;
        }
        const bool specialised = kind == "s";
        if (!specialised && kind != "u") return fail(number, "a pipeline's line starts with u or s");
        out.push_back(specialised ? 1 : 0);
        if (!hex_bytes(next_field(rest), key_bytes, out)) return fail(number, "the key isn't hex of the key's size");
        uint32_t count = 0;
        for (std::string_view token = next_field(rest); !token.empty(); token = next_field(rest)) {
            if (!specialised) return fail(number, "the ubershader's pipeline has no words");
            // v, v*n (v n times) or a,b*n (the pair n times)
            uint32_t times = 1;
            if (const size_t star = token.find('*'); star != std::string_view::npos) {
                if (!parse_number(token.substr(star + 1), times, 10) || times == 0) return fail(number, "invalid repeat");
                token = token.substr(0, star);
            }
            uint32_t pair[2] = {0, 0};
            unsigned n = 0;
            for (std::string_view part = token;;) {
                const size_t comma = part.find(',');
                const std::string_view digits = part.substr(0, comma);
                if (n == 2 || digits.size() > 8 || !parse_number(digits, pair[n], 16)) return fail(number, "invalid word");
                ++n;
                if (comma == std::string_view::npos) break;
                part.remove_prefix(comma + 1);
            }
            if (uint64_t(count) + uint64_t(times) * n > words) return fail(number, "more words than the shape has");
            for (uint32_t t = 0; t < times; ++t)
                for (unsigned i = 0; i < n; ++i) put_word(out, pair[i]);
            count += times * n;
        }
        if (specialised && count != words) return fail(number, "fewer words than the shape has");
        ++seen;
    }
    if (!header) return fail(number, "no POPKEYS1 line");
    if (seen != pipelines) return fail(number, "the number of pipelines isn't the first line's");
    if (fnv64(out, 16) != checksum) return fail(number, "the pipelines' checksum isn't the first line's");
    return out;
}

// Each seed decoded once into a static of its own, kept for the program's life (the renderer reads it as
// it starts) and freed at exit. (Made with new and never freed, it was a leak to LeakSanitizer.)
std::span<const uint8_t> pipeline_seed(Family family) {
    switch (family) {
        case Family::wii_sports: {
            static const std::vector<uint8_t> seed = decoded(seed_wii_sports::kSeedText, sizeof seed_wii_sports::kSeedText, "Wii Sports");
            return seed;
        }
        case Family::wii_play: {
            static const std::vector<uint8_t> seed = decoded(seed_wii_play::kSeedText, sizeof seed_wii_play::kSeedText, "Wii Play");
            return seed;
        }
        case Family::wii_sports_resort: {
            static const std::vector<uint8_t> seed =
                decoded(seed_wii_sports_resort::kSeedText, sizeof seed_wii_sports_resort::kSeedText, "Wii Sports Resort");
            return seed;
        }
    }
    return {};
}

}  // namespace rp
