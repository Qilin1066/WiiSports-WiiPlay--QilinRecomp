// Where this port keeps what it writes (saves, settings, the pipeline cache).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <filesystem>

namespace qilin::host {

// The game this program is (one project builds several): the name of its
// data folder ("wiiplay") and what the system calls it ("Wii Play": the sound
// mixer, the window's application name). Set first thing in main, before
// user_folder() is asked.
void set_app(const char* folder, const char* title);
const char* app_title();

// The game's data folder, as the other Qilin recomps keep theirs:
// qilin/<folder> (set_app) in the platform's per-user application data (Windows:
// %LOCALAPPDATA%; macOS: ~/Library/Application Support; iPadOS and iOS: the
// app's Documents, which the Files app shows; elsewhere $XDG_DATA_HOME or
// ~/.local/share), or RP_SAVE_DIR if set. Created
// if missing. Up to v0.17.0 it was SDL's folder for Qilin/WiiSports-WiiPlay-QilinComp:
// what's there moves here once.
std::filesystem::path user_folder();

}  // namespace qilin::host
