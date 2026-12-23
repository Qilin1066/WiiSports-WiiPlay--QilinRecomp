// The Android touch controls' bridge (rp/src/android_touch.cpp) and their
// mapping to the player's controls (touch.hpp), with no Android, window or disc.
#include <cstdio>

#include "android_touch.hpp"

namespace touch = rp::android_touch;
using namespace rp;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
constexpr uint32_t bit(Control c) { return 1u << c; }
}  // namespace

int main() {
    // Off until the launcher's choice and the app's resume arrive, and blocked until the main thread first ticks.
    touch::set_input(kTouchA, 0, 0);
    check(touch::held(false).controls == 0, "nothing reaches the game before the overlay is configured and resumed");
    touch::configure(true, true);
    touch::set_resumed(true);
    touch::update_ui(false, false);
    touch::set_input(kTouchA | kTouchB | kTouchOne | kTouchTwo | kTouchPlus | kTouchMinus | kTouchHome, 0, 0);
    check(touch::held(false).controls == (bit(kCtlA) | bit(kCtlB) | bit(kCtlOne) | bit(kCtlTwo) | bit(kCtlPlus) | bit(kCtlMinus) | bit(kCtlHome)),
          "the remote's buttons are its controls");
    touch::set_input(kTouchSwingLeft | kTouchThrust | kTouchFlick | kTouchShake | kTouchTwistRight | kTouchTiltBack | kTouchSideways |
                         kTouchRecentre, 0, 0);
    check(touch::held(false).controls == (bit(kCtlSwingLeft) | bit(kCtlThrust) | bit(kCtlFlick) | bit(kCtlShake) | bit(kCtlTwistRight) |
                                          bit(kCtlTiltBack) | bit(kCtlSideways) | bit(kCtlRecentre)),
          "the motion shortcuts are the desktop's controls, drawn back while held and struck when let go");
    touch::set_input(kTouchC | kTouchZ | kTouchNunchukThrust, 60, -80);
    TouchHeld h = touch::held(true);
    check(h.controls == (bit(kCtlC) | bit(kCtlZ) | bit(kCtlNunchukThrust)) && h.stick_x == 0.6f && h.stick_y == -0.8f,
          "with a Nunchuk the stick is its stick, with C, Z and its thrust");
    check(touch::ui_state() == 2, "the overlay is told the remote has a Nunchuk (C and Z shown)");
    touch::set_input(0, 100, 0);
    h = touch::held(false);
    check(h.controls == bit(kCtlRight) && h.stick_x == 0 && h.stick_y == 0 && touch::ui_state() == 0,
          "without a Nunchuk the stick is the cross pad");
    touch::set_input(0, -71, 71);
    check(touch::held(false).controls == (bit(kCtlLeft) | bit(kCtlUp)), "the cross pad's diagonals");
    touch::set_input(0, 92, -30);
    check(touch::held(false).controls == bit(kCtlRight), "near an axis, one direction only");
    touch::set_input(0, 20, 30);
    check(touch::held(false).controls == 0, "a stick near its middle presses no direction");
    touch::set_input(0, 500, -500);
    h = touch::held(true);
    check(h.stick_x == 1.0f && h.stick_y == -1.0f, "the stick is clamped");
    // A scene that steers or aims the remote with the stick (controls.cpp's presets): a stick without a Nunchuk.
    touch::set_input(kTouchB, -50, 25);
    h = touch::held(false, true);
    check(h.controls == bit(kCtlB) && h.stick_x == -0.5f && h.stick_y == 0.25f && touch::ui_state() == 4,
          "without a Nunchuk the stick can still be a stick (no cross pad, no C and Z shown)");
    h = touch::held(false, true, true);
    check(touch::ui_state() == (4 | 8), "a stick that steers a sideways remote is labelled as steering");
    h = touch::held(true, true, true);
    check(touch::ui_state() == 2, "with a Nunchuk the stick is its stick, neither angle nor steer");
    touch::set_input(kTouchA | kTouchSwingUp, -100, 100);
    h = touch::held(false, true);
    check(h.controls == (bit(kCtlA) | bit(kCtlSwingUp)) && h.stick_x == -1.0f && h.stick_y == 1.0f,
          "the buttons and the stick are read from the same touch");

    // Tap: a touch on the picture aims, and clicks (A) unless the overlay says "aim".
    check(touch::tap_clicks(), "a tap clicks by default (as on iPadOS)");
    touch::configure(true, false);
    check(!touch::tap_clicks() && touch::held(false).controls == 0, "Tap: aim leaves the click out, and changing it lets go of everything");
    touch::configure(false, false);
    check(touch::tap_clicks(), "with the touch controls off, a touch is the mouse it always was");

    // Settings: the menu has the input while it's open, and until the main thread has seen the request.
    touch::configure(true, true);
    touch::set_input(kTouchA, 0, 0);
    touch::request_menu();
    touch::update_ui(false, false);
    check(touch::held(false).controls == 0, "a pending Settings request holds the game's input back");
    check(touch::take_menu_request() && !touch::take_menu_request(), "the Settings button toggles the menu once");
    touch::update_ui(true, true);
    check(touch::ui_state() == 1 && touch::held(false).controls == 0, "the open menu takes every touch, and lets the held ones go");
    touch::update_ui(false, false);
    touch::set_input(kTouchB, 0, 0);
    check(touch::held(false).controls == bit(kCtlB), "closed again, the overlay plays");
    touch::set_resumed(false);
    check(touch::held(false).controls == 0, "in the background nothing is held");
    touch::set_resumed(true);
    check(touch::held(false).controls == 0, "back in front, nothing held before is held still");
    touch::configure(false, true);
    touch::set_input(kTouchA, 100, 0);
    check(touch::held(false).controls == 0, "with the touch controls off, the overlay holds nothing (a controller plays)");
    touch::request_menu();
    check(touch::take_menu_request(), "Settings works with the touch controls off too");
    return failures ? 1 : 0;
}
