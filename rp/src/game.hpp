// Which game this program is: everything that differs between Wii Sports, Wii
// Play and Wii Sports Resort, as data the shared runtime reads. The runtime
// (rp/src) is compiled once; each game's description is in rp/games/<id>.cpp,
// and each executable picks its own with one small file compiled for it
// (rp/games/select.cpp, -DRP_GAME=<name>), as CMake's rp_game() does.
//
// An address of 0 is one not known yet: what needs it says so and stops, or
// leaves its feature off (pictures between frames without matrix sites, the
// speaker check without the encoder).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>
#include <span>

#include "qilin/rt/system.hpp"

namespace wiiplay {

// The Revolution SDK a game links. Wii Sports and Wii Play link the same
// builds (OS Apr 2007, GX Nov 2006, WPAD May 2007, ...); Wii Sports Resort
// links 2009's. Where a replaced SDK function's guest structures differ
// between the two, the replacement branches on game().sdk.
enum class Sdk : uint8_t {
    rvl_2007,  // Wii Sports, Wii Play
    rvl_2009,  // Wii Sports Resort
};

// What __start does and the OS globals the runtime sets, in one lifted program
// (boot.cpp, os.cpp). Found by reading the program's code: __init_registers
// gives the stack top and the two small-data bases, __init_data the copy and
// zero tables.
struct BootAddresses {
    uint32_t stack_top = 0;      // _stack_addr (r1)
    uint32_t sda_base = 0;       // _SDA_BASE_ (r13)
    uint32_t sda2_base = 0;      // _SDA2_BASE_ (r2)
    uint32_t rom_copy_info = 0;  // __rom_copy_info: {rom, address, size}, size 0 ends
    uint32_t bss_init_info = 0;  // __bss_init_info: {address, size}, size 0 ends
    uint32_t init_user = 0;      // __init_user: the static constructors
    uint32_t main = 0;           // main(argc, argv)
    uint32_t exit = 0;           // exit(status)
    uint32_t db_init = 0;        // DBInit
    uint32_t os_init = 0;        // OSInit
    // OSArena's globals (small data): __OSArenaLo/Hi and the MEM2 pair.
    uint32_t arena_lo_mem1 = 0, arena_hi_mem1 = 0, arena_lo_mem2 = 0, arena_hi_mem2 = 0;
    bool known() const { return stack_top && sda_base && sda2_base && rom_copy_info && bss_init_info && init_user && main && exit; }
};

// A call site of GXLoadPosMtxImm whose loads the recorder tags for pictures
// between frames (mtxtag.cpp, interp.hpp): by its return address, which thing
// each load is and where the camera's view is.
struct MatrixSite {
    enum class View : uint8_t {
        k4x4At,         // a 4x4 with rows as vectors at view_at (an engine's current camera), transposed to GX's 3x4
        k3x4At,         // GX's 3x4 at view_at
        kCallerStack,   // GX's 3x4 at the caller's r1 + view_at
    };
    uint32_t lr;         // the return address
    uint8_t reg = 0;     // the register that tells which thing (0: none; loads pair by their order)
    int16_t field = -1;  // the thing is the word at that register plus this (-1: the register itself)
    View view = View::k4x4At;
    uint32_t view_at = 0;
};

// One lifted program. main.dol is every game's first; Wii Sports Resort hands
// over to a second (files/sys/mpls_movie/player.dol and its RELs, the
// MotionPlus introduction movie), described here but not built yet: a program
// past the first needs its lifted code in a namespace of its own and a
// hand-over in the runtime.
struct Program {
    const char* name;    // "main", "mpls_movie"
    const char* dol;     // on the extracted disc: "sys/main.dol"
    const char* sha256;  // the supported build's, lower-case hex
    bool built = true;   // lifted and linked into the executable
    BootAddresses boot{};
    // Replacements particular to this program (widescreen and other
    // enhancements, fixes), beside the shared SDK ones: for rt::provide.
    std::span<const qilin::rt::Provided> hooks{};
    // Pictures between frames: GXLoadPosMtxImm's address and the call sites
    // tagged. Without the address or any site, they aren't offered.
    uint32_t gx_load_pos_mtx_imm = 0;
    std::span<const MatrixSite> matrix_sites{};
    // The SDK's WENC encoder (state, flag, samples, count, out), for
    // --check-speaker.
    uint32_t wenc_get_encode_data = 0;
};

struct Game {
    const char* id;        // the disc's game ID: "RHAE01"
    uint8_t revision;      // the disc's revision
    const char* exe;       // "wiiplay": the executable, <exe>.ini, <exe>.log, the data folder qilin/<exe>
    const char* title;     // "Wii Play": the window, the menu, messages
    const char* region;    // "USA"
    const char* plan;      // the library plan, from the source tree: "data/RHAE01/plan.tsv"
    Sdk sdk;
    std::span<const uint8_t> languages;  // SC language codes the disc has (SCGetLanguage: 1 English, 3 French, 4 Spanish, ...)
    std::span<const Program> programs;   // [0]: main.dol
    const Program& main_program() const { return programs[0]; }
};

// This program's game (rp/games/select.cpp, compiled into each executable).
const Game& game();

// Every game's description (rp/games/<id>.cpp).
namespace games {
extern const Game wii_sports;          // RSPE01
extern const Game wii_play;            // RHAE01
extern const Game wii_sports_resort;   // RZTE01
}  // namespace games

}  // namespace wiiplay
