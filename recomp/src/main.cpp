// qilin: the static recompiler for Wii Sports, Wii Play and Wii Sports Resort (Wii).
//
//   qilin info    <main.dol> [--json out.json]   SHA-256, supported build, entry point, sections, BSS
//   qilin insns   <main.dol> [-o out.txt]        every word of the text sections, decoded
//                                                (for the binutils cross-check)
//   qilin disasm  <words.bin> [--base addr] [-o out.txt]
//                                                a file of big-endian words, decoded (encoding sweep)
//   qilin profile <main.dol>                     instruction profile of the text sections
//   qilin cfg     <main.dol> [--json out.json]   function discovery + control flow, summary
//   qilin coverage <main.dol> [--list]           word accounting of the text: code / padding / unknown
//   qilin suspects <main.dol>                    functions with problems, for review
//   qilin lift    <main.dol> -o <dir> [--plan plan.tsv | --plans <dir>] [--files n] [--leaf-single] [--no-ps-vectors] [--no-pipe-runs] [--no-leaves] [--full-sync]
//                                                the game's code as C++ (--out is -o), and build_record.cpp:
//                                                the build, its start-up addresses and its SDK
//                                                functions found by their shape (sdk_match.hpp);
//                                                --game names the game when there's no sys/boot.bin;
//                                                --plans takes the plan of main.dol's own build from a
//                                                folder of plans (<ID>.tsv, <ID>_<revision>.tsv: the kit's)
//   qilin sdk     <main.dol> [--game ID] [--from ID] [-o out.inc]
//                                                the SDK functions and variables found by their shape
//                                                (exit 0 all found, and as the table says for a known build)
//   qilin identify <extracted disc folder> --json [--build <title>]
//                                                what the folder is, for the downloads' launcher: one
//                                                JSON object on stdout (identify.hpp); exit 0 the
//                                                supported build, 3 another, 2 unreadable
//   qilin extract <image> --out <folder>         a disc image (RVZ, WIA; a GameCube disc as ISO or GCZ too)
//                                                unpacked in Dolphin's layout (extract.hpp): exit 0
//                                                extracted, 4 an encrypted Wii image (ISO, WBFS, CISO,
//                                                GCZ: Dolphin's disc tool unpacks it), 2 any other failure
//
// Listings are one line per word: address, word, text ("8000310c 4e800020 bclr 20,lt,0").
// Exit status is non-zero on any error; nothing fails silently.
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cfg.hpp"
#include "decoder.hpp"
#include "dol.hpp"
#include "extract.hpp"
#include "identify.hpp"
#include "lift.hpp"
#include "sdk_match.hpp"
#include "sha256.hpp"
#include "qilin/command_line.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"

#ifndef QILIN_VERSION
#define QILIN_VERSION "unknown"
#endif

using namespace qilin;

namespace {

struct Failure {
    std::string message;
};

int usage() {
    std::print(stderr,
               "qilin " QILIN_VERSION "\n"
               "usage:\n"
               "  qilin info    <main.dol> [--json out.json]\n"
               "  qilin insns   <main.dol> [-o out.txt]\n"
               "  qilin disasm  <words.bin> [--base addr] [-o out.txt]\n"
               "  qilin profile <main.dol>\n"
               "  qilin cfg     <main.dol> [--json out.json]\n"
               "  qilin coverage <main.dol> [--list]\n"
               "  qilin suspects <main.dol>\n"
               "  qilin lift    <main.dol> -o <dir> [--plan plan.tsv | --plans <dir>] [--files n] [--game ID] [--leaf-single] [--no-ps-vectors] [--no-pipe-runs] [--no-leaves] [--full-sync]\n"
               "  qilin sdk     <main.dol> [--game ID] [--from ID] [-o out.inc]\n"
               "  qilin identify <disc image or extracted disc folder> [--json] [--build <title>]\n"
               "  qilin extract <image> --out <folder>\n"
               "  qilin --version\n");
    return 2;
}

struct Args {
    std::string command, input;
    std::optional<std::string> game, from;
    std::optional<std::string> out, json, plan, plans;
    uint32_t base = 0, files = 0;
    bool list = false, leaf_single = false, full_sync = false, no_ps_vectors = false, no_pipe_runs = false, no_leaves = false;
};

uint32_t parse_u32(std::string_view s) {
    const std::string_view given = s;  // (said whole: "--base 0x" said "not a number: ")
    int radix = 10;
    if (s.starts_with("0x") || s.starts_with("0X")) {
        s.remove_prefix(2);
        radix = 16;
    }
    uint32_t v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v, radix);
    if (s.empty() || ec != std::errc{} || end != s.data() + s.size()) throw Failure{std::format("not a number: '{}'", given)};
    return v;
}

Args parse_args(std::span<char*> argv) {
    Args a;
    a.command = argv[1];
    for (size_t i = 2; i < argv.size(); ++i) {
        const std::string_view arg = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argv.size()) throw Failure{std::format("{} needs a value", arg)};
            return argv[++i];
        };
        if (arg == "-o" || arg == "--out") a.out = value();
        else if (arg == "--json") a.json = value();
        else if (arg == "--base") a.base = parse_u32(value());
        else if (arg == "--plan") a.plan = value();
        else if (arg == "--plans") a.plans = value();
        else if (arg == "--game") a.game = value();
        else if (arg == "--from") a.from = value();
        else if (arg == "--files") a.files = parse_u32(value());
        else if (arg == "--list") a.list = true;
        else if (arg == "--leaf-single") a.leaf_single = true;
        else if (arg == "--full-sync") a.full_sync = true;
        else if (arg == "--no-ps-vectors") a.no_ps_vectors = true;
        else if (arg == "--no-pipe-runs") a.no_pipe_runs = true;
        else if (arg == "--no-leaves") a.no_leaves = true;
        else if (arg.starts_with("-")) throw Failure{std::format("unknown option {}", arg)};
        else if (a.input.empty()) a.input = arg;
        else throw Failure{std::format("unexpected argument {}", arg)};
    }
    if (a.input.empty()) throw Failure{"missing input file"};
    return a;
}

Dol load_dol(const std::string& path) {
    auto dol = Dol::load(native_path(path));
    if (!dol) throw Failure{std::format("{}: {}", path, dol.error())};
    return std::move(*dol);
}

