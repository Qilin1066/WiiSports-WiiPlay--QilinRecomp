// What the player does, for the guest's Wii Remotes (wpad.cpp): written by
// the main thread after each poll (controls.cpp, from the bindings in
// settings.hpp), read by the remotes' 200-a-second sampling on the guest's
// side, under one lock.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>

#include "motion.hpp"

namespace rp {

constexpr unsigned kRemotes = 4;

// One remote's player.
struct RemoteInput {
    bool present = false;            // a player has this remote (the first always does)
    uint16_t buttons = 0;            // WPAD's core button bits, as the remote's own (the cross pad as it lies in the hand)
    bool c = false, z = false;       // the Nunchuk's buttons
    float stick_x = 0, stick_y = 0;  // the Nunchuk's stick, -1 to 1 (y up)
    float point_x = 0, point_y = 0;  // where it points: -1 to 1 across the picture (y up)
    bool pointer_on = true;          // at the screen at all
    float twist = 0;                 // turned about where it points, radians (right side down: positive)
    float tilt = 0;                  // tipped about the player's left-right line, radians (its top towards the
                                     // player: positive; nose up, or held sideways, leaning back)
    float nunchuk_twist = 0, nunchuk_tilt = 0;  // the Nunchuk's hold, alike
    bool sideways = false;           // held like a NES pad (twist steers)
    bool nunchuk = false;            // a Nunchuk plugged in
    motion::Vec3 turn;               // virtual gyro from the right stick, radians per second
    uint32_t recentre_seq = 0;       // reset the accumulated virtual rotation
    bool native = false, motion_plus = false;
    bool native_idle = false;        // a real remote lying idle while the others play: the pointer and Nunchuk are virtual
    std::array<motion::Dot, 4> dots{};  // physical IR camera reports
    motion::Vec3 nunchuk_force{0, 0, 1};  // physical Nunchuk, in body axes and g
    // Strokes: [0] the remote, [1] the Nunchuk. `wind`: one being drawn back
    // now (its control held; none: nothing); a new `strike_seq` starts
    // `strike` (from where it was drawn back to, if the same kind).
    motion::GestureCommand wind[2];
    motion::GestureCommand strike[2];
    uint32_t strike_seq[2] = {0, 0};
    // A controller with motion sensors: its readings (g_real_samples) are
    // the remote's accelerometer and gyroscope.
    bool real = false;
};
// A motion-sensing controller's reading, in the remote's own axes (motion.hpp
// Body::Real), queued at the remote's 200 a second.
struct RealSample {
    motion::Vec3 force_g, rate;
};

inline std::mutex g_input_lock;
inline std::array<RemoteInput, kRemotes> g_remote_input;
inline std::array<std::deque<RealSample>, kRemotes> g_real_samples;  // (oldest first)

// Whether the guest wants each remote to rumble.
inline std::array<std::atomic<bool>, kRemotes> g_rumble{};

}  // namespace rp
