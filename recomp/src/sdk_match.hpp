// The SDK matcher: where each SDK function and variable the runtime uses sits
// in a main.dol, found at lift time by its shape, so a build of a game this
// project has never seen (another revision, another region) gets its own
// addresses rather than the supported build's.
//
// The shapes are sdk_fingerprints.inc (tools/analysis/sdk_fingerprints.py,
// from the table the runtime has, rp/src/sdk_symbols.inc, and the supported
// discs): for each function of each supported build, its length in words and a
// hash of its code with the relocated fields masked out, and for one whose
// shape isn't unique, its distance from the nearest unique functions. A shape
// found exactly once in the main.dol is that function; one next to a found
// function is checked where the distance says. One that differs by a single
// loaded number (its line in the source file, for OSPanic) is taken where the
// nearest found functions on both sides of it agree it is. The game's own
// builds' shapes are tried first. Variables come from the code of the functions that use
// them (the recipes of tools/analysis/sdk_symbols.py).
//
// A supported build (by its main.dol's SHA-256) must come out exactly as the
// table says; a build described from a decompilation's map (by SHA-1) must
// agree with the map wherever it says; any other build of the game is taken
// unchecked. Whatever the game needs and isn't found is named.
//
// Also here: the start-up addresses __start gives (boot.cpp's), found by the
// shape of __start, __init_registers and __init_data.
//
// Developer tool code: std::format is fine here.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dol.hpp"

namespace qilin::sdk {

struct Build {
    unsigned index;
    std::string_view id;  // the disc's game ID
    unsigned revision;
    std::string_view sha256, sha1;  // main.dol's (one of them may be empty)
    bool checked;                   // played from this project's own disc; false: described from a map
    std::string_view source;        // where its addresses come from
};
struct Row {
    std::string_view name;
    bool variable;
};
struct Pin {
    unsigned build;
    std::string_view name;
    uint32_t address;
};
struct Shape {
    unsigned build;
    std::string_view name;
    uint32_t words;
    uint64_t hash;
    std::string_view before;  // a unique function before it ("": none) and how far back
    uint32_t before_distance;
    std::string_view after;   // and after it
    uint32_t after_distance;
};
struct Variable {
    std::string_view name, function, recipe;  // recipe: "pair:N", "pair-after:WORD:N" or "sda"
};
struct Fingerprints {
    std::span<const Build> builds;
    std::span<const Row> rows;
    std::span<const Pin> pins;
    std::span<const Shape> shapes;
    std::span<const Variable> variables;
};
// The generated ones (sdk_fingerprints.inc).
const Fingerprints& fingerprints();

// A Broadway word with its relocated fields masked out (sdk_symbols.py's mask_word).
uint32_t mask_word(uint32_t word);
// The hash of a run of masked words (sdk_fingerprints.py's poly).
uint64_t hash_words(std::span<const uint32_t> masked);

// The three letters of a game ID that name the game in every region ("RSP" of RSPE01, RSPP01, RSPJ01).
inline std::string_view family(std::string_view id) { return id.substr(0, 3); }

struct Result {
    std::string problem;            // why nothing could be matched (a game this tool has no builds of)
    const Build* build = nullptr;   // the supported or described build this main.dol is, if any
    std::vector<std::pair<std::string_view, uint32_t>> found;  // every row, in order (0: not in this game, or not found)
    std::vector<std::string_view> missing;                    // what the game needs and wasn't found
    std::vector<std::string> disagree;                         // where a known build's table says otherwise
    bool ok() const { return problem.empty() && missing.empty() && disagree.empty(); }
    uint32_t operator[](std::string_view name) const;
    // "supported", "described" or "experimental"
    std::string_view standing() const { return !build ? "experimental" : build->checked ? "supported" : "described"; }
};
// Match `dol` (with that SHA-1 of its file) for the game whose disc ID is `game_id`. `only`, if
// given, limits the shapes to that build's (to see how far one build's shapes reach another's).
Result match(const Dol& dol, std::string_view sha1, std::string_view game_id, const Fingerprints& data = fingerprints(),
             const Build* only = nullptr);

// What __start (the entry point) gives: __init_registers' stack and small-data bases, __init_data's
// tables, and the calls it ends with (__init_user, main, exit). 0 where its shape isn't found.
struct Boot {
    uint32_t stack_top = 0, sda_base = 0, sda2_base = 0, rom_copy_info = 0, bss_init_info = 0;
    uint32_t init_user = 0, main = 0, exit = 0;
    bool complete() const { return stack_top && sda_base && sda2_base && rom_copy_info && bss_init_info && init_user && main && exit; }
    std::string missing() const;  // the names of what wasn't found, comma separated
};
Boot find_boot(const Dol& dol);

}  // namespace qilin::sdk
