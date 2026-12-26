// Which game this program is: everything that differs between Wii Sports, Wii
// Play and Wii Sports Resort, as data the shared runtime reads. The runtime
// (rp/src) is compiled once; each game's description is in rp/games/<id>.cpp,
// and each executable picks its own with one small file compiled for it
// (rp/games/select.cpp, -DRP_GAME=<name>), as CMake's rp_game() does.
//
// An address of 0 is one not known yet: what needs it says so and stops, or
// leaves its feature off (pictures between frames without GXLoadPosMtxImm's
// address, the speaker check without the encoder).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qilin/rt/system.hpp"

namespace rp {

// The Revolution SDK a game links. Wii Sports and Wii Play link the same
// builds (OS Apr 2007, GX Nov 2006, WPAD May 2007, ...); Wii Sports Resort
// links 2009's. Where a replaced SDK function's guest structures differ
// between the two, the replacement branches on game().sdk.
enum class Sdk : uint8_t {
    rvl_2007,  // Wii Sports, Wii Play
    rvl_2009,  // Wii Sports Resort
};

// Which game, whatever the build: what the runtime does differently for each
// (the controls' scenes, the Nunchuk), never which disc it is.
enum class Family : uint8_t { wii_sports, wii_play, wii_sports_resort };

// The console's region, from the disc's game ID (its fourth letter): what the
// console reports (SCGetProductArea, VIGetTvFormat, SCGetEuRgb60Mode) and the
// languages a disc of that region has when its description doesn't say.
enum class Area : uint8_t { japan, usa, europe, korea };
Area area_of(const char* id);
// SC language codes (SCGetLanguage: 0 Japanese, 1 English, 2 German, 3 French,
// 4 Spanish, 5 Italian, 6 Dutch, 9 Korean) a disc of that region has.
std::span<const uint8_t> area_languages(Area area);

// Objects of the RP engine (Wii Sports and Wii Play) the controls read, in
// one build: 0 where not known, which leaves what needs it off.
struct EngineAddresses {
    uint32_t scene_manager = 0;  // RPSysSceneMgr::spInstance (its current scene's ID at +0x18)
    uint32_t queued_scene = 0;   // RPSysQueuedScene::spInstance (Wii Sports: the scene after the Nunchuk check)
    uint32_t sport_choice = 0;   // Wii Sports: the object whose +4 is the sport chosen, +8 2 from the main menu
    uint32_t golf_manager = 0;   // Wii Sports Golf: the object whose +28 is the club in hand
    uint32_t home_menu = 0;      // RPSysHomeMenuMgr::spInstance (+0xB the menu taking input, +0xC drawn)
    // The two bytes of that manager that say the menu is open (either set): Wii Sports' and Wii Play's +0xB and
    // +0xC; Wii Sports Resort's later manager has one, +0x4E (set as it opens, cleared once it has closed).
    uint8_t home_open_at = 0x0B, home_drawn_at = 0x0C;
    // Wii Sports Resort: the pointer to the object whose +0x14 is the sport chosen (the scene table's sport
    // number: 0 Swordplay, 1 Power Cruising, 2 Archery, ... 12 Cycling) and +0x18 its mode, set as the menu's
    // sport and mode are picked, before its player select (and so before the sport's scene).
    uint32_t chosen_sport = 0;
};

// KPAD's channels (inside_kpads), for the aiming height KPADSetSensorHeight
// keeps (wpad.cpp): the first's address, the distance between them, and the
// height's offset in one. 0: not known, the console's usual height is used.
struct KpadLayout {
    uint32_t base = 0, stride = 0, height = 0;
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
        // GX's 3x4 at view_at + view_stride * the halfword at view_index, that below view_count: one
        // camera of a table, the current one's number beside it (nw4r g3d's G3DState: g3d_site below).
        // A number past the table's end: the load is tagged by its call site alone.
        k3x4Indexed,
        // GX's 3x4 at register view_reg (the caller's, at the call) plus view_at: a camera handed to
        // the drawing function (nw4r ef's DrawInfo: ef_site below). Not in memory: by call site alone.
        kRegister,
    };
    uint32_t lr;         // the return address
    // The register that tells which thing (0: none; loads pair by their order). r1 with a field:
    // the word in the caller's frame there, such as the return address its own caller left (one
    // drawing helper called from many places: each place is its own thing).
    uint8_t reg = 0;
    int16_t field = -1;  // the thing is the word at that register plus this (-1: the register itself)
    View view = View::k4x4At;
    uint32_t view_at = 0;
    uint32_t view_index = 0;   // k3x4Indexed: the halfword that numbers the current camera
    uint16_t view_stride = 0;  // ... the distance between two cameras' matrices
    uint16_t view_count = 0;   // ... and how many the table has
    uint8_t view_reg = 0;      // kRegister: the register
    // Only where the caller was called from here (0: from anywhere): the word at the caller's r1 +
    // caller_at, its saved return address. A shared drawer's call site whose callers draw under
    // different cameras; the first site that matches is taken, so these come before a site for the
    // same return address without one.
    uint32_t caller = 0;
    int16_t caller_at = 0;
};

