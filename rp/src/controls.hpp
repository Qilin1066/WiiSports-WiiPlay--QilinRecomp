// The players' controls, turned each poll into what their Wii Remotes do
// (input.hpp, for wpad.cpp): which controller is whose, the bindings
// (settings.hpp), the pointer, the twist, the strokes, a motion controller's
// sensors, and the scripted input of runs without a player (RP_INPUT,
// RP_POINTER and their second player's RP_INPUT2, RP_POINTER2).
//
// Players: with second_player off, every controller and the keyboard and
// mouse play the first Wii Remote. Otherwise the keyboard and mouse are
// always player one's, and the controllers go to players by the order each
// first had a button pressed (second_player's "second controller": the
// first is player one's too; "first controller": it is player two's), up
// to four, or as the settings choose them (controller1-4).
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include "input.hpp"
#include "settings.hpp"

namespace qilin::host {
class Display;
}

namespace rp {

// The rumble tried from the menu: the controllers buzz for half a second, by Controls::release_all.
void try_rumble();

class Controls {
public:
    // Reads RP_INPUT, RP_INPUT2, RP_POINTER, RP_POINTER2.
    Controls();
    // The bindings' keys looked up (again after the menu changes them).
    void look_up(const Settings& s, const qilin::host::Display* display);
    // After a poll: every remote's input from its player's controls. `seconds`: game time,
    // for the scripts.
    void update(const Settings& s, qilin::host::Display* display, double seconds);
    // Every control let go (the menu open, the app in the background); after it, nothing
    // counts until everything has been let go.
    void release_all(qilin::host::Display* display);

private:
    struct KeyInput {
        int key;
        uint32_t controls;
    };
    struct Press {
        double at, length;
        uint32_t button;    // a pad button
        uint32_t controls;  // or a Wii Remote control (bit(Control))
        uint8_t stick = 0;  // or a pad's stick pushed all the way: 1 to 8, the left's up, down, left, right, then the right's
        int scene = -1;     // `at` counts from the moment the game last began this scene (-1: from the start)
    };
    struct Point {
        double at;
        float x, y;
        int scene = -1;  // as Press::scene: `at` from the moment the game last began this scene
    };
    // One player's state between polls.
    struct Player {
        float point_x = 0, point_y = 0;
        float wheel_twist = 0;
        bool sideways = false;
        uint32_t controller_instance = 0;
        uint32_t held_before = 0;     // the controls held at the last update
        uint32_t recentre_seq = 0;
        motion::GestureCommand wind[2];
        std::optional<double> bowling_since;  // game time at the start of an assisted delivery
        bool golf_addressing = false;   // Golf's swing control is held, addressing or winding the club
        double golf_since = 0, golf_until = 0;  // game time at address and end of follow-through
        motion::GestureCommand golf_stroke;
        uint32_t strike_seq[2] = {0, 0};
        motion::GestureCommand strike[2];
        double wind_since = 0;     // game time the remote's present draw began
        bool wind_keys = false;    // ... drawn by the swing keys (not the right stick, nor an assist)
        bool swing_lock = false;   // a key stroke struck by a change of keys: the rest draw nothing until let go
        // The right stick's swing: held out (the way it went, snapped to eight, and how far at most).
        bool stroke_out = false;
        float stroke_x = 0, stroke_y = 0, stroke_peak = 0;
        double grip_until = 0;     // game time B is held to (Frisbee's throw)
        // HOME pressed: the HOME Button Menu taken to be open, the remote pointing at the screen and the
        // right stick turning it, until HOME again or a new scene. (HOME held at the last update.)
        bool home_pointer = false, home_before = false;
        double centre_since = -1;  // game time Canoeing's recentre (the cross pad's down) began; -1: none
        double pedal_next = 0;     // game time of Cycling's next pedal stroke on the right stick (0: not pedalling)
        size_t pedal_hand = 0;     // ... and the hand that strokes it (0 the remote, 1 the Nunchuk)
        bool flick_out = false;    // the right stick pushed up to flick (held sideways), not yet back
        // A motion controller: its readings turned to 200 a second, the pointer's turning, and
        // its tilt (from gravity) for the twist.
        uint32_t motion_instance = 0;
        uint64_t real_ns = 0;
        double real_due = 0;
        motion::Vec3 real_force{0, 0, 1}, real_rate;
        float real_roll = 0;
        bool real = false;
        // Which way is up in the controller's own axes (its gyroscope's turns, pulled towards its
        // accelerometer's gravity): the pointer turns about the room's up and across, not the pad's.
        motion::Vec3 real_up{0, 0, 1};
        // The gyroscope's resting offset, learnt while the controller lies still (`still_*`: the
        // stillness so far, its turning summed and how long, and the acceleration it began with).
        motion::Vec3 gyro_bias, still_sum, still_force;
        double still_time = 0;
    };
    // Each physical pad or mouse bit can activate several logical controls.
    std::array<uint32_t, 32> pad_controls_{}, mouse_controls_{};
    std::array<uint32_t, kControlCount> analog_triggers_{};
    std::vector<KeyInput> key_controls_;
    std::array<std::vector<RealSample>, kRemotes> real_out_;
    std::vector<Press> presses_[2];
    std::vector<Point> points_[2];
    bool scripted_second_ = false;
    bool wait_release_ = false;
    // Every button let go but a stick or trigger still off centre: since when (unset: not so). One that
    // rests there (drift, a trigger resting at mid-range) stops holding the gate after a moment.
    std::optional<std::chrono::steady_clock::time_point> analog_wait_since_;
    bool focused_ = true;  // the window had the input focus at the last update
    bool sideways_scene_ = false;  // the scene's preset holds the remote sideways (Charge!, Wakeboarding)
    int scene_ = -1;       // the game's scene at the last update (logged as it changes)
    std::array<double, 64> scene_began_{};  // the game time each scene (below 64) last began at, -1 before it has (Press::scene)
    bool nunchuk_ = false;   // the Nunchuk plugged in at the last update (logged as it changes)
    int chosen_sport_ = -1;  // Wii Sports Resort's sport chosen in its menu at the last update (logged as it changes)
    int home_open_ = -2;   // the HOME Button Menu open at the last update (controls.cpp's home_menu_open; logged)
    // The sticks' style (settings.hpp's Sticks): the settings' at the start and whenever the menu changes it,
    // stepped on by the stick_style control meanwhile.
    unsigned sticks_ = 0;
    int sticks_setting_ = -1;
    double home_until_ = 0;  // game time HOME is held to (the settings menu's HOME button)
    std::array<Player, 4> players_;

    uint32_t controls_held(uint32_t pad_buttons, const qilin::host::Display* display, bool keys) const;
};

}  // namespace rp
