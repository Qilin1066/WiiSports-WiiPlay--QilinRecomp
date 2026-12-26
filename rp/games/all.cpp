// Every build's description, and the choice of one for the build a program
// was lifted from (game.hpp: all_games, choose_game, area_of).
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "game.hpp"

namespace rp {

namespace {
constexpr const Game* kAll[] = {&games::wii_sports, &games::wii_play, &games::wii_sports_resort, &games::wii_sports_eur,
                                 &games::wii_sports_resort_eur, &games::wii_sports_rev0};

constexpr uint8_t kJapan[] = {0};
constexpr uint8_t kUsa[] = {1, 3, 4};               // English, French, Spanish
constexpr uint8_t kEurope[] = {1, 2, 3, 4, 5, 6};   // English, German, French, Spanish, Italian, Dutch
constexpr uint8_t kKorea[] = {9};

const char* area_name(Area a) {
    switch (a) {
    case Area::japan: return "Japan";
    case Area::europe: return "Europe";
    case Area::korea: return "Korea";
    case Area::usa: break;
    }
    return "USA";
}

// What choose_game makes lives as long as the program (game() hands it out).
std::mutex g_lock;
std::deque<Game> g_games;
std::deque<std::vector<Program>> g_programs;
std::deque<std::string> g_text;
const char* keep(std::string s) { return g_text.emplace_back(std::move(s)).c_str(); }

// Where a description's start-up addresses and the lift's disagree ("" if nowhere); fills the
// description's zeros from the lift's.
std::string merge_boot(BootAddresses& b, const BootAddresses& lifted) {
    std::string problem;
    const auto take = [&](uint32_t& mine, uint32_t found, const char* name) {
        if (!mine) mine = found;
        else if (found && found != mine) problem += std::string(problem.empty() ? "" : ", ") + name;
    };
    take(b.stack_top, lifted.stack_top, "the stack's top");
    take(b.sda_base, lifted.sda_base, "_SDA_BASE_");
    take(b.sda2_base, lifted.sda2_base, "_SDA2_BASE_");
    take(b.rom_copy_info, lifted.rom_copy_info, "__rom_copy_info");
    take(b.bss_init_info, lifted.bss_init_info, "__bss_init_info");
    take(b.init_user, lifted.init_user, "__init_user");
    take(b.main, lifted.main, "main");
    take(b.exit, lifted.exit, "exit");
    take(b.db_init, lifted.db_init, "DBInit");
    take(b.os_init, lifted.os_init, "OSInit");
    return problem;
}
}  // namespace

std::span<const Game* const> all_games() { return kAll; }

Area area_of(const char* id) {
    switch (id && std::strlen(id) >= 4 ? id[3] : 'E') {
    case 'J': return Area::japan;
    case 'K': return Area::korea;
    // Europe's and Australia's discs (P), and Europe's by language (D German, F French, S Spanish,
    // I Italian, H Dutch, X/Y/Z other mixes, U Australia).
    case 'P': case 'D': case 'F': case 'S': case 'I': case 'H': case 'X': case 'Y': case 'Z': case 'U': return Area::europe;
    default: return Area::usa;
    }
}

std::span<const uint8_t> area_languages(Area area) {
    switch (area) {
    case Area::japan: return kJapan;
    case Area::europe: return kEurope;
    case Area::korea: return kKorea;
    case Area::usa: break;
    }
    return kUsa;
}

GameChoice choose_game(const Game& supported, const LiftedBuildView& lifted) {
    const std::lock_guard lock(g_lock);
    const auto same = [](const char* a, const char* b) { return a && b && *a && std::strcmp(a, b) == 0; };
    const Game* match = nullptr;
    for (const Game* g : kAll)  // by main.dol's SHA-256, then its SHA-1
        if (g->family == supported.family && same(g->main_program().sha256, lifted.sha256)) match = g;
    if (!match)
        for (const Game* g : kAll)
            if (g->family == supported.family && same(g->main_program().sha1, lifted.sha1)) match = g;
    if (!match)  // then the disc's ID and revision, for a build described without its main.dol's SHA-256
        for (const Game* g : kAll)
            if (g->family == supported.family && !*g->main_program().sha256 && same(g->id, lifted.disc_id) &&
                g->revision == lifted.revision)
                match = g;

    std::string problem;
    if (match && match->standing == Standing::supported) {
        BootAddresses b = match->main_program().boot;
        problem = merge_boot(b, lifted.boot);
        if (!problem.empty())
            problem = std::string("main.dol's start-up isn't where the description says (") + problem + "): rp/games/" + match->id + ".cpp";
        return {match, problem.empty() ? std::string_view() : keep(problem)};
    }
    // A described build: its description, with what only the lift knows; any other: the game's, with the build's own.
    Game& g = g_games.emplace_back(match ? *match : supported);
    std::vector<Program>& programs = g_programs.emplace_back(g.programs.begin(), g.programs.end());
    Program& p = programs[0];  // this one's main.dol, then the description's others (not built yet: game.hpp's Program)
    p.sha256 = keep(lifted.sha256 ? lifted.sha256 : "");
    p.sha1 = keep(lifted.sha1 ? lifted.sha1 : "");
    if (!match) {
        g.id = keep(lifted.disc_id ? lifted.disc_id : supported.id);
        g.revision = static_cast<uint8_t>(lifted.revision);
        const Area area = area_of(g.id);
        g.region = area_name(area);
        if (area != area_of(supported.id)) g.languages = area_languages(area);
        g.standing = Standing::unchecked;
        // Addresses only the supported build has: left out (their features off).
        p.boot = BootAddresses{};
        p.hooks = {};
        p.gx_load_pos_mtx_imm = 0;
        p.matrix_sites = {};
        p.gx_load_pos_mtx_indx = 0;
        p.wenc_get_encode_data = 0;
        p.engine = {};
        p.kpad = {};
    }
    problem = merge_boot(p.boot, lifted.boot);
    if (!problem.empty())
        problem = std::string("main.dol's start-up isn't where the description of ") + g.id + " revision " +
                  std::to_string(g.revision) + " says (" + problem + ")";
    g.programs = programs;
    return {&g, problem.empty() ? std::string_view() : keep(problem)};
}

}  // namespace rp
