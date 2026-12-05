// Wii Play (USA), disc RHAE01 revision 1: the description the shared runtime
// reads (game.hpp). Addresses are found by reading the game's own code;
// docs/runtime.md says how and where to add them.
#include "game.hpp"

namespace wiiplay::games {

namespace {

constexpr uint8_t kLanguages[] = {1, 3, 4};  // English, French, Spanish

constexpr Program kPrograms[] = {
    {
        .name = "main",
        .dol = "sys/main.dol",
        .sha256 = "ef8a9e3069168ac2f6f664ab5258a320dd4b748ff46d0f6142435801c1d49447",
        // entry 80006124; text1 80007800 + 3,024,064 B; BSS 8035F980 + 925,868 B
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
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace wiiplay::games
