// The game this executable is (game.hpp): compiled into each one with
// -DRP_GAME=<name in rp::games>, by CMake's rp_game() (and for the tests).
#include "game.hpp"

#ifndef RP_GAME
#error "compile with -DRP_GAME=wii_sports, wii_play or wii_sports_resort"
#endif

namespace rp {
const Game& game() { return games::RP_GAME; }
}  // namespace rp