// nw4r g3d's draws, the same in the three games (both g3d builds): the camera a model is drawn
// under is G3DState's current one, which ScnRoot's DrawOpa and DrawXlu (SetGlbSettings ->
// SetCameraProjMtx) copy from the ScnRoot's cameras before drawing: a table of 32 camera matrices
// at +0x34, 0x30 apart, the current one's number the halfword at +2 (GetCameraMtxPtr reads
// exactly that). `camera_state` is that object's address (G3DState's sCameraMtxState). The
// matrix loaded is the model's view matrix (camera times world: CalcView's work, or for a Mii's
// head ScnRfl's GetMtx(MTX_VIEW) handed to RFLSetMtx), each at its own place in its model's
// buffer frame after frame: its address (r3) tells one thing drawn from another.
constexpr MatrixSite g3d_site(uint32_t lr, uint32_t camera_state) {
    return {.lr = lr, .reg = 3, .field = -1, .view = MatrixSite::View::k3x4Indexed, .view_at = camera_state + 0x34,
            .view_index = camera_state + 2, .view_stride = 0x30, .view_count = 32};
}
// The same load inside LoadResShpPrimitive (`lr`, its frame `frame` bytes) when the game's own code
// draws a shape with a view matrix it made from a camera of its own (`camera`, GX's 3x4), outside
// the ScnRoot's traversal: G3DState's current camera is then whatever the last traversal left.
// `from`: the return address of the game's call. The matrix is the game's (often one on its stack
// for every instance): loads pair by their order.
constexpr MatrixSite g3d_site_from(uint32_t lr, int16_t frame, uint32_t from, uint32_t camera) {
    return {.lr = lr, .view = MatrixSite::View::k3x4At, .view_at = camera, .caller = from, .caller_at = int16_t(frame + 4)};
}

// nw4r ef's particle draws, the same in Wii Sports and Wii Play (Resort's later ef: its description)
// (DrawDirectional, the Free, Line,
// Point, Stripe and SmoothStripe strategies' Draw): each concatenates the DrawInfo's view matrix
// (its first member, the camera the effects are drawn under) with the emitter's or a particle's
// matrix and loads that. `draw_info` and `manager` are the registers holding the DrawInfo and the
// ParticleManager at the load (from the function's arguments; read in each function's code): one
// manager's particles pair by their order. The billboards (InitGraphics, DrawDirectionalBillboard)
// load a fixed matrix and place their vertices in view space: no camera of their own to take.
constexpr MatrixSite ef_site(uint32_t lr, uint8_t draw_info, uint8_t manager) {
    return {.lr = lr, .reg = manager, .field = -1, .view = MatrixSite::View::kRegister, .view_reg = draw_info};
}

// EGG::DrawGX's helpers, under its camera (s_cameraMtx, GX's 3x4, which the RP renderer copies
// each view's camera to before drawing it): DrawLine, DrawLineStrip and BeginDrawPolygon load the
// camera itself (their vertices are in the world), DrawDL a matrix its caller made from it (the
// sports' and Wii Play's games' own models: an aiming line, a puck, a tank's shell). Many callers
// share each helper, each drawing its own thing: told apart by the caller's return address, saved
// at the helper's r1 + `saved_lr` (its frame size plus 4).
constexpr MatrixSite drawgx_site(uint32_t lr, uint32_t camera, int16_t saved_lr) {
    return {.lr = lr, .reg = 1, .field = saved_lr, .view = MatrixSite::View::k3x4At, .view_at = camera};
}

