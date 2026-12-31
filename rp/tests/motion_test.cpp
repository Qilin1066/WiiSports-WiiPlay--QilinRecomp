// The Wii Remote's emulated sensors (rp/src/motion.hpp) against the math the
// games' own libraries do with them: KPAD's (acceleration, the pointer from
// the camera's dots, the twist from both) and KMPLS's (MotionPlus: the pose
// from the gyroscope's turns), written out here from the SDK's behaviour.
#include "motion.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include "qilin/host/wii_ir.h"

using namespace rp::motion;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
bool near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

// ---- KPAD, as far as these tests need it
struct Kpad {
    double sensor_height = 0.2;  // the bar below the screen
    // KPADStatus acc: (-X, -Z, Y) over the gravity unit.
    static Vec3 acc(const int16_t c[3], int one_g) { return {-double(c[0]) / one_g, -double(c[2]) / one_g, double(c[1]) / one_g}; }
    // calc_acc_horizon's target: the acceleration across the remote, turned so level is (1, 0).
    static bool acc_horizon(Vec3 a, double& hx, double& hy) {
        const double n = std::sqrt(a.x * a.x + a.y * a.y);
        if (n == 0 || n >= 2) return false;
        const double ax = a.x / n, ay = a.y / n;
        hx = -ay, hy = -ax;  // accXY_nrm_hori (0, -1)
        return true;
    }
    // calc_acc_vertical: how far it points from straight up or down (x > 0.7 for the pointer to count).
    static double vertical_x(Vec3 a) {
        const double xy = std::sqrt(a.x * a.x + a.y * a.y), n = std::sqrt(xy * xy + a.z * a.z);
        return xy / n;
    }
    // From two dots, with the acceleration's horizon choosing their order (select_2obj_first):
    // the pointer (pos) and the twist (horizon). False if KPAD would not take them.
    bool read(const std::array<Dot, 4>& d, double hx, double hy, double& px, double& py, double& ox, double& oy) const {
        if (!d[0].size || !d[1].size) return false;
        double c[2][2];
        for (int i = 0; i < 2; ++i) {
            c[i][0] = d[static_cast<size_t>(i)].x * 2.0 / 1024 - 1023.0 / 1024;
            c[i][1] = d[static_cast<size_t>(i)].y * 2.0 / 1024 - 767.0 / 1024;
            if (std::fabs(c[i][0]) >= 0.95 || std::fabs(c[i][1]) >= 0.70) return false;  // kobj_frame
        }
        double vx = c[1][0] - c[0][0], vy = c[1][1] - c[0][1];
        const double len = std::sqrt(vx * vx + vy * vy);
        const double dist = (0.2 / kCameraTan) / len;  // kp_dist_vv1 / length: metres
        if (dist <= 0.2 / kCameraTan || dist >= 4.0) return false;  // err_dist_min, max (1 + sensitivity 3)
        vx /= len, vy /= len;
        double hori_x = vx, hori_y = -vy;  // sec_nrm_hori (1, 0)
        const double agree = hx * hori_x + hy * hori_y;
        if (std::fabs(agree) <= 0.9) return false;
        if (agree < 0) vx = -vx, vy = -vy, hori_x = -hori_x, hori_y = -hori_y;
        ox = hori_x, oy = hori_y;
        // calc_dpd_variable: the middle, turned back by the dots' tilt, from the aiming point, scaled.
        const double mx = (c[0][0] + c[1][0]) / 2, my = (c[0][1] + c[1][1]) / 2;
        const double f1 = vx, f2 = -vy;
        const double rx = f1 * mx - f2 * my, ry = f2 * mx + f1 * my;
        const double scale = pointer_scale(sensor_height);
        const double wx = (0 - rx) * scale, wy = (sensor_height - ry) * scale;
        px = wx, py = wy;  // accXY_nrm_hori (0, -1): as it is
        return true;
    }
};

// ---- KMPLS: the pose from MotionPlus, turned about its own right, down and forward axes
struct Kmpls {
    Vec3 X, Y, Z;  // the remote's right, down and forward, in KMPLS's world (right, down, forward)
    static double rate(uint16_t raw, bool slow) {  // degrees a second, from the calibration wpad.cpp reports
        return (raw - double(kGyroZero)) * (slow ? double(kGyroSlowDegrees) / kGyroSlowScale : double(kGyroFastDegrees) / kGyroFastScale);
    }
    void step(const uint16_t g[3], const bool slow[3], double dt) {
        const double a = rate(g[0], slow[0]) * kPi / 180 * dt, b = rate(g[1], slow[1]) * kPi / 180 * dt,
                     c = rate(g[2], slow[2]) * kPi / 180 * dt;
        Vec3 x = X, y = Y, z = Z;
        y = y + a * Z, z = z - a * Y;  // pitch
        Vec3 x2 = x, z2 = z;
        z2 = z + b * X, x2 = x - b * Z;  // yaw
        x = x2, z = z2;
        Vec3 x3 = x + c * y, y3 = y - c * x;  // roll
        X = x3 * (1 / x3.length()), Y = y3 * (1 / y3.length()), Z = z * (1 / z.length());
    }
    static Vec3 world(Vec3 v) { return {v.x, -v.z, v.y}; }  // ours (right, forward, up) to KMPLS's
    void set(const Pose& p) { X = world(p.right()), Y = world(p.up() * -1.0), Z = world(p.forward()); }
};