// stdout, or the -o file.
class Output {
public:
    explicit Output(const std::optional<std::string>& path) {
        if (!path) return;
        file_ = rt::open_file(native_path(*path), "w");
        if (!file_) throw Failure{std::format("cannot write {}", *path)};
    }
    ~Output() {
        if (file_) std::fclose(file_);
    }
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;
    std::FILE* get() const { return file_ ? file_ : stdout; }

    void finish() {
        std::FILE* out = get();
        const bool ok = std::ferror(out) == 0;
        const int result = file_ ? std::fclose(out) : std::fflush(out);
        file_ = nullptr;
        if (result != 0 || !ok) throw Failure{"cannot finish writing the listing"};
    }

private:
    std::FILE* file_ = nullptr;
};

void write_text_file(const std::filesystem::path& path, std::string_view text) {
    std::ofstream f(path, std::ios::binary);
    f << text;
    f.close();
    if (!f) throw Failure{std::format("cannot write {}", utf8_path(path))};
}

void list_words(std::FILE* out, std::span<const uint8_t> bytes, uint32_t base) {
    for (size_t i = 0; i + 4 <= bytes.size(); i += 4) {
        const uint32_t pc = base + static_cast<uint32_t>(i);
        const ppc::Insn in = ppc::decode(read_be32(bytes.data() + i));
        std::println(out, "{:08x} {:08x} {}", pc, in.word, ppc::disasm(in, pc));
    }
}

// An output given as the very file read (qilin insns main.dol -o main.dol): refused before the
// game's executable is truncated and written over with text.
void refuse_overwriting_input(const Args& a, const std::optional<std::string>& output, const char* what) {
    std::error_code ec;
    if (output && std::filesystem::equivalent(native_path(a.input), native_path(*output), ec))
        throw Failure{std::format("{} {} is the input file itself: give another file", what, *output)};
}

// A disc's revision as said: "unknown" when there was no disc header to read it from (-1).
std::string revision_text(int revision) { return revision < 0 ? std::string("unknown") : std::to_string(revision); }

int cmd_info(const Args& a) {
    refuse_overwriting_input(a, a.json, "--json");
    const Dol dol = load_dol(a.input);
    const std::string json = to_json(dol);
    if (a.json) {
        write_text_file(native_path(*a.json), json);
    } else {
        std::print("{}", json);
    }
    return 0;
}

int cmd_insns(const Args& a) {
    refuse_overwriting_input(a, a.out, "-o");
    const Dol dol = load_dol(a.input);
    Output out(a.out);
    for (const DolSection& s : dol.sections)
        if (s.text) list_words(out.get(), dol.image().subspan(s.address - dol.base(), s.size), s.address);
    out.finish();
    return 0;
}

int cmd_disasm(const Args& a) {
    if (a.base % 4 != 0) throw Failure{"the disassembly base must be a multiple of 4"};
    const auto input = native_path(a.input);
    std::ifstream f(input, std::ios::binary);
    if (!f) throw Failure{std::format("cannot open {}", a.input)};
    std::error_code ec;
    const auto measured = std::filesystem::file_size(input, ec);
    const bool known_size = !ec;
    constexpr uint64_t address_space = uint64_t{1} << 32;
    if (known_size && measured % 4) throw Failure{std::format("{}: size is not a multiple of 4", a.input)};
    if (known_size && measured > address_space - a.base)
        throw Failure{std::format("{}: input extends beyond the 32-bit address space", a.input)};
    if (a.out && std::filesystem::equivalent(input, native_path(*a.out), ec))
        throw Failure{"the disassembly input and listing must be different files"};

    Output out(a.out);
    std::array<uint8_t, 16 * 1024> bytes;
    uint64_t address = a.base;
    do {
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (f.bad() || (f.fail() && !f.eof())) throw Failure{std::format("cannot read {}", a.input)};
        const auto count = static_cast<size_t>(f.gcount());
        if (count % 4) throw Failure{std::format("{}: size is not a multiple of 4", a.input)};
        if (count > address_space - address)
            throw Failure{std::format("{}: input extends beyond the 32-bit address space", a.input)};
        if (count) list_words(out.get(), std::span(bytes).first(count), static_cast<uint32_t>(address));
        address += count;
    } while (!f.eof());
    if (known_size && address - a.base != measured)
        throw Failure{std::format("{} changed during disassembly", a.input)};
    out.finish();
    return 0;
}

int cmd_profile(const Args& a) {
    const Dol dol = load_dol(a.input);
    std::map<ppc::Op, uint64_t> counts;
    uint64_t words = 0;
    for (const DolSection& s : dol.sections) {
        if (!s.text) continue;
        for (uint32_t pc = s.address; pc < s.end(); pc += 4, ++words) ++counts[ppc::decode(dol.u32(pc)).op];
    }
    std::vector<std::pair<ppc::Op, uint64_t>> sorted(counts.begin(), counts.end());
    const auto label = [](ppc::Op op) -> std::string_view {
        return op == ppc::Op::invalid ? "(not an instruction)" : ppc::spec(op).name;
    };
    std::ranges::sort(sorted, [&](const auto& x, const auto& y) {
        if (x.second != y.second) return x.second > y.second;
        return label(x.first) < label(y.first);
    });
    std::println("{} words in text sections, {} distinct instructions", words,
                 sorted.size() - (counts.contains(ppc::Op::invalid) ? 1 : 0));
    uint64_t paired = 0, privileged = 0, floating = 0;
    for (const auto& [op, n] : sorted) {
        const ppc::Spec& s = ppc::spec(op);
        if (s.flags & ppc::kPaired) paired += n;
        if (s.flags & ppc::kPrivileged) privileged += n;
        if (s.flags & ppc::kFloat) floating += n;
        std::println("{:>10} {:6.3f}%  {}", n, 100.0 * double(n) / double(words), label(op));
    }
    std::println("floating point {}, paired single {}, privileged {}", floating, paired, privileged);
    return 0;
}

