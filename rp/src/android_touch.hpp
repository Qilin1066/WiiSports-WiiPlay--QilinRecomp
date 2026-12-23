// The Android app's touch controls and Settings button (tools/player-kit/android):
// what the overlay holds, written by Android's UI thread through JNI
// (android_touch.cpp), read by the main thread at each Controls::update, as
// the keyboard's keys are (touch.hpp turns it into the player's controls).
// Settings opens and closes the settings menu on the main thread. Compiled
// into Android's runtime, and into rp_touch_test on every system.
#pragma once

#include "touch.hpp"

namespace rp::android_touch {

// Main thread, at Controls::update for player one: what the overlay holds,
// nothing while it's off, the app is in the background or the menu has it.
// `nunchuk`: the remote has one (the stick is its stick; else the cross pad). `analog`: without
// one, the stick is still wanted as a stick (it steers or aims the remote: controls.cpp's presets).
// `steer`: of those, the remote is held sideways and the stick steers it (the overlay's "Steer" label;
// otherwise "Angle").
TouchHeld held(bool nunchuk, bool analog = false, bool steer = false);
// Whether a touch on the picture clicks (the remote's A) as well as aiming
// the pointer: the overlay's Tap toggle ("Tap: A" or "Tap: aim").
bool tap_clicks();
// Main thread, after the menu's tick: whether its menu is open (or
// opening), and whether the game's input is held back.
void update_ui(bool settings, bool blocked);
bool take_menu_request();  // the Settings button was pressed (once)
// From the overlay (Android's UI thread).
void set_input(int buttons, int x, int y);
void configure(bool touch, bool tap_a);
void set_resumed(bool resumed);
void request_menu();
// For the overlay: 1 the settings menu is open, 2 the remote has a Nunchuk, 4 without one the stick
// steers or angles the remote (a stick, not the cross pad: its label can say so).
int ui_state();

}  // namespace rp::android_touch
