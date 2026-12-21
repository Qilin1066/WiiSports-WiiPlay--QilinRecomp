// Wii Sports (USA), disc RSPE01 revision 1: the description the shared runtime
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
        .sha256 = "dd68fe55d6c3d558ecb5a648457ca050dda9c1f6e403c02626017c729a575354",
        // entry 80006124; text1 800076E0 + 3,463,584 B; BSS 803CAF00 + 1,030,940 B
        // From __start (80006124), __init_registers (80006290) and __init_data (80006320).
        .boot = {.stack_top = 0x804D6A20u, .sda_base = 0x804C5380u, .sda2_base = 0x804C7A20u,
                 .rom_copy_info = 0x80006420u, .bss_init_info = 0x800064B0u, .init_user = 0x800F6F50u,
                 .main = 0x80183EE4u, .exit = 0x800F6FB8u, .db_init = 0x80138A18u, .os_init = 0x800EC818u},
        .camera_set_perspective = 0x8006CBBCu,
        .gx_load_pos_mtx_imm = 0x800E327Cu,  // GXLoadPosMtxImm
        // The ogws map's spInstance__13RPSysSceneMgr and spInstance__16RPSysQueuedScene, two
        // objects in .sbss its map leaves unnamed (read in the game's code), and inside_kpads.
        .engine = {.scene_manager = 0x804BF4D8u, .queued_scene = 0x804BF4F8u, .sport_choice = 0x804BF708u,
                   .golf_manager = 0x804BF900u},
        .kpad = {.base = 0x8040E158u, .stride = 1316, .height = 188},
    },
};

}  // namespace

const Game wii_sports = {
    .id = "RSPE01",
    .revision = 1,
    .exe = "wiisports",
    .title = "Wii Sports",
    .region = "USA",
    .plan = "data/RSPE01/plan.tsv",
    .sdk = Sdk::rvl_2007,
    .family = Family::wii_sports,
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace rp::games