int cmd_cfg(const Args& a) {
    refuse_overwriting_input(a, a.json, "--json");
    const Dol dol = load_dol(a.input);
    Cfg cfg(dol);
    cfg.run();
    std::print("{}", cfg.summary());
    for (const Suspect& s : cfg.unread_switches()) std::println("function {:08X}: {}", s.start, s.why);
    for (const uint32_t at : cfg.table_calls()) std::println("the bctr at {:08X} calls through a table of functions", at);
    if (a.json) {
        write_text_file(native_path(*a.json), cfg.to_json());
    }
    return 0;
}

int cmd_coverage(const Args& a) {
    const Dol dol = load_dol(a.input);
    Cfg cfg(dol);
    cfg.run();
    uint64_t unknown = 0;
    for (const Coverage& c : cfg.coverage()) {
        const uint64_t words = c.code + c.padding + c.dead + c.unknown;
        std::println("{} {:08X}-{:08X}: {} words: code {} ({}), padding {}, dead {}, unknown {} ({}) in {} spans", c.section,
                     c.lo, c.hi, words, c.code, percent(c.code, words, 3), c.padding, c.dead, c.unknown,
                     percent(c.unknown, words, 3), c.unknown_spans.size());
        if (a.list) {
            for (const auto& [lo, hi] : c.unknown_spans) std::println("  {:08X}-{:08X} ({} words)", lo, hi, (hi - lo) / 4);
            for (const auto& [lo, hi] : c.dead_spans) std::println("  dead {:08X}-{:08X} ({} words)", lo, hi, (hi - lo) / 4);
        }
        unknown += c.unknown;
    }
    return unknown ? 3 : 0;
}

int cmd_suspects(const Args& a) {
    const Dol dol = load_dol(a.input);
    Cfg cfg(dol);
    cfg.run();
    for (const Suspect& s : cfg.suspects()) std::println("{:08X} {}", s.start, s.why);
    std::string rejected;
    for (uint32_t r : cfg.rejected()) rejected += std::format(" {:08X}", r);
    std::println("{} suspects; rejected starts: {}{}", cfg.suspects().size(), cfg.rejected().size(), rejected);
    return 0;
}

// The disc a main.dol is from: its game ID and revision, from the disc header (sys/boot.bin)
// beside it, else --game's ID (revision unknown, -1). Empty without either.
struct Disc {
    std::string id;
    int revision = -1;
};
Disc disc_of(const Args& a) {
    Disc d;
    const auto sys = native_path(a.input).parent_path();
    const auto boot = sys / "boot.bin";
    std::ifstream f(boot, std::ios::binary);
    char header[8] = {};
    std::error_code ec;
    // One that is there but can't be read, or is cut short, is said: taken as missing, the lift went
    // on without finding the SDK (and the build record had none of it).
    if (std::filesystem::exists(boot, ec) && !(f && f.read(header, sizeof header)))
        throw Failure{std::format("{} can't be read, or is too short to be a disc header: extract the disc again", utf8_path(boot))};
    if (f) {
        d.id.assign(header, 6);
        d.revision = static_cast<unsigned char>(header[7]);
        for (const char c : d.id)
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')))
                throw Failure{std::format("{} isn't a disc header (its game ID is unreadable)", utf8_path(boot))};
        std::ifstream outer(sys.parent_path() / "disc" / "header.bin", std::ios::binary);
        char disc_header[8]{};
        if (outer.read(disc_header, sizeof disc_header) && d.id == std::string_view(disc_header, 6))
            d.revision = static_cast<unsigned char>(disc_header[7]);
    }
    if (a.game) {
        if (a.game->size() < 3) throw Failure{std::format("--game {}: a disc's game ID, as RSPE01", *a.game)};
        if (d.id.empty()) d.id = *a.game;
        else if (sdk::family(d.id) != sdk::family(*a.game))
            throw Failure{std::format("{} is the disc header of {}, not of {} (--game)", utf8_path(boot), d.id, *a.game)};
    }
    return d;
}

std::string file_sha1(const std::string& path) {
    std::ifstream f(native_path(path), std::ios::binary);
    if (!f) throw Failure{std::format("cannot read {}", path)};
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (f.bad()) throw Failure{std::format("cannot read {}", path)};
    return sha1_hex(bytes);
}

// The SDK's places in `dol`, by their shape (a Failure for a game the tool has no shapes for).
sdk::Result find_sdk(const Dol& dol, const std::string& sha1, const Disc& disc, const sdk::Build* only = nullptr) {
    sdk::Result r = sdk::match(dol, sha1, disc.id, sdk::fingerprints(), only);
    if (!r.problem.empty()) throw Failure{r.problem};
    return r;
}
// What the game needs and wasn't found, by name; where a known build's table says otherwise.
std::string sdk_failure(const sdk::Result& r, const Disc& disc) {
    std::string text = std::format("{} revision {} ({} {} build", disc.id, revision_text(disc.revision), r.standing() == "experimental" ? "an" : "a", r.standing());
    if (r.build) text += std::format(": {}", r.build->source);
    text += ")";
    if (!r.missing.empty()) {
        text += std::format(": {} of the {} SDK functions and variables the runtime uses weren't found by their shape:",
                            r.missing.size(), r.found.size());
        for (const std::string_view m : r.missing) text += std::format(" {}", m);
        text += ". Its SDK differs from every build the tool knows: tools/analysis/sdk_fingerprints.py says how to add it.";
    }
    if (!r.disagree.empty()) text += ": found elsewhere than its table says:";
    for (const std::string& d : r.disagree) text += std::format("\n  {}", d);
    return text;
}

int cmd_sdk(const Args& a) {
    refuse_overwriting_input(a, a.out, "-o");
    const Dol dol = load_dol(a.input);
    Disc disc = disc_of(a);
    if (disc.id.empty()) throw Failure{"no disc header beside the main.dol (sys/boot.bin): name the game with --game <ID>"};
    const sdk::Build* only = nullptr;
    if (a.from) {
        for (const sdk::Build& b : sdk::fingerprints().builds)
            if (b.id == *a.from && b.checked) only = &b;
        if (!only) throw Failure{std::format("--from {}: no supported build with that ID", *a.from)};
    }
    const sdk::Result r = find_sdk(dol, file_sha1(a.input), disc, only);
    if (disc.revision < 0 && r.build) disc.revision = static_cast<int>(r.build->revision);
    Output out(a.out);
    std::println(out.get(), "// {} revision {}, main.dol SHA-256 {}: {} {} build{}", disc.id, revision_text(disc.revision), dol.sha256,
                 r.standing() == "experimental" ? "an" : "a", r.standing(),
                 r.build ? std::format(" ({})", r.build->source) : std::string());
    for (const auto& [name, address] : r.found) std::println(out.get(), "{{\"{}\", 0x{:08X}u}},", name, address);
    out.finish();
    size_t n = 0;
    for (const auto& f : r.found) n += f.second != 0;
    std::println(stderr, "{} of {} found{}", n, r.found.size(), r.ok() ? std::string() : "; " + sdk_failure(r, disc));
    return r.ok() ? 0 : 1;
}

