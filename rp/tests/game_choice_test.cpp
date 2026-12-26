// Which description a lifted build gets (game.hpp's choose_game, rp/games/all.cpp): by
// main.dol's SHA-256, then its SHA-1, then the disc's ID and revision; any other build of the
// game unchecked, with its own start-up addresses, its disc's region and that region's
// languages, and every address only the supported build has left out. And the regions.
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string_view>

#include "game.hpp"

namespace {

int failures = 0;
#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                            \
        }                                                                          \
    } while (0)

using namespace rp;

bool same(const char* a, const char* b) { return std::strcmp(a, b) == 0; }

LiftedBuildView lifted(const char* sha256, const char* sha1, const char* id, unsigned revision, BootAddresses boot = {}) {
    return {sha256, sha1, id, revision, boot};
}

void test_supported() {
    const Game& sports = games::wii_sports;
    // The supported main.dol, with what the lift found agreeing (or not found): its own description.
    GameChoice c = choose_game(sports, lifted(sports.main_program().sha256, "", "RSPE01", 1, sports.main_program().boot));
    CHECK(c.game == &sports && c.problem.empty() && c.game->standing == Standing::supported);
    c = choose_game(sports, lifted(sports.main_program().sha256, "", "RSPE01", 1));
    CHECK(c.game == &sports && c.problem.empty());
    // The lift found main elsewhere: said, by name.
    BootAddresses moved = sports.main_program().boot;
    moved.main += 4;
    c = choose_game(sports, lifted(sports.main_program().sha256, "", "RSPE01", 1, moved));
    CHECK(c.game == &sports && std::string_view(c.problem).find("main") != std::string_view::npos);
    // Each game's own, by its hash, whichever game's program asks (the family decides).
    c = choose_game(games::wii_play, lifted(games::wii_play.main_program().sha256, "", "RHAE01", 1));
    CHECK(c.game == &games::wii_play);
    c = choose_game(games::wii_play, lifted(sports.main_program().sha256, "", "RSPE01", 1));
    CHECK(c.game != &sports && c.game->family == Family::wii_play && c.game->standing == Standing::unchecked);
    // Europe's revision 1, by its own hash: its own description (region, five languages, its objects).
    const Game& eur = games::wii_sports_eur;
    c = choose_game(sports, lifted(eur.main_program().sha256, "", "RSPP01", 1, eur.main_program().boot));
    CHECK(c.game == &eur && c.problem.empty() && c.game->standing == Standing::supported && same(c.game->region, "Europe"));
    CHECK(c.game->languages.size() == 5 && c.game->main_program().engine.golf_manager && c.game->main_program().kpad.base);
    CHECK(area_of(c.game->id) == Area::europe && c.game->main_program().boot.known());
}

void test_described() {
    const Game& sports = games::wii_sports;
    const Game& rev0 = games::wii_sports_rev0;
    BootAddresses found{.stack_top = 0x804F0000u, .sda_base = 0x804E0000u, .sda2_base = 0x804E8000u, .rom_copy_info = 0x80006420u,
                        .bss_init_info = 0x800064B0u, .init_user = 0x800D0AA0u, .main = 0x80156448u, .exit = 0x800D0B08u,
                        .db_init = 0x80111FF8u, .os_init = 0x800C6454u};
    // By its SHA-1 (the ogws map's build.sha1): the described build, its hash and stack from the lift.
    GameChoice c = choose_game(sports, lifted("aa", rev0.main_program().sha1, "RSPE01", 0, found));
    CHECK(c.problem.empty() && c.game->standing == Standing::described && c.game->revision == 0);
    CHECK(same(c.game->main_program().sha256, "aa") && c.game->main_program().boot.stack_top == 0x804F0000u);
    CHECK(c.game->main_program().boot.main == 0x80156448u && c.game->main_program().gx_load_pos_mtx_imm == 0x800BCBC0u);
    CHECK(c.game->main_program().engine.scene_manager == 0x804DFA50u && c.game->main_program().boot.known());
    // By the disc's ID and revision (another SHA-1): the same description.
    c = choose_game(sports, lifted("bb", "cc", "RSPE01", 0, found));
    CHECK(c.problem.empty() && c.game->standing == Standing::described && same(c.game->main_program().sha256, "bb"));
    // The lift and the map disagree: said.
    found.main = 0x80156450u;
    c = choose_game(sports, lifted("aa", rev0.main_program().sha1, "RSPE01", 0, found));
    CHECK(std::string_view(c.problem).find("main") != std::string_view::npos);
}

