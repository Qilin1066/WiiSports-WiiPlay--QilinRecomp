// The SDK matcher (recomp/src/sdk_match.hpp), without game files:
//  - its shapes and pins (sdk_fingerprints.inc) against the table the runtime has
//    (rp/src/sdk_symbols.inc): every row, in order, every supported build's address exactly;
//  - matching on a made-up program: unique shapes, a one-word stub and a function linked twice
//    found next to a found one, a variable from its function's code, a supported build pinned
//    (and caught when its table disagrees), another build taken unchecked, what isn't found
//    named, a game with no shapes refused;
//  - __start's shape (find_boot), and SHA-1.
// The real discs: `qilin sdk <main.dol>` (CMake's qilin_sdk_match_<game> with a disc configured).
#include <cstdint>
#include <cstdio>
#include <print>
#include <string>
#include <string_view>
#include <vector>

#include "dol.hpp"
#include "sdk_match.hpp"
#include "sha256.hpp"

using namespace qilin;

namespace {

int failures = 0;
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::println(stderr, "{}:{}: CHECK failed: {}", __FILE__, __LINE__, #cond); \
            ++failures;                                                                 \
        }                                                                               \
    } while (0)

struct TableRow {
    const char* name;
    uint32_t address[3];  // Wii Sports, Wii Play, Wii Sports Resort (sdk.hpp's columns)
};
constexpr TableRow kTable[] = {
#include "sdk_symbols.inc"
};

void test_against_table() {
    const sdk::Fingerprints& f = sdk::fingerprints();
    CHECK(f.rows.size() == std::size(kTable));
    for (size_t i = 0; i < f.rows.size() && i < std::size(kTable); ++i) CHECK(f.rows[i].name == kTable[i].name);
    // The supported builds are the table's columns, in order.
    const char* columns[] = {"RSPE01", "RHAE01", "RZTE01"};
    for (unsigned c = 0; c < 3; ++c) {
        CHECK(f.builds[c].index == c && f.builds[c].id == columns[c] && f.builds[c].checked && f.builds[c].sha256.size() == 64);
        size_t pins = 0;
        for (const TableRow& row : kTable) {
            uint32_t pinned = 0;
            for (const sdk::Pin& p : f.pins)
                if (p.build == c && p.name == row.name) pinned = p.address;
            if (pinned != row.address[c]) std::println(stderr, "  {} in {}: pinned {:08X}, table {:08X}", row.name, columns[c], pinned, row.address[c]);
            CHECK(pinned == row.address[c]);
            pins += row.address[c] != 0;
        }
        // Every function the build has, a shape; each shape not found alone, next to a unique one of its build.
        size_t shapes = 0;
        for (const sdk::Shape& s : f.shapes) {
            if (s.build != c) continue;
            ++shapes;
            CHECK(s.words > 0);
            for (const std::string_view anchor : {s.before, s.after})
                if (!anchor.empty()) {
                    bool there = false;
                    for (const sdk::Shape& t : f.shapes) there |= t.build == c && t.name == anchor && t.before.empty() && t.after.empty();
                    CHECK(there);
                }
        }
        size_t variables = 0;
        for (const sdk::Row& r : f.rows) {
            bool has = false;
            for (const TableRow& row : kTable) has |= row.name == r.name && row.address[c];
            variables += r.variable && has;
        }
        CHECK(shapes + variables == pins);
    }
    // The builds pinned beside the columns (Wii Sports' European disc): supported, by a SHA-256, pinned
    // at a row for every row its game's column has (and no other), and no shapes of their own.
    for (const sdk::Build& b : f.builds) {
        if (!b.checked || b.index < 3) continue;
        CHECK(b.sha256.size() == 64 && b.sha1.empty() && !b.source.empty());
        unsigned column = 3;
        for (unsigned c = 0; c < 3; ++c)
            if (sdk::family(columns[c]) == sdk::family(b.id)) column = c;
        CHECK(column < 3);
        for (const TableRow& row : kTable) {
            uint32_t pinned = 0;
            for (const sdk::Pin& p : f.pins)
                if (p.build == b.index && p.name == row.name) pinned = p.address;
            CHECK(column < 3 && (pinned != 0) == (row.address[column] != 0));
        }
        for (const sdk::Shape& s : f.shapes) CHECK(s.build != b.index);
    }
    // The described builds: their pins are only rows of the table.
    for (const sdk::Build& b : f.builds) {
        if (b.checked) continue;
        CHECK(b.sha256.empty() && b.sha1.size() == 40 && !b.source.empty());
        for (const sdk::Pin& p : f.pins)
            if (p.build == b.index) {
                bool row = false;
                for (const sdk::Row& r : f.rows) row |= r.name == p.name;
                CHECK(row && p.address);
            }
    }
}