// build_record.cpp (runtime/include/qilin/rt/lifted_build.hpp): what the runtime chooses its description of the game by.
std::string build_record(const Dol& dol, const std::string& sha1, const Disc& disc, const sdk::Result* r, const sdk::Boot& boot) {
    std::string text = "// Generated by qilin lift: do not edit, do not commit.\n"
                       "// The build lifted (qilin/rt/lifted_build.hpp): its hashes, its disc, its start-up addresses and where\n"
                       "// its SDK functions and variables were found by their shape.\n"
                       "#include \"qilin/rt/lifted_build.hpp\"\n\nnamespace qilin::gen {\nnamespace {\n"
                       "constexpr ::qilin::lifted::Symbol kSymbols[] = {\n";
    unsigned count = 0;
    if (r)
        for (const auto& [name, address] : r->found) {
            text += std::format("    {{\"{}\", 0x{:08X}u}},\n", name, address);
            ++count;
        }
    if (!count) text += "    {\"\", 0u},\n";
    text += "};\n}  // namespace\n";
    text += std::format("extern const ::qilin::lifted::Build kLiftedBuild = {{\"{}\", \"{}\", \"{}\", {}u, \"{}\",\n"
                        "    {{0x{:08X}u, 0x{:08X}u, 0x{:08X}u, 0x{:08X}u, 0x{:08X}u, 0x{:08X}u, 0x{:08X}u, 0x{:08X}u}},\n"
                        "    kSymbols, {}u}};\n}}  // namespace qilin::gen\n",
                        dol.sha256, sha1, r ? disc.id : std::string(), disc.revision < 0 ? 0 : disc.revision,
                        r ? r->standing() : std::string_view(), boot.stack_top, boot.sda_base, boot.sda2_base, boot.rom_copy_info,
                        boot.bss_init_info, boot.init_user, boot.main, boot.exit, count);
    return text;
}

// Every function, lifted to C++ if it's all in the current slice, else a stub
// that traps with the reason. Writes functions.hpp, lifted_NNN.cpp, table.cpp
// and unlifted.txt into the -o directory.
// The library plan (data/<build>/plan.tsv): address ranges, each lifted,
// replaced (native code at the library's API) or dropped (never runs).
struct PlanRange {
    uint32_t start, end;
    std::string plan, library;
};
std::vector<PlanRange> load_plan(const std::string& path) {
    std::ifstream f(native_path(path), std::ios::binary);
    if (!f) throw Failure{std::format("cannot read {}", path)};
    std::vector<PlanRange> out;
    std::string line;
    for (unsigned n = 1; std::getline(f, line); ++n) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.find('\0') != std::string::npos)
            throw Failure{std::format("{}:{}: embedded NUL in plan", path, n)};
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> col;
        for (size_t i = 0;;) {
            const size_t t = line.find('\t', i);
            col.push_back(line.substr(i, t == std::string::npos ? t : t - i));
            if (t == std::string::npos) break;
            i = t + 1;
        }
        if (col.size() != 4 || (col[2] != "lift" && col[2] != "replace" && col[2] != "drop"))
            throw Failure{std::format("{}:{}: expected start, end, lift|replace|drop, library", path, n)};
        // Hexadecimal without 0x, as identify_libraries.py writes them; a bad one said with its line.
        const auto address = [&](const std::string& text) {
            const bool hex = !text.empty() && text.size() <= 8 &&
                             std::ranges::all_of(text, [](char ch) { return std::isxdigit(static_cast<unsigned char>(ch)) != 0; });
            if (!hex) throw Failure{std::format("{}:{}: '{}' isn't an address (eight hexadecimal digits, no 0x)", path, n, text)};
            return parse_u32("0x" + text);
        };
        PlanRange r{address(col[0]), address(col[1]), col[2], col[3]};
        if (r.end <= r.start) throw Failure{std::format("{}:{}: empty range", path, n)};
        for (const PlanRange& o : out) {  // disjoint, or one inside the other
            if (r.start == o.start && r.end == o.end && (r.plan != o.plan || r.library != o.library))
                throw Failure{std::format("{}:{}: {:08X}-{:08X} has conflicting plan rows", path, n, r.start, r.end)};
            if (r.start < o.end && o.start < r.end && !(r.start >= o.start && r.end <= o.end) && !(o.start >= r.start && o.end <= r.end))
                throw Failure{std::format("{}:{}: {:08X}-{:08X} overlaps {:08X}-{:08X} without nesting", path, n, r.start, r.end, o.start, o.end)};
        }
        out.push_back(std::move(r));
    }
    if (!f.eof() || f.bad()) throw Failure{std::format("cannot read the complete plan {}", path)};
    return out;
}

// A C++ string literal holding s.
std::string cpp_string(std::string_view s) {
    std::string q = "\"";
    for (unsigned char ch : s) {
        if (ch == '"' || ch == '\\') q += '\\', q += static_cast<char>(ch);
        else if (ch < 0x20 || ch >= 0x7F) q += std::format("\\{:03o}", ch);
        else q += static_cast<char>(ch);
    }
    return q + "\"";
}