void test_rest() {
    Pose flat;
    int16_t c[3];
    accelerometer(flat, {}, kAccOneG, c);
    check(c[0] == 0 && c[1] == 0 && c[2] == kAccOneG, "flat and still: 1 g out of the face");
    const Vec3 a = Kpad::acc(c, kAccOneG);
    check(near(a.x, 0, 1e-9) && near(a.y, -1, 1e-9) && near(a.z, 0, 1e-9), "KPAD reads (0, -1, 0), its reset value");
    // Pointing straight up: 1 g along Y, towards its back.
    Pose up;
    up.q = Quat::axis_angle({1, 0, 0}, kPi / 2);
    accelerometer(up, {}, kAccOneG, c);
    check(c[1] == -kAccOneG && c[2] == 0, "pointing up: 1 g along its length");
    check(Kpad::vertical_x(Kpad::acc(c, kAccOneG)) < 0.7, "and KPAD stops trusting the pointer");
    accelerometer(flat, {0, 0, 50 * kGravity}, kAccOneG, c);
    check(c[2] == kAccMax, "a hard push saturates at the 10-bit top");
    int16_t n[3];
    accelerometer(flat, {}, kNunchukOneG, n);
    check(n[2] == kNunchukOneG, "the Nunchuk's own scale");
}

void test_pointer() {
    Kpad k;
    double worst = 0;
    int read = 0, tried = 0, missed = 0;
    for (double roll : {0.0, 0.5, -0.9, 1.4}) {
        for (double x = -1; x <= 1.001; x += 0.25)
            for (double y = -1; y <= 1.001; y += 0.25) {
                const Pose p = aim(x, y, roll, k.sensor_height);
                int16_t c[3];
                accelerometer(p, {}, kAccOneG, c);
                double hx = 0, hy = 0, px = 0, py = 0, ox = 0, oy = 0;
                ++tried;
                if (!Kpad::acc_horizon(Kpad::acc(c, kAccOneG), hx, hy) || !k.read(camera(p), hx, hy, px, py, ox, oy)) {
                    std::printf("  not read: twist %.2f at (%.2f, %.2f)\n", roll, x, y);
                    continue;
                }
                ++read;
                worst = std::max({worst, std::fabs(px - x), std::fabs(py - y)});
                // The twist the dots show is the one the accelerometer feels.
                if (std::fabs(ox - hx) > 0.02 || std::fabs(oy - hy) > 0.02) {
                    std::printf("  twist %.2f at (%.2f, %.2f): dots (%.3f, %.3f), accelerometer (%.3f, %.3f)\n", roll, x, y, ox, oy, hx, hy);
                    worst = 9;
                }
            }
    }
    std::printf("  %d of %d poses read, worst pointer error %.4f\n", read, tried, worst);
    check(missed == 0 && read > tried * 9 / 10, "every point of the screen, and all but its far corners twisted, gives KPAD two dots it takes");
    check(worst < 0.01, "KPAD's pointer is where it was aimed (to a hundredth of the screen)");
    // Its horizon: level at no twist, turned with it.
    {
        const Pose p = aim(0, 0, 0.6, k.sensor_height);
        int16_t c[3];
        accelerometer(p, {}, kAccOneG, c);
        double hx = 0, hy = 0, px = 0, py = 0, ox = 0, oy = 0;
        Kpad::acc_horizon(Kpad::acc(c, kAccOneG), hx, hy);
        check(k.read(camera(p), hx, hy, px, py, ox, oy) && near(std::atan2(oy, ox), 0.6, 0.02),
              "KPAD's horizon is the twist (right side down: positive)");
    }
    {
        double cx, cy;
        check(dots_centre(aim(0, 0, 0, 0.2), cx, cy) && near(cx, 0, 0.003) && near(cy, 0.2, 0.003),
              "the screen's middle: the dots at the sensor height's point");
    }
    // Pointing well away: no dots.
    check(!camera(aim(4, 0, 0, 0.2))[0].size, "pointing far off the screen: the camera sees nothing");
}

