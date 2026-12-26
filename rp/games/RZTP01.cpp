// Wii Sports Resort (Europe), disc RZTP01 revision 1: the description the shared
// runtime reads (game.hpp). The same program as the USA revision 1 (RZTE01.cpp)
// with a few functions more: nothing moves up to 801A8A90, which has the whole
// SDK, NW4R and the Miis; the code after it is 0x1F0, 0x278 and, from
// RPSysSceneMgr's neighbours to the end, 0x320 bytes on; small data is 0x6A0 on
// and BSS 0x700. Each address below was read off the instruction that uses it, the
// counterpart of the USA build's; what each is, RZTE01.cpp says.
#include "game.hpp"

namespace rp::games {

namespace {

// English, German, French, Spanish, Italian: the disc's files/EN, GE, FR, SP and IT (no Dutch).
constexpr uint8_t kLanguages[] = {1, 2, 3, 4, 5};

constexpr uint32_t kG3dCameras = 0x807C51F4u, kCamera = 0x807CF5F8u, kDrawGxCamera = 0x807CD080u;
constexpr uint32_t kSceneCamera = 0x807CF5C0u, kArrayCamera = 0x807D2030u;
constexpr MatrixSite camera_site(uint32_t lr, uint32_t camera, uint8_t reg = 0) {
    return {.lr = lr, .reg = reg, .view = MatrixSite::View::k3x4At, .view_at = camera};
}
constexpr MatrixSite kMatrixSites[] = {
    // (Before LoadResShpPrimitive's own site: the first that matches is taken.)
    g3d_site_from(0x80181F54u, 96, 0x802AAB0Cu, kCamera),
    g3d_site_from(0x80181F54u, 96, 0x802AAC10u, kCamera),
    g3d_site_from(0x80181F54u, 96, 0x802AAD40u, kCamera),
    g3d_site(0x80181F54u, kG3dCameras),
    g3d_site(0x80181F98u, kG3dCameras),  // (its GXLoadPosMtxIndx: skinned shapes, from the view matrix array)
    g3d_site(0x80102FB4u, kG3dCameras),
    g3d_site(0x801034A0u, kG3dCameras),
    camera_site(0x80285958u, kCamera, 28),
    camera_site(0x80347D08u, kCamera, 22),
    camera_site(0x803B86D0u, kCamera),
    camera_site(0x8045F484u, kCamera),
    camera_site(0x8046AC10u, kCamera),
    camera_site(0x805B0B80u, kCamera),
    camera_site(0x80644998u, kCamera),
    drawgx_site(0x801A6C50u, kDrawGxCamera, 36),
    drawgx_site(0x801A6E3Cu, kDrawGxCamera, 36),
    drawgx_site(0x801A8A10u, kDrawGxCamera, 84),
    camera_site(0x801A68C0u, kDrawGxCamera),
    camera_site(0x801A8A90u, kDrawGxCamera),
    camera_site(0x801E25ACu, kDrawGxCamera),
    camera_site(0x803737B0u, kDrawGxCamera),
    camera_site(0x80373920u, kDrawGxCamera),
    camera_site(0x80373A08u, kDrawGxCamera),
    camera_site(0x80441F3Cu, kDrawGxCamera),
    camera_site(0x80567414u, kDrawGxCamera),
    camera_site(0x8055F85Cu, kDrawGxCamera),
    camera_site(0x8055FFA8u, kDrawGxCamera),
    camera_site(0x80254C60u, kSceneCamera),
    camera_site(0x802AA228u, kArrayCamera),
    camera_site(0x802AAD88u, kArrayCamera),
    camera_site(0x802AF060u, kArrayCamera),
    camera_site(0x8034AC74u, kArrayCamera),
    camera_site(0x804389D0u, kArrayCamera),
    ef_site(0x801300A0u, 21, 22),
    ef_site(0x8013014Cu, 21, 22),
    ef_site(0x8013217Cu, 25, 26),
    ef_site(0x80132A0Cu, 21, 22),
};

constexpr Program kPrograms[] = {
    {
        .name = "main",
        .dol = "sys/main.dol",
        .sha256 = "855e4ffe4f8d69d172c44b05ec3a4ddb89645bebfadca41c98effab69111d448",
        // entry 80006310; text1 800071C0 + 6,607,104 B; BSS 806F44A0 + 928,728 B
        // From __start (80006310), __init_registers (80006480) and __init_data (80006510).
        .boot = {.stack_top = 0x807E7078u, .sda_base = 0x806F87C0u, .sda2_base = 0x806FE720u,
                 .rom_copy_info = 0x80006624u, .bss_init_info = 0x800066B4u, .init_user = 0x800523F0u,
                 .main = 0x8022E620u, .exit = 0x80052460u, .db_init = 0x800999A0u, .os_init = 0x80044460u},
        .camera_set_perspective = 0x80188E60u,
        .gx_load_pos_mtx_imm = 0x80039AE0u,  // GXLoadPosMtxImm
        .matrix_sites = kMatrixSites,
        .gx_load_pos_mtx_indx = 0x80039B30u,  // GXLoadPosMtxIndx
        // The scene manager is read by the scene table's lookup (0x8022EDF0, its scene's ID at +0x18), the sport
        // chosen at 0x802C3BB4 (+0x14), the HOME Button Menu's manager made at 0x8024399C (+0x4E set at
        // 0x802434E8, cleared at 0x80243394); KPAD's channels at 0x800C8814.
        .engine = {.scene_manager = 0x806F5338u, .home_menu = 0x806F53F8u, .home_open_at = 0x4E, .home_drawn_at = 0x4E,
                   .chosen_sport = 0x806F5538u},
        .kpad = {.base = 0x8076A718u, .stride = 1640, .height = 296},
    },
    {
        // The MotionPlus introduction movie, as on the USA disc.
        .name = "mpls_movie",
        .dol = "files/sys/mpls_movie/player.dol",
        .sha256 = "",
        .built = false,
    },
};

}  // namespace

const Game wii_sports_resort_eur = {
    .id = "RZTP01",
    .revision = 1,
    .exe = "wiisportsresort",
    .title = "Wii Sports Resort",
    .region = "Europe",
    .plan = "data/RZTP01/plan.tsv",
    .sdk = Sdk::rvl_2009,
    .family = Family::wii_sports_resort,
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace rp::games
