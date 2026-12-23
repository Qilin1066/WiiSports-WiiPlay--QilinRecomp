// The settings menu's Miis page: a Mii maker over the database the three
// games share (mii_db.hpp). It lists the Miis; makes, copies, deletes and
// randomises them; edits the name, creator, gender, birthday, favourite
// colour, height, weight and every face part within the ranges RFL accepts;
// repairs a Mii the games would skip; puts back an earlier copy of the database
// (its save history); imports a dropped RFL_DB.dat or single
// .mii files and exports both for a Wii, Dolphin or a Mii tool.
//
// Changes are saved to the shared database (the one before kept in its save
// history) and reach a game the next time it starts: RFL reads the database
// once, when the game starts, so a game that is running keeps the Miis it
// read. Its own later writes (the hidden Miis) keep the saved changes.
//
// Runs on the main thread, inside the menu's ImGui window. Runtime code: no std::format.
#pragma once

namespace rp {

// Draws the page (in an open tab item).
void mii_page();

}  // namespace rp