void test_sideways() {
    const Pose p = sideways(0);
    int16_t c[3];
    accelerometer(p, {}, kAccOneG, c);
    check(c[2] == kAccOneG && c[0] == 0 && c[1] == 0, "sideways and level: still 1 g out of the face");
    accelerometer(sideways(0.5), {}, kAccOneG, c);
    // Turned clockwise like a wheel: the pointing end (on the left) rises, so the push holding it up
    // has a part along its length, towards the front: -Y.
    check(c[1] < -40 && c[0] == 0, "steered right: the pointing end rises");
}

void test_gyroscope() {
    uint16_t g[3];
    bool slow[3];
    gyroscope({100 * kPi / 180, 0, 0}, g, slow);
    check(g[0] == kGyroZero + 2000 && slow[0], "100 degrees a second nose up: slow mode, 20 counts a degree");
    gyroscope({0, 0, -1000 * kPi / 180}, g, slow);
    check(!slow[1] && near(Kmpls::rate(g[1], slow[1]), 1000, 0.5), "1000 degrees a second nose right: fast mode, read back by the calibration");
    gyroscope({0, 0, 0}, g, slow);
    check(g[0] == kGyroZero && g[1] == kGyroZero && g[2] == kGyroZero && slow[0] && slow[1] && slow[2], "still: zero, slow");

    // KMPLS follows the remote through turns about every axis.
    const struct {
        const char* what;
        Vec3 axis;  // world
    } turns[] = {{"turned right", {0, 0, -1}}, {"tipped up", {1, 0, 0}}, {"twisted", {0, 1, 0}}, {"all at once", {0.6, 0.48, -0.64}}};
    for (const auto& t : turns) {
        Body b;
        Pose start = aim(0, 0, 0, 0.2);
        b.reset(start);
        Kmpls m;
        m.set(start);
        Pose target = start;
        const Vec3 axis = t.axis * (1 / t.axis.length());
        for (int i = 0; i < 300; ++i) {
            target.q = (Quat::axis_angle(axis, 1.2 * kPi / kSampleHz) * target.q).normalized();  // 216 degrees a second
            b.step(target, {});
            uint16_t raw[3];
            bool sl[3];
            gyroscope(b.rate(), raw, sl);
            m.step(raw, sl, 1 / kSampleHz);
        }
        for (int i = 0; i < 40; ++i) {  // and settles
            b.step(target, {});
            uint16_t raw[3];
            bool sl[3];
            gyroscope(b.rate(), raw, sl);
            m.step(raw, sl, 1 / kSampleHz);
        }
        Kmpls want;
        want.set(b.pose());
        const double err = std::max({(m.X - want.X).length(), (m.Y - want.Y).length(), (m.Z - want.Z).length()});
        std::printf("  %s: KMPLS's pose off by %.4f\n", t.what, err);
        char what[96];
        std::snprintf(what, sizeof what, "MotionPlus, %s 1.5 turns: KMPLS's pose is the remote's", t.what);
        check(err < 0.03, what);
    }
}