// One lifted program. main.dol is every game's first; Wii Sports Resort hands
// over to a second (files/sys/mpls_movie/player.dol and its RELs, the
// MotionPlus introduction movie), described here but not built yet: a program
// past the first needs its lifted code in a namespace of its own and a
// hand-over in the runtime.
struct Program {
    const char* name;    // "main", "mpls_movie"
    const char* dol;     // on the extracted disc: "sys/main.dol"
    const char* sha256;  // the build's, lower-case hex ("" if not known: a build described without its disc)
    const char* sha1 = "";  // also known by its SHA-1 (a decompilation's build.sha1)
    bool built = true;   // lifted and linked into the executable
    BootAddresses boot{};
    // Replacements particular to this program (widescreen and other
    // enhancements, fixes), beside the shared SDK ones: for rt::provide.
    std::span<const qilin::rt::Provided> hooks{};
    uint32_t camera_set_perspective = 0;  // NW4R camera setter in this build's lift plan
    // Pictures between frames: GXLoadPosMtxImm's address and the call sites
    // tagged under a camera of their own; every other call site is tagged by
    // itself, the camera inside each matrix (mtxtag.cpp). Without the address,
    // they aren't offered.
    uint32_t gx_load_pos_mtx_imm = 0;
    std::span<const MatrixSite> matrix_sites{};
    // GXLoadPosMtxIndx (a matrix of the array GXSetArray gave, by its index), made native beside the
    // loader where the plan replaces it too (mtxtag.cpp): its loads under the same sites' cameras.
    // 0: the decoder tags indexed loads by where they read from, under the last tagged load's camera.
    uint32_t gx_load_pos_mtx_indx = 0;
    // The SDK's WENC encoder (state, flag, samples, count, out), for
    // --check-speaker.
    uint32_t wenc_get_encode_data = 0;
    EngineAddresses engine{};
    KpadLayout kpad{};
};

// How the description of the running build was chosen (all.cpp's choose_game).
enum class Standing : uint8_t {
    supported,  // the build this port is played on: its description, checked against the disc
    described,  // a build described without its disc here (from a decompilation's map): not tried
    unchecked,  // a build not described at all: the game's description with its own addresses found by shape
};

struct Game {
    const char* id;        // the disc's game ID: "RHAE01"
    uint8_t revision;      // the disc's revision
    const char* exe;       // "wiiplay": the executable, <exe>.ini, <exe>.log, the data folder qilin/<exe>
    const char* title;     // "Wii Play": the window, the menu, messages
    const char* region;    // "USA"
    const char* plan;      // the library plan, from the source tree: "data/RHAE01/plan.tsv"
    Sdk sdk;
    Family family;
    Standing standing = Standing::supported;
    std::span<const uint8_t> languages;  // SC language codes the disc has (SCGetLanguage: 1 English, 3 French, 4 Spanish, ...)
    std::span<const Program> programs;   // [0]: main.dol
    const Program& main_program() const { return programs[0]; }
};

// This program's game (rp/games/select.cpp, compiled into each executable):
// the description of the build it was lifted from (qilin/rt/lifted_build.hpp), chosen
// by choose_game; before that is known, or in a program without lifted code,
// the game's supported build's.
const Game& game();

// The pipelines seen while making the builds of a game (rp/src/pipeline_seeds.cpp: pipelines.keys'
// records from test runs of its scenes, tools/make_pipeline_seed.py): what renderer.hpp's
// set_pipeline_seed takes. Empty for a game with none yet.
std::span<const uint8_t> pipeline_seed(Family family);
// A seed's text (rp/src/pipeline_seed_<game>.txt, tools/pipeline_seed_common.py) as pipelines.keys'
// bytes, checked against the count and checksum its first line gives: empty, with *error saying
// why, if it isn't whole.
std::vector<uint8_t> decode_pipeline_seed(std::string_view text, std::string* error);

// Every build's description (rp/games/<id>.cpp), the supported ones first.
namespace games {
extern const Game wii_sports;          // RSPE01 revision 1
extern const Game wii_sports_rev0;     // RSPE01 revision 0 (described from the ogws decompilation's map)
extern const Game wii_sports_eur;      // RSPP01 revision 1 (Europe, Australia)
extern const Game wii_play;            // RHAE01 revision 1
extern const Game wii_sports_resort;   // RZTE01 revision 1
extern const Game wii_sports_resort_eur;  // RZTP01 revision 1 (Europe)
}  // namespace games
std::span<const Game* const> all_games();

// The description for the build a program was lifted from (rp/games/all.cpp), of the
// game whose supported build is `supported`: the one with main.dol's SHA-256, else its
// SHA-1, else the disc's ID and revision; else the game's own, unchecked, with the
// build's own start-up and SDK addresses (found at lift time by their shape), the disc's
// ID, revision and region, and every address only one build has (matrix sites, the
// engine's objects, the game's own hooks) left out. Where a description and the lifted
// record disagree, `problem` says so (load_game stops with it). Never fatal: game()
// calls it.
struct GameChoice {
    const Game* game;
    std::string_view problem;  // "" if none
};
struct LiftedBuildView {  // (lifted_build.hpp's Build, without the header: the tests make these)
    const char* sha256;
    const char* sha1;
    const char* disc_id;
    unsigned revision;
    BootAddresses boot;  // from __start's shape (db_init and os_init from the SDK table)
};
GameChoice choose_game(const Game& supported, const LiftedBuildView& lifted);
// What choose_game said about this program's build ("" if nothing).
std::string_view game_problem();

}  // namespace rp