// ---- A made-up program --------------------------------------------------

void put32(std::vector<uint8_t>& d, size_t o, uint32_t v) {
    d[o] = static_cast<uint8_t>(v >> 24), d[o + 1] = static_cast<uint8_t>(v >> 16), d[o + 2] = static_cast<uint8_t>(v >> 8),
    d[o + 3] = static_cast<uint8_t>(v);
}

// Text at 0x80004000: `words` from there; entry at 0x80004000.
std::vector<uint8_t> make_dol(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> d(0x100 + 4 * words.size(), 0);
    put32(d, 0, 0x100);
    put32(d, 0x48, 0x80004000);
    put32(d, 0x90, static_cast<uint32_t>(4 * words.size()));
    put32(d, 0xE0, 0x80004000);
    for (size_t i = 0; i < words.size(); ++i) put32(d, 0x100 + 4 * i, words[i]);
    return d;
}

uint64_t shape_hash(const std::vector<uint32_t>& words, size_t at, size_t n) {
    std::vector<uint32_t> masked;
    for (size_t i = at; i < at + n; ++i) masked.push_back(sdk::mask_word(words[i]));
    return sdk::hash_words(masked);
}

void test_made_up_program() {
    // A: 5 words, unique. B: a lone blr (only next to A). C and D: the same 5 words (a function
    // linked twice: only next to E). E: 4 words, unique. F (a variable's user): reads r13-0x7FF0.
    // The small-data base: lis r13,0x8001; ori r13,r13,0x2340 in the first text section.
    std::vector<uint32_t> w = {
        0x3DA08001, 0x61AD2340, 0x4E800020,                        // 0: r13 = 0x80012340; blr
        0x9421FFF0, 0x7C0802A6, 0x90010014, 0x38600005, 0x4E800020,  // 3: A
        0x4E800020,                                                // 8: B
        0x38600001, 0x38800002, 0x7C632214, 0x60000000, 0x4E800020,  // 9: C
        0x38600001, 0x38800002, 0x7C632214, 0x60000000, 0x4E800020,  // 14: D
        0x3860FFFF, 0x7C6300D0, 0x7C631B78, 0x4E800020,              // 19: E
        0x806D8010, 0x4E800020,                                    // 23: F: lwz r3,-0x7FF0(r13)
    };
    const auto at = [](size_t i) { return 0x80004000u + static_cast<uint32_t>(4 * i); };
    const std::vector<uint8_t> file = make_dol(w);
    const auto dol = Dol::parse(file);
    CHECK(dol.has_value());
    if (!dol) return;
    const std::string sha = dol->sha256;
    const sdk::Build builds[] = {{0, "TSTE01", 1, sha, "", true, "the test's table"},
                                 {1, "TSTE01", 0, "", "0123456789012345678901234567890123456789", false, "a test map"}};
    const sdk::Row rows[] = {{"A", false}, {"B", false}, {"C", false}, {"D", false}, {"E", false}, {"F", false},
                             {"Var", true}, {"Other", false}};
    const sdk::Pin pins[] = {{0, "A", at(3)}, {0, "B", at(8)}, {0, "C", at(9)}, {0, "D", at(14)}, {0, "E", at(19)},
                             {0, "F", at(23)}, {0, "Var", 0x80012340u - 0x7FF0u}};
    const sdk::Shape shapes[] = {
        {0, "A", 5, shape_hash(w, 3, 5), "", 0, "", 0},
        {0, "B", 1, shape_hash(w, 8, 1), "A", 4 * 5, "E", 4 * 11},
        {0, "C", 5, shape_hash(w, 9, 5), "A", 4 * 6, "E", 4 * 10},
        {0, "D", 5, shape_hash(w, 14, 5), "A", 4 * 11, "E", 4 * 5},
        {0, "E", 4, shape_hash(w, 19, 4), "", 0, "", 0},
        {0, "F", 2, shape_hash(w, 23, 2), "E", 4 * 4, "", 0},
    };
    const sdk::Variable variables[] = {{"Var", "F", "sda"}};
    const sdk::Fingerprints f{builds, rows, pins, shapes, variables};

    // The supported build: everything found, as its table says.
    sdk::Result r = sdk::match(*dol, "", "TSTE01", f);
    CHECK(r.ok() && r.build == &builds[0] && r.standing() == "supported");
    CHECK(r["A"] == at(3) && r["B"] == at(8) && r["C"] == at(9) && r["D"] == at(14) && r["E"] == at(19) && r["F"] == at(23));
    CHECK(r["Var"] == 0x80012340u - 0x7FF0u && r["Other"] == 0 && r.found.size() == std::size(rows));
    // The same game from another region, another build: unchecked, found all the same.
    std::vector<uint32_t> moved = w;
    moved.insert(moved.begin() + 3, {0x60000000, 0x60000000});  // everything after the start-up 8 bytes later
    const std::vector<uint8_t> moved_file = make_dol(moved);
    const auto other = Dol::parse(moved_file);
    r = sdk::match(*other, "", "TSTP01", f);
    CHECK(r.ok() && !r.build && r.standing() == "experimental");
    CHECK(r["A"] == at(5) && r["B"] == at(10) && r["C"] == at(11) && r["D"] == at(16) && r["E"] == at(21) && r["F"] == at(25));
    // Described by SHA-1: checked against its map's pins; a disagreement is named.
    const sdk::Pin described_pins[] = {{1, "A", at(5)}, {1, "E", at(99)}};
    const sdk::Fingerprints described{builds, rows, described_pins, shapes, variables};
    r = sdk::match(*other, builds[1].sha1, "TSTE01", described);
    CHECK(r.build == &builds[1] && r.standing() == "described");
    CHECK(r.disagree.size() == 1 && r.disagree[0].starts_with("E found at"));
    // A supported build whose table says otherwise.
    const sdk::Pin wrong[] = {{0, "A", at(3)}, {0, "B", at(8)}, {0, "C", at(14)}, {0, "D", at(9)}, {0, "E", at(19)},
                              {0, "F", at(23)}, {0, "Var", 0x80012340u - 0x7FF0u}};
    r = sdk::match(*dol, "", "TSTE01", {builds, rows, wrong, shapes, variables});
    CHECK(!r.ok() && r.disagree.size() == 2);
    // E's code changed: E isn't found, nor F (found only next to E), nor F's variable; each is named.
    // C and D still are, next to A.
    std::vector<uint32_t> changed = w;
    changed[20] = 0x7C6300D1;  // neg. r3,r3
    const std::vector<uint8_t> changed_file = make_dol(changed);
    const auto third = Dol::parse(changed_file);
    r = sdk::match(*third, "", "TSTJ01", f);
    CHECK(!r.ok() && r.missing == (std::vector<std::string_view>{"E", "F", "Var"}));
    CHECK(r["C"] == at(9) && r["D"] == at(14));
    // A game with no shapes.
    r = sdk::match(*dol, "", "ABCE01", f);
    CHECK(!r.problem.empty() && r.problem.find("TST") != std::string::npos);
    // Only one build's shapes.
    r = sdk::match(*dol, "", "TSTE01", f, &builds[1]);
    CHECK(r.missing.size() == 7);
}

