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
#include <cstdint>
#include <vector>

#include "motion.hpp"
#include "settings.hpp"

namespace qilin::host {
class Display;
}

namespace rp {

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
    struct Input {
        Binding::Kind kind;
        uint32_t pad;
        int key;
    };
    struct Press {
        double at, length;
        uint32_t button;    // a pad button
        uint32_t controls;  // or a Wii Remote control (bit(Control))
    };
    struct Point {
        double at;
        float x, y;
    };
    // One player's state between polls.
    struct Player {
        float point_x = 0, point_y = 0;
        float wheel_twist = 0;
        bool sideways = false;
        uint32_t held_before = 0;     // the controls held at the last update
        float stick_mag = 0;          // the right stick's last length, and when it last rested
        double rest_time = 0;
        bool flicking = false;        // a flick under way: the stick moves no pointer until it rests
        motion::GestureCommand wind[2];
        bool golf_addressing = false;   // Golf's swing control is held, addressing or winding the club
        double golf_since = 0, golf_until = 0;  // game time at address and end of follow-through
        motion::GestureCommand golf_stroke;
        uint32_t strike_seq[2] = {0, 0};
        motion::GestureCommand strike[2];
        // A motion controller: its readings turned to 200 a second, the pointer's turning, and
        // its tilt (from gravity) for the twist.
        uint64_t real_ns = 0;
        double real_due = 0;
        motion::Vec3 real_force{0, 0, 1}, real_rate;
        float real_roll = 0;
        bool real = false;
    };
    std::vector<Input> bindings_[kControlCount];
    std::vector<Press> presses_[2];
    std::vector<Point> points_[2];
    bool scripted_second_ = false;
    bool wait_release_ = false;
    bool charge_ = false;  // Wii Play's Charge! under way (held sideways)
    int scene_ = -1;       // the game's scene at the last update (logged as it changes)
    std::array<Player, 4> players_;
    double last_seconds_ = -1;

    uint32_t controls_held(const std::vector<Input>* b, uint32_t pad_buttons, const qilin::host::Display* display, bool keys) const;
};

}  // namespace rp
