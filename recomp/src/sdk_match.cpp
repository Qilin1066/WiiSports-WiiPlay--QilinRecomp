// The SDK matcher (sdk_match.hpp). Developer tool code: std::format is fine here.
#include "sdk_match.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <map>
#include <unordered_map>

namespace qilin::sdk {

namespace {

constexpr uint64_t kBase = 0x100000001B3ull;  // sdk_fingerprints.py's HASH_BASE
constexpr uint32_t kMinSearchWords = 4;        // shorter shapes: only next to a found function

#define SDK_BUILD(index, id, revision, sha256, sha1, checked, source) {index, id, revision, sha256, sha1, checked, source},
#define SDK_ROW(name, variable)
#define SDK_PIN(build, name, address)
#define SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance)
#define SDK_VARIABLE(name, function, recipe)
constexpr Build kBuilds[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_BUILD
#undef SDK_ROW
#define SDK_BUILD(index, id, revision, sha256, sha1, checked, source)
#define SDK_ROW(name, variable) {name, variable},
constexpr Row kRows[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_ROW
#undef SDK_PIN
#define SDK_ROW(name, variable)
#define SDK_PIN(build, name, address) {build, name, address},
constexpr Pin kPins[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_PIN
#undef SDK_SHAPE
#define SDK_PIN(build, name, address)
#define SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance) \
    {build, name, words, hash, before, before_distance, after, after_distance},
constexpr Shape kShapes[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_SHAPE
#undef SDK_VARIABLE
#define SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance)
#define SDK_VARIABLE(name, function, recipe) {name, function, recipe},
constexpr Variable kVariables[] = {
#include "sdk_fingerprints.inc"
};
#undef SDK_BUILD
#undef SDK_ROW
#undef SDK_PIN
#undef SDK_SHAPE
#undef SDK_VARIABLE

// The text sections as masked words, with the hash of every prefix: any run's hash in O(1).
class Text {
public:
    explicit Text(const Dol& dol) {
        for (const DolSection& s : dol.sections) {
            if (!s.text) continue;
            Section t{s.address, {0}};
            const uint32_t n = s.size / 4;
            t.prefix.reserve(n + 1);
            for (uint32_t i = 0; i < n; ++i) t.prefix.push_back(t.prefix.back() * kBase + mask_word(dol.u32(s.address + 4 * i)));
            sections_.push_back(std::move(t));
        }
    }
    // The hash of the n words at `address`, if they are all in one text section.
    bool at(uint32_t address, uint32_t n, uint64_t& hash) const {
        for (const Section& s : sections_) {
            const uint64_t words = s.prefix.size() - 1;
            if (address < s.address || (address - s.address) % 4 || (address - s.address) / 4 + uint64_t{n} > words) continue;
            const size_t i = (address - s.address) / 4;
            hash = s.prefix[i + n] - s.prefix[i] * power(n);
            return true;
        }
        return false;
    }
    // Whether the n words at `address` are the ones hashed but for the number one of them loads (li): a
    // function that passes its place in the source file on (OSPanic's line), from a file a few lines longer.
    bool one_number_apart(uint32_t address, uint32_t n, uint64_t hash) const {
        uint64_t mine = 0;
        if (!at(address, n, mine)) return false;
        uint64_t inverse = kBase;  // of kBase, modulo 2^64 (Newton's steps: each doubles the right bits, from 3)
        for (int i = 0; i < 5; ++i) inverse *= 2 - kBase * inverse;
        // The hashes' difference is the changed word's, times kBase once for every word after it.
        uint64_t apart = hash - mine;
        for (uint32_t i = n; i-- > 0; apart *= inverse) {
            uint64_t word = 0;
            at(address + 4 * i, 1, word);
            const uint64_t other = word + apart;
            if (word >> 26 == 14 && (word >> 16 & 31) == 0 && other >> 16 == word >> 16 && other != word) return true;
        }
        return false;
    }
    // For each wanted hash of runs of n words: how many runs have it (up to 2) and the first one's address.
    void find(uint32_t n, std::unordered_map<uint64_t, std::pair<unsigned, uint32_t>>& wanted) const {
        // A filter on the hash's low 16 bits first: most runs are no shape's.
        std::array<uint64_t, 1024> filter{};
        for (const auto& [h, hit] : wanted) filter[(h & 0xFFFF) >> 6] |= uint64_t{1} << (h & 63);
        const uint64_t p = power(n);
        for (const Section& s : sections_) {
            const size_t words = s.prefix.size() - 1;
            for (size_t i = 0; i + n <= words; ++i) {
                const uint64_t h = s.prefix[i + n] - s.prefix[i] * p;
                if (!(filter[(h & 0xFFFF) >> 6] >> (h & 63) & 1)) continue;
                const auto it = wanted.find(h);
                if (it == wanted.end()) continue;
                if (it->second.first++ == 0) it->second.second = s.address + static_cast<uint32_t>(4 * i);
            }
        }
    }

private:
    struct Section {
        uint32_t address;
        std::vector<uint64_t> prefix;
    };
    static uint64_t power(uint32_t n) {
        uint64_t r = 1, b = kBase;
        for (; n; n >>= 1, b *= b)
            if (n & 1) r *= b;
        return r;
    }
    std::vector<Section> sections_;
};

// A variable's recipe on the function at `start` (sdk_symbols.py's variable()).
uint32_t variable(const Dol& dol, uint32_t sda, uint32_t start, std::string_view how) {
    uint32_t n = 0, after = 0;
    bool counting = true;
    const auto number = [](std::string_view s, int base) {
        uint32_t v = 0;
        std::from_chars(s.data(), s.data() + s.size(), v, base);
        return v;
    };
    if (how.starts_with("pair-after:")) {
        const std::string_view rest = how.substr(11);
        const size_t colon = rest.find(':');
        after = number(rest.substr(0, colon), 16);
        n = number(rest.substr(colon + 1), 10);
        counting = false;
    } else if (how.starts_with("pair:")) {
        n = number(how.substr(5), 10);
    }
    std::array<uint32_t, 32> hi{};
    std::array<bool, 32> has_hi{};
    std::vector<uint32_t> pairs;
    for (uint32_t a = start; a < start + 0x800; a += 4) {
        if (!dol.text_section_at(a)) break;
        const uint32_t w = dol.u32(a);
        if (w == 0x4E800020u) break;  // blr: the function's end
        const uint32_t op = w >> 26, rd = (w >> 21) & 31, ra = (w >> 16) & 31, imm = w & 0xFFFF;
        const int32_t simm = static_cast<int16_t>(imm);
        if (how == "sda" && op >= 32 && op <= 47 && ra == 13) return sda + static_cast<uint32_t>(simm);
        if (!counting) {
            counting = w == after;
            continue;
        }
        if (op == 15 && ra == 0) {
            hi[rd] = imm << 16;
            has_hi[rd] = true;
        } else if (op == 14 && ra != 0 && has_hi[ra]) {
            has_hi[ra] = false;
            pairs.push_back(hi[ra] + static_cast<uint32_t>(simm));
            if (pairs.size() > n) return pairs[n];
        }
    }
    return 0;
}

// r13 as __init_registers sets it: the first lis r13 / ori r13 of the first text section.
uint32_t small_data_base(const Dol& dol) {
    for (const DolSection& s : dol.sections) {
        if (!s.text) continue;
        for (uint32_t a = s.address; a + 8 <= s.end(); a += 4) {
            const uint32_t w = dol.u32(a), lo = dol.u32(a + 4);
            if (w >> 16 == 0x3DA0 && lo >> 16 == 0x61AD) return (w & 0xFFFF) << 16 | (lo & 0xFFFF);
        }
        break;
    }
    return 0;
}

}  // namespace

const Fingerprints& fingerprints() {
    static const Fingerprints f{kBuilds, kRows, kPins, kShapes, kVariables};
    return f;
}

uint32_t mask_word(uint32_t w) {
    const uint32_t op = w >> 26, ra = (w >> 16) & 31;
    if (op == 18) return w & 0xFC000003u;
    if (op == 12 || op == 13 || op == 14 || op == 15 || op == 24 || op == 25) return op == 14 && ra == 0 ? w : w & 0xFFFF0000u;
    if (op >= 32 && op <= 55) return ra == 1 ? w : w & 0xFFFF0000u;
    if (op == 56 || op == 57 || op == 60 || op == 61) return ra == 1 ? w : w & 0xFFFFF000u;
    return w;
}

uint64_t hash_words(std::span<const uint32_t> masked) {
    uint64_t h = 0;
    for (const uint32_t w : masked) h = h * kBase + w;
    return h;
}

uint32_t Result::operator[](std::string_view name) const {
    for (const auto& [n, a] : found)
        if (n == name) return a;
    return 0;
}

Result match(const Dol& dol, std::string_view sha1, std::string_view game_id, const Fingerprints& data, const Build* only) {
    Result r;
    const std::string_view fam = family(game_id);
    // The game's builds (of any region and revision), and which of them this main.dol is.
    std::vector<unsigned> mine;
    for (const Build& b : data.builds)
        if (family(b.id) == fam) {
            mine.push_back(b.index);
            if ((!b.sha256.empty() && b.sha256 == dol.sha256) || (!b.sha1.empty() && b.sha1 == sha1)) r.build = &b;
        }
    if (mine.empty()) {
        std::string known;
        for (const Build& b : data.builds)
            if (known.find(family(b.id)) == std::string::npos) known += std::format("{}{}", known.empty() ? "" : ", ", family(b.id));
        r.problem = std::format("{} is no game this tool has the SDK's shapes for (it knows the games {}...)", game_id, known);
        return r;
    }
    const auto is_mine = [&](unsigned build) { return std::ranges::find(mine, build) != mine.end(); };
    // What the game has: a supported build, its own rows; another, every row a build of the game has, and it
    // needs those all the supported ones have (one region's disc can use a function another's doesn't).
    const bool supported = r.build && r.build->checked;
    std::map<std::string_view, bool> expected;  // (whether it is needed)
    for (const Pin& p : data.pins)
        if (p.address && (supported ? p.build == r.build->index : is_mine(p.build))) expected[p.name] = true;
    if (!supported)
        for (auto& [name, needed] : expected)
            for (const Build& b : data.builds)
                if (b.checked && is_mine(b.index))
                    needed = needed && std::ranges::any_of(data.pins, [&](const Pin& p) {
                                 return p.build == b.index && p.address && p.name == name;
                             });
    // The shapes to try: the game's own builds' first.
    std::vector<const Shape*> shapes;
    for (const int pass : {0, 1})
        for (const Shape& s : data.shapes)
            if ((is_mine(s.build) == (pass == 0)) && expected.contains(s.name) && (!only || s.build == only->index))
                shapes.push_back(&s);

    const Text text(dol);
    std::map<std::string_view, uint32_t> found;
    // Unique shapes, by their length.
    std::map<uint32_t, std::unordered_map<uint64_t, std::pair<unsigned, uint32_t>>> by_length;
    for (const Shape* s : shapes)
        if (s->words >= kMinSearchWords) by_length[s->words][s->hash];
    for (auto& [n, wanted] : by_length) text.find(n, wanted);
    for (const Shape* s : shapes) {
        if (found.contains(s->name) || s->words < kMinSearchWords) continue;
        const auto& hit = by_length[s->words][s->hash];
        if (hit.first == 1) found[s->name] = hit.second;
    }
    // Next to found ones, until nothing more is found.
    for (bool more = true; more;) {
        more = false;
        for (const Shape* s : shapes) {
            if (found.contains(s->name)) continue;
            uint32_t at = 0;
            uint64_t h = 0;
            if (const auto b = found.find(s->before); !s->before.empty() && b != found.end() &&
                                                       text.at(b->second + s->before_distance, s->words, h) && h == s->hash)
                at = b->second + s->before_distance;
            else if (const auto a = found.find(s->after); !s->after.empty() && a != found.end() &&
                                                            text.at(a->second - s->after_distance, s->words, h) && h == s->hash)
                at = a->second - s->after_distance;
            if (at) {
                found[s->name] = at;
                more = true;
            }
        }
    }
    // Then those with one number changed, only where the found functions on both sides of them say: the
    // nearest before and after in the shape's build, moved by the same distance here.
    const std::map<std::string_view, uint32_t> exact = found;
    for (const Shape* s : shapes) {
        if (found.contains(s->name) || s->words < kMinSearchWords) continue;
        uint32_t own = 0;
        for (const Pin& p : data.pins)
            if (p.build == s->build && p.name == s->name) own = p.address;
        if (!own) continue;
        uint32_t before = 0, after = 0, before_here = 0, after_here = 0;
        for (const Pin& p : data.pins) {
            if (p.build != s->build || !p.address) continue;
            const auto f = exact.find(p.name);
            if (f == exact.end()) continue;
            if (p.address < own && p.address > before) before = p.address, before_here = f->second;
            if (p.address > own && (!after || p.address < after)) after = p.address, after_here = f->second;
        }
        if (before && after && before_here - before == after_here - after &&
            text.one_number_apart(own + (before_here - before), s->words, s->hash))
            found[s->name] = own + (before_here - before);
    }
    // In a build that isn't supported, also what only the other games' builds have, where its shape is unique.
    if (!supported) {
        std::map<uint32_t, std::unordered_map<uint64_t, std::pair<unsigned, uint32_t>>> others;
        const auto is_other = [&](const Shape& s) {
            return s.words >= kMinSearchWords && !expected.contains(s.name) && (!only || s.build == only->index);
        };
        for (const Shape& s : data.shapes)
            if (is_other(s)) others[s.words][s.hash];
        for (auto& [n, wanted] : others) text.find(n, wanted);
        for (const Shape& s : data.shapes) {
            if (!is_other(s) || found.contains(s.name)) continue;
            const auto& hit = others[s.words][s.hash];
            const auto taken = [&](const auto& f) { return f.second == hit.second; };
            if (hit.first == 1 && std::ranges::none_of(found, taken)) found[s.name] = hit.second;
        }
    }
    // Variables, from the functions that use them.
    const uint32_t sda = small_data_base(dol);
    for (const Variable& v : data.variables)
        if (expected.contains(v.name))
            if (const auto f = found.find(v.function); f != found.end())
                if (const uint32_t a = variable(dol, sda, f->second, v.recipe)) found[v.name] = a;

    for (const Row& row : data.rows) {
        const auto f = found.find(row.name);
        const uint32_t a = f == found.end() ? 0 : f->second;
        r.found.emplace_back(row.name, a);
        if (const auto e = expected.find(row.name); e != expected.end() && e->second && !a) r.missing.push_back(row.name);
    }
    // A known build: what is found must be what its table says.
    if (r.build) {
        std::map<std::string_view, uint32_t> pinned;
        for (const Pin& p : data.pins)
            if (p.build == r.build->index) pinned[p.name] = p.address;
        for (const auto& [name, a] : r.found) {
            const auto p = pinned.find(name);
            if (p != pinned.end() && a && a != p->second)
                r.disagree.push_back(std::format("{} found at {:08X}, {} says {:08X}", name, a, r.build->source, p->second));
            else if (r.build->checked && p == pinned.end() && a)
                r.disagree.push_back(std::format("{} found at {:08X}, not in {}", name, a, r.build->source));
        }
    }
    return r;
}

std::string Boot::missing() const {
    std::string out;
    const auto add = [&](uint32_t v, const char* name) {
        if (!v) out += std::format("{}{}", out.empty() ? "" : ", ", name);
    };
    add(stack_top, "the stack's top (__init_registers' r1)");
    add(sda_base, "_SDA_BASE_ (r13)");
    add(sda2_base, "_SDA2_BASE_ (r2)");
    add(rom_copy_info, "__init_data's copy table");
    add(bss_init_info, "__init_data's zero table");
    add(init_user, "__init_user");
    add(main, "main");
    add(exit, "exit");
    return out;
}

Boot find_boot(const Dol& dol) {
    Boot b;
    const auto in_text = [&](uint32_t a) { return dol.text_section_at(a) != nullptr && dol.text_section_at(a + 3) != nullptr; };
    const auto target = [](uint32_t a, uint32_t w) {
        uint32_t li = w & 0x03FFFFFCu;
        if (li & 0x02000000u) li |= 0xFC000000u;
        return a + li;
    };
    // __start: its calls in order, to the first plain branch right after a call that leaves it
    // (to exit; its own branches stay within it).
    constexpr uint32_t kStartSpan = 0x400;
    std::vector<uint32_t> calls;
    uint32_t a = dol.entry;
    for (bool last_was_call = false; in_text(a) && a < dol.entry + kStartSpan; a += 4) {
        const uint32_t w = dol.u32(a);
        if (w >> 26 == 18 && (w & 3) == 1) {
            calls.push_back(target(a, w));
            last_was_call = true;
            continue;
        }
        if (w >> 26 == 18 && (w & 3) == 0 && last_was_call && target(a, w) - dol.entry >= kStartSpan) {
            b.exit = target(a, w);
            break;
        }
        last_was_call = false;
    }
    if (!b.exit || calls.size() < 5) return Boot{};
    b.main = calls[calls.size() - 1];
    b.init_user = calls[calls.size() - 2];
    // __init_registers (its first call): lis/ori of r1, r2 and r13, then blr.
    for (uint32_t p = calls[0]; in_text(p + 4) && p < calls[0] + 0x200; p += 4) {
        const uint32_t w = dol.u32(p), lo = dol.u32(p + 4);
        if (w == 0x4E800020u) break;
        const uint32_t reg = (w >> 21) & 31;
        if (w >> 26 == 15 && (w >> 16 & 31) == 0 && lo >> 26 == 24 && ((lo >> 21) & 31) == reg && ((lo >> 16) & 31) == reg) {
            const uint32_t v = (w & 0xFFFF) << 16 | (lo & 0xFFFF);
            if (reg == 1) b.stack_top = v;
            else if (reg == 2) b.sda2_base = v;
            else if (reg == 13) b.sda_base = v;
        }
    }
    // __init_data (its third call, after __init_hardware; Wii Party's __start calls it second, before
    // __init_hardware, which builds no address): the first two addresses it builds with lis/addi, the
    // copy table then the zero table.
    for (size_t i = 1; i <= 2 && !b.rom_copy_info; ++i) {
        std::array<uint32_t, 32> hi{};
        std::array<bool, 32> has{};
        std::vector<uint32_t> pairs;
        for (uint32_t p = calls[i]; in_text(p) && p < calls[i] + 0x200 && pairs.size() < 2; p += 4) {
            const uint32_t w = dol.u32(p), op = w >> 26, rd = (w >> 21) & 31, ra = (w >> 16) & 31;
            if (w == 0x4E800020u) break;
            if (op == 15 && ra == 0) hi[rd] = (w & 0xFFFF) << 16, has[rd] = true;
            else if (op == 14 && ra && has[ra]) has[ra] = false, pairs.push_back(hi[ra] + static_cast<uint32_t>(static_cast<int16_t>(w & 0xFFFF)));
        }
        if (pairs.size() == 2) b.rom_copy_info = pairs[0], b.bss_init_info = pairs[1];
    }
    return b;
}

}  // namespace qilin::sdk
