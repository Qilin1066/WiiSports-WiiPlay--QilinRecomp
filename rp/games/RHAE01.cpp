// Wii Play (USA), disc RHAE01 revision 1: the description the shared runtime
// reads (game.hpp). Addresses are found by reading the game's own code;
// docs/runtime.md says how and where to add them.
#include "game.hpp"

namespace rp::games {

namespace {

constexpr uint8_t kLanguages[] = {1, 3, 4};  // English, French, Spanish

constexpr Program kPrograms[] = {
    {
        .name = "main",
        .dol = "sys/main.dol",
        .sha256 = "ef8a9e3069168ac2f6f664ab5258a320dd4b748ff46d0f6142435801c1d49447",
        // entry 80006124; text1 80007800 + 3,024,064 B; BSS 8035F980 + 925,868 B
        // From __start (80006124), __init_registers (80006290) and __init_data (80006320).
        .boot = {.stack_top = 0x80451A30u, .sda_base = 0x80442AC0u, .sda2_base = 0x80444B00u,
                 .rom_copy_info = 0x80006420u, .bss_init_info = 0x800064B0u, .init_user = 0x800F6938u,
                 .main = 0x80183B1Cu, .exit = 0x800F69A0u, .db_init = 0x80138400u, .os_init = 0x800EC4A0u},
        .camera_set_perspective = 0x8006C8D8u,
        .gx_load_pos_mtx_imm = 0x800E3004u,  // GXLoadPosMtxImm
        // RPSysSceneMgr's instance and KPAD's channels (read in the game's code).
        .engine = {.scene_manager = 0x8043C468u},
        .kpad = {.base = 0x803A2BD8u, .stride = 1316, .height = 188},
    },
};

}  // namespace

const Game wii_play = {
    .id = "RHAE01",
    .revision = 1,
    .exe = "wiiplay",
    .title = "Wii Play",
    .region = "USA",
    .plan = "data/RHAE01/plan.tsv",
    .sdk = Sdk::rvl_2007,
    .family = Family::wii_play,
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace rp::games