void test_gestures() {
    // A swing to the right: hard enough to saturate, turning nose right, ending at rest.
    Body b;
    const Pose rest = aim(0, 0, 0, 0.2);
    b.reset(rest);
    b.strike({Gesture::swing, 1, 0, 1});
    double peak = 0, max_y = 0, yaw_peak = 0;
    int steps = 0;
    while (b.busy() && steps < 400) {
        b.step(rest, {});
        ++steps;
        int16_t c[3];
        accelerometer_body(b.force_g(), kAccOneG, c);
        const Vec3 a = Kpad::acc(c, kAccOneG);
        peak = std::max(peak, a.length());
        max_y = std::max(max_y, double(c[1]));
        uint16_t g[3];
        bool sl[3];
        gyroscope(b.rate(), g, sl);
        yaw_peak = std::max(yaw_peak, Kmpls::rate(g[1], sl[1]));
    }
    std::printf("  swing: %d reports, peak %.2f g, yaw %.0f degrees a second\n", steps, peak, yaw_peak);
    check(steps > 80 && steps < 250, "a tapped swing: the stroke at once and an unhurried recovery, under a second and a quarter");
    check(peak > 3.4, "a strong swing saturates KPAD's 3.4 g, as a real one does");
    check(max_y > 300, "pulled hard towards the elbow along its length, +Y (the arc's inward pull)");
    check(yaw_peak > 900 && yaw_peak < 1800, "the stroke turns nose right at a real swing's speed, in MotionPlus's fast range");
    for (int i = 0; i < 10; ++i) b.step(rest, {});
    check(near(b.force_g().length(), 1, 0.02) && b.rate().length() < 0.01, "and comes back to rest: gravity alone, not turning");

    // A slow swing stays gentle.
    b.reset(rest);
    b.strike({Gesture::swing, 0, 1, 0});
    double gentle = 0;
    while (b.busy()) {
        b.step(rest, {});
        gentle = std::max(gentle, b.force_g().length());
    }
    std::printf("  weak swing: peak %.2f g\n", gentle);
    check(gentle < 3.0 && gentle > 1.1, "a weak swing up: felt, not saturated");

    // A backswing while held: slow (no stroke the wrong way for a recogniser to see), then the
    // stroke from there when let go, faster and longer than from rest.
    b.reset(rest);
    double wind_peak = 0, wind_yaw = 0;
    for (int i = 0; i < 80; ++i) {
        b.wind({Gesture::swing, -1, 0, 1}, i / kSampleHz);
        b.step(rest, {});
        wind_peak = std::max(wind_peak, b.force_g().length());
        wind_yaw = std::max(wind_yaw, std::fabs(b.rate().z) * 180 / kPi);
    }
    std::printf("  backswing: peak %.2f g, %.0f degrees a second\n", wind_peak, wind_yaw);
    check(wind_peak < 2.2 && wind_yaw < 400, "the draw back is unhurried: under 2.2 g, under 400 degrees a second");
    b.strike({Gesture::swing, -1, 0, 1});
    double turned = 0;
    while (b.busy()) {
        b.step(rest, {});
        turned = std::max(turned, b.rate().z);  // nose left: about up
    }
    check(turned * 180 / kPi > 900, "let go: the stroke the other way, fast");

    // A punch: forward then stopped, along the remote's length.
    b.reset(rest);
    b.strike({Gesture::thrust, 0, 0, 1});
    double fwd = 0, back = 0;
    while (b.busy()) {
        b.step(rest, {});
        fwd = std::max(fwd, b.force_g().y);
        back = std::min(back, b.force_g().y);
    }
    std::printf("  thrust: %.2f g forward, %.2f g stopping\n", fwd, back);
    check(fwd > 3 && back < -3, "a punch: hard forward along its length, then stopped as hard");

    // A flick: nose up, quickly.
    b.reset(rest);
    b.strike({Gesture::flick, 0, 0, 1});
    double pitch = 0;
    while (b.busy()) {
        b.step(rest, {});
        pitch = std::max(pitch, b.rate().x);
    }
    check(pitch * 180 / kPi > 300, "a flick tips the nose up fast");
}

void test_real() {
    // A real controller's data passes through, gestures on top.
    Body b;
    const Pose rest = aim(0, 0, 0, 0.2);
    b.reset(rest);
    Body::Real real;
    real.present = true;
    real.force_g = {0.1, 0.2, 0.97};
    real.rate = {0.5, -0.2, 0.1};
    b.step(rest, real);
    b.step(rest, real);
    b.step(rest, real);
    check(near(b.force_g().x, 0.1, 1e-6) && near(b.force_g().z, 0.97, 1e-6) && near(b.rate().x, 0.5, 1e-6),
          "a controller's own sensors are the remote's");
}

