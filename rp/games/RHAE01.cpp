// Wii Play (USA), disc RHAE01 revision 1: the description the shared runtime
// reads (game.hpp). Addresses are found by reading the game's own code;
// docs/runtime.md says how and where to add them.
#include "game.hpp"

namespace rp::games {

namespace {

constexpr uint8_t kLanguages[] = {1, 3, 4};  // English, French, Spanish

// Pictures between frames (game.hpp's g3d_site), as Wii Sports': G3DState's cameras (80384620), nw4r
// g3d's shapes (LoadResShpPrimitive's load at 8006669C) and the Miis' heads (RFLDrawOpaCore's at
// 8016D2C0, RFLDrawXluCore's at 8016D7AC).
// EGG::DrawGX under its camera (s_cameraMtx, 8039F340, game.hpp's drawgx_site): DrawLine (80087AC4) and
// DrawLineStrip (80087CC8) load it; DrawDL (8008971C) a matrix its caller made from it: the games'
// own drawing (the minigames from 80227000 up concatenate s_cameraMtx with their objects' matrices).
// nw4r ef's particles (game.hpp's ef_site), the same strategies and registers as Wii Sports':
// DrawDirectional (80025AA8), the Free (8002786C), Line (80027E64), Point (80028320), Stripe
// (8002A574) and SmoothStripe (8002E92C) Draw.
constexpr uint32_t kG3dCameras = 0x80384620u, kDrawGxCamera = 0x8039F340u;
constexpr MatrixSite kMatrixSites[] = {
    g3d_site(0x800666A0u, kG3dCameras),
    g3d_site(0x800666E4u, kG3dCameras),  // (its GXLoadPosMtxIndx: skinned shapes, from the view matrix array)
    g3d_site(0x8016D2C4u, kG3dCameras),
    g3d_site(0x8016D7B0u, kG3dCameras),
    drawgx_site(0x80087AC8u, kDrawGxCamera, 36),
    drawgx_site(0x80087CCCu, kDrawGxCamera, 36),
    drawgx_site(0x80089720u, kDrawGxCamera, 36),
    ef_site(0x80025AACu, 25, 26),
    ef_site(0x80027870u, 26, 27),
    ef_site(0x80027E68u, 25, 26),
    ef_site(0x80028324u, 30, 31),
    ef_site(0x8002A578u, 27, 28),
    ef_site(0x8002E930u, 26, 27),
};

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
        .matrix_sites = kMatrixSites,
        .gx_load_pos_mtx_indx = 0x800E3054u,  // GXLoadPosMtxIndx
        // RPSysSceneMgr's instance and KPAD's channels (read in the game's code).
        .engine = {.scene_manager = 0x8043C468u,
                   // RPSysHomeMenuMgr::spInstance: read by the eleven functions that read Wii Sports' 804BF5A8.
                   .home_menu = 0x8043C538u},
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
