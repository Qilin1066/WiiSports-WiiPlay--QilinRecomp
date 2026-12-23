// Wii Sports Resort (USA), disc RZTE01 revision 1: the description the shared
// runtime reads (game.hpp). Addresses are found by reading the game's own
// code; docs/runtime.md says how and where to add them.
#include "game.hpp"

namespace rp::games {

namespace {

constexpr uint8_t kLanguages[] = {1, 3, 4};  // English, French, Spanish

constexpr Program kPrograms[] = {
    {
        .name = "main",
        .dol = "sys/main.dol",
        .sha256 = "95d273a31ebe1ef50fd1a1b847f75082525db970195126305dc967c119d8890e",
        // entry 80006310; text1 800071C0 + 6,606,304 B; BSS 806F3E00 + 928,632 B
        // From __start (80006310), __init_registers (80006480) and __init_data (80006510).
        .boot = {.stack_top = 0x807E6978u, .sda_base = 0x806F8120u, .sda2_base = 0x806FE080u,
                 .rom_copy_info = 0x80006624u, .bss_init_info = 0x800066B4u, .init_user = 0x800523F0u,
                 .main = 0x8022E3A8u, .exit = 0x80052460u, .db_init = 0x800999A0u, .os_init = 0x80044460u},
        .camera_set_perspective = 0x80188E60u,
        .gx_load_pos_mtx_imm = 0x80039AE0u,  // GXLoadPosMtxImm
        // RPSysSceneMgr's instance (small data, r13 - 0x3488: the scene table's lookup at 0x8022EB78 reads its
        // current scene's ID at +0x18, as Wii Sports' does) and KPAD's channels (read in its code).
        .engine = {.scene_manager = 0x806F4C98u},
        .kpad = {.base = 0x8076A018u, .stride = 1640, .height = 296},
    },
    {
        // The MotionPlus introduction movie: a program of its own, with its
        // RELs and HomeButton2 data beside it, that the game hands over to.
        .name = "mpls_movie",
        .dol = "files/sys/mpls_movie/player.dol",
        .sha256 = "",
        .built = false,
    },
};

}  // namespace

const Game wii_sports_resort = {
    .id = "RZTE01",
    .revision = 1,
    .exe = "wiisportsresort",
    .title = "Wii Sports Resort",
    .region = "USA",
    .plan = "data/RZTE01/plan.tsv",
    .sdk = Sdk::rvl_2009,
    .family = Family::wii_sports_resort,
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace rp::games