void test_packing() {
    Sample s;
    s.acc[0] = -3, s.acc[1] = 200, s.acc[2] = 104;
    s.dots[0] = {400, 486, 2};
    s.dots[1] = {624, 486, 2};
    s.nunchuk_acc[2] = kNunchukOneG;
    s.stick[0] = -82, s.stick[1] = 40;
    uint16_t g[3];
    bool slow[3];
    gyroscope({0.5, 30.0, -1.0}, g, slow);  // (fast about the forward axis: 30 rad/s is past the slow range)
    std::copy(g, g + 3, s.gyro);
    std::copy(slow, slow + 3, s.gyro_slow);
    uint8_t out[kStatusMax];
    const auto be16 = [&](size_t at) { return static_cast<uint16_t>(out[at] << 8 | out[at + 1]); };

    // The remote alone, with its camera (format 2): 0x2A bytes, no Nunchuk.
    size_t n = pack_status({2, 0, 0x0C08 | 0x4000, true, false, false, false}, s, out);
    check(n == 0x2A && be16(0) == 0x0C08 && int16_t(be16(2)) == -3 && be16(4) == 200 && be16(6) == 104,
          "core format: buttons (the Nunchuk's C left out) and acceleration, big-endian");
    check(be16(8) == 400 && be16(10) == 486 && be16(12) == 2 && out[14] == 0 && be16(16) == 624 && out[22] == 1 && be16(24 + 4) == 0,
          "and the camera's two objects, the others empty");
    check(out[0x28] == 0 && out[0x29] == 0, "device type and no error");
    n = pack_status({1, 0, 0, true, false, false, false}, s, out);
    check(be16(8) == 0, "no camera data in a format without it");

    // A Nunchuk (format 5).
    n = pack_status({5, 1, 0x4000, true, true, false, false}, s, out);
    check(n == 0x32 && be16(0) == 0x4000 && be16(0x2E) == kNunchukOneG && int8_t(out[0x30]) == -82 && out[0x31] == 40,
          "Nunchuk format: C in the buttons, its acceleration and stick");

    // MotionPlus with the Nunchuk passed through (2009, format 16).
    n = pack_status({16, 6, 0x2000, true, true, true, true}, s, out);
    check(n == 0x3E && out[0x28] == 6, "MotionPlus format: 0x3E bytes, device MotionPlus with a Nunchuk");
    check(out[0x36] == (kMplsDataValid | kMplsExtensionValid | kMplsExtensionConnected | kMplsPitchSlow | kMplsYawSlow),
          "its status: data valid, the Nunchuk's too, slow pitch and yaw, fast roll");
    check(be16(0x38) == g[0] && be16(0x3A) == g[1] && be16(0x3C) == g[2] && int8_t(out[0x30]) == -82, "pitch, yaw, roll after the Nunchuk's");
    n = pack_status({16, 5, 0x2000, true, true, false, true}, s, out);
    check(out[0x36] == (kMplsDataValid | kMplsExtensionConnected | kMplsPitchSlow | kMplsYawSlow) && be16(0) == 0 && out[0x30] == 0,
          "MotionPlus alone: the Nunchuk plugged in but not passed through");
    n = pack_status({16, 0, 0, true, false, false, false}, s, out);
    check(n == 0x2A, "the 2007 SDK has no MotionPlus format");
    StatusInfo off{16, 0, 0, true, false, false, true};
    off.motion_plus_on = false;
    n = pack_status(off, s, out);
    check(n == 0x3E && out[0x36] == 0 && be16(0x38) == 0, "MotionPlus switched off: format 16 carries no gyroscope data");
    // The camera's extended (full) mode: the size is the dot's area; format 9 adds its box and pixels.
    StatusInfo full{9, 0, 0, true, false, false, false};
    full.dpd = 5;
    n = pack_status(full, s, out);
    check(n == 0x5A && be16(12) == 13 && be16(0x2A) == 398 && be16(0x2A + 2) == 484 && be16(0x2A + 4) == 402 &&
              be16(0x2A + 6) == 488 && be16(0x2A + 8) == 13 && out[0x2A + 10] == 2 && be16(0x2A + 12 + 4) == 626,
          "full camera mode: area as the size, each dot's bounding box, pixels and radius");
    StatusInfo gone;
    gone.present = false, gone.dev = 253;
    n = pack_status(gone, s, out);
    check(out[0x28] == 253 && out[0x29] == 0xFF && be16(0) == 0, "no remote: not found, error -1");
}

}  // namespace

// Strokes kept and let go without false ones: a drawn-back stroke let go eases back (no snap the
// game reads as a swing), a draw held through a stroke's return starts from rest, a stroke asked
// for during another is struck after it, and a big jump of the hold turns no faster than MotionPlus reads.
void test_strokes_kept() {
    const Pose rest = aim(0, 0, 0, 0.2);
    const GestureCommand swing{Gesture::swing, -1, 0, 1};
    Body b;
    b.reset(rest);
    for (int i = 0; i < 80; ++i) {
        b.wind(swing, (i + 1) / kSampleHz);
        b.step(rest, {});
    }
    b.unwind();
    double peak = 0, rate = 0;
    int steps = 0;
    while (b.busy() && steps < 400) {
        b.step(rest, {});
        ++steps;
        peak = std::max(peak, b.force_g().length());
        rate = std::max(rate, b.rate().length() * 180 / kPi);
    }
    std::printf("  let go: %d reports back, peak %.2f g, %.0f degrees a second\n", steps, peak, rate);
    check(steps > 20 && steps < 120, "a drawn-back stroke let go eases back to rest in a fraction of a second");
    check(peak < 2.2 && rate < 400, "and its return is unhurried: no swing for the game to read");

    // A swing's control held again while the last swing returns: drawn back from rest once it's done.
    b.reset(rest);
    b.strike({Gesture::swing, 1, 0, 1});
    const int stroke = int(gesture_length({Gesture::swing, 1, 0, 1}) * kSampleHz);  // (its stroke and return)
    double held = 0, after = 0;
    for (int i = 0; i < 400; ++i) {
        held += 1 / kSampleHz;
        b.wind(swing, held);
        b.step(rest, {});
        if (i >= stroke - 2) after = std::max(after, b.rate().length() * 180 / kPi);
    }
    check(after < 400, "a draw held through a stroke's return starts from rest, not a jump back");

    // Two punches a moment apart: both thrown.
    b.reset(rest);
    const GestureCommand punch{Gesture::thrust, 0, 0, 1};
    b.strike(punch);
    int punches = 0;
    bool forward = false;
    for (int i = 0; i < 400; ++i) {
        if (i == 20) b.strike(punch);
        b.step(rest, {});
        const bool now = b.force_g().y > 3;
        if (now && !forward) ++punches;
        forward = now;
    }
    std::printf("  two punches asked for: %d thrown\n", punches);
    check(punches == 2, "a punch asked for during another is thrown after it, not lost");

    // The hold turned 85 degrees at once (a tilt key): MotionPlus's fast range isn't passed.
    b.reset(rest);
    const Pose tipped = tilted(rest, 85 * kPi / 180);
    double fastest = 0;
    for (int i = 0; i < 200; ++i) {
        b.step(tipped, {});
        uint16_t g[3];
        bool sl[3];
        gyroscope(b.rate(), g, sl);
        for (int k = 0; k < 3; ++k) fastest = std::max(fastest, std::fabs(Kmpls::rate(g[k], sl[k])));
    }
    std::printf("  a tilt of 85 degrees: %.0f degrees a second at most\n", fastest);
    check(fastest < 1600, "a big jump of the hold turns within MotionPlus's fast range (its sum stays true)");
}

