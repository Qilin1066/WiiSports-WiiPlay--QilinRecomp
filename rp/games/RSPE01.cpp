// Wii Sports (USA), disc RSPE01 revision 1: the description the shared runtime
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
        .sha256 = "dd68fe55d6c3d558ecb5a648457ca050dda9c1f6e403c02626017c729a575354",
        // entry 80006124; text1 800076E0 + 3,463,584 B; BSS 803CAF00 + 1,030,940 B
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
    .languages = kLanguages,
    .programs = kPrograms,
};

}  // namespace wiiplay::games
