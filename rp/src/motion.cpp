#include "motion.hpp"

#include <algorithm>
#include <utility>

namespace rp::motion {

Quat Quat::axis_angle(Vec3 a, double angle) {
    const double s = std::sin(angle / 2);
    return {std::cos(angle / 2), a.x * s, a.y * s, a.z * s};
}
Quat operator*(Quat a, Quat b) {
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
Vec3 Quat::rotate(Vec3 v) const {
    const Vec3 u{x, y, z};
    const Vec3 t = 2.0 * cross(u, v);
    return v + w * t + cross(u, t);
}
Quat Quat::normalized() const {
    const double n = std::sqrt(w * w + x * x + y * y + z * z);
    return n > 0 ? Quat{w / n, x / n, y / n, z / n} : Quat{};
}
Vec3 Quat::log() const {
    Quat q = normalized();
    if (q.w < 0) q = {-q.w, -q.x, -q.y, -q.z};
    const double s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    if (s < 1e-12) return {2 * q.x, 2 * q.y, 2 * q.z};
    const double angle = 2 * std::atan2(s, q.w);
    return Vec3{q.x, q.y, q.z} * (angle / s);
}
Quat Quat::exp(Vec3 r) {
    // An exact zero rotation keeps the sign of each zero component.
    if (r.x == 0.0 && r.y == 0.0 && r.z == 0.0) return {1.0, r.x, r.y, r.z};
    const double angle = r.length();
    if (angle < 1e-12) return Quat{1, r.x / 2, r.y / 2, r.z / 2}.normalized();
    return axis_angle(r * (1 / angle), angle);
}

namespace {

int16_t counts(double g, int one_g) {
    return static_cast<int16_t>(std::clamp<long>(std::lround(g * one_g), kAccMin, kAccMax));
}

// The two lights in the camera's picture, in pixels (unrounded); false when one is behind it.
bool project(const Pose& p, double px[2], double py[2], double* depths = nullptr) {
    const Vec3 r = p.right(), f = p.forward(), u = p.up();
    for (int i = 0; i < 2; ++i) {
        const Vec3 d = Vec3{i == 0 ? -kLedHalfSeparation : kLedHalfSeparation, 0, 0} - p.pos;
        const double depth = dot(d, f);
        if (depth <= 0.05) return false;
        if (depths) depths[i] = depth;
        // KPAD's units put the picture's middle half a pixel in (1023/1024, 767/1024): so does the lens.
        px[i] = 511.5 + kFocal * dot(d, r) / depth;
        py[i] = 383.5 - kFocal * dot(d, u) / depth;
    }
    return true;
}

// A smooth step from 0 to 1 (zero speed and acceleration at both ends: a hand's stroke).
double smooth(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * t * (10 + t * (-15 + 6 * t));
}

constexpr double kDeg = kPi / 180;

}  // namespace

std::array<Dot, 4> camera(const Pose& p) {
    std::array<Dot, 4> dots{};
    double px[2], py[2], depths[2];
    if (!project(p, px, py, depths)) return dots;
    for (int i = 0; i < 2; ++i) {
        // Reject coordinates outside the range whose nearest pixel is visible.
        // Keep lround's behavior on exceptional inputs where the conversion can overflow.
        const auto nearest_pixel = [](double coordinate) {
            const int pixel = static_cast<int>(coordinate);
            return pixel + (coordinate - pixel >= 0.5);
        };
        long x, y, size;
        const double apparent_size = 4.0 / depths[i];
        if (px[i] > -0.5 && px[i] < 1023.5 && py[i] > -0.5 && py[i] < 767.5) {
            x = nearest_pixel(px[i]);
            y = nearest_pixel(py[i]);
            size = nearest_pixel(apparent_size);
        } else {
            constexpr double kSafe = 0x1p30;
            if (px[i] > -kSafe && px[i] < kSafe && py[i] > -kSafe && py[i] < kSafe) continue;
            x = std::lround(px[i]);
            y = std::lround(py[i]);
            if (x < 0 || x > 1023 || y < 0 || y > 767) continue;
            size = std::lround(apparent_size);
        }
        // A light's size shrinks with distance (about 2 pixels at the usual 2 m).
        dots[static_cast<size_t>(i)] = {static_cast<uint16_t>(x), static_cast<uint16_t>(y),
                                        static_cast<uint8_t>(std::clamp<long>(size, 1, 15))};
    }
    return dots;
}

void accelerometer_body(Vec3 force_g, int one_g, int16_t out[3]) {
    out[0] = counts(-force_g.x, one_g);  // X: the remote's left
    out[1] = counts(-force_g.y, one_g);  // Y: the remote's back
    out[2] = counts(force_g.z, one_g);
}

void accelerometer(const Pose& p, Vec3 accel, int one_g, int16_t out[3]) {
    const Vec3 force = accel * (1 / kGravity) + Vec3{0, 0, 1};  // what it feels: the push holding it up, and its acceleration
    accelerometer_body({dot(force, p.right()), dot(force, p.forward()), dot(force, p.up())}, one_g, out);
}

void gyroscope(Vec3 rate, uint16_t out[3], bool slow[3]) {
    // KMPLS's pitch, yaw and roll: about the remote's right, down and forward axes.
    const double deg[3] = {rate.x / kDeg, -rate.z / kDeg, rate.y / kDeg};
    for (int i = 0; i < 3; ++i) {
        slow[i] = std::fabs(deg[i]) < kGyroSlowLimit;
        const long v = std::lround(kGyroZero + deg[i] * (slow[i] ? kGyroSlowCounts : kGyroFastCounts));
        out[i] = static_cast<uint16_t>(std::clamp<long>(v, 0, kGyroMax));
    }
}

size_t pack_status(const StatusInfo& info, const Sample& s, uint8_t* out) {
    const uint32_t f = info.format;
    const size_t size = f <= 2 ? 0x2A : f <= 5 ? 0x32 : f <= 8 ? 0x36 : f == 9 ? 0x5A : f == 16 && info.sdk_2009 ? 0x3E : 0x2A;
    std::fill(out, out + size, uint8_t{0});
    const auto put16 = [&](size_t at, uint16_t v) { out[at] = static_cast<uint8_t>(v >> 8), out[at + 1] = static_cast<uint8_t>(v); };
    out[0x28] = info.dev;
    if (!info.present) {
        out[0x29] = 0xFF;  // WPAD_ERR_NO_CONTROLLER
        return size;
    }
    const bool mp = f == 16 && info.sdk_2009, whole = f == 9 || mp;
    const bool acc = whole || f % 3 != 0, camera = (whole || f % 3 == 2) && info.camera;
    const bool nunchuk = info.nunchuk && ((f >= 3 && f <= 5) || (mp && info.through));
    put16(0, nunchuk ? info.buttons : static_cast<uint16_t>(info.buttons & ~0x6000u));
    if (acc)
        for (size_t i = 0; i < 3; ++i) put16(2 + 2 * i, static_cast<uint16_t>(s.acc[i]));
    if (camera)
        for (size_t i = 0; i < 4; ++i) {
            const Dot& d = s.dots[i];
            if (!d.size) continue;
            // The extended (full) mode's reports carry a dot's radius, and WPAD gives its area as the size.
            const bool full = info.dpd == 5;
            const double area = kPi * d.size * d.size;
            put16(8 + 8 * i, d.x), put16(8 + 8 * i + 2, d.y);
            put16(8 + 8 * i + 4, full ? static_cast<uint16_t>(std::lround(area)) : d.size);
            out[8 + 8 * i + 6] = static_cast<uint8_t>(i);
            if (f == 9 && full) {  // WPADStatusEx's DPDObjEx: the box the dot fills, its pixels and radius
                const size_t at = 0x2A + 12 * i;
                put16(at, static_cast<uint16_t>(std::max(0, d.x - d.size)));
                put16(at + 2, static_cast<uint16_t>(std::max(0, d.y - d.size)));
                put16(at + 4, static_cast<uint16_t>(std::min(1023, d.x + d.size)));
                put16(at + 6, static_cast<uint16_t>(std::min(767, d.y + d.size)));
                put16(at + 8, static_cast<uint16_t>(std::lround(area)));
                out[at + 10] = d.size;
            }
        }
    if (nunchuk) {
        for (size_t i = 0; i < 3; ++i) put16(0x2A + 2 * i, static_cast<uint16_t>(s.nunchuk_acc[i]));
        out[0x30] = static_cast<uint8_t>(s.stick[0]);
        out[0x31] = static_cast<uint8_t>(s.stick[1]);
    }
    // MotionPlus's data only while it is on: switched off, its reports have none (status 0), and a
    // format 16 left set until KPAD changes it read as valid gyroscope data the remote wasn't sending.
    if (mp && info.motion_plus_on) {
        uint8_t stat = kMplsDataValid;
        if (s.gyro_slow[0]) stat |= kMplsPitchSlow;
        if (s.gyro_slow[1]) stat |= kMplsYawSlow;
        if (s.gyro_slow[2]) stat |= kMplsRollSlow;
        if (info.nunchuk) stat |= kMplsExtensionConnected;
        if (nunchuk) stat |= kMplsExtensionValid;
        out[0x36] = stat;
        for (size_t i = 0; i < 3; ++i) put16(0x38 + 2 * i, s.gyro[i]);
    }
    return size;
}

bool LightPair::see(const std::array<Dot, 4>& dots) {
    size_t seen[2], n = 0;
    for (size_t i = 0; i < dots.size() && n < 2; ++i)
        if (dots[i].size) seen[n++] = i;
    if (n == 2) {
        const Dot &a = dots[seen[0]], &b = dots[seen[1]];
        ax = a.x, ay = a.y, bx = b.x, by = b.y;
        return known = ax != bx || ay != by;
    }
    if (n == 0 || !known) return known = false;
    // One left: the nearer of the two as they were, the other as far from it as it was.
    const Dot& d = dots[seen[0]];
    const auto far = [&](double x, double y) { return (d.x - x) * (d.x - x) + (d.y - y) * (d.y - y); };
    const bool first = far(ax, ay) <= far(bx, by);
    const double dx = d.x - (first ? ax : bx), dy = d.y - (first ? ay : by);
    ax += dx, bx += dx, ay += dy, by += dy;
    return true;
}

namespace {

// The lights' middle in KPAD's units (2/1024 a pixel, 0 at the picture's middle) turned back by their
// tilt, and the direction from the first to the second that it was turned by.
struct Middle {
    double x, y, f1, f2;
};
Middle middle_of(const LightPair& p) {
    const double length = std::hypot(p.bx - p.ax, p.by - p.ay);
    const double f1 = (p.bx - p.ax) / length, f2 = -(p.by - p.ay) / length;
    const double mx = (p.ax + p.bx - 1023) / 1024, my = (p.ay + p.by - 767) / 1024;
    return {f1 * mx - f2 * my, f2 * mx + f1 * my, f1, f2};
}

}  // namespace

std::array<Dot, 4> widen_dots(const std::array<Dot, 4>& dots, double widening, LightPair* pair) {
    LightPair now;
    LightPair& lights = pair ? *pair : now;
    const bool seen = lights.see(dots);  // (kept up without a widening too: it may begin with one light)
    if (!(widening > 1.0001) || !std::isfinite(widening) || !seen) return dots;
    // The across part of the middle made w times as far (either order of the two gives the same), and
    // turned again: how far both are moved, in pixels.
    const Middle m = middle_of(lights);
    const double across = m.x * (widening - 1) * 512, dx = m.f1 * across, dy = -m.f2 * across;
    std::array<Dot, 4> out = dots;
    for (Dot& d : out) {
        if (!d.size) continue;
        const long x = std::lround(d.x + dx), y = std::lround(d.y + dy);
        if (x < 0 || x > 1023 || y < 0 || y > 767) d = {};
        else d.x = static_cast<uint16_t>(x), d.y = static_cast<uint16_t>(y);
    }
    return out;
}

bool dots_centre(const Pose& p, double& cx, double& cy) {
    const std::array<Dot, 4> d = camera(p);
    if (!d[0].size || !d[1].size) return false;
    // As KPAD reads them: (pixel * 2 - 1023) / 1024 across, (pixel * 2 - 767) / 1024 down.
    cx = ((d[0].x + d[1].x) - 1023.0) / 1024.0;
    cy = ((d[0].y + d[1].y) - 767.0) / 1024.0;
    return true;
}

bool dots_pointer(const std::array<Dot, 4>& dots, double sensor_height, double& x, double& y, Vec3 up, LightPair* pair) {
    LightPair now;
    LightPair& lights = pair ? *pair : now;
    if (!lights.see(dots)) return false;
    // The room's right as the camera's picture has it (x right, y down), for the way up is in the
    // remote's axes: the bar's left light comes first along it. Pointing nearly straight up or down
    // there is none to tell by, and the picture's own is taken.
    if (std::hypot(up.x, up.z) < 0.2) up = {0, 0, 1};
    if ((lights.bx - lights.ax) * up.z + (lights.by - lights.ay) * up.x < 0) std::swap(lights.ax, lights.bx), std::swap(lights.ay, lights.by);
    const Middle m = middle_of(lights);
    const double scale = pointer_scale(sensor_height);
    x = -m.x * scale, y = (sensor_height - m.y) * scale;
    return true;
}

double pointer_scale(double sensor_height) {
    // KPAD's: the picture's half diagonal over the nearer edge from the aiming point.
    const double sx = 1.0, sy = 768.0 / 1024.0;
    const double edge = std::min(sx, sy - std::fabs(sensor_height));
    return std::sqrt(sx * sx + sy * sy) / edge;
}

Pose aim(double x, double y, double roll, double sensor_height) {
    // Wanted: the lights' middle where KPAD reads (x, y) from it (with no twist, the pointer is the
    // sensor height's point less the middle, scaled). Found by Newton's method on the turn left or
    // right and up or down, from the angles a pinhole camera gives.
    const double scale = pointer_scale(sensor_height);
    const double want_x = -x / scale, want_y = sensor_height - y / scale;
    const auto yaw_rotation = [](double angle) { return Quat::axis_angle({0, 0, -1}, angle); };
    const auto pitch_rotation = [](double angle) { return Quat::axis_angle({1, 0, 0}, angle); };
    const auto pose_of = [](Quat yaw, Quat pitch) {
        Pose p;
        p.q = yaw * pitch;
        return p;
    };
    double yaw = std::atan(-want_x * kCameraTan), pitch = std::atan(want_y * kCameraTan) + std::atan2(0.0, kRestDistance);
    for (int i = 0; i < 6; ++i) {
        double cx, cy, ax, ay, bx, by;
        constexpr double h = 1e-5;
        const auto centre = [&](Quat yw, Quat pt, double& ox, double& oy) {
            const Pose p = pose_of(yw, pt);
            double px[2], py[2];
            if (!project(p, px, py)) return false;
            ox = ((px[0] + px[1]) - 1023.0) / 1024.0, oy = ((py[0] + py[1]) - 767.0) / 1024.0;
            return true;
        };
        const Quat yaw_q = yaw_rotation(yaw), pitch_q = pitch_rotation(pitch);
        if (!centre(yaw_q, pitch_q, cx, cy) || !centre(yaw_rotation(yaw + h), pitch_q, ax, ay) ||
            !centre(yaw_q, pitch_rotation(pitch + h), bx, by)) break;
        const double j11 = (ax - cx) / h, j21 = (ay - cy) / h, j12 = (bx - cx) / h, j22 = (by - cy) / h;
        const double det = j11 * j22 - j12 * j21;
        if (std::fabs(det) < 1e-12) break;
        const double ex = want_x - cx, ey = want_y - cy;
        yaw += (j22 * ex - j12 * ey) / det;
        pitch += (-j21 * ex + j11 * ey) / det;
    }
    Pose p = pose_of(yaw_rotation(yaw), pitch_rotation(pitch));
    // A twist about where it points turns the picture about its middle; KPAD turns it back.
    p.q = Quat::axis_angle(p.forward(), roll) * p.q;
    return p;
}

Pose sideways(double roll) {
    Pose p;
    p.q = Quat::axis_angle({0, 1, 0}, roll) * Quat::axis_angle({0, 0, 1}, kPi / 2);
    return p;
}

Pose tilted(Pose p, double tilt) {
    p.q = (Quat::axis_angle({1, 0, 0}, tilt) * p.q).normalized();
    return p;
}

Pose hold(double x, double y, double twist, double tilt, double sensor_height, bool side) {
    if (side) return tilted(sideways(twist), tilt);
    if (tilt <= 0) return tilted(aim(x, y, twist, sensor_height), tilt);
    Pose p = tilted(aim(x, y, 0, sensor_height), tilt);
    p.q = (Quat::axis_angle({0, 1, 0}, twist) * p.q).normalized();
    return p;
}

Pose upright(double x, double y, double lean, double tilt, double sensor_height) {
    // The turn and tip that aiming at (x, y) gives a remote pointing ahead, from where aiming at the
    // middle points it (the sensor height's lift taken off): the body turned with the aim.
    const Vec3 f = aim(x, y, 0, sensor_height).forward(), middle = aim(0, 0, 0, sensor_height).forward();
    const double yaw = std::atan2(f.x, f.y);
    const double pitch = std::atan2(f.z, std::hypot(f.x, f.y)) - std::atan2(middle.z, std::hypot(middle.x, middle.y));
    Pose p;
    p.q = (Quat::axis_angle({0, 0, -1}, yaw) * Quat::axis_angle({0, 1, 0}, lean) * Quat::axis_angle({1, 0, 0}, kPi / 2 + tilt + pitch))
              .normalized();
    return p;
}

Pose nunchuk_hold(double twist, double tilt) {
    Pose p;
    p.pos = {-0.25, -1.9, -0.2};
    p = tilted(p, tilt);
    p.q = (Quat::axis_angle({0, 1, 0}, twist) * p.q).normalized();
    return p;
}

namespace {

// A swing's arc: about the axis that carries where it points towards the direction given.
Vec3 swing_axis(const GestureCommand& g, Vec3 f) {
    Vec3 d{g.dir_x, g.dir_depth, g.dir_y};
    d = d - f * dot(d, f);
    double length = d.length();
    if (length < 1e-6) {
        // Pointing along the swing (a sideways remote swung left or right): across it, on the side
        // asked for (the old fallback, x again, was left to rounding: both swings went the same way,
        // or NaN when it came out exactly 0).
        d = cross(Vec3{0, 0, 1}, f) * (g.dir_x < 0 ? -1.0 : 1.0);
        length = d.length();
        if (length < 1e-6) {
            d = Vec3{0, 1, 0} - f * f.y;
            length = d.length();
        }
        if (length < 1e-6) {
            d = Vec3{0, 0, 1};
            length = 1.0;
        }
    }
    const Vec3 axis = cross(f, d * (1 / length));
    return axis * (1 / axis.length());
}
constexpr double kSwingBack = 45 * kDeg;  // drawn all the way back
double swing_back(const GestureCommand& g) { return g.back > 0 ? g.back : kSwingBack; }
constexpr double kSwingRadius = 0.5;      // the pivot (elbow and shoulder) behind the hand
constexpr double kThrustBack = 0.12;      // metres drawn back
double thrust_back(const GestureCommand& g) { return g.back > 0 ? g.back : kThrustBack; }
// The stroke's time and reach, by strength.
double stroke_seconds(const GestureCommand& g) {
    const double s = std::clamp(g.strength, 0.0, 1.0);
    switch (g.kind) {
        case Gesture::swing: {
            const double slowest = g.slowest > 0 ? g.slowest : 0.5;
            return slowest - (slowest - 0.18) * s;
        }
        case Gesture::thrust: return 0.5 - 0.38 * s;
        case Gesture::flick: return 0.3 - 0.2 * s;
        case Gesture::shake: return 0.5;
        case Gesture::none: break;
    }
    return 0;
}
double swing_through(const GestureCommand& g) { return g.through > 0 ? g.through : (50 + 40 * std::clamp(g.strength, 0.0, 1.0)) * kDeg; }
double thrust_reach(const GestureCommand& g) { return 0.15 + 0.2 * std::clamp(g.strength, 0.0, 1.0); }
constexpr double kRecover = 0.5;  // back to rest after a swing or a thrust, unhurried
// A thrust's path: along where it points, dipping a quarter as far as it goes (a punch lands a
// little low; Wii Sports Boxing takes a punch whose pull doesn't turn upwards for a straight one).
Vec3 thrust_move(Vec3 f, double d) { return f * d + Vec3{0, 0, -0.25 * d}; }

Offset arc(Vec3 axis, Vec3 f, double radius, double angle) {
    Offset o;
    o.turn = Quat::axis_angle(axis, angle);
    o.move = o.turn.rotate(f * radius) - f * radius;
    return o;
}

}  // namespace

double gesture_length(const GestureCommand& g) {
    switch (g.kind) {
        case Gesture::swing:
        case Gesture::thrust: return stroke_seconds(g) + kRecover;
        case Gesture::flick: return stroke_seconds(g) + 0.25;
        case Gesture::shake: return stroke_seconds(g);
        case Gesture::none: break;
    }
    return 0;
}

double stroke_length(const GestureCommand& g) { return stroke_seconds(g); }

Offset wound_at(const GestureCommand& g, Vec3 f, double wound) {
    const double w = smooth(std::clamp(wound, 0.0, 1.0));
    Offset o;
    if (g.kind == Gesture::swing) o = arc(swing_axis(g, f), f, kSwingRadius, -swing_back(g) * w);
    else if (g.kind == Gesture::thrust) o.move = thrust_move(f, -thrust_back(g) * w);
    return o;
}

Offset gesture_at(const GestureCommand& g, Vec3 f, double t) {
    const double ts = stroke_seconds(g);
    const double from = std::clamp(g.wound, 0.0, 1.0);
    Offset o;
    switch (g.kind) {
        case Gesture::swing: {
            // From where it was drawn back to, through, and back to rest.
            const double start = -swing_back(g) * smooth(from), through = swing_through(g);
            const double a = t < ts ? start + (through - start) * smooth(t / ts) : through * (1 - smooth((t - ts) / kRecover));
            o = arc(swing_axis(g, f), f, kSwingRadius, a);
            break;
        }
        case Gesture::thrust: {
            const double start = -thrust_back(g) * smooth(from), reach = thrust_reach(g);
            const double d = t < ts ? start + (reach - start) * smooth(t / ts) : reach * (1 - smooth((t - ts) / kRecover));
            o.move = thrust_move(f, d);
            break;
        }
        case Gesture::flick: {
            Vec3 side = cross(f, Vec3{0, 0, 1});
            if (side.length() < 1e-6) side = {1, 0, 0};
            const double a = t < ts ? 45 * kDeg * smooth(t / ts) : 45 * kDeg * (1 - smooth((t - ts) / 0.25));
            o = arc(side * (1 / side.length()), f, 0.12, a);  // about the wrist: the nose lifts
            break;
        }
        case Gesture::shake: {
            const double window = std::sin(kPi * std::clamp(t / ts, 0.0, 1.0));
            o.move = Vec3{0.06 * std::sin(2 * kPi * 6 * t) * window, 0, 0};
            break;
        }
        case Gesture::none: break;
    }
    return o;
}

void Body::wind(const GestureCommand& g, double held) {
    if (gesture_.kind != Gesture::none || (g.kind != Gesture::swing && g.kind != Gesture::thrust)) return;
    if (wind_.kind != Gesture::none && wind_.kind != g.kind && wind_.wound > 0) {
        unwind();  // (another stroke's draw: this one eases back first)
        return;
    }
    const double wind_time = g.wind_time > 0 ? g.wind_time : kWindSeconds;
    // A new draw starts from where the last one is (at rest, or easing back), never from
    // `held` alone: held keeps counting while a stroke recovers, and taken at once it would
    // jump the remote back by its whole backswing in one report.
    const double wound = wind_.kind == g.kind ? wind_.wound : 0;
    wind_ = g;
    wind_.wound = wound;
    wind_target_ = std::min(held / wind_time, 1.0);
    unwinding_ = false;
}

void Body::strike(GestureCommand g) {
    if (g.kind == Gesture::none) return;
    if (gesture_.kind != Gesture::none) {
        // During another stroke: struck as soon as it is through (a quick combination of
        // punches or a volley isn't lost); during its return to rest, at once, from where
        // the remote is.
        if (gesture_t_ < stroke_seconds(gesture_)) {
            pending_ = g;
            return;
        }
        from_ = prev_off_;
        from_left_ = 0.06;
    } else if (wind_.kind != Gesture::none && wind_.kind != g.kind) {
        from_ = prev_off_;  // (a flick while a swing is drawn back: from the drawn-back pose)
        from_left_ = 0.06;
    }
    g.wound = wind_.kind == g.kind ? wind_.wound : 0;
    if (g.by_wound) g.strength *= g.wound;
    if (wind_.kind == g.kind) g.dir_x = wind_.dir_x, g.dir_y = wind_.dir_y, g.dir_depth = wind_.dir_depth;  // (the arc it was drawn back along)
    wind_ = {};
    wind_target_ = 0;
    unwinding_ = false;
    gesture_ = g;
    gesture_t_ = 0;
}

void Body::reset(const Pose& p) {
    base_ = pose_ = p;
    prev_pos_[0] = prev_pos_[1] = p.pos;
    prev_q_ = p.q;
    primed_ = true;
    history_ = 0;
    gesture_ = wind_ = pending_ = {};
    wind_target_ = 0;
    unwinding_ = false;
    unwind_from_ = unwind_left_ = 0;
    from_ = prev_off_ = {};
    from_left_ = 0;
    force_ = {dot(Vec3{0, 0, 1}, p.right()), dot(Vec3{0, 0, 1}, p.forward()), dot(Vec3{0, 0, 1}, p.up())};
    rate_ = {};
}

const Pose& Body::step(const Pose& target, const Real& real) {
    constexpr double dt = 1 / kSampleHz;
    if (!primed_) reset(target);
    // A hand follows in about 12 ms, no faster than a quick wrist turns (1500 degrees a
    // second, inside MotionPlus's fast range, so KMPLS's sum of it stays true after a big
    // jump: a tilt or twist key, the sideways hold, a recentre) and a hand moves (3 m/s).
    const double k = 1 - std::exp(-dt / 0.012);
    Quat to = target.q;
    if (base_.q.w * to.w + base_.q.x * to.x + base_.q.y * to.y + base_.q.z * to.z < 0) to = {-to.w, -to.x, -to.y, -to.z};
    Vec3 turn = (base_.q.conj() * to).log() * k;
    constexpr double kMaxTurn = 1500 * kPi / 180 * dt, kMaxMove = 3.0 * dt;
    if (turn.length() > kMaxTurn) turn = turn * (kMaxTurn / turn.length());
    base_.q = (base_.q * Quat::exp(turn)).normalized();
    Vec3 move = (target.pos - base_.pos) * k;
    if (move.length() > kMaxMove) move = move * (kMaxMove / move.length());
    base_.pos = base_.pos + move;

    Offset off;
    if (gesture_.kind != Gesture::none) {
        const double length = gesture_length(gesture_);
        gesture_t_ += dt;
        off = gesture_at(gesture_, base_.forward(), std::min(gesture_t_, length));
        if (from_left_ > 0) {
            // Blended in from where an interrupted return had the remote.
            const double w = smooth(1 - from_left_ / 0.06);
            Quat a = from_.turn, b = off.turn;
            if (a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z < 0) b = {-b.w, -b.x, -b.y, -b.z};
            off.turn = (a * Quat::exp((a.conj() * b).log() * w)).normalized();
            off.move = from_.move + (off.move - from_.move) * w;
            from_left_ -= dt;
        }
        if (gesture_t_ >= length) gesture_ = {};
        if (pending_.kind != Gesture::none && gesture_.kind != Gesture::none && gesture_t_ >= stroke_seconds(gesture_)) {
            prev_off_ = off;
            const GestureCommand next = pending_;
            pending_ = {};
            strike(next);
        } else if (pending_.kind != Gesture::none && gesture_.kind == Gesture::none) {
            const GestureCommand next = pending_;
            pending_ = {};
            strike(next);
        }
    } else if (wind_.kind != Gesture::none) {
        // Drawn back as fast as the control asks, and eased back (a third of a second) when let go.
        const double wind_time = wind_.wind_time > 0 ? wind_.wind_time : kWindSeconds;
        // (Over 0.4 s however far it was drawn, a little slower than the draw itself, wound_at easing it
        // in and out: let go at a third of a second it came back hard enough to read as a weak swing.)
        if (unwinding_) {
            unwind_left_ = std::max(0.0, unwind_left_ - dt / 0.4);
            wind_.wound = unwind_from_ * unwind_left_;
        }
        else wind_.wound = std::min(wind_target_, wind_.wound + dt / wind_time);
        off = wound_at(wind_, base_.forward(), wind_.wound);
        if (unwinding_ && unwind_left_ <= 0) wind_ = {}, unwinding_ = false;
    }
    pose_.q = (off.turn * base_.q).normalized();
    pose_.pos = base_.pos + off.move;

    const Vec3 accel = (pose_.pos - 2.0 * prev_pos_[0] + prev_pos_[1]) * (1 / (dt * dt));
    const Vec3 r = pose_.right(), f = pose_.forward(), u = pose_.up();
    const Vec3 felt = (history_ >= 2 ? accel : Vec3{}) * (1 / kGravity);
    if (real.present) {
        // The controller's own acceleration and turning, and the gesture's on top.
        const Vec3 gesture_rate_world = (off.turn * prev_off_.turn.conj()).log() * (1 / dt);
        force_ = real.force_g + Vec3{dot(felt, r), dot(felt, f), dot(felt, u)};
        rate_ = real.rate + Vec3{dot(gesture_rate_world, r), dot(gesture_rate_world, f), dot(gesture_rate_world, u)};
    } else {
        const Vec3 total = felt + Vec3{0, 0, 1};
        force_ = {dot(total, r), dot(total, f), dot(total, u)};
        rate_ = (prev_q_.conj() * pose_.q).log() * (1 / dt);  // in the remote's own axes
    }
    prev_off_ = off;
    prev_pos_[1] = prev_pos_[0];
    prev_pos_[0] = pose_.pos;
    prev_q_ = pose_.q;
    history_ = std::min(history_ + 1, 2);
    return pose_;
}

}  // namespace rp::motion
