// Wii Sports (USA), disc RSPE01 revision 1: the description the shared runtime
// reads (game.hpp). Addresses are found by reading the game's own code;
// docs/runtime.md says how and where to add them.
#include "game.hpp"

namespace rp::games {

namespace {

constexpr uint8_t kLanguages[] = {1, 3, 4};  // English, French, Spanish

// Pictures between frames (game.hpp's g3d_site): G3DState's cameras (sCameraMtxState, 803EFBA0) for
// nw4r g3d's shapes (LoadResShpPrimitive's load at 80066980) and the Miis' heads (RFLDrawOpaCore's at
// 8016D678, RFLDrawXluCore's at 8016DB64: ScnRfl draws them inside the ScnRoot's DrawOpa and DrawXlu).
// The RP engine's own drawing under its current camera: RPGrpRenderer::Rendering copies each view's
// camera matrix (RPGrpCamera +0x144, the one it hands g3d) to 804A4508 before drawing it (its getter
// is 801BD5DC). Tennis concatenates that with an object's matrix on the stack and loads it (8023B360,
// 8023B4E4: no id, by their order); Baseball's blob shadows (RPUtlShadowDrawer::drawShadow, 801BFA00)
// concatenate sGlobalMtx (804A4800), which initMtx copies from it, with the drawer's own matrix,
// the drawer (r31) telling one shadow from another. Rendering copies the same camera on to EGG::DrawGX's
// s_cameraMtx (8040A8C0, game.hpp's drawgx_site): DrawLine (80087F70), DrawLineStrip (80088174) and
// BeginDrawPolygon (80087B00) load it, DrawDL (80089C80) a matrix its caller made from it (Bowling's,
// Tennis's, Boxing's and the sports' common code: PSMTXConcat of s_cameraMtx and a model's matrix).
// nw4r ef's particles (game.hpp's ef_site), from each strategy's InitColor call (the ParticleManager in
// r4, the DrawInfo in r6, from the function's own arguments): DrawDirectional (80025970), the Free
// (80027734), Line (80027D2C), Point (800281E8), Stripe (8002A43C) and SmoothStripe (8002E7F4) Draw.
constexpr uint32_t kG3dCameras = 0x803EFBA0u, kRpCamera = 0x804A4508u, kShadowCamera = 0x804A4800u;
constexpr uint32_t kDrawGxCamera = 0x8040A8C0u;
constexpr MatrixSite kMatrixSites[] = {
    g3d_site(0x80066984u, kG3dCameras),
    g3d_site(0x800669C8u, kG3dCameras),  // (its GXLoadPosMtxIndx: skinned shapes, from the view matrix array)
    g3d_site(0x8016D67Cu, kG3dCameras),
    g3d_site(0x8016DB68u, kG3dCameras),
    {.lr = 0x801BFA04u, .reg = 31, .view = MatrixSite::View::k3x4At, .view_at = kShadowCamera},
    {.lr = 0x8023B364u, .view = MatrixSite::View::k3x4At, .view_at = kRpCamera},
    {.lr = 0x8023B4E8u, .view = MatrixSite::View::k3x4At, .view_at = kRpCamera},
    drawgx_site(0x80087B04u, kDrawGxCamera, 84),
    drawgx_site(0x80087F74u, kDrawGxCamera, 36),
    drawgx_site(0x80088178u, kDrawGxCamera, 36),
    drawgx_site(0x80089C84u, kDrawGxCamera, 36),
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
        .sha256 = "dd68fe55d6c3d558ecb5a648457ca050dda9c1f6e403c02626017c729a575354",
        // entry 80006124; text1 800076E0 + 3,463,584 B; BSS 803CAF00 + 1,030,940 B
        // From __start (80006124), __init_registers (80006290) and __init_data (80006320).
        .boot = {.stack_top = 0x804D6A20u, .sda_base = 0x804C5380u, .sda2_base = 0x804C7A20u,
                 .rom_copy_info = 0x80006420u, .bss_init_info = 0x800064B0u, .init_user = 0x800F6F50u,
                 .main = 0x80183EE4u, .exit = 0x800F6FB8u, .db_init = 0x80138A18u, .os_init = 0x800EC818u},
        .camera_set_perspective = 0x8006CBBCu,
        .gx_load_pos_mtx_imm = 0x800E327Cu,  // GXLoadPosMtxImm
        .matrix_sites = kMatrixSites,
        .gx_load_pos_mtx_indx = 0x800E32CCu,  // GXLoadPosMtxIndx
        // The ogws map's spInstance__13RPSysSceneMgr and spInstance__16RPSysQueuedScene, two
        // objects in .sbss its map leaves unnamed (read in the game's code), and inside_kpads.
        .engine = {.scene_manager = 0x804BF4D8u, .queued_scene = 0x804BF4F8u, .sport_choice = 0x804BF708u,
                   .golf_manager = 0x804BF900u, .home_menu = 0x804BF5A8u},  // (the map's spInstance__16RPSysHomeMenuMgr)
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