void test_unchecked() {
    const Game& sports = games::wii_sports;
    const BootAddresses found{.stack_top = 1, .sda_base = 2, .sda2_base = 3, .rom_copy_info = 4, .bss_init_info = 5, .init_user = 6,
                              .main = 7, .exit = 8, .db_init = 9, .os_init = 10};
    // A European disc: its ID, region and languages, its own start-up; nothing only revision 1 has.
    GameChoice c = choose_game(sports, lifted("dd", "ee", "RSPP01", 0, found));
    CHECK(c.problem.empty() && c.game->standing == Standing::unchecked && c.game->family == Family::wii_sports);
    CHECK(same(c.game->id, "RSPP01") && c.game->revision == 0 && same(c.game->region, "Europe") && same(c.game->exe, "wiisports"));
    CHECK(c.game->languages.size() == 6 && c.game->languages[0] == 1 && c.game->languages[1] == 2);
    const Program& p = c.game->main_program();
    CHECK(same(p.sha256, "dd") && p.boot.stack_top == 1 && p.boot.os_init == 10 && p.boot.known());
    CHECK(p.gx_load_pos_mtx_imm == 0 && p.engine.scene_manager == 0 && p.kpad.base == 0 && p.matrix_sites.empty() && p.hooks.empty());
    // The supported build's ID and revision with another main.dol (a modified one): unchecked too.
    c = choose_game(sports, lifted("ff", "", "RSPE01", 1, found));
    CHECK(c.game->standing == Standing::unchecked && same(c.game->region, "USA") && c.game->languages.size() == 3);
    // Japan's and Korea's.
    c = choose_game(games::wii_play, lifted("gg", "", "RHAJ01", 0, found));
    CHECK(same(c.game->region, "Japan") && c.game->languages.size() == 1 && c.game->languages[0] == 0);
    c = choose_game(games::wii_play, lifted("hh", "", "RHAK01", 0, found));
    CHECK(same(c.game->region, "Korea") && c.game->languages.size() == 1 && c.game->languages[0] == 9);
    // A game with more than one program keeps the others (not built yet).
    c = choose_game(games::wii_sports_resort, lifted("ii", "", "RZTP01", 0, found));
    CHECK(c.game->programs.size() == 2 && same(c.game->programs[1].name, "mpls_movie") && same(c.game->main_program().sha256, "ii"));
    // What the lift didn't find stays unknown (start_game says so).
    c = choose_game(sports, lifted("jj", "", "RSPP01", 0));
    CHECK(!c.game->main_program().boot.known());
}

void test_regions() {
    CHECK(area_of("RSPE01") == Area::usa && area_of("RSPP01") == Area::europe && area_of("RSPJ01") == Area::japan);
    CHECK(area_of("RSPK01") == Area::korea && area_of("RSPD01") == Area::europe && area_of("RSPU01") == Area::europe);
    CHECK(area_languages(Area::usa).size() == 3 && area_languages(Area::europe).size() == 6);
    // Every description: its family's, the supported builds first and distinct.
    CHECK(all_games().size() == 6 && all_games()[0] == &games::wii_sports && all_games()[3] == &games::wii_sports_eur &&
          all_games()[4] == &games::wii_sports_resort_eur && all_games()[5] == &games::wii_sports_rev0);
    for (const Game* g : all_games()) CHECK(!g->languages.empty() && g->programs.size() >= 1);
    // A program without lifted code (these tests): the supported build's description.
    CHECK(&game() == &games::wii_play && game_problem().empty());
}

