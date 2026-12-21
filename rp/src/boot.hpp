// Booting the game (boot.cpp).
#pragma once

#include <filesystem>
#include <span>
#include <string>

#include "qilin/rt/system.hpp"

namespace rp {

// The game's main.dol (checked against its description's build, game.hpp)
// into MEM1, and the boot information in low memory. `folder` holds the extracted disc: sys/, files/
// (or DATA/sys/, DATA/files/: Dolphin's Extract Entire Disc). Missing, moved or incomplete: a fatal
// error saying so, and what to do.
void load_game(const std::filesystem::path& folder);

// __start, natively: registers, data, DBInit, OSInit, constructors, main, exit.
[[noreturn]] void start_game();

// Each library's replacements (os.cpp, ...).
std::span<const qilin::rt::Provided> os_replacements();
std::span<const qilin::rt::Provided> dvd_replacements();
std::span<const qilin::rt::Provided> vi_replacements();
// The console settings the game reads (sc.cpp), from the settings file; before the game starts.
void set_console(unsigned language, bool widescreen, unsigned sound, bool eurgb60 = true);
std::span<const qilin::rt::Provided> sc_replacements();
std::span<const qilin::rt::Provided> wpad_replacements();
std::span<const qilin::rt::Provided> nand_replacements();
// The flash's folder and the shared Miis, ready (nand.cpp): before the game
// starts, as the games reach NAND (RFL opens its database) without NANDInit.
void nand_init();
// What to tell the player about the last save that couldn't be written (a full disk, a read-only
// folder), once: empty if none since the last call (nand.cpp; the window's thread asks each frame).
std::string take_save_warning();
std::span<const qilin::rt::Provided> exec_replacements();   // OSExecl: Resort's MotionPlus movie (exec.cpp)
std::span<const qilin::rt::Provided> nwc24_replacements();  // WiiConnect24, offline (nwc24.cpp)

}  // namespace rp