const char* native_helper(const Dol& dol, const Function& f) {
    // Match the instructions as well as the address because the fast paths
    // reproduce each routine's exact register effects.
    static constexpr struct {
        uint32_t addresses[3], size;
        std::string_view digest;
        const char* helper;
    } routines[] = {
        {{0x80004000u}, 0x50, "2ae30d938e412adf2364d7d2c9768f1b36c4b0bcefaf934345ec62b428b2a046", "try_native_memcpy_2007"},
        {{0x80004000u}, 0x29C, "4b0937a77677e415129d2bd25a0e7f39d5b343260cdb65575a3044fac5bf9281", "try_native_memcpy_2009"},
        {{0x80004050u, 0x8000429Cu}, 0xB4, "5c05dd3ef66ec373c547f7d833fbd49a94758ee85bb65eea3509074be3e9c792", "try_native_fill_mem"},
        {{0x800B1750u, 0x800B1BD4u, 0x800071C0u}, 0x1C, "f58f7c8d679971405aab2dad8962c759a9df2175d01e58db592f9ae361e706db", "try_native_strlen"},
        {{0x800B4F1Cu, 0x800B5420u, 0x8000AB14u}, 0x4C, "ab681fe16038d8d49dd2cb6d793333d30bdf07835454dd43af45f03296fe3bcd", "try_native_memcmp"},
        {{0x800B8ECCu, 0x800B9414u, 0x8000E9CCu}, 0x40, "24e8c9534c8f394b64dc4a77d2b554b37dffe12239c2edb866851283eac57039", "try_native_strncmp"},
        // PSMTXCopy, PSMTXTransApply, PSMTXScaleApply, PSMTXMultVec (native_math.hpp)
        {{0x800E7624u, 0x800E73ACu, 0x8003E760u}, 0x34, "16a1071dcfbc5fc2775a7b929ee6903ac5ab4d946af9119d57f5c8b823f41df1", "try_native_mtx_copy"},
        {{0x800E7D58u, 0x800E7A90u, 0x8003EEC0u}, 0x4C, "282352ff267e0d5e83043d89188bc46363fe127380a6eb5414487ff0da6072f7", "try_native_mtx_trans_apply"},
        {{0x800E7DCCu, 0x800E7B04u, 0x8003EF40u}, 0x58, "a80e661ad837f24fd73ee2aed9890c8bd1d5b8c8236c53c33d4a636a0065c453", "try_native_mtx_scale_apply"},
        {{0x800E8260u, 0x800E7F98u, 0x8003F410u}, 0x54, "0e86b49668bd9172bfd1256aa2842a4326032efab48cb6b8df58523a63992e78", "try_native_mtx_mult_vec"},
        // PSMTXConcat, with the address of each build's (0, 1)
        {{0x800E7658u}, 0xCC, "210d01523838935dc10e9e7eea905ac3f353571838d82e49ed7d075bc91e957e", "try_native_mtx_concat<0x804BD660u>"},
        {{0x800E73E0u}, 0xCC, "ee2afde86184ca522f159af6ef5c08e6f5636745353d19dc2d1e856eddd17984", "try_native_mtx_concat<0x8043ADA0u>"},
        {{0x8003E7A0u}, 0xCC, "0120c30ea9fcf000bb3b4e6705a271672bbbc7f566d54d6d4199b7b22bac20bc", "try_native_mtx_concat<0x806F01E8u>"},
    };
    for (const auto& routine : routines) {
        if (f.end - f.start == routine.size && std::ranges::find(routine.addresses, f.start) != std::end(routine.addresses) &&
            sha256_hex(dol.image().subspan(f.start - dol.base(), routine.size)) == routine.digest)
            return routine.helper;
    }
    return nullptr;
}

constexpr std::string_view kLiftedBanner = "// Generated by qilin lift: do not edit, do not commit.\n";

void remove_old_chunks(const std::filesystem::path& dir, size_t files) {
    std::vector<std::filesystem::path> obsolete;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        const std::string name = utf8_path(entry.path().filename());
        if (!name.starts_with("lifted_") || !name.ends_with(".cpp")) continue;
        const auto number = std::string_view(name).substr(7, name.size() - 11);
        size_t index = 0;
        const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), index);
        if (ec != std::errc{} || end != number.data() + number.size() ||
            index < files || name != std::format("lifted_{:03}.cpp", index)) continue;
        if (entry.symlink_status().type() != std::filesystem::file_type::regular) continue;
        std::ifstream old(entry.path(), std::ios::binary);
        std::array<char, kLiftedBanner.size()> header;
        old.read(header.data(), static_cast<std::streamsize>(header.size()));
        const bool generated = old && std::string_view(header.data(), header.size()) == kLiftedBanner;
        old.close();
        if (generated) obsolete.push_back(entry.path());
    }
    for (const auto& path : obsolete) std::filesystem::remove(path);
}

// --plans <dir>: the library plan of main.dol's own build, from a folder of plans (the kit's plans/,
// named as data/'s folders): <ID>.tsv for a supported build (by its SHA-256), else <ID>_<revision>.tsv,
// the plan identify names ("plan"). It becomes --plan; true when one was taken so (the build's own).
bool take_plan(Args& a, const Dol& dol, const Disc& disc) {
    if (!a.plans) return false;
    if (a.plan) throw Failure{"lift takes --plan or --plans, not both"};
    std::string name;
    if (const KnownBuild* known = known_build(dol.sha256)) {
        name = std::string(known->disc_id);
    } else {
        if (disc.id.empty())
            throw Failure{std::format("main.dol (SHA-256 {}) is no supported build, and there's no disc header beside it (sys/boot.bin) "
                                      "to name its plan: name the game with --game <ID>",
                                      dol.sha256)};
        if (disc.revision < 0)
            throw Failure{std::format("{} (main.dol SHA-256 {}): its revision isn't known (no sys/boot.bin beside main.dol), so "
                                      "neither is its plan",
                                      disc.id, dol.sha256)};
        name = std::format("{}_{:02}", disc.id, disc.revision);
    }
    const auto root = native_path(*a.plans);
    auto file = root / (name + ".tsv");
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) file = root / name / "plan.tsv";
    if (!std::filesystem::is_regular_file(file, ec))
        throw Failure{std::format("{} revision {} (main.dol SHA-256 {}): no library plan of its own in {} ({}.tsv). It needs one "
                                  "(data/{}/plan.tsv, made from this main.dol with tools/analysis/identify_libraries.py --plan-out)",
                                  disc.id.empty() ? name : disc.id, revision_text(disc.revision), dol.sha256, *a.plans, name, name)};
    std::ifstream plan(file);
    constexpr std::string_view digest_prefix = "# main.dol SHA-256: ";
    for (std::string line; std::getline(plan, line) && (line.empty() || line.front() == '#');) {
        if (!line.starts_with(digest_prefix)) continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (std::string_view(line).substr(digest_prefix.size()) != dol.sha256)
            throw Failure{std::format("{} is for a different main.dol (this one has SHA-256 {})", utf8_path(file), dol.sha256)};
    }
    a.plan = utf8_path(file);
    a.plans.reset();
    return true;
}