// A real remote's dots in a widened frame: KPAD's pointer w times as far across, the height, twist and
// distance kept; a dot moved out of the camera's picture lost.
void test_widened_dots() {
    Kpad k;
    double worst = 0;
    bool read_all = true;
    for (double roll : {0.0, 0.6, -1.0})
        for (double x : {-0.5, -0.2, 0.0, 0.3, 0.55}) {
            const double y = 0.25;
            const Pose p = aim(x, y, roll, k.sensor_height);
            int16_t c[3];
            accelerometer(p, {}, kAccOneG, c);
            double hx = 0, hy = 0, px = 0, py = 0, ox = 0, oy = 0;
            Kpad::acc_horizon(Kpad::acc(c, kAccOneG), hx, hy);
            if (!k.read(widen_dots(camera(p), 1.5), hx, hy, px, py, ox, oy)) {
                read_all = false;
                continue;
            }
            worst = std::max({worst, std::fabs(px - 1.5 * x), std::fabs(py - y), std::fabs(ox - hx) + std::fabs(oy - hy)});
        }
    std::printf("  widened 1.5: worst error %.4f\n", worst);
    check(read_all && worst < 0.02, "a real remote's dots, widened, put KPAD's pointer 1.5 times as far across, its height and twist kept");
    const std::array<Dot, 4> one{Dot{300, 300, 2}};
    check(widen_dots(one, 1.5)[0].x == 300, "a single dot is left as it is");
    const std::array<Dot, 4> edge{Dot{100, 384, 2}, Dot{700, 384, 2}};
    const auto moved = widen_dots(edge, 2.0);
    check(!moved[0].size && moved[1].size, "a dot moved out of the camera's picture is lost");
}

// A real remote's own dots to KPAD's pointer (the cursor placed where the game's pointer is).
void test_dots_pointer() {
    Kpad k;
    double worst = 0;
    bool read_all = true;
    for (double roll : {0.0, 0.4, -0.7})
        for (double x : {-0.6, 0.0, 0.45})
            for (double y : {-0.5, 0.1, 0.6}) {
                const Pose p = aim(x, y, roll, k.sensor_height);
                double px = 0, py = 0;
                if (!dots_pointer(camera(p), k.sensor_height, px, py)) {
                    read_all = false;
                    continue;
                }
                worst = std::max({worst, std::fabs(px - x), std::fabs(py - y)});
            }
    std::printf("  dots to the pointer: worst error %.4f\n", worst);
    check(read_all && worst < 0.01, "a remote's dots give KPAD's pointer where it was aimed, twisted or not");
    std::array<Dot, 4> swapped = camera(aim(0.3, -0.2, 0, k.sensor_height));
    std::swap(swapped[0], swapped[1]);
    double sx = 0, sy = 0;
    check(dots_pointer(swapped, k.sensor_height, sx, sy) && near(sx, 0.3, 0.01) && near(sy, -0.2, 0.01),
          "whichever order the camera lists the two lights in");
    const std::array<Dot, 4> one{Dot{300, 300, 2}};
    check(!dots_pointer(one, k.sensor_height, sx, sy), "one light alone gives no pointer");
}

// ---- a real remote: from the bytes its camera sends to the game's pointer