// Pictures between frames: each supported build describes its matrix sites (Wii Sports, Wii Play,
// Resort, and Wii Sports' European build from the USA one's), every return address in its program's
// text and every camera table in its BSS, g3d's laid out as G3DState's (32 cameras 0x30 apart at
// +0x34, the number at +2).
void test_matrix_sites() {
    struct Text {
        const Game* game;
        uint32_t text, text_end, bss, bss_end;
    };
    const Text builds[] = {
        {&games::wii_sports, 0x800076E0u, 0x800076E0u + 3463584u, 0x803CAF00u, 0x803CAF00u + 1030940u},
        {&games::wii_play, 0x80007800u, 0x80007800u + 3024064u, 0x8035F980u, 0x8035F980u + 925868u},
        {&games::wii_sports_resort, 0x800071C0u, 0x800071C0u + 6606304u, 0x806F3E00u, 0x806F3E00u + 928632u},
        {&games::wii_sports_eur, 0x800076E0u, 0x800076E0u + 3464064u, 0x803E5480u, 0x803E5480u + 1030940u},
        {&games::wii_sports_resort_eur, 0x800071C0u, 0x800071C0u + 6607104u, 0x806F44A0u, 0x806F44A0u + 928728u},
    };
    for (const Text& t : builds) {
        const Program& p = t.game->main_program();
        CHECK(p.gx_load_pos_mtx_imm >= t.text && p.gx_load_pos_mtx_imm < t.text_end && !p.matrix_sites.empty());
        unsigned g3d = 0;
        // GXLoadPosMtxIndx, replaced by every plan (the skinned shapes' loads): in the text, after GXLoadPosMtxImm.
        CHECK(p.gx_load_pos_mtx_indx > p.gx_load_pos_mtx_imm && p.gx_load_pos_mtx_indx < t.text_end && p.gx_load_pos_mtx_indx % 4 == 0);
        for (size_t i = 0; i < p.matrix_sites.size(); ++i) {
            const MatrixSite& s = p.matrix_sites[i];
            CHECK(s.lr >= t.text + 4 && s.lr < t.text_end && s.lr % 4 == 0 && s.reg < 32);
            // A register's id read through r1: a word of the caller's frame (a saved return address).
            if (s.reg == 1) CHECK(s.field > 0 && s.field % 4 == 0);
            // A camera from a register (nw4r ef's DrawInfo): one the caller keeps across calls.
            if (s.view == MatrixSite::View::kRegister) CHECK(s.view_reg >= 14 && s.view_reg < 32 && s.view_at == 0);
            else CHECK(s.view_at >= t.bss && s.view_at + 48 <= t.bss_end);
            // A site for one caller only: its caller in the text, and before any site for the same
            // return address that takes every caller (the first match is taken).
            if (s.caller) {
                CHECK(s.caller >= t.text + 4 && s.caller < t.text_end && s.caller % 4 == 0 && s.caller_at > 0 && s.caller_at % 4 == 0);
                for (size_t j = 0; j < i; ++j) CHECK(p.matrix_sites[j].lr != s.lr || p.matrix_sites[j].caller != 0);
            }
            if (s.view != MatrixSite::View::k3x4Indexed) continue;
            ++g3d;
            CHECK(s.view_index + 0x32 == s.view_at && s.view_stride == 0x30 && s.view_count == 32 && s.reg == 3);
            CHECK(s.view_at + 0x30u * 31u + 48u <= t.bss_end);
        }
        CHECK(g3d == 4);  // the shapes, the skinned shapes' indexed loads and the Miis' two passes
        // No return address twice but for one caller each.
        for (size_t i = 0; i < p.matrix_sites.size(); ++i)
            for (size_t j = i + 1; j < p.matrix_sites.size(); ++j)
                CHECK(p.matrix_sites[i].lr != p.matrix_sites[j].lr || p.matrix_sites[i].caller != 0);
    }
    // nw4r ef's six particle strategies in Wii Sports and Wii Play, under their DrawInfo, told apart
    // by their ParticleManager; EGG::DrawGX's helpers under its camera, told apart by their callers.
    for (const Game* g : {&games::wii_sports, &games::wii_play, &games::wii_sports_eur}) {
        unsigned ef = 0, drawgx = 0;
        for (const MatrixSite& s : g->main_program().matrix_sites) {
            ef += s.view == MatrixSite::View::kRegister && s.reg >= 14 && s.field == -1 && s.reg != s.view_reg;
            drawgx += s.reg == 1 && s.view == MatrixSite::View::k3x4At;
        }
        CHECK(ef == 6 && (drawgx >= 3 || g == &games::wii_sports_eur));
    }
    CHECK(games::wii_sports_rev0.main_program().matrix_sites.empty());
    // Europe's: the USA build's NW4R sites at the same addresses, its camera table 0x1A580 on.
    CHECK(games::wii_sports_eur.main_program().matrix_sites[0].lr == games::wii_sports.main_program().matrix_sites[0].lr &&
          games::wii_sports_eur.main_program().matrix_sites[0].view_at == games::wii_sports.main_program().matrix_sites[0].view_at + 0x1A580u);
    // An unchecked build of a game with sites: left out (another build's addresses).
    const BootAddresses found{.stack_top = 1, .sda_base = 2, .sda2_base = 3, .rom_copy_info = 4, .bss_init_info = 5, .init_user = 6,
                              .main = 7, .exit = 8, .db_init = 9, .os_init = 10};
    const GameChoice c = choose_game(games::wii_sports_resort, lifted("kk", "", "RZTE01", 0, found));
    CHECK(c.game->standing == Standing::unchecked && c.game->main_program().matrix_sites.empty());
}

}  // namespace

int main() {
    test_supported();
    test_described();
    test_unchecked();
    test_regions();
    test_matrix_sites();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("game_choice_test: all checks passed\n");
    return 0;
}
