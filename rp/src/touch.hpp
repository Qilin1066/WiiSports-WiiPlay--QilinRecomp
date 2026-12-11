// The Android touch controls (tools/player-kit/android, TouchLayout.java) as
// the player's controls: each of the overlay's buttons is one of settings.hpp's
// Controls, held as its key would be, and its stick is the Nunchuk's, or the
// cross pad's without one. Checked without Android or game data
// (rp/tests/touch_test.cpp); android_touch.cpp keeps what the overlay holds,
// and controls.cpp adds it to player one's.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "settings.hpp"

namespace rp {

// The overlay's controls, as TouchLayout.java numbers them (the same bits there).
enum : uint32_t {
    kTouchA = 1u << 0, kTouchB = 1u << 1, kTouchOne = 1u << 2, kTouchTwo = 1u << 3,
    kTouchPlus = 1u << 4, kTouchMinus = 1u << 5, kTouchHome = 1u << 6, kTouchC = 1u << 7, kTouchZ = 1u << 8,
    kTouchSwingLeft = 1u << 9, kTouchSwingRight = 1u << 10, kTouchSwingUp = 1u << 11, kTouchSwingDown = 1u << 12,
    kTouchThrust = 1u << 13, kTouchNunchukThrust = 1u << 14, kTouchFlick = 1u << 15, kTouchShake = 1u << 16,
    kTouchTwistLeft = 1u << 17, kTouchTwistRight = 1u << 18, kTouchTiltForward = 1u << 19, kTouchTiltBack = 1u << 20,
    kTouchSideways = 1u << 21, kTouchRecentre = 1u << 22,
};

// What the overlay holds: its buttons, and its stick from -100 to 100 (y up).
struct TouchState {
    uint32_t buttons = 0;
    int stick_x = 0, stick_y = 0;
};

// The same as the player's controls: bit(Control) for each held, and the
// Nunchuk's stick, -1 to 1 (y up; 0 without a Nunchuk).
struct TouchHeld {
    uint32_t controls = 0;
    float stick_x = 0, stick_y = 0;
};

inline TouchHeld touch_held(const TouchState& t, bool nunchuk) {
    static constexpr struct {
        uint32_t touch;
        Control control;
    } kMap[] = {
        {kTouchA, kCtlA}, {kTouchB, kCtlB}, {kTouchOne, kCtlOne}, {kTouchTwo, kCtlTwo}, {kTouchPlus, kCtlPlus},
        {kTouchMinus, kCtlMinus}, {kTouchHome, kCtlHome}, {kTouchC, kCtlC}, {kTouchZ, kCtlZ},
        {kTouchSwingLeft, kCtlSwingLeft}, {kTouchSwingRight, kCtlSwingRight}, {kTouchSwingUp, kCtlSwingUp},
        {kTouchSwingDown, kCtlSwingDown}, {kTouchThrust, kCtlThrust}, {kTouchNunchukThrust, kCtlNunchukThrust},
        {kTouchFlick, kCtlFlick}, {kTouchShake, kCtlShake}, {kTouchTwistLeft, kCtlTwistLeft},
        {kTouchTwistRight, kCtlTwistRight}, {kTouchTiltForward, kCtlTiltForward}, {kTouchTiltBack, kCtlTiltBack},
        {kTouchSideways, kCtlSideways}, {kTouchRecentre, kCtlRecentre},
    };
    TouchHeld out;
    for (const auto& m : kMap)
        if (t.buttons & m.touch) out.controls |= 1u << m.control;
    const int x = t.stick_x < -100 ? -100 : t.stick_x > 100 ? 100 : t.stick_x;
    const int y = t.stick_y < -100 ? -100 : t.stick_y > 100 ? 100 : t.stick_y;
    if (nunchuk) {
        out.stick_x = float(x) / 100.0f, out.stick_y = float(y) / 100.0f;
        return out;
    }
    // No Nunchuk: the cross pad, eight ways, once the stick is 40% out; an
    // axis counts within 67.5 degrees of it (sin 22.5 degrees: 0.38).
    const float length = std::sqrt(float(x * x + y * y));
    if (length >= 40.0f) {
        if (float(std::abs(x)) >= 0.38f * length) out.controls |= 1u << (x < 0 ? kCtlLeft : kCtlRight);
        if (float(std::abs(y)) >= 0.38f * length) out.controls |= 1u << (y < 0 ? kCtlDown : kCtlUp);
    }
    return out;
}

}  // namespace rp