// The infrared part of the remote's report 0x37 for up to four lights, by the camera's own rows,
// which it counts from the bottom of its picture up (the games' WPAD takes each from 767 as it reads a
// report, and leaves the columns: Wii Sports 800D35B0, Wii Play 800D3B78, Wii Sports Resort 8002A2E8).
struct RawLight {
    unsigned x = 1023, y = 1023;  // (what it sends for none)
};
void pack_lights(const std::array<RawLight, 4>& l, unsigned char out[10]) {
    for (size_t pair = 0; pair < 2; ++pair) {
        const RawLight &a = l[pair * 2], &b = l[pair * 2 + 1];
        unsigned char* p = out + pair * 5;
        p[0] = static_cast<unsigned char>(a.x), p[1] = static_cast<unsigned char>(a.y);
        p[2] = static_cast<unsigned char>((a.y >> 8) << 6 | (a.x >> 8) << 4 | (b.y >> 8) << 2 | (b.x >> 8));
        p[3] = static_cast<unsigned char>(b.x), p[4] = static_cast<unsigned char>(b.y);
    }
}
// As the Wii driver (cmake/wii-remote.cmake) and Display::poll hand them on: a touchpad's fingers.
std::array<Dot, 4> received(const std::array<RawLight, 4>& l) {
    unsigned char bytes[10];
    pack_lights(l, bytes);
    QilinWiiIrDot dots[4];
    qilin_wii_ir_decode(bytes, dots);
    std::array<Dot, 4> out{};
    for (size_t i = 0; i < 4; ++i) {
        if (!dots[i].visible) continue;
        const float tx = static_cast<float>(dots[i].x) / 1023.0f, ty = static_cast<float>(dots[i].y) / 767.0f;
        out[i] = {static_cast<uint16_t>(std::lround(tx * 1023)), static_cast<uint16_t>(std::lround(ty * 767)), 1};
    }
    return out;
}
std::array<RawLight, 4> seen_by(const Pose& p) {
    std::array<RawLight, 4> l{};
    const auto d = camera(p);
    for (size_t i = 0; i < 2; ++i)
        if (d[i].size) l[i] = {d[i].x, 767u - d[i].y};
    return l;
}

void test_real_pointer() {
    // Reports worked out by hand, the remote level and the bar below the screen. Pointing up, the bar
    // sinks in the camera's picture (its low rows); pointing right, it goes to the left.
    {
        const auto at = [](unsigned x, unsigned y) { return std::array<RawLight, 4>{RawLight{x - 60, y}, RawLight{x + 60, y}}; };
        const auto pointer = [&](unsigned x, unsigned y, double& px, double& py) {
            double ox = 0, oy = 0, gx = 0, gy = 0;
            const auto dots = received(at(x, y));
            const bool game = Kpad{}.read(dots, 1, 0, gx, gy, ox, oy);
            const bool ours = dots_pointer(dots, 0.2, px, py);
            return game && ours && near(px, gx, 1e-9) && near(py, gy, 1e-9);  // (y down the screen)
        };
        double mx = 0, my = 0, ux = 0, uy = 0, dx = 0, dy = 0, lx = 0, ly = 0, rx = 0, ry = 0;
        const bool all = pointer(512, 281, mx, my) && pointer(512, 181, ux, uy) && pointer(512, 381, dx, dy) &&
                         pointer(612, 281, lx, ly) && pointer(412, 281, rx, ry);
        check(all && near(mx, 0, 0.01) && near(my, 0, 0.01), "a real remote's report: the bar a little below its camera's middle is the screen's middle");
        check(all && uy < -0.3 && dy > 0.3, "a real remote pointed up moves the pointer up, and down down");
        check(all && lx < -0.3 && rx > 0.3, "a real remote pointed left moves the pointer left, and right right");
    }
    // Every way of holding it, the bar below or above the screen (each game's own heights, and the
    // console's), the lights in either order and in either half of the report.
    double worst = 0, worst_wide = 0, worst_one = 0;
    int missed = 0, tried = 0, wrong_way = 0;
    for (double height : {0.35, 0.2, -0.2, -0.15})
        for (double roll : {0.0, 0.5, -0.9, kPi / 2, -kPi / 2, 2.6, kPi})
            for (double x : {-0.4, 0.0, 0.3})
                for (double y : {-0.4, 0.0, 0.3})
                    for (unsigned order = 0; order < 3; ++order) {
                        const Pose p = aim(x, y, roll, height);
                        auto lights = seen_by(p);
                        if (order == 1) std::swap(lights[0], lights[1]);
                        if (order == 2) lights = {RawLight{}, lights[1], RawLight{}, lights[0]};
                        const auto dots = received(lights);
                        int16_t c[3];
                        accelerometer(p, {}, kAccOneG, c);
                        double hx = 0, hy = 0, gx = 0, gy = 0, ox = 0, oy = 0, px = 0, py = 0;
                        ++tried;
                        // (KPAD takes any pair of the four: handed to its reading here as the first two.)
                        std::array<Dot, 4> two{};
                        size_t n = 0;
                        for (const Dot& d : dots)
                            if (d.size) two[n++] = d;
                        Kpad k;
                        k.sensor_height = height;
                        const Vec3 up{-double(c[0]) / kAccOneG, -double(c[1]) / kAccOneG, double(c[2]) / kAccOneG};
                        LightPair pair;
                        if (n != 2 || !Kpad::acc_horizon(Kpad::acc(c, kAccOneG), hx, hy) || !k.read(two, hx, hy, gx, gy, ox, oy) ||
                            !dots_pointer(dots, height, px, py, up, &pair)) {
                            ++missed;
                            continue;
                        }
                        worst = std::max({worst, std::fabs(gx - x), std::fabs(gy - y), std::fabs(px - x), std::fabs(py - y)});
                        if ((x != 0 && gx * x <= 0) || (y != 0 && gy * y <= 0)) ++wrong_way;
                        // One of the two lost: the pointer stays, and follows the other.
                        auto one = dots;
                        for (Dot& d : one)
                            if (d.size) { d = {}; break; }
                        double qx = 0, qy = 0;
                        if (dots_pointer(one, height, qx, qy, up, &pair)) worst_one = std::max({worst_one, std::fabs(qx - x), std::fabs(qy - y)});
                        else ++missed;
                        // ... and in a widened frame it is moved as the two were.
                        LightPair wide;
                        const auto both = widen_dots(dots, 1.33, &wide), left = widen_dots(one, 1.33, &wide);
                        for (size_t i = 0; i < 4; ++i)
                            if (one[i].size) worst_wide = std::max({worst_wide, std::fabs(double(left[i].x) - both[i].x), std::fabs(double(left[i].y) - both[i].y)});
                    }
    std::printf("  a real remote's reports: %d of %d not read, %d the wrong way, worst error %.4f, with one light %.4f, widened %.1f pixels\n", missed, tried, wrong_way,
                worst, worst_one, worst_wide);
    check(missed == 0 && wrong_way == 0 && worst < 0.012,
          "a real remote's reports put the game's pointer and ours where it points: level, rolled, upside down, the bar above or below, the lights in any order");
    check(worst_one < 0.012 && worst_wide == 0, "one light lost for a moment doesn't move the pointer, in a widened frame either");
    double nx = 0, ny = 0;
    LightPair pair;
    const auto none = received({});
    check(!none[0].size && !none[1].size && !none[2].size && !none[3].size && !dots_pointer(none, 0.2, nx, ny, {0, 0, 1}, &pair), "no light in the report: no pointer");
    check(!dots_pointer(received({RawLight{300, 300}}), 0.2, nx, ny, {0, 0, 1}, &pair), "one light with no pair before it: no pointer");
}