int cmd_lift(const Args& given) {
    Args a = given;
    if (!a.out) throw Failure{"lift needs -o <directory>"};
    const Dol dol = load_dol(a.input);
    // The build: with a disc header (or --game), its SDK by its shape and its start-up by __start's,
    // stopping here, naming them, if what the runtime needs isn't found (sdk_match.hpp).
    Disc disc = disc_of(a);
    const std::string sha1 = file_sha1(a.input);
    std::optional<sdk::Result> sdk_found;
    const sdk::Boot boot = sdk::find_boot(dol);
    bool own_plan = false;
    if (!disc.id.empty()) {
        sdk_found = find_sdk(dol, sha1, disc);
        if (disc.revision < 0 && sdk_found->build) disc.revision = static_cast<int>(sdk_found->build->revision);
        if (!sdk_found->ok()) throw Failure{sdk_failure(*sdk_found, disc)};
        own_plan = take_plan(a, dol, disc);
        const bool supported = sdk_found->build && sdk_found->build->checked;
        if (!boot.complete() && !supported)
            throw Failure{std::format("{} revision {}: __start's shape isn't the one the tool knows; not found: {}", disc.id,
                                      disc.revision, boot.missing())};
        // A library plan is a supported build's address ranges: another build's code is elsewhere,
        // so it takes a plan of its own (--plans).
        if (a.plan && !supported && !own_plan)
            throw Failure{std::format("{} revision {} ({} {} build, main.dol SHA-256 {}): its SDK was found by its shape, but the "
                                      "library plan {} is the supported build's address ranges, and this build needs its own "
                                      "(tools/analysis/identify_libraries.py --plan-out, from this main.dol)",
                                      disc.id, disc.revision, sdk_found->standing() == "experimental" ? "an" : "a", sdk_found->standing(), dol.sha256, *a.plan)};
    }
    take_plan(a, dol, disc);  // (without a disc header: a supported build's, by its SHA-256)
    Cfg cfg(dol);
    cfg.run();
    // In the player's build.log: what a report of a game that stops needs.
    for (const Suspect& s : cfg.unread_switches()) std::println(stderr, "qilin: function {:08X}: {}", s.start, s.why);
    for (const uint32_t at : cfg.table_calls()) std::println(stderr, "qilin: the bctr at {:08X} calls through a table of functions", at);
    const std::vector<PlanRange> plan = a.plan ? load_plan(*a.plan) : std::vector<PlanRange>{};
    auto plan_of = [&](uint32_t start) -> const PlanRange* {
        if (!a.plan) return nullptr;
        const PlanRange* best = nullptr;  // the narrowest range holding the function decides
        for (const PlanRange& r : plan)
            if (start >= r.start && start < r.end && (!best || r.end - r.start < best->end - best->start)) best = &r;
        if (!best) throw Failure{std::format("function {:08X} is in no range of the plan", start)};
        return best;
    };
    const std::filesystem::path dir = native_path(*a.out);
    std::filesystem::create_directories(dir);
    // A file whose text is unchanged is left alone, so a build after an update
    // recompiles only what the update changed.
    auto write = [&](const std::string& name, const std::string& text) {
        {
            std::ifstream old(dir / name, std::ios::binary);
            if (old && std::string(std::istreambuf_iterator<char>(old), {}) == text) return;
        }
        write_text_file(dir / name, text);
    };

    const size_t total = cfg.functions().size();
    const size_t kChunk = a.files ? (total + a.files - 1) / a.files : 400;
    std::string header =
        "// Generated by qilin lift from the game's main.dol: do not edit, do not commit.\n"
        "#pragma once\n#include \"qilin/rt/system.hpp\"\n\nnamespace qilin::gen {\n";
    std::string table =
        "// Generated by qilin lift: every function, by address.\n#include \"functions.hpp\"\n\n"
        "namespace qilin::gen {\nextern const FunctionEntry kFunctions[] = {\n";
    header += "using ::qilin::rt::FunctionEntry;\nusing ::qilin::rt::ReplacedEntry;\n"
              "extern const FunctionEntry kFunctions[];\nextern const unsigned kFunctionCount;\n"
              "// Functions the plan replaces or drops: each is a thunk into the runtime's registry.\n"
              "extern const ReplacedEntry kReplaced[];\nextern const unsigned kReplacedCount;\n\n";
    std::string replaced_table =
        "// Generated by qilin lift: the functions the plan replaces or drops.\n#include \"functions.hpp\"\n\n"
        "namespace qilin::gen {\nextern const ReplacedEntry kReplaced[] = {\n";
    std::string chunk, unlifted;
    bool chunk_has_native = false;
    std::map<std::string, size_t> reasons;
    size_t lifted = 0, stubs = 0, lifted_insns = 0, n = 0, files = 0, thunks = 0, dropped = 0, thunk_insns = 0;
    const std::function<bool(uint32_t)> lifted_code = [&](uint32_t start) {
        const PlanRange* r = plan_of(start);
        return !r || r->plan == "lift";
    };
    // Small functions done in place where they're called (small_leaves): lifted code, none of it with a
    // native version. Each stays as a function for every other way to it.
    const SmallLeaves leaves = a.full_sync || a.no_leaves ? SmallLeaves{} : small_leaves(cfg, [&](uint32_t start) {
        return lifted_code(start) && start != boot.main && !native_helper(dol, cfg.functions().at(start));
    });
    // What each lifted function, with everything it calls, may touch of the Cpu: a call's
    // write-backs and reads are cut down to that (lift.hpp, RegSet). Code the plan doesn't lift
    // has no summary, which makes it, and whatever can reach it, "everything".
    std::map<uint32_t, CallSummary> summaries;
    if (!a.full_sync)
        for (const auto& [start, f] : cfg.functions())
            if (lifted_code(start)) summaries[start] = summarize(lift_input(cfg, f, lifted_code, leaves.functions));
    const std::map<uint32_t, RegSet> effects = close_over_calls(summaries);
    const auto callee_regs = [&effects](uint32_t callee) {
        const auto it = effects.find(callee);
        return it == effects.end() ? nullptr : &it->second;
    };
    // XER[SO] and XER[OV] are set only by the overflow-enable forms and mtxer: where no lifted
    // function has either, both are 0 all along (LiftInput::xer_sticky_zero). And the small data
    // bases (LiftInput::small_data_fixed): __start's values, which the runtime sets before any lifted
    // code runs and gives every new thread, where no lifted function writes r2 or r13. The lifted
    // main checks them once, as it starts. (--full-sync: everything as it was, to measure against.
    // From Billy Hatcher QilinRecomp.)
    bool xer_sticky_zero = !a.full_sync;
    bool small_data_fixed = !a.full_sync && boot.sda_base && boot.sda2_base && boot.main && cfg.functions().contains(boot.main);
    if (const PlanRange* r = small_data_fixed ? plan_of(boot.main) : nullptr; r && r->plan != "lift") small_data_fixed = false;
    for (const auto& [start, f] : cfg.functions()) {
        if (const PlanRange* r = plan_of(start); r && r->plan != "lift") continue;
        for (const uint32_t at : f.insns) {
            const ppc::Insn in = cfg.insn(at);
            if (((ppc::spec(in.op).flags & ppc::kOe) && in.oe()) || (in.op == ppc::Op::mtspr && in.spr() == 1)) xer_sticky_zero = false;
        }
        if (const auto it = summaries.find(start); small_data_fixed && it != summaries.end() && (it->second.assigned & (1u << 2 | 1u << 13))) {
            std::println(stderr, "qilin: {:08X} writes r2 or r13: the small data bases stay registers", start);
            small_data_fixed = false;
        }
    }
    auto flush = [&] {
        if (chunk.empty() && !a.files) return;
        write(std::format("lifted_{:03}.cpp", files++),
              std::string(kLiftedBanner) + "#include \"functions.hpp\"\n" +
                  (chunk_has_native ? "#include \"qilin/rt/native_math.hpp\"\n#include \"qilin/rt/native_memory.hpp\"\n" : "") +
                  "\nnamespace qilin::gen {\nusing namespace ::qilin::rt;\n\n" + chunk + "}  // namespace qilin::gen\n");
        chunk.clear();
        chunk_has_native = false;
    };
    for (const auto& [start, f] : cfg.functions()) {
        header += std::format("void {}(::qilin::rt::Cpu& c);\n", fn_name(start));
        table += std::format("    {{0x{:08X}u, {}}},\n", start, fn_name(start));
        if (const PlanRange* r = plan_of(start); r && r->plan != "lift") {
            chunk += std::format("void {}(Cpu& c) {{ c.hooks->replaced(c, 0x{:08X}u); }}\n\n", fn_name(start), start);
            replaced_table += std::format("    {{0x{:08X}u, {}, {}}},\n", start, cpp_string(r->library), r->plan == "drop");
            ++thunks;
            dropped += r->plan == "drop";
            thunk_insns += f.insns.size();
            if (++n % kChunk == 0) flush();
            continue;
        }
        LiftInput input = a.full_sync ? lift_input(cfg, f) : lift_input(cfg, f, lifted_code, leaves.functions);
        input.single_leaf_only = a.leaf_single;  // (single mode as it was, to measure against)
        input.paired_vectors = !a.no_ps_vectors;  // (paired singles as two floats each, to measure against)
        input.pipe_runs = !a.no_pipe_runs;       // (each store to the pipe by itself, to measure against)
        input.callee_regs = callee_regs;         // (--full-sync: nothing known, everything goes back and forth)
        const char* native = a.full_sync ? nullptr : native_helper(dol, f);
        if (native) input.native_entry = std::format("    if ({}(c)) return;\n", native);
        input.xer_sticky_zero = xer_sticky_zero;
        input.small_data_fixed = small_data_fixed, input.r2_value = boot.sda2_base, input.r13_value = boot.sda_base;
        if (small_data_fixed && start == boot.main)
            input.native_entry += std::format("    if (c.r[2] != 0x{:08X}u || c.r[13] != 0x{:08X}u) [[unlikely]] c.hooks->trap(c, 0x{:08X}u, \"r2 or r13 isn't the small data base the program was lifted with\");\n",
                                              boot.sda2_base, boot.sda_base, start);
        const Lifted l = lift(input);
        if (l.ok) {
            chunk += l.code + "\n";
            chunk_has_native |= native != nullptr;
            ++lifted;
            lifted_insns += f.insns.size();
        } else {
            chunk += std::format("void {}(Cpu& c) {{ c.hooks->trap(c, 0x{:08X}u, \"not lifted: {} at {:08X}\"); }}\n\n",
                                 fn_name(start), start, l.why, l.why_at);
            unlifted += std::format("{:08X} {} at {:08X}\n", start, l.why, l.why_at);
            ++reasons[l.why];
            ++stubs;
        }
        if (++n % kChunk == 0) flush();
    }
    if (!chunk.empty()) flush();  // (empty when the functions divide evenly into the files)
    while (a.files && files < a.files) flush();
    if (a.files && files != a.files) throw Failure{std::format("{} functions don't fit {} files", n, a.files)};
    header += "}  // namespace qilin::gen\n";
    replaced_table += std::format("{}}};\nextern const unsigned kReplacedCount = {};\n}}  // namespace qilin::gen\n",
                                  thunks ? "" : "    {0u, nullptr, false},\n", thunks);
    write("replaced.cpp", replaced_table);
    table += std::format("}};\nextern const unsigned kFunctionCount = {};\n}}  // namespace qilin::gen\n", n);
    write("functions.hpp", header);
    write("table.cpp", table);
    write("unlifted.txt", unlifted);
    write("build_record.cpp", build_record(dol, sha1, disc, sdk_found ? &*sdk_found : nullptr, boot));
    remove_old_chunks(dir, files);

    size_t insns = 0;
    for (const auto& [start, f] : cfg.functions()) insns += f.insns.size();
    if (a.plan) {
        std::println("{} functions: {} lifted, {} replaced and {} dropped (thunks into the runtime), {} stubs; "
                     "{} of the {} instructions outside replaced and dropped code lifted ({}); {} files",
                     n, lifted, thunks - dropped, dropped, stubs, lifted_insns, insns - thunk_insns,
                     percent(lifted_insns, insns - thunk_insns, 1), files + 3);
    } else {
        std::println("{} functions: {} lifted ({}), {} stubs; {} of {} instructions lifted ({}); {} files",
                     n, lifted, percent(lifted, n, 1), stubs, lifted_insns, insns, percent(lifted_insns, insns, 1), files + 3);
    }
    if (!leaves.functions.empty())
        std::println("  {} calls of {} small functions done in place ({} instructions)", leaves.calls, leaves.functions.size(), leaves.instructions);
    std::vector<std::pair<size_t, std::string>> by;
    for (const auto& [why, k] : reasons) by.emplace_back(k, why);
    std::ranges::sort(by, std::greater{});
    for (size_t k = 0; k < by.size() && k < 15; ++k) std::println("  {:6} {}", by[k].first, by[k].second);
    return 0;
}