// A function that loads another number (its line in a longer source file, for OSPanic): found where the
// functions on both sides of it say, and only with that one difference.
void test_one_number() {
    const std::vector<uint32_t> w = {
        0x4E800020,                                                              // 0
        0x9421FFF0, 0x7C0802A6, 0x90010014, 0x38600005, 0x4E800020,              // 1: X
        0x9421FFF0, 0x38600000, 0x38800334, 0x7C632214, 0x38210010, 0x4E800020,  // 6: Y (li r4,820)
        0x3860FFFF, 0x7C6300D0, 0x7C631B78, 0x4E800020,                          // 12: Z
    };
    const auto at = [](size_t i) { return 0x80004000u + static_cast<uint32_t>(4 * i); };
    const sdk::Build builds[] = {{0, "TSTE01", 1, "none", "", true, "the test's table"}};
    const sdk::Row rows[] = {{"X", false}, {"Y", false}, {"Z", false}};
    const sdk::Pin pins[] = {{0, "X", at(1)}, {0, "Y", at(6)}, {0, "Z", at(12)}};
    const sdk::Shape shapes[] = {{0, "X", 5, shape_hash(w, 1, 5), "", 0, "", 0},
                                 {0, "Y", 6, shape_hash(w, 6, 6), "", 0, "", 0},
                                 {0, "Z", 4, shape_hash(w, 12, 4), "", 0, "", 0}};
    const sdk::Fingerprints f{builds, rows, pins, shapes, {}};
    const auto y = [&](const std::vector<uint32_t>& words) {
        const std::vector<uint8_t> file = make_dol(words);
        const sdk::Result r = sdk::match(*Dol::parse(file), "", "TSTK01", f);
        CHECK(r["X"] && r["Z"] && r.ok() == (r["Y"] != 0));
        return r["Y"];
    };
    std::vector<uint32_t> moved = w;  // everything 8 bytes on
    moved.insert(moved.begin() + 1, {0x60000000, 0x60000000});
    CHECK(y(moved) == at(8));
    std::vector<uint32_t> line = moved;
    line[10] = 0x38800348;  // li r4,840
    CHECK(y(line) == at(8));
    line[10] = 0x38800001;  // a smaller number
    CHECK(y(line) == at(8));
    line[9] = 0x38600001;  // and another number: a different function of the same form
    CHECK(y(line) == 0);
    line = moved, line[10] = 0x38A00348;  // another register
    CHECK(y(line) == 0);
    line = moved, line[11] = 0x7C632215;  // other code
    CHECK(y(line) == 0);
    line = moved, line[10] = 0x38800348;
    line.insert(line.begin() + 14, 0x60000000);  // Z moved further than X
    CHECK(y(line) == 0);
}

