// Booting the game: main.dol into MEM1, the boot information the disc loader
// leaves in low memory, then what __start does, natively (the plan replaces
// the start-up code: docs/code-analysis.md). Which game, and where its
// start-up code is, come from its description (game.hpp).
#include "qilin/rt/report.hpp"
#include "boot.hpp"

#include <cstdio>
#include <string>
#include <system_error>
#include <vector>

#include "dol.hpp"
#include "game.hpp"
#include "os.hpp"
#include "sc.hpp"
#include "threads.hpp"
#include "qilin/disc_assets.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/system.hpp"

namespace rp {
namespace rt = qilin::rt;

namespace {

std::vector<uint8_t> read_file(const std::filesystem::path& p) {
    std::vector<uint8_t> out;
    if (FILE* f = rt::open_file(p, "rb")) {
        uint8_t buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.insert(out.end(), buf, buf + n);
        const bool failed = std::ferror(f) != 0;
        std::fclose(f);
        if (failed) rt::fatal(nullptr, "cannot read all of %s (a disk or drive error?)", qilin::utf8_path(p).c_str());
    } else {
        rt::fatal(nullptr, "cannot read %s", qilin::utf8_path(p).c_str());
    }
    return out;
}

// Low memory as the Wii's boot program, IOS53 and the disc's apploader leave
// it for a retail console. The values are Dolphin's (Boot_BS2Emu.cpp,
// IOS/VersionInfo.cpp: hardware observations, GPL-2.0-or-later; facts only,
// docs/prior-art.md). The OS replacements own the OS's own state, so these
// matter for code that reads them directly: lifted code reads only the bus
// clock (docs/runtime-analysis.md).
void write_boot_info(std::span<const uint8_t> disc_header) {
    std::memcpy(rt::guest_ptr(0x80000000u), disc_header.data(), 0x20);  // disc ID, version, magic
    rt::poke32(0x80000020u, 0x0D15EA5Eu);  // boot magic
    rt::poke32(0x80000024u, 1);
    rt::poke32(0x80000028u, 0x01800000u);  // MEM1 size
    rt::poke32(0x8000002Cu, 0x00000023u);  // console type: retail Wii (RVL retail 3)
    rt::poke32(0x80000030u, 0);            // arena low: none, so OSInit uses the linker's
    rt::poke32(0x80000034u, 0x817FEC60u);  // arena high
    rt::poke32(0x800000ECu, 0x81800000u);  // debug monitor: none (top of MEM1)
    rt::poke32(0x800000F0u, 0x01800000u);  // simulated memory size
    rt::poke32(0x800000F4u, 0);            // BI2: none (no debugger, no arguments)
    rt::poke32(0x800000F8u, 0x0E7BE2C0u);  // bus clock, 243 MHz
    rt::poke32(0x800000FCu, 0x2B73A840u);  // CPU clock, 729 MHz
    rt::poke32(0x800000CCu, eu_rgb60() ? 5 : pal50() ? 1 : 0);  // video: NTSC, or EuRGB60 or PAL on a European disc (the IPL's VI set-up; sc.hpp)
    rt::poke32(0x800030D8u, 0xFFFFFFFFu);
    rt::poke16(0x800030E0u, 0);            // PADInit
    rt::poke16(0x800030E6u, 0x8201);
    rt::poke32(0x80003100u, 0x01800000u);  // MEM1 physical and simulated size, end, arena
    rt::poke32(0x80003104u, 0x01800000u);
    rt::poke32(0x80003108u, 0x81800000u);
    rt::poke32(0x8000310Cu, 0);
    rt::poke32(0x80003110u, 0x81800000u);
    rt::poke32(0x80003118u, 0x04000000u);  // MEM2, as IOS53 leaves it
    rt::poke32(0x8000311Cu, 0x04000000u);
    rt::poke32(0x80003120u, 0x93600000u);
    rt::poke32(0x80003124u, 0x90000800u);  // MEM2 arena
    rt::poke32(0x80003128u, 0x935E0000u);
    rt::poke32(0x80003130u, 0x935E0000u);  // IPC buffer
    rt::poke32(0x80003134u, 0x93600000u);
    rt::poke32(0x80003138u, 0x00000011u);  // Hollywood revision
    rt::poke32(0x80003140u, 0x0035161Fu);  // IOS53 version
    rt::poke32(0x80003144u, 0x00030110u);
    rt::poke32(0x80003148u, 0x93600000u);  // IOS's reserved MEM2
    rt::poke32(0x8000314Cu, 0x93620000u);
    rt::poke32(0x80003158u, 0x0000FF01u);  // RAM vendor
    rt::poke8(0x8000315Cu, 0x80);          // boot flag
    rt::poke16(0x8000315Eu, 0x0113);       // boot program version
    std::memcpy(rt::guest_ptr(0x80003180u), disc_header.data(), 4);  // game ID, kept for the OS's check
    rt::poke32(0x80003184u, 0x80000000u);
}

// The extracted disc the game was started with: the folder holding sys and files, or the one Dolphin's
// Extract Entire Disc makes around it (DATA/sys/main.dol inside), as the launcher and the iPad app take.
// Not one: a message that says what is wrong and what to do, rather than a file's name and "not a
// regular DOL file" (a shortcut whose disc was moved, or is on a drive that isn't plugged in).
std::filesystem::path disc_folder(const std::filesystem::path& given) {
    namespace fs = std::filesystem;
    const Game& g = game();
    std::error_code ec;
    const auto file = [&](const fs::path& p) { return fs::is_regular_file(p, ec); };
    if (!fs::is_directory(given, ec))
        rt::fatal(nullptr, "%s's disc folder %s isn't there: it was moved, renamed or deleted, or it is on a drive that isn't "
                           "connected. Connect the drive, or choose the disc's folder again (the launcher's Choose your disc).",
                  g.title, qilin::utf8_path(given).c_str());
    fs::path folder = given;
    if (!file(folder / "sys" / "main.dol")) {
        folder /= "DATA";
        if (!file(folder / "sys" / "main.dol"))
            rt::fatal(nullptr, "%s isn't an extracted disc: it has no sys/main.dol. Choose the folder Dolphin's Extract Entire Disc "
                               "made from your %s disc (%s), the one holding sys and files.",
                      qilin::utf8_path(given).c_str(), g.title, g.id);
    }
    std::string missing;
    const auto lacks = [&](const char* part) {
        if (!missing.empty()) missing += ", ";
        missing += part;
    };
    for (const char* part : {"sys/boot.bin", "sys/fst.bin"})
        if (!file(folder / part)) lacks(part);
    if (!fs::is_directory(qilin::disc_assets(folder), ec)) lacks("files");
    if (!missing.empty())
        rt::fatal(nullptr, "%s has the game's main.dol but not the rest of the disc (no %s): extract the whole disc again "
                           "(Dolphin: Extract Entire Disc) and choose that folder.",
                  qilin::utf8_path(folder).c_str(), missing.c_str());
    return folder;
}

}  // namespace

void load_game(const std::filesystem::path& given) {
    const Game& g = game();
    const Program& program = g.main_program();
    const std::filesystem::path folder = disc_folder(given);
    if (folder != given) rt::log("disc: %s (the partition folder inside the one given)", qilin::utf8_path(folder).c_str());
    set_game_folder(folder);
    const auto dol_path = folder / program.dol;
    auto dol = qilin::Dol::load(dol_path);
    if (!dol) rt::fatal(nullptr, "%s: %s", qilin::utf8_path(dol_path).c_str(), dol.error().c_str());
    // The build is the one the program was lifted from (game.hpp's choose_game): its main.dol, byte for byte.
    if (!game_problem().empty())
        rt::fatal(nullptr, "%s (%s, %s revision %u): %.*s", g.title, g.region, g.id, unsigned(g.revision), int(game_problem().size()),
                  game_problem().data());
    if (dol->sha256 != program.sha256)
        rt::fatal(nullptr, "%s isn't the build this program was made from (%s, %s, %s revision %u): SHA-256 %s. Build the game again "
                           "from this disc.",
                  qilin::utf8_path(dol_path).c_str(), g.title, g.region, g.id, unsigned(g.revision), dol->sha256.c_str());
    if (g.standing != Standing::supported)
        rt::log("disc: %s (%s, %s revision %u) is %s: not tried with this port, its addresses found by their shape when it was "
                "built. Anything that goes wrong may be this build's own.",
                g.title, g.region, g.id, unsigned(g.revision),
                g.standing == Standing::described ? "a build described from a decompilation's map" : "a build taken unchecked");
    // The image covers every section and the BSS; bytes outside the sections are zero.
    std::memcpy(rt::guest_ptr(dol->base()), dol->image().data(), dol->image().size());

    const std::vector<uint8_t> boot = read_file(folder / "sys" / "boot.bin");
    if (boot.size() < 0x20 || std::memcmp(boot.data(), g.id, 6) != 0)
        rt::fatal(nullptr, "%s isn't %s's disc header (%s)", qilin::utf8_path(folder / "sys" / "boot.bin").c_str(), g.title, g.id);
    if (boot[7] != g.revision)
        rt::log("disc: partition revision %u has the same main.dol as this build", unsigned(boot[7]));
    write_boot_info(std::span(boot).first(0x20));
}

[[noreturn]] void start_game() {
    const BootAddresses& b = game().main_program().boot;
    if (!b.known() || !b.db_init || !b.os_init)
        rt::fatal(nullptr, "%s: the start-up addresses of main.dol aren't in the game's description yet (rp/games/%s.cpp, BootAddresses)",
                  game().title, game().id);
    rt::Cpu c = rt::new_cpu();
    rt::set_thread_cpu(&c);  // for a crash report's call stack
    init_threads(c);
    // __init_registers: the stack and the two small-data bases.
    c.r[1] = b.stack_top;
    c.r[2] = b.sda2_base;
    c.r[13] = b.sda_base;
    // __init_hardware (FP on, paired singles on, FPRs and caches cleared) has
    // nothing left to do: the Cpu starts zeroed, with both on.
    // The outermost frame: a back chain and LR of -1 end the stack.
    c.r[1] -= 8;
    rt::poke32(c.r[1], 0xFFFFFFFFu);
    rt::poke32(c.r[1] + 4, 0xFFFFFFFFu);
    // __init_data: copy each ROM section to its address (none moves in a DOL),
    // zero each BSS range.
    for (uint32_t e = b.rom_copy_info;; e += 12) {
        const uint32_t size = rt::peek32(e + 8);
        if (size == 0) break;
        const uint32_t rom = rt::peek32(e), to = rt::peek32(e + 4);
        if (rom != to) std::memmove(rt::guest_ptr(to), rt::guest_ptr(rom), size);
    }
    for (uint32_t e = b.bss_init_info;; e += 8) {
        const uint32_t size = rt::peek32(e + 4);
        if (size == 0) break;
        std::memset(rt::guest_ptr(rt::peek32(e)), 0, size);
    }
    rt::poke32(0x80000044u, 0);  // the debugger's exception mask
    // DBInit, OSInit: native (os.cpp). No debugger, so no MetroTRK.
    rt::call(c, b.db_init);
    rt::call(c, b.os_init);
    // __check_pad3 resets when the buttons that ask for it are held at boot: none are.
    rt::call(c, b.init_user);  // static constructors
    c.r[3] = 0;                // argc
    c.r[4] = 0;                // argv
    rt::call(c, b.main);
    rt::call(c, b.exit);  // exit(main's result)
    rt::fatal(&c, "exit returned");
}

}  // namespace rp