// The launcher's contract (identify.hpp): JSON whatever happens, and only
// exit codes 0, 3 and 2.
int cmd_identify(int argc, char** argv) {
    std::optional<std::string> path, build;
    bool json = false;
    std::string problem;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--json") json = true;
        else if (a == "--build" && i + 1 < argc) build = argv[++i];
        else if (!a.starts_with("-") && !path) path = std::string(a);
        else problem = std::format("identify: unexpected argument {}", a);
    }
    if (!path) problem = "identify takes one folder";
    Identity id;
    if (!problem.empty()) {
        id.message = problem;
    } else {
        try {
            id = identify(native_path(*path), build.value_or(""));
        } catch (const std::exception& e) {
            id = Identity{};
            id.message = std::format("The recompiler failed: {}.", e.what());
        }
    }
    // Without --json (a person at a terminal, not the launcher): the answer in words, with the same
    // exit code. It said only "identify needs --json" before, whatever the disc.
    if (!json) {
        std::FILE* to = stdout;  // (the answer, whichever it is: the exit code tells which)
        if (id.ok && !id.title.empty())
            std::println(to, "{} ({} revision {}{})", id.title, id.id, id.version, id.checked ? ", a supported build" : ", not checked");
        std::println(to, "{}", id.message);
        std::fflush(to);
        return id.code;
    }
    std::print("{}", to_json(id));
    std::fflush(stdout);
    return id.code;
}

