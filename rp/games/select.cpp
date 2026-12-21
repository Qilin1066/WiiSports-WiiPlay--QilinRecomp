// The game this executable is (game.hpp): compiled into each one with
// -DRP_GAME=<name in rp::games> (its supported build's description), by
// CMake's rp_game() (and for the tests). The build it runs is the one its
// lifted code came from (qilin/rt/lifted_build.hpp), chosen once that is known.
#include "game.hpp"
#include "qilin/rt/lifted_build.hpp"

#ifndef RP_GAME
#error "compile with -DRP_GAME=wii_sports, wii_play or wii_sports_resort"
#endif

namespace rp {

namespace {
const GameChoice& chosen(const qilin::lifted::Build& b) {
    static const GameChoice choice = [&b] {
        BootAddresses boot{.stack_top = b.boot.stack_top, .sda_base = b.boot.sda_base, .sda2_base = b.boot.sda2_base,
                           .rom_copy_info = b.boot.rom_copy_info, .bss_init_info = b.boot.bss_init_info,
                           .init_user = b.boot.init_user, .main = b.boot.main, .exit = b.boot.exit,
                           .db_init = b.symbol("DBInit"), .os_init = b.symbol("OSInit")};
        return choose_game(games::RP_GAME, {b.dol_sha256, b.dol_sha1, b.disc_id, b.disc_revision, boot});
    }();
    return choice;
}
}  // namespace

const Game& game() {
    const qilin::lifted::Build* b = qilin::lifted::build();
    return b ? *chosen(*b).game : games::RP_GAME;
}

std::string_view game_problem() {
    const qilin::lifted::Build* b = qilin::lifted::build();
    return b ? chosen(*b).problem : std::string_view();
}

}  // namespace rp
