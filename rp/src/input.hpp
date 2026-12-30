// What the player does, for the guest's Wii Remotes (wpad.cpp): written by
// the main thread after each poll (controls.cpp, from the bindings in
// settings.hpp), read by the remotes' 200-a-second sampling on the guest's
// side, under one lock.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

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
    bool upright = false;            // held pointing up, its face to the player (motion.hpp's upright: twist leans it)
    bool nunchuk = false;            // a Nunchuk plugged in
    motion::Vec3 turn;               // virtual gyro from the right stick, radians per second
    uint32_t recentre_seq = 0;       // reset the accumulated virtual rotation
    bool native = false, motion_plus = false;
    int battery = -1;                // a real remote's battery, percent (-1: not told, a virtual remote: full)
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
    uint32_t motion_instance = 0;
};
// A motion-sensing controller's reading, in the remote's own axes (motion.hpp
// Body::Real), queued at the remote's 200 a second.
struct RealSample {
    motion::Vec3 force_g, rate;
};

inline std::mutex g_input_lock;
inline std::array<RemoteInput, kRemotes> g_remote_input;
inline std::array<std::deque<RealSample>, kRemotes> g_real_samples;  // (oldest first)

// With g_input_lock held, publish the input and the matching sensor reports.
inline void publish_real_motion(const std::array<RemoteInput, kRemotes>& input,
                                const std::array<std::vector<RealSample>, kRemotes>& readings,
                                const std::array<bool, kRemotes>& discard) {
    constexpr size_t kPendingReports = 9;  // one report now, up to 40 ms still queued
    for (size_t i = 0; i < kRemotes; ++i) {
        auto& queue = g_real_samples[i];
        if (discard[i] || input[i].motion_instance != g_remote_input[i].motion_instance) queue.clear();
        const auto& samples = readings[i];
        const size_t take = std::min(samples.size(), kPendingReports);
        while (queue.size() + take > kPendingReports) queue.pop_front();
        queue.insert(queue.end(), samples.end() - take, samples.end());
    }
    g_remote_input = input;
}


// After the menu or another window the game gets nothing until all is let go (the press that closed the menu isn't
// play). But a worn button may never rest, and a key may be held for another program: after this long what is still
// held counts as it is, where the game would otherwise have stayed without any input for good.
class LetGo {
public:
    static constexpr uint64_t kMostMs = 1500;
    // Something is to be let go first (again): said at each pass while it is so.
    void ask() { waiting_ = true, since_ms_ = 0; }
    bool waiting() const { return waiting_; }
    // A look at the controls; whether the game is to have nothing of this one.
    bool look(bool any_held, uint64_t now_ms) {
        if (!waiting_) return false;
        if (since_ms_ == 0) since_ms_ = now_ms ? now_ms : 1;
        if (!any_held || now_ms - since_ms_ >= kMostMs) waiting_ = false;
        return true;
    }

private:
    bool waiting_ = false;
    uint64_t since_ms_ = 0;
};

// A key or button that does its thing once a press: `down` at every look, true at the look that finds it newly down.
class Press {
public:
    bool look(bool down) {
        const bool before = down_;
        down_ = down;
        return down && !before;
    }

private:
    bool down_ = false;
};

// A remote's motor as the game sets it. One put on and off again between two looks of the main thread (a short
// knock) is still given on once: only the last value was looked at, and the knock was never felt.
class Motor {
public:
    void store(bool on, std::memory_order = std::memory_order_relaxed) {
        if (on) knock_.store(true, std::memory_order_relaxed);
        on_.store(on, std::memory_order_release);
    }
    bool load(std::memory_order = std::memory_order_relaxed) const { return on_.load(std::memory_order_relaxed); }
    // The main thread's look: on now, or was since the last one.
    bool take() {
        const bool on = on_.load(std::memory_order_acquire);
        return knock_.exchange(false, std::memory_order_relaxed) || on;
    }

private:
    std::atomic<bool> on_{false}, knock_{false};
};

// Whether the guest wants each remote to rumble.
inline std::array<Motor, kRemotes> g_rumble{};

// The aiming height KPAD has for a remote (wpad.cpp: what the game set with KPADSetSensorHeight, else
// the console's sensor bar's), for a real remote's pointer worked out from its own camera's dots.
double kpad_sensor_height(unsigned remote);

// Between the settings menu and the controls, both on the main thread: HOME pressed on player one's
// remote once the menu has closed (a pad's Guide button is often the system's: Steam's, the Xbox
// Game Bar's, the PlayStation button's, and never reaches the game); and what the controls have to
// say on screen (a stick style chosen by its binding), shown by the menu as its notices are.
struct ControlRequests {
    bool press_home = false;
    std::string notice;
};
inline ControlRequests g_control_requests;

}  // namespace rp
