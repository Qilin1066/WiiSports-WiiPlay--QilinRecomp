// Wii Sports (Europe, Australia), disc RSPP01 revision 1: the description the
// shared runtime reads (game.hpp). The same program as the USA revision 1
// (RSPE01.cpp) with a European front end: its code is the USA build's, moved
// (the SDK 0x100 bytes on, the RP engine and the game 0x1C4 to 0x1CC; small
// data and BSS 0x1A580), with a few functions of its own (PAL video, the
// language choice). Each address was found from the USA build's by the code's
// shape: the functions aligned by size and masked code
// (tools/analysis/identify_libraries.py --game sports_eur), and each object read
// by the same instruction of the counterpart function as in the USA build.
#include "game.hpp"

namespace rp::games {

namespace {

// English, German, French, Spanish, Italian: the disc's files/EN, GE, FR, SP and IT (no Dutch).
constexpr uint8_t kLanguages[] = {1, 2, 3, 4, 5};

// Pictures between frames: the USA build's sites (RSPE01.cpp) where this build's code is the USA
// build's at a known distance, as its plan's ranges show them (data/RSPP01/plan.tsv against
// data/RSPE01/plan.tsv): NW4R where it was (800076E0 to 800838A8 in both: g3d's LoadResShpPrimitive,
// ef's strategies), RFL 0x100 on (80167C2C to 801775DC, the same size), the RP engine's range that
// holds RPUtlShadowDrawer 0x1CC on (801A860C to 801CCD3C), and BSS 0x1A580 on (as the engine's
// objects and KPAD's channels above). EGG (its range 0x108 longer here) and the game's own code
// (Tennis) moved by amounts not known site by site: left by call site. The runtime checks each site
// against main.dol as the loader first runs and leaves out, with a line in the log, any that isn't a
// call of GXLoadPosMtxImm.
constexpr uint32_t kG3dCameras = 0x8040A120u, kShadowCamera = 0x804BED80u;  // the USA build's 803EFBA0, 804A4800
constexpr MatrixSite kMatrixSites[] = {
    g3d_site(0x80066984u, kG3dCameras),
    g3d_site(0x800669C8u, kG3dCameras),  // (its GXLoadPosMtxIndx)
    g3d_site(0x8016D77Cu, kG3dCameras),
    g3d_site(0x8016DC68u, kG3dCameras),
    {.lr = 0x801BFBD0u, .reg = 31, .view = MatrixSite::View::k3x4At, .view_at = kShadowCamera},
    ef_site(0x80025974u, 25, 26),
    ef_site(0x80027738u, 26, 27),
    ef_site(0x80027D30u, 25, 26),
    ef_site(0x800281ECu, 30, 31),
    ef_site(0x8002A440u, 27, 28),
    ef_site(0x8002E7F8u, 26, 27),
};

constexpr Program kPrograms[] = {
    {
        .name = "main",
        .dol = "sys/main.dol",
        .sha256 = "8c07719eda7765dafbd04c0a289b46e01eb89ca1abf0b7b88ee611ebfc9fc15b",
        .sha1 = "0328a87d999995f95592f91c8d948d9995bb06bd",
        // entry 80006124; text1 800076E0 + 3,464,064 B; BSS 803E5480 + 1,030,940 B
        // From __start (80006124), __init_registers (80006290) and __init_data (80006320), as qilin lift finds them.
        .boot = {.stack_top = 0x804F0FA0u, .sda_base = 0x804DF900u, .sda2_base = 0x804E1FA0u,
                 .rom_copy_info = 0x80006420u, .bss_init_info = 0x800064B0u, .init_user = 0x800F7050u,
                 .main = 0x801840A8u, .exit = 0x800F70B8u, .db_init = 0x80138B18u, .os_init = 0x800EC918u},
        .gx_load_pos_mtx_imm = 0x800E337Cu,  // GXLoadPosMtxImm (the USA build's 800E327C)
        .matrix_sites = kMatrixSites,
        .gx_load_pos_mtx_indx = 0x800E33CCu,  // GXLoadPosMtxIndx (the USA build's 800E32CC)
        // The USA build's 804BF4D8, 804BF4F8, 804BF708, 804BF900 (each read by 15 to 88 instructions there; every
        // counterpart reads the one below) and inside_kpads (8040E158; KPAD's code, and so its layout, is the same).
        .engine = {.scene_manager = 0x804D9A58u, .queued_scene = 0x804D9A78u, .sport_choice = 0x804D9C88u,
                   .golf_manager = 0x804D9E80u, .home_menu = 0x804D9B28u},  // (and the USA build's 804BF5A8)
        .kpad = {.base = 0x804286D8u, .stride = 1316, .height = 188},
    },
};

}  // namespace

const Game wii_sports_eur = {
    .id = "RSPP01",
    .revision = 1,
    .exe = "wiisports",
    .title = "Wii Sports",
    .region = "Europe",
    .plan = "data/RSPP01/plan.tsv",
    .sdk = Sdk::rvl_2007,
    .family = Family::wii_sports,
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace rp::games