// The launcher's contract (extract.hpp): exit 0 extracted, 4 needs Dolphin, 2 anything else;
// one line on standard output when it worked, on standard error when it didn't.
int cmd_extract(int argc, char** argv) {
    std::optional<std::string> image, out;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if ((a == "--out" || a == "-o") && i + 1 < argc) {
            out = argv[++i];
        } else if (!a.starts_with("-") && !image) {
            image = std::string(a);
        } else {
            std::println(stderr, "qilin extract: unexpected argument {}", a);
            return 2;
        }
    }
    if (!image || !out) {
        std::println(stderr, "usage: qilin extract <image> --out <folder>");
        return 2;
    }
    Extracted result;
    try {
        result = extract_image(native_path(*image), native_path(*out));
    } catch (const std::exception& e) {
        result = Extracted{2, std::format("The recompiler failed: {}.", e.what())};
    }
    std::println(result.code == 0 ? stdout : stderr, "{}", result.message);
    std::fflush(stdout);
    return result.code;
}

}  // namespace

int main(int argc, char** argv) {
    // Windows: the arguments in UTF-8 from the UTF-16 command line, not the
    // ANSI code page (a folder named in Japanese, or one with accents on a Japanese system).
    // A name Windows can't give in UTF-8 (an unpaired surrogate) is said in the commands' own
    // way, identify's JSON and exit 2, rather than ending the program unexplained.
    std::optional<qilin::CommandLine> command_line;
    try {
        command_line.emplace(argc, argv);
    } catch (const std::exception& e) {
        const std::string why = std::format("The command line can't be read ({}): rename the file or folder, whose name has "
                                            "characters Windows can't pass on, and try again.", e.what());
        if (argc >= 2 && std::string_view(argv[1]) == "identify") {
            qilin::Identity id;
            id.message = why;
            std::print("{}", qilin::to_json(id));
        } else {
            std::println(stderr, "qilin: {}", why);
        }
        return 2;
    }
    argc = command_line->count();
    argv = command_line->values();
    if (argc >= 2 && std::string_view(argv[1]) == "identify") return cmd_identify(argc, argv);
    if (argc >= 2 && std::string_view(argv[1]) == "extract") return cmd_extract(argc, argv);
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::println("qilin " QILIN_VERSION);
        return 0;
    }
    if (argc == 2 && (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h")) {
        usage();
        return 0;  // (asked for: not an error)
    }
    // A command that isn't one is named, not only answered with the usage (a typo looked like a
    // missing argument).
    static constexpr std::string_view kCommands[] = {"info", "insns", "disasm", "profile", "cfg", "coverage", "suspects", "lift", "sdk"};
    if (argc >= 2 && std::ranges::find(kCommands, std::string_view(argv[1])) == std::end(kCommands)) {
        std::println(stderr, "qilin: unknown command '{}'", argv[1]);
        return usage();
    }
    if (argc < 3) return usage();
    try {
        const Args a = parse_args(std::span(argv, static_cast<size_t>(argc)));
        if (a.command == "info") return cmd_info(a);
        if (a.command == "insns") return cmd_insns(a);
        if (a.command == "disasm") return cmd_disasm(a);
        if (a.command == "profile") return cmd_profile(a);
        if (a.command == "cfg") return cmd_cfg(a);
        if (a.command == "coverage") return cmd_coverage(a);
        if (a.command == "suspects") return cmd_suspects(a);
        if (a.command == "lift") return cmd_lift(a);
        if (a.command == "sdk") return cmd_sdk(a);
        return usage();
    } catch (const Failure& f) {
        std::println(stderr, "qilin: {}", f.message);
        return 1;
    } catch (const std::exception& e) {
        std::println(stderr, "qilin: internal error: {}", e.what());
        return 1;
    }
}
