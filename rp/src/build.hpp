// The running game's start-up places, under the names the OS replacements use
// (os.cpp): each is a field of the game's description (game.hpp,
// BootAddresses), read when first used. New code reads
// game().main_program().boot itself.
#pragma once

#include <cstdint>

#include "game.hpp"

namespace wiiplay::build {

inline const BootAddresses& boot() { return game().main_program().boot; }

inline const uint32_t& kStackTop = boot().stack_top;
inline const uint32_t& kSdaBase = boot().sda_base;
inline const uint32_t& kSdaBase2 = boot().sda2_base;

// OS globals (small data, r13-relative), from OSArena's accessors.
inline const uint32_t& kArenaLoMem1 = boot().arena_lo_mem1;  // __OSArenaLo
inline const uint32_t& kArenaLoMem2 = boot().arena_lo_mem2;  // s_mem2ArenaLo
inline const uint32_t& kArenaHiMem1 = boot().arena_hi_mem1;  // __OSArenaHi
inline const uint32_t& kArenaHiMem2 = boot().arena_hi_mem2;  // s_mem2ArenaHi

// MEM1's arena starts after the main stack, 32-byte aligned, when no debugger
// is attached (OSInit); MEM2's comes from IOS (0x80003124).
inline const uint32_t kArenaLoMem1Value = (boot().stack_top + 31) & ~31u;

}  // namespace wiiplay::build
