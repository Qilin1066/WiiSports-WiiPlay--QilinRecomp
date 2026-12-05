// Which game runs, and where its SDK functions and variables sit.
//
// The three games link the same Revolution SDK libraries at different
// addresses (Wii Sports and Wii Play the same 2006/07 builds, Wii Sports
// Resort 2009 ones), so the replacements are written once, by the SDK's
// names, and each game's addresses come from sdk_symbols.inc
// (tools/analysis/sdk_symbols.py writes it). The program picks its game
// before it registers any replacement.
//
// Header-only: every file that replaces SDK functions includes it.
#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <span>
#include <string_view>
#include <vector>

#include "qilin/rt/system.hpp"

namespace wiiplay {

enum class Game : uint8_t { sports, play, resort };

struct GameInfo {
    Game game;
    const char* disc_id;  // "RSPE01"
    const char* title;    // "Wii Sports"
    const char* folder;   // the data folder's name: "wiisports"
    uint32_t title_lo;    // the title ID's low word: the disc ID's first four letters, 'RSPE'
};

inline constexpr GameInfo kGames[] = {
    {Game::sports, "RSPE01", "Wii Sports", "wiisports", 0x52535045u},
    {Game::play, "RHAE01", "Wii Play", "wiiplay", 0x52484145u},
    {Game::resort, "RZTE01", "Wii Sports Resort", "wiisportsresort", 0x525A5445u},
};

namespace sdk_detail {
struct Symbol {
    const char* name;
    uint32_t address[3];  // by Game
};
inline constexpr Symbol kSymbols[] = {
#include "sdk_symbols.inc"
};
inline const GameInfo* g_game = nullptr;
inline uint32_t (*g_lookup)(std::string_view name) = nullptr;
}  // namespace sdk_detail

// Tests: answer every address lookup from `lookup` instead (guest functions at
// made-up addresses), with no game chosen.
inline void set_symbol_lookup(uint32_t (*lookup)(std::string_view name)) { sdk_detail::g_lookup = lookup; }

inline const GameInfo& game_info(Game game) { return kGames[static_cast<unsigned>(game)]; }
inline bool game_selected() { return sdk_detail::g_game != nullptr; }
// Choose the game, once, before any *_replacements() call.
inline void select_game(Game game) {
    if (sdk_detail::g_game && sdk_detail::g_game->game != game)
        qilin::rt::fatal(nullptr, "the game was chosen as %s, then as %s", sdk_detail::g_game->title, game_info(game).title);
    sdk_detail::g_game = &game_info(game);
}
// From a disc ID ("RSPE01", "RHAE01", "RZTE01"); false if it's none of them.
inline bool select_game(std::string_view disc_id) {
    for (const GameInfo& g : kGames)
        if (disc_id == g.disc_id) {
            select_game(g.game);
            return true;
        }
    return false;
}
inline const GameInfo& game_info() {
    if (!sdk_detail::g_game) qilin::rt::fatal(nullptr, "the game wasn't chosen before its SDK was needed");
    return *sdk_detail::g_game;
}

// The address of an SDK function or variable in a game; 0 if the game has
// none, or it isn't known yet.
inline uint32_t sdk_address(Game game, std::string_view name) {
    for (const auto& s : sdk_detail::kSymbols)
        if (name == s.name) return s.address[static_cast<unsigned>(game)];
    return 0;
}
inline uint32_t sdk_address(std::string_view name) {
    return sdk_detail::g_lookup ? sdk_detail::g_lookup(name) : sdk_address(game_info().game, name);
}
// The same, fatal if there is none: for what the runtime can't do without.
inline uint32_t sdk_required(std::string_view name) {
    const uint32_t a = sdk_address(name);
    if (!a)
        qilin::rt::fatal(nullptr, "%.*s's address in %s isn't known (rp/src/sdk_symbols.inc)", int(name.size()), name.data(),
                         sdk_detail::g_lookup ? "the test" : game_info().title);
    return a;
}

// A replacement by its SDK name.
struct Hle {
    const char* name;
    qilin::rt::Replacement fn;
};
// The list with the chosen game's addresses, for rt::provide. A function the
// game doesn't link (or whose address isn't known) is left out. The result
// lives as long as the program.
inline std::span<const qilin::rt::Provided> resolve(std::span<const Hle> list) {
    static std::deque<std::vector<qilin::rt::Provided>> kept;  // one per call: spans into them stay valid
    std::vector<qilin::rt::Provided>& out = kept.emplace_back();
    for (const Hle& h : list)
        if (const uint32_t a = sdk_address(h.name)) out.push_back({a, h.name, h.fn});
    return out;
}

}  // namespace wiiplay
