// Wii Sports (USA), disc RSPE01 revision 0: described from the ogws
// decompilation's map of it (third_party/ogws/RSPE01_00, CC0), with no disc
// here to try it on, so taken as `described` (game.hpp's Standing): chosen by
// its main.dol's SHA-1 (the map's build.sha1) or the disc's ID and revision,
// and what `qilin lift` finds by shape is checked against it.
//
// Each value says where it comes from. What the map doesn't give is 0 here
// and comes from the lift (lifted_build.hpp): the stack and small-data bases
// (__init_registers' code), and every SDK address (sdk_symbols.inc has
// revision 1's; the lift finds revision 0's by their shape and checks the
// ones the map names, recomp/src/sdk_fingerprints.inc). The objects the
// controls read that revision 1's map leaves unnamed (the sport chosen, Golf's
// club) aren't known in this build: those features are off.
#include "game.hpp"

namespace rp::games {

namespace {

constexpr uint8_t kLanguages[] = {1, 3, 4};  // English, French, Spanish: revision 1's (the same USA release)

constexpr Program kPrograms[] = {
    {
        .name = "main",
        .dol = "sys/main.dol",
        .sha256 = "",                                         // not known: no disc here
        .sha1 = "affe3e260e4ebf99f13ef291c9504de1bd0bb7ec",  // ogws config/RSPE01_00/build.sha1
        .boot = {.rom_copy_info = 0x80006420u,  // ogws symbols.txt: _rom_copy_info
                 .bss_init_info = 0x800064B0u,  // ogws: _bss_init_info
                 .init_user = 0x800D0AA0u,      // ogws: __init_user
                 .main = 0x80156448u,           // ogws: main
                 .exit = 0x800D0B08u,           // ogws: exit
                 .db_init = 0x80111FF8u,        // ogws: DBInit
                 .os_init = 0x800C6454u},       // ogws: OSInit
        .gx_load_pos_mtx_imm = 0x800BCBC0u,     // ogws: GXLoadPosMtxImm
        .engine = {.scene_manager = 0x804DFA50u,   // ogws: spInstance__13RPSysSceneMgr
                   .queued_scene = 0x804DFA70u,    // ogws: spInstance__16RPSysQueuedScene
                   .home_menu = 0x804DFB20u},      // ogws: lbl_804DFB20, revision 1's 804BF5A8 by its neighbours
    },
};

}  // namespace

const Game wii_sports_rev0 = {
    .id = "RSPE01",
    .revision = 0,
    .exe = "wiisports",
    .title = "Wii Sports",
    .region = "USA",
    .plan = "data/RSPE01/plan.tsv",  // revision 1's: this build needs its own before it can be lifted
    .sdk = Sdk::rvl_2007,
    .family = Family::wii_sports,
    .standing = Standing::described,
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace rp::games