// Held upright (Archery's bow, Canoeing's paddle): pointing up with its face to the player, leant about the
// line to the screen, turned with the body about the room's up by the aim; and a paddle's stroke, swung
// towards the screen, tips its top forward and back again, MotionPlus's sum following it.
void test_upright() {
    const Pose p = upright(0, 0, 0, 0, 0.2);
    check(near(p.forward().z, 1, 1e-6) && near(p.up().y, -1, 1e-6), "upright: pointing up, its face towards the player");
    const auto dots = camera(p);
    check(!dots[0].size && !dots[1].size, "upright: the camera sees no sensor bar");
    const Pose leant = upright(0, 0, 0.3, 0, 0.2);
    check(near(leant.forward().x, std::sin(0.3), 1e-6) && leant.right().z < -0.2, "upright, leant: its top to the right, its right side down");
    const Pose turned = upright(0.5, 0, 0, 0, 0.2);  // (a quarter screen across: about 5 degrees)
    check(near(turned.forward().z, 1, 1e-6) && -turned.up().x > 0.05, "upright, aimed right: turned about the room's up, still upright");
    const Pose raised = upright(0, -0.5, 0, 0, 0.2);  // (KPAD's y, down for more)
    check(-raised.up().z > 0.05, "upright, aimed up: its back, towards the screen, rises");

    GestureCommand stroke{Gesture::swing, 0, 0, 1};
    stroke.dir_depth = 1;
    Body b;
    b.reset(p);
    Kmpls m;
    m.set(p);
    double forward = 0;
    for (int i = 0; i < 300; ++i) {
        if (i == 0) b.strike(stroke);
        b.step(p, {});
        forward = std::max(forward, b.pose().forward().y);
        uint16_t raw[3];
        bool sl[3];
        gyroscope(b.rate(), raw, sl);
        m.step(raw, sl, 1 / kSampleHz);
        if (i == 60) {
            Kmpls want;
            want.set(b.pose());
            const double err = std::max({(m.X - want.X).length(), (m.Y - want.Y).length(), (m.Z - want.Z).length()});
            check(err < 0.03, "a paddle stroke: KMPLS's pose is the remote's through it");
        }
    }
    check(forward > 0.6 && near(b.pose().forward().z, 1, 1e-3), "a paddle stroke tips the upright remote's top towards the screen, and back");
}

int main() {
    test_rest();
    test_upright();
    test_pointer();
    test_sideways();
    test_gyroscope();
    test_gestures();
    test_strokes_kept();
    test_real();
    test_packing();
    test_widened_dots();
    test_dots_pointer();
    test_real_pointer();
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