// What one region's disc has and another's doesn't: a supported build needs its own functions, one that
// isn't supported those every supported build of the game has, and what only another game has is found too.
void test_regions_functions() {
    const std::vector<uint32_t> w = {
        0x4E800020,                                                  // 0
        0x9421FFF0, 0x7C0802A6, 0x90010014, 0x38600005, 0x4E800020,  // 1: X, in every build
        0x9421FFF0, 0x38600000, 0x38800334, 0x7C632214, 0x4E800020,  // 6: Y, in the Korean disc only
        0x3860FFFF, 0x7C6300D0, 0x7C631B78, 0x4E800020,              // 11: Z, another game's
    };
    const auto at = [](size_t i) { return 0x80004000u + static_cast<uint32_t>(4 * i); };
    std::vector<uint32_t> plain(w.begin(), w.begin() + 6);
    const std::vector<uint8_t> all_file = make_dol(w), plain_file = make_dol(plain);
    const auto all = Dol::parse(all_file), usa = Dol::parse(plain_file);
    const std::string all_sha = all->sha256, usa_sha = usa->sha256;
    const sdk::Row rows[] = {{"X", false}, {"Y", false}, {"Z", false}};
    const sdk::Pin pins[] = {{0, "X", at(1)}, {1, "X", at(1)}, {1, "Y", at(6)}, {2, "Y", at(50)}, {2, "Z", at(60)}};
    const sdk::Shape shapes[] = {{0, "X", 5, shape_hash(w, 1, 5), "", 0, "", 0},
                                 {2, "Y", 5, shape_hash(w, 6, 5), "", 0, "", 0},
                                 {2, "Z", 4, shape_hash(w, 11, 4), "", 0, "", 0}};
    const sdk::Build builds[] = {{0, "TSTE01", 1, usa_sha, "", true, "the test's table"},
                                 {1, "TSTK01", 0, all_sha, "", true, "the test's table"},
                                 {2, "OTHE01", 0, "other", "", true, "the test's table"}};
    const sdk::Fingerprints f{builds, rows, pins, shapes, {}};
    // The USA disc doesn't need Y; the Korean one has it, and Z (which its table doesn't name) isn't looked for.
    sdk::Result r = sdk::match(*usa, "", "TSTE01", f);
    CHECK(r.ok() && r["X"] == at(1) && r["Y"] == 0 && r["Z"] == 0);
    r = sdk::match(*all, "", "TSTK01", f);
    CHECK(r.ok() && r["X"] == at(1) && r["Y"] == at(6) && r["Z"] == 0);
    // Discs of builds that aren't supported: X is needed, Y and Z are found where they are there.
    const sdk::Build unknown[] = {{0, "TSTE01", 1, "a", "", true, "the test's table"},
                                  {1, "TSTK01", 0, "b", "", true, "the test's table"}, builds[2]};
    const sdk::Fingerprints g{unknown, rows, pins, shapes, {}};
    r = sdk::match(*usa, "", "TSTP01", g);
    CHECK(r.ok() && r["X"] == at(1) && r["Y"] == 0 && r["Z"] == 0);
    r = sdk::match(*all, "", "TSTP01", g);
    CHECK(r.ok() && r["Y"] == at(6) && r["Z"] == at(11));
    std::vector<uint32_t> without = w;
    without[3] = 0x7C6300D1;
    const std::vector<uint8_t> without_file = make_dol(without);
    r = sdk::match(*Dol::parse(without_file), "", "TSTP01", g);
    CHECK(!r.ok() && r.missing == (std::vector<std::string_view>{"X"}));
}

