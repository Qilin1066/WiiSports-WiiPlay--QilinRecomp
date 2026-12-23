// Wii Sports Resort (USA), disc RZTE01 revision 1: the description the shared
// runtime reads (game.hpp). Addresses are found by reading the game's own
// code; docs/runtime.md says how and where to add them.
#include "game.hpp"

namespace rp::games {

namespace {

constexpr uint8_t kLanguages[] = {1, 3, 4};  // English, French, Spanish

// Pictures between frames (game.hpp's g3d_site), read in its code (no map): G3DState's cameras at
// 807C4AF4 (its GetCameraMtxPtr at 801826D0; SetCameraProjMtx at 80182620, which the ScnRoot's
// SetGlbSettings at 8018DE50 calls for each camera, the current one's number kept), nw4r g3d's
// shapes (LoadResShpPrimitive at 80181E60, its load at 80181F50) and the Miis' heads
// (RFLDrawOpaCore's load at 80102FB0, RFLDrawXluCore's at 8010349C; RFLSetMtx is handed the
// ScnObj's view matrix, as in Wii Sports).
//
// The game's own drawing, beside g3d's (each load's matrix read back to where it is made):
// - Its camera, the view matrix at 807CEEF8 (+8 of the object at 807CEEF0, which the sports'
//   code hands to the models' CalcView and reads each object's depth from): game code multiplies
//   it by an object's matrix with PSMTXConcat (8003E7A0) and loads that (80285634, the object in
//   r28; 803479E4, in r22; 803B83AC, 8045F160, 8046A8EC), or loads it itself and draws in the
//   world (805B085C, 80644674). The shapes the function at 802AA51C draws through
//   LoadResShpPrimitive (802AA7E8, 802AA8EC, 802AAA1C: instances of one shape, each the camera
//   times its place and size, on its stack) are under it, not G3DState's camera (that function
//   draws outside the ScnRoot); the other game callers of LoadResShpPrimitive (802AFB1C, the
//   functions at 8036EAAC and 8027DD0C) hand it no matrix: their models load from the arrays
//   they set (G3DState's SetViewPosNrmMtxArray, 80182150), indexed loads the decoder tags.
// - EGG::DrawGX's camera at 807CC980 (its PSMTXCopy targets copy each view's camera there, from
//   807CEEC0 at 802546A8 or 807D1930 at 8028C0F8): the helper at 801A6C14 (17 callers) and those
//   at 801A6838, 801A6E00 and 801E2380 load it and draw in the world; the one at 801A89D4 (51
//   callers, EGG's DrawDL here) and the one at 801A8A60 load it times the matrix they are handed.
//   The helpers called from many places are told apart by their callers. Game code loads it at
//   803733C0's three, 80441C18 and 805670F0, and concatenates it at 8055F52C and 8055FC78.
// - The two cameras copied there, loaded themselves by the code that draws under them: 807CEEC0
//   (8025493C) and 807D1930 (802A9F04, 802AAA64, 802AED3C, 8034A950, 804386AC).
// - nw4r ef's particles (game.hpp's ef_site; this build's ef copies the DrawInfo's view matrix to its
//   stack, moving it along its own depth for a depth offset, before the concatenation): the strategies
//   at 8012FD80 (two loads), 80131EA0 and 80132790, the DrawInfo and the ParticleManager kept in the
//   registers they are moved to from r4 and r5 at the start and never written again. (At 80132DC0,
//   801353F0 and 8013A290 those registers are reused, or read as something larger, on the way: left
//   by call site.)
constexpr uint32_t kG3dCameras = 0x807C4AF4u, kCamera = 0x807CEEF8u, kDrawGxCamera = 0x807CC980u;
constexpr uint32_t kSceneCamera = 0x807CEEC0u, kArrayCamera = 0x807D1930u;
constexpr MatrixSite camera_site(uint32_t lr, uint32_t camera, uint8_t reg = 0) {
    return {.lr = lr, .reg = reg, .view = MatrixSite::View::k3x4At, .view_at = camera};
}
constexpr MatrixSite kMatrixSites[] = {
    // (Before LoadResShpPrimitive's own site: the first that matches is taken.)
    g3d_site_from(0x80181F54u, 96, 0x802AA7ECu, kCamera),
    g3d_site_from(0x80181F54u, 96, 0x802AA8F0u, kCamera),
    g3d_site_from(0x80181F54u, 96, 0x802AAA20u, kCamera),
    g3d_site(0x80181F54u, kG3dCameras),
    g3d_site(0x80181F98u, kG3dCameras),  // (its GXLoadPosMtxIndx: skinned shapes, from the view matrix array)
    g3d_site(0x80102FB4u, kG3dCameras),
    g3d_site(0x801034A0u, kG3dCameras),
    camera_site(0x80285638u, kCamera, 28),
    camera_site(0x803479E8u, kCamera, 22),
    camera_site(0x803B83B0u, kCamera),
    camera_site(0x8045F164u, kCamera),
    camera_site(0x8046A8F0u, kCamera),
    camera_site(0x805B0860u, kCamera),
    camera_site(0x80644678u, kCamera),
    drawgx_site(0x801A6C50u, kDrawGxCamera, 36),
    drawgx_site(0x801A6E3Cu, kDrawGxCamera, 36),
    drawgx_site(0x801A8A10u, kDrawGxCamera, 84),
    camera_site(0x801A68C0u, kDrawGxCamera),
    camera_site(0x801A8A90u, kDrawGxCamera),
    camera_site(0x801E23BCu, kDrawGxCamera),
    camera_site(0x80373490u, kDrawGxCamera),
    camera_site(0x80373600u, kDrawGxCamera),
    camera_site(0x803736E8u, kDrawGxCamera),
    camera_site(0x80441C1Cu, kDrawGxCamera),
    camera_site(0x805670F4u, kDrawGxCamera),
    camera_site(0x8055F53Cu, kDrawGxCamera),
    camera_site(0x8055FC88u, kDrawGxCamera),
    camera_site(0x80254940u, kSceneCamera),
    camera_site(0x802A9F08u, kArrayCamera),
    camera_site(0x802AAA68u, kArrayCamera),
    camera_site(0x802AED40u, kArrayCamera),
    camera_site(0x8034A954u, kArrayCamera),
    camera_site(0x804386B0u, kArrayCamera),
    ef_site(0x801300A0u, 21, 22),
    ef_site(0x8013014Cu, 21, 22),
    ef_site(0x8013217Cu, 25, 26),
    ef_site(0x80132A0Cu, 21, 22),
};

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
        .matrix_sites = kMatrixSites,
        .gx_load_pos_mtx_indx = 0x80039B30u,  // GXLoadPosMtxIndx
        // RPSysSceneMgr's instance (small data, r13 - 0x3488: the scene table's lookup at 0x8022EB78 reads its
        // current scene's ID at +0x18, as Wii Sports' does) and KPAD's channels (read in its code). The sport
        // chosen: r13 - 0x3288's object, whose +0x14 the menu's mode pick sets (0x802C855C, from the sport and
        // mode table at 0x80673B20, through the setter at 0x8026A334) and which 0x802C389C hands to the
        // sport-to-scene lookup (0x8022EB2C).
        // The HOME Button Menu's manager: r13 - 0x33C8 (made at 0x8024367C); its +0x4E is set as the menu opens
        // (0x802431C8) and cleared once it has closed (0x80243074).
        .engine = {.scene_manager = 0x806F4C98u, .home_menu = 0x806F4D58u, .home_open_at = 0x4E, .home_drawn_at = 0x4E,
                   .chosen_sport = 0x806F4E98u},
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