void test_boot() {
    // __start: bl __init_registers; bl __init_hardware; bl __init_data; bl (a helper); b .+4; bl DBInit;
    // bl OSInit; bl __init_user; bl main; b exit.
    std::vector<uint32_t> w(320, 0x60000000);  // (exit beyond __start's 0x400 bytes: its own branches stay within them)
    const auto bl = [&](size_t from, size_t to) {
        w[from] = 0x48000001 | ((static_cast<uint32_t>(4 * (to - from))) & 0x03FFFFFC);
    };
    // A call then a branch within __start (as Wii Sports' __start has) isn't the end; the branch out after main is.
    bl(0, 20), bl(1, 40), bl(2, 30), bl(3, 46), bl(4, 41), bl(5, 42), bl(6, 43), bl(8, 44);
    w[7] = 0x48000000 | (4 * 1);           // b .+4: within __start
    w[9] = 0x48000000 | (4 * (300 - 9));   // b exit
    // __init_registers at 20: lis/ori r1, r2, r13; blr.
    const uint32_t regs[] = {0x3C20804D, 0x60216A20, 0x3C40804C, 0x60427A20, 0x3DA0804C, 0x61AD5380, 0x4E800020};
    for (size_t i = 0; i < std::size(regs); ++i) w[20 + i] = regs[i];
    // __init_data at 30: lis r29,0x8000; addi r29,r29,0x6420 ... lis r29,0x8000; addi r29,r29,0x64B0; blr.
    const uint32_t data[] = {0x3FA08000, 0x3BBD6420, 0x60000000, 0x3FA08000, 0x3BBD64B0, 0x4E800020};
    for (size_t i = 0; i < std::size(data); ++i) w[30 + i] = data[i];
    for (const size_t i : {40, 41, 42, 43, 44, 46, 300}) w[i] = 0x4E800020;
    const std::vector<uint8_t> file = make_dol(w);
    const auto dol = Dol::parse(file);
    CHECK(dol.has_value());
    if (!dol) return;
    const sdk::Boot b = sdk::find_boot(*dol);
    CHECK(b.complete() && b.missing().empty());
    CHECK(b.stack_top == 0x804D6A20u && b.sda2_base == 0x804C7A20u && b.sda_base == 0x804C5380u);
    CHECK(b.rom_copy_info == 0x80006420u && b.bss_init_info == 0x800064B0u);
    CHECK(b.init_user == 0x80004000u + 4 * 43 && b.main == 0x80004000u + 4 * 44 && b.exit == 0x80004000u + 4 * 300);
    // No __start's shape: nothing, and what's missing is named.
    std::vector<uint32_t> plain(8, 0x4E800020);
    const std::vector<uint8_t> plain_file = make_dol(plain);
    const sdk::Boot none = sdk::find_boot(*Dol::parse(plain_file));
    CHECK(!none.complete() && none.missing().find("main") != std::string::npos);
}

void test_sha1() {
    const std::string_view abc = "abc";
    CHECK(sha1_hex({reinterpret_cast<const uint8_t*>(abc.data()), abc.size()}) == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(sha1_hex({}) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    const std::string long_text(1000, 'a');
    CHECK(sha1_hex({reinterpret_cast<const uint8_t*>(long_text.data()), long_text.size()}) == "291e9a6c66994949b57ba5e650361e98fc36b1ba");
    const std::string two_blocks(56, 'a');  // the padding spills into a second block
    CHECK(sha1_hex({reinterpret_cast<const uint8_t*>(two_blocks.data()), two_blocks.size()}) == "c2db330f6083854c99d4b5bfb6e8f29f201be699");
}

}  // namespace

int main() {
    test_against_table();
    test_made_up_program();
    test_one_number();
    test_regions_functions();
    test_boot();
    test_sha1();
    if (failures) {
        std::println(stderr, "{} checks failed", failures);
        return 1;
    }
    std::println("sdk_match_test: all checks passed");
    return 0;
}
