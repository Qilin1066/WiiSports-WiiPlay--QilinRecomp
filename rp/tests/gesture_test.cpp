// The strokes the Wii Remote emulation draws (rp/src/motion.hpp), through
// the games' own tests of them, written out here from their code (Wii Sports
// rev 1 and Wii Play rev 1, USA): the accelerometer's counts as KPAD reads
// them, sample by sample at 200 a second, into each recogniser.
#include "motion.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <utility>
#include <cstdio>
#include <vector>

using namespace rp::motion;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}

// KPADStatus acc (and the Nunchuk's fs.acc): (-X, -Z, Y) over the gravity unit.
Vec3 kpad(const int16_t c[3], int one_g) { return {-double(c[0]) / one_g, -double(c[2]) / one_g, double(c[1]) / one_g}; }

// What the remote (or the Nunchuk) reports through a stroke, as wpad.cpp makes it: at rest
// first, drawn back for `wind` seconds (its control held), struck, then at rest again.
std::vector<Vec3> stroke(const Pose& rest, GestureCommand g, double wind, double before = 0.5, double after = 0.6,
                         int one_g = kAccOneG) {
    Body b;
    b.reset(rest);
    std::vector<Vec3> out;
    const auto sample = [&] {
        b.step(rest, {});
        int16_t c[3];
        accelerometer_body(b.force_g(), one_g, c);
        out.push_back(kpad(c, one_g));
    };
    for (int i = 0; i < int(before * kSampleHz); ++i) sample();
    for (int i = 0; i < int(wind * kSampleHz); ++i) {
        b.wind(g, (i + 1) / kSampleHz);
        sample();
    }
    b.strike(g);
    while (b.busy()) sample();
    for (int i = 0; i < int(after * kSampleHz); ++i) sample();
    return out;
}

// ---- Wii Sports Tennis: the swing (0x8024BE00 per sample, 0x8024B8DC its sums, 0x8024B734 the side)
struct Tennis {
    int hint = 2;  // 2: either side alike; 0 or 1: that side expected, the other needs 2.217 times as much
    bool active = false, first = true;
    int quiet = 0, state = 2;
    double ccw = 0, cw = 0, prev_th = 0, prev_len = 0;
    std::vector<int> sides;  // each side decided (0: anticlockwise in KPAD's x-y, 1: clockwise)
    void notify(int side) { sides.push_back(side); }
    void accumulate(Vec3 a) {
        const double th = (a.x == 0 && a.y == 0) ? 0 : std::atan2(a.y, a.x), len = std::hypot(a.x, a.y);
        if (!first) {
            double d = th - prev_th;
            while (d > kPi) d -= 2 * kPi;
            while (d < -kPi) d += 2 * kPi;
            const double c = 0.5 * len * prev_len * std::sin(d);
            if (c >= 0) ccw += c;
            else cw -= c;
        }
        first = false, prev_th = th, prev_len = len;
        double t_ccw = 1.725, t_cw = 1.725;
        if (hint == 0) t_cw *= 2.217;
        if (hint == 1) t_ccw *= 2.217;
        if (state == 2) {
            if (ccw >= t_ccw) state = 0, notify(0), cw = 0;
            if (cw >= t_cw) state = 1, notify(1), ccw = 0;
        } else if (state == 0) {
            if (cw >= t_cw && cw >= 0.5 * ccw) state = 1, notify(1), ccw = 0;
        } else if (ccw >= t_ccw && ccw >= 0.5 * cw) {
            state = 0, notify(0), cw = 0;
        }
    }
    void sample(Vec3 a) {
        const bool trig = a.z > 1.075;
        if (!active) {
            if (!trig) return;
            active = true, quiet = 0, first = true, ccw = cw = 0, state = 2;
            accumulate(a);
        } else if (trig) {
            quiet = 0;
            accumulate(a);
        } else if (++quiet > 10) {
            active = false;
        } else {
            accumulate(a);
        }
    }
};

void test_tennis() {
    const Pose rest = aim(0, 0, 0, 0.2);
    const struct {
        double dir_x, wind;
        int side;
        const char* what;
    } cases[] = {
        {-1, 0.2, 0, "Tennis: swing left (forehand), tapped: one swing, anticlockwise"},
        {-1, 0.35, 0, "Tennis: swing left, drawn all the way back"},
        {1, 0.2, 1, "Tennis: swing right (backhand), tapped: one swing, clockwise"},
        {1, 0.35, 1, "Tennis: swing right, drawn all the way back"},
    };
    for (const auto& k : cases)
        for (int hint = 0; hint < 3; ++hint) {
            Tennis t;
            t.hint = hint;
            double zmax = 0;
            for (const Vec3& a : stroke(rest, {Gesture::swing, k.dir_x, 0, 1}, k.wind)) t.sample(a), zmax = std::max(zmax, a.z);
            std::printf("  hint %d: %zu decided, first %d, last %d; z up to %.2f\n", hint, t.sides.size(),
                        t.sides.empty() ? -1 : t.sides.front(), t.sides.empty() ? -1 : t.sides.back(), zmax);
            if (hint == 2) check(!t.sides.empty() && t.sides.front() == k.side && t.sides.back() == k.side, k.what);
            else if (hint == k.side) check(!t.sides.empty() && t.sides.back() == k.side, "  and with the ball on that side");
        }
}

// ---- Wii Sports Boxing: RPUtlAccAnalyzer (0x801BAF60) per sample, the punch test (0x802C8360) per frame
struct Boxing {
    std::vector<Vec3> lp;  // the low-passed samples, newest last
    Vec3 l{0, -1, 0};
    int cooldown = 0, toggle = 0;
    std::vector<int> punches;  // 1: straight, 2: hook or uppercut
    void sample(Vec3 a) {
        l = l * 0.8 + a * 0.2;
        lp.push_back(l);
    }
    void frame() {
        int type = 0;
        if (cooldown == 0 && lp.size() >= 86) {
            toggle = toggle ? 0 : -1;
            const size_t n = lp.size();
            double sy = 0, sm = 0, ly = 0, lm = 0;
            for (size_t i = 0; i < 6; ++i) sy += lp[n - 1 - i].y, sm += lp[n - 1 - i].length();
            for (size_t i = 6; i < 86; ++i) ly += lp[n - 1 - i].y, lm += lp[n - 1 - i].length();
            const double dy = sy / 6 - ly / 80, dmag = sm / 6 - lm / 80;
            if (dy < -10) cooldown = 20;
            else if (dmag > 1.6 && dy <= 0 && toggle >= 0) type = 2;
            if (!type && dmag > 0.4 && dy >= 0 && toggle >= 0) type = 1;
            if (type) cooldown = 20, punches.push_back(type);
        }
        if (cooldown > 0) --cooldown;
    }
};

// Both hands through Boxing's analyser, frame by frame as the game reads them (3 or 4 samples a
// frame), with its rule that a punch counts only when the two hands' pull differs by over 0.7 g.
void box(const std::vector<Vec3>& remote, const std::vector<Vec3>& nunchuk, std::vector<int>& right, std::vector<int>& left) {
    Boxing r, n;
    double mag_r = 1, mag_n = 1;
    size_t at = 0;
    for (int frame = 0; at < remote.size(); ++frame) {
        const size_t end = std::min(remote.size(), size_t((frame + 1) * kSampleHz / 60));
        for (; at < end; ++at) r.sample(remote[at]), n.sample(nunchuk[std::min(at, nunchuk.size() - 1)]);
        const size_t rb = r.punches.size(), nb = n.punches.size();
        r.frame(), n.frame();
        const auto g = [](const Boxing& b) { return ((b.lp.back() + b.lp[b.lp.size() > 1 ? b.lp.size() - 2 : 0]) * 0.5).length(); };
        mag_r = 0.1 * mag_r + 0.9 * g(r), mag_n = 0.1 * mag_n + 0.9 * g(n);
        const bool lost = std::fabs(mag_n - mag_r) <= 0.7;
        if (r.punches.size() > rb && !lost) right.push_back(r.punches.back());
        if (n.punches.size() > nb && !lost) left.push_back(n.punches.back());
    }
}

void test_boxing() {
    const Pose rest = aim(0, 0, 0, 0.2);
    Pose nunchuk_rest;
    nunchuk_rest.pos = {-0.25, -1.9, -0.2};
    const GestureCommand punch{Gesture::thrust, 0, 0, 1};
    for (const double wind : {0.0, 0.2}) {
        std::vector<Vec3> r_rest = stroke(rest, {}, 0, 1.5, 0), n_rest = stroke(nunchuk_rest, {}, 0, 1.5, 0, kNunchukOneG);
        const std::vector<Vec3> r = stroke(rest, punch, wind), n = stroke(nunchuk_rest, punch, wind, 0.5, 0.6, kNunchukOneG);
        std::vector<Vec3> remote = r_rest, nunchuk = n_rest;
        remote.insert(remote.end(), r.begin(), r.end());
        nunchuk.insert(nunchuk.end(), n.size(), n_rest.back());
        std::vector<int> right, left;
        box(remote, nunchuk, right, left);
        std::printf("  right punch (wound %.1f s): %zu right, %zu left, first type %d\n", wind, right.size(), left.size(), right.empty() ? 0 : right[0]);
        check(right.size() == 1 && left.empty() && right[0] == 1, "Boxing: a thrust of the remote is one right straight");
        remote = r_rest, nunchuk = n_rest;
        remote.insert(remote.end(), n.size(), r_rest.back());
        nunchuk.insert(nunchuk.end(), n.begin(), n.end());
        right.clear(), left.clear();
        box(remote, nunchuk, right, left);
        std::printf("  left punch: %zu right, %zu left, first type %d\n", right.size(), left.size(), left.empty() ? 0 : left[0]);
        check(left.size() == 1 && right.empty() && left[0] == 1, "Boxing: a thrust of the Nunchuk is one left straight");
    }
}

// ---- Wii Sports Bowling: the throw (0x8031C3F8, once a frame on the frame's samples averaged; its
// tuning from BowExcelGlobal.bin and the swing's constructor 0x8031EBC8). B held starts it; the
// arm's angle is modelled from how far |a| strays from 1 g; letting go of B in the forward swing
// throws at the largest |a| of the last 6 frames, if over 1.2 g and not turning the wrong way.
struct Bowling {
    enum Result { kNone, kDropped, kBackwards, kThrown } result = kNone;
    double speed = 0, angle = 0;
    int state = 0, since = 0, still = 0, since_still = 999, peaks[2] = {0, 0}, kind = 0;
    Vec3 lpf{0, -1, 0};
    std::vector<Vec3> hist;
    double arm = 0, arm_was = 0, s32 = 0, s36 = 0, s40 = 1, top = 0;
    static double pitch(Vec3 a) { return std::atan2(a.z, -a.y); }
    void frame(Vec3 a, bool b) {
        if (result != kNone) return;
        a = {std::clamp(a.x, -3.4, 3.4), std::clamp(a.y, -3.4, 3.4), std::clamp(a.z, -3.4, 3.4)};
        const Vec3 was = lpf;
        lpf = lpf + (a - lpf) * 0.1;
        const double moved = (lpf - was).length();
        hist.push_back(a);
        const size_t n = hist.size();
        const double m = a.length();
        const auto mag = [&](size_t back) { return hist[n - 1 - back].length(); };
        switch (state) {
            case 0:
                still = moved < 0.06 ? still + 1 : 0;
                since_still = still > 30 ? 0 : since_still + 1;
                if (since_still < 120 && b) state = 1, since = -1;
                break;
            case 1: {
                bool steady = true;
                for (size_t i = 0; i + 1 < n && i < 30; ++i)
                    if (std::fabs(pitch(hist[n - 1 - i]) - pitch(hist[n - 2 - i])) > 0.08 ||
                        (hist[n - 1 - i] - hist[n - 2 - i]).length() > 0.08)
                        steady = false;
                const double th = pitch(a);
                if (th > 0 || !steady) state = 2, since = -1;
                if (steady) arm_was = arm, arm = th;
                if (!b) result = kDropped;
                break;
            }
            case 2: {
                if (since == 0) s32 = 0, s36 = 0, s40 = 1;
                s36 += 0.2 * (std::fabs(m - 1) * 0.08 - s36);
                if (since == 0) s36 = std::max(arm - arm_was, 0.0);
                if (arm > 1.570795) s40 -= 0.05;
                s40 = std::max(s40, 0.0);
                s32 = std::min(s32 + s36, 1.0);
                arm += s40 * s32 * 0.2;
                if (n >= 3) {
                    const double a1 = mag(0), a2 = mag(1), a3 = mag(2);
                    for (int k = 0; k < 2; ++k) {
                        if (peaks[k] == 0) {
                            if (a2 > (k ? 1.5 : 0.0) && a2 >= a1 && a2 > a3) ++peaks[k];
                        } else if (peaks[k] == 1) {
                            if ((k == 0 || a2 < 0.9 * top) && a2 <= a1 && a2 < a3) ++peaks[k];
                        }
                    }
                }
                if (s40 < 1 && kind == 0) kind = top > 1.6 ? 2 : 1;
                top = std::max(top, m);
                const bool seen = kind != 0 && peaks[kind - 1] >= 2;
                if (s40 < 0.3 && seen && (std::fabs(m - 1) > 0.8 || std::fabs(mag(0) - mag(1)) > 0.08)) state = 4, since = -1;
                if (!b) result = kBackwards;
                break;
            }
            case 4:
                arm = std::max(arm - std::fabs(m - 1) * 0.08, -1.2217295);
                if (!b) {
                    double turn = 0;
                    speed = 0;
                    for (size_t i = 0; i < 6 && i + 1 < n; ++i) {
                        const Vec3 p = hist[n - 1 - i], q = hist[n - 2 - i];
                        turn += p.y * q.z - p.z * q.y;
                        speed = std::max(speed, p.length());
                    }
                    if (turn / (6 * speed) < -0.15) speed = 0;
                    angle = arm;
                    result = speed > 1.2 ? kThrown : kDropped;
                }
                break;
        }
        ++since;
    }
};

// A bowl as the scripts make one: still, B pressed, the swing up drawn back while its key is
// held (the backswing), struck (the forward swing), B let go `release` seconds after the strike.
Bowling bowl(double hold, double release, double strength = 1) {
    const Pose rest = aim(0, 0, 0, 0.2);
    Body body;
    body.reset(rest);
    Bowling bw;
    const GestureCommand g{Gesture::swing, 0, 1, strength};
    const int b_at = 200, wind_at = b_at + int(kBowlingGripSeconds * kSampleHz), strike_at = wind_at + int(hold * kSampleHz),
              release_at = strike_at + int(release * kSampleHz);
    Vec3 sum;
    int in_frame = 0;
    for (int i = 0; i < release_at + 400; ++i) {
        if (i >= wind_at && i < strike_at) body.wind(g, (i - wind_at + 1) / kSampleHz);
        if (i == strike_at) body.strike(g);
        body.step(rest, {});
        int16_t c[3];
        accelerometer_body(body.force_g(), kAccOneG, c);
        sum = sum + kpad(c, kAccOneG);
        ++in_frame;
        if (int((i + 1) * 60 / kSampleHz) != int(i * 60 / kSampleHz)) {
            bw.frame(sum * (1.0 / in_frame), i >= b_at && i < release_at);
            sum = {}, in_frame = 0;
        }
    }
    return bw;
}

void test_bowling() {
    const Bowling assisted = bowl(kBowlingWindSeconds, kBowlingReleaseSeconds);
    check(assisted.result == Bowling::kThrown && assisted.speed > 2,
          "Bowling: the assisted timing throws forward at full speed");
    for (const double release : {0.1, 0.15, 0.2}) {
        const Bowling b = bowl(0.8, release);
        std::printf("  backswing held 0.8 s, B let go %.2f s after the stroke: result %d, speed %.2f g, at %.0f degrees\n", release,
                    int(b.result), b.speed, b.angle * 180 / kPi);
        check(b.result == Bowling::kThrown && b.speed > 2 && b.angle < 110 * kPi / 180,
              "Bowling: B held, swing up drawn back and struck, B let go in the stroke: thrown, fast, forwards");
    }
    const Bowling hurried = bowl(0.4, 0.15);
    check(hurried.result == Bowling::kBackwards,
          "Bowling: a backswing under half a second is let go before the game sees the forward swing (dropped behind)");
    const Bowling late = bowl(0.8, 0.5);
    check(late.result != Bowling::kThrown || late.speed < 2, "Bowling: let go long after the stroke: slow, if at all");
}

// ---- Wii Play Charge!: the jump (0x802A3FE8): the frame's samples averaged (each axis within
// 3.4 g), a jolt across the remote (x and y) of 2.5 g or more while its length (z) stays within 3 g.
void test_charge() {
    const Pose rest = sideways(0);
    const std::vector<Vec3> s = stroke(rest, {Gesture::flick, 0, 0, 1}, 0);
    int jumps = 0;
    double best = 0;
    for (size_t at = 0; at + 3 <= s.size(); at += 3) {
        Vec3 sum;
        for (size_t i = at; i < at + 3; ++i)
            sum = sum + Vec3{std::clamp(s[i].x, -3.4, 3.4), std::clamp(s[i].y, -3.4, 3.4), std::clamp(s[i].z, -3.4, 3.4)};
        const Vec3 a = sum * (1.0 / 3);
        const double m2 = a.x * a.x + a.y * a.y;
        best = std::max(best, m2);
        if (m2 >= 6.25 && std::fabs(a.z) <= 3.0) ++jumps;
    }
    std::printf("  flick held sideways: x-y jolt up to %.2f g squared, %d frames over 6.25\n", best, jumps);
    check(jumps > 0, "Charge!: a flick held sideways jumps");
    const std::vector<Vec3> still = stroke(rest, {}, 0, 1.0, 0);
    check(std::fabs(still.back().y + 1) < 0.02 && std::fabs(still.back().x) < 0.02, "Charge!: held sideways and level: (0, -1, 0), no turn, no speed-up");
}

// The samples a frame (60 a second) reads of the remote's 200: [begin, end), the newest last.
std::vector<std::pair<size_t, size_t>> frames(size_t samples) {
    std::vector<std::pair<size_t, size_t>> out;
    for (size_t f = 0;; ++f) {
        const size_t b = size_t(double(f) * kSampleHz / 60), e = size_t(double(f + 1) * kSampleHz / 60);
        if (e > samples) break;
        out.push_back({b, e});
    }
    return out;
}

// A hold settled: what the remote reports after a second still in `pose`.
Vec3 held(const Pose& pose, int one_g = kAccOneG) { return stroke(pose, {}, 0, 1.0, 0, one_g).back(); }

// ---- Wii Play Charge!: steering and speed (0x802A5370 and the race's update): the frame's average;
// only while x*x + y*y stays under 1.44 (1.2 g): steer = atan2(z, |(x, y)|) / 90 degrees (linear, no dead
// zone), lean = atan2(x, |(y, z)|) / 90 degrees: -0.2 (18 degrees forward) starts it moving, about
// -0.11 gives full acceleration, -0.5 the full speed cap; leaning back brakes.
void test_charge_steer() {
    const auto angles = [](Vec3 a, double& steer, double& lean) {
        steer = std::atan2(a.z, std::hypot(a.x, a.y)) / (kPi / 2);
        lean = std::atan2(a.x, std::hypot(a.y, a.z)) / (kPi / 2);
        return a.x * a.x + a.y * a.y < 1.44;
    };
    double steer = 0, lean = 0;
    bool ok = angles(held(tilted(sideways(0), -85 * kPi / 180)), steer, lean);
    std::printf("  leaning forward (85 degrees): steer %.2f, lean %.2f\n", steer, lean);
    check(ok && lean <= -0.5 && std::fabs(steer) < 0.02, "Charge!: tilt forward held sideways: moving, full speed, straight");
    ok = angles(held(tilted(sideways(0), 85 * kPi / 180)), steer, lean);
    check(ok && lean > 0.5 && std::fabs(steer) < 0.02, "Charge!: tilt back held sideways: brakes");
    double steer_r = 0, steer_l = 0;
    ok = angles(held(tilted(sideways(75 * kPi / 180), -0.4)), steer_r, lean) &&
         angles(held(tilted(sideways(-75 * kPi / 180), -0.4)), steer_l, lean);
    std::printf("  twisted 75 degrees each way while leaning on: steer %.2f, %.2f\n", steer_r, steer_l);
    check(ok && std::fabs(steer_r) > 0.6 && std::fabs(steer_l) > 0.6 && steer_r * steer_l < 0 && lean <= -0.2,
          "Charge!: twisting held sideways steers both ways, still leaning on, in the steering's range");
}

// ---- Wii Play Fishing: the pull up (0x8020680C, once a frame while a fish bites): the frame's newest
// sample's y under -1.4 g and none of the 20 newest over -0.5 g (held level or pointing down before it).
int fishing_pulls(const std::vector<Vec3>& s) {
    int pulls = 0;
    for (const auto& [b, e] : frames(s.size())) {
        if (!(s[e - 1].y < -1.4) || e < 20) continue;
        bool low = true;
        for (size_t i = e - 20; i < e; ++i)
            if (s[i].y > -0.5) low = false;
        if (low) ++pulls;
    }
    return pulls;
}
void test_fishing() {
    for (const double aim_y : {0.0, -0.6}) {
        const Pose rest = aim(0, aim_y, 0, 0.35);
        const int pulls = fishing_pulls(stroke(rest, {Gesture::flick, 0, 0, 1}, 0));
        std::printf("  flick pointing %.1f down the screen: %d frames pass\n", -aim_y, pulls);
        check(pulls > 0, "Fishing: a flick pulls up");
        check(fishing_pulls(stroke(rest, {}, 0, 1.5, 0)) == 0, "Fishing: held still: no pull");
    }
}

// ---- Wii Play Billiards: the shot (B pressed on the cue ball: 0x802BF9D4; armed 0x802BF754; the thrust
// 0x802BE744, a frame at a time): drawn back over 0.1 m from where B was pressed, then pushed in past it
// with B held. The power is from the 20 newest samples: the distance's steps in (each under 0.03 m)
// times 7500 by a weight, and the ten hardest pulls away from gravity (forwards) times 40; under 6 is
// no shot, at most 150. KPAD's distance is from the lights' separation (kp_dist_vv1 / length).
struct Billiards {
    int state = 2, shots = 0;
    double ref = 0, power = 0;
    Vec3 grav{0, -1, 0};
};
double kpad_dist(const Pose& p) {
    const std::array<Dot, 4> d = camera(p);
    if (!d[0].size || !d[1].size) return -1;
    const double vx = (double(d[1].x) - d[0].x) * 2 / 1024, vy = (double(d[1].y) - d[0].y) * 2 / 1024;
    return (0.2 / kCameraTan) / std::hypot(vx, vy);
}
Billiards cue(double wind, double strength) {
    const Pose rest = aim(0, -0.3, 0, 0.35);
    Body body;
    body.reset(rest);
    Billiards bl;
    const GestureCommand g{Gesture::thrust, 0, 0, strength};
    std::vector<Vec3> acc;
    std::vector<double> dist;
    const int b_at = 100, wind_at = 140, strike_at = wind_at + int(wind * kSampleHz), end = strike_at + 300;
    for (int i = 0; i < end; ++i) {
        if (i >= wind_at && i < strike_at) body.wind(g, (i - wind_at + 1) / kSampleHz);
        if (i == strike_at) body.strike(g);
        dist.push_back(kpad_dist(body.step(rest, {})));
        int16_t c[3];
        accelerometer_body(body.force_g(), kAccOneG, c);
        acc.push_back(kpad(c, kAccOneG));
    }
    for (const auto& [b, e] : frames(acc.size())) {
        const size_t n = e - 1;  // the newest
        const bool b_held = n >= size_t(b_at);
        if (bl.state == 2 && b_held) bl.state = 3, bl.ref = dist[n];
        else if (bl.state == 3 && dist[n] > bl.ref + 0.1) bl.state = 4;
        else if (bl.state == 4) {
            const Vec3 a = acc[n];
            const double len = a.length();
            if (std::fabs(len - 1) < 0.2) bl.grav = bl.grav + a * (0.5 / len), bl.grav = bl.grav * (1 / bl.grav.length());
            const bool fwd = dist[n] >= 0 && dist[n] < bl.ref;
            if (!fwd || e <= 21) continue;
            std::vector<double> steps, v;
            for (size_t i = 0; i < 20; ++i) {
                const double d = dist[n - i - 1] - dist[n - i];
                if (dist[n - i] >= 0 && dist[n - i - 1] >= 0 && d < 0.03) steps.push_back(d);
                const Vec3 s = acc[n - i];
                v.push_back((s - bl.grav).length() * (s.z > bl.grav.z ? -1 : 1));
            }
            if (steps.size() < 3) continue;
            const double w = 0.5 + 0.4 * std::clamp((dist[n] - 1) / 1.5, 0.0, 1.0);
            double mean_d = 0;
            for (double d : steps) mean_d += d;
            mean_d /= double(steps.size());
            std::sort(v.begin(), v.end(), std::greater<>());
            double top = 0;
            int hard = 0;
            for (size_t i = 0; i < 10; ++i) top += v[i], hard += v[i] > 3.4;
            const double p = (1 - w) * mean_d * 7500 + std::max(0.0, top / 10 * (1 + hard / 10.0) * 40 * w);
            if (p < 6) {
                bl.state = 3;
                continue;
            }
            bl.power = std::clamp(p, 10.0, 150.0), ++bl.shots, bl.state = 6;
        }
    }
    return bl;
}
void test_billiards() {
    for (const double strength : {0.2, 0.6, 1.0}) {
        const Billiards b = cue(0.5, strength);
        std::printf("  B held, thrust drawn back 0.5 s, strength %.1f: %d shot, power %.0f (10-150)\n", strength, b.shots, b.power);
        check(b.shots == 1, "Billiards: B on the cue ball, the thrust drawn back and let go: one shot");
    }
    check(cue(0.5, 0.2).power < cue(0.5, 1.0).power, "Billiards: a harder thrust is a harder shot");
    check(cue(0.05, 1.0).shots == 0, "Billiards: not drawn back the game's 10 cm: no shot");
}

// ---- Wii Sports Baseball: the bat (0x8026D5DC, 0x8025D7D8): a swing starts when a sample other than the
// frame's newest reads z over 1.2 g; its power (0x80259EF4, 0x8026D570) is 0.3 times the largest step in
// the x-y pull between frames' newest samples, 0.4 none, 0.9 full. The pitch (0x8026D830): the frame's
// second newest sample over 2.5 g, its speed by the same steps (0.7 / 0.9 / 1.1 / 1.2 a tier each).
double frame_steps(const std::vector<Vec3>& s) {
    double m = 0;
    const auto f = frames(s.size());
    for (size_t k = 1; k < f.size(); ++k) {
        const Vec3 a = s[f[k].second - 1], b = s[f[k - 1].second - 1];
        m = std::max(m, std::hypot(a.x - b.x, a.y - b.y));
    }
    return 0.3 * m;
}
void test_baseball() {
    for (const double tilt : {0.0, 70.0}) {
        const Pose rest = tilted(aim(0, 0, 0, 0.35), tilt * kPi / 180);
        for (const double dir : {-1.0, 1.0}) {
            const std::vector<Vec3> s = stroke(rest, {Gesture::swing, dir, 0, 1}, 0.2);
            int starts = 0;
            for (const auto& [b, e] : frames(s.size()))
                for (size_t i = b; i + 1 < e; ++i)
                    if (s[i].z > 1.2) {
                        ++starts;
                        break;
                    }
            const double p = frame_steps(s), power = std::clamp((p - 0.4) / 0.5, 0.0, 1.0);
            std::printf("  swing %s from %.0f degrees up: %d frames over 1.2 g, power %.2f\n", dir < 0 ? "left" : "right", tilt, starts, power);
            check(starts > 0 && power > 0.9, "Baseball: a swing starts the bat, at full power");
        }
        check(frame_steps(stroke(rest, {}, 0, 1.0, 0)) < 0.4, "Baseball: held still: no power");
    }
    const Pose rest = aim(0, 0, 0, 0.35);
    for (const double strength : {0.4, 1.0}) {
        const std::vector<Vec3> s = stroke(rest, {Gesture::swing, 0, -1, strength}, 0.3);
        int over = 0;
        for (const auto& [b, e] : frames(s.size()))
            if (e - b >= 2 && s[e - 2].length() > 2.5) ++over;
        const double p = frame_steps(s);
        const int tier = p > 1.2 ? 4 : p > 1.1 ? 3 : p > 0.9 ? 2 : p > 0.7 ? 1 : 0;
        std::printf("  overhead swing at %.1f: %d frames over 2.5 g, speed tier %d of 4\n", strength, over, tier);
        check(over >= 2, "Baseball: an overhead swing pitches");
        if (strength == 1.0) check(tier == 4, "Baseball: a full overhead swing is the fastest pitch");
    }
}

// ---- Wii Sports Boxing: each glove's height from its hand's gravity (0x802F5D84, 0x802D3CF8): the
// low-passed pull's direction d, (d.x, d.z, d.y) turned about x by -0.10 pi (the remote) or -0.14 pi
// (the Nunchuk); height = clamp((z + 0.8) / 1.8, 0, 1) * 2 - 1. A guard is both hands up.
double glove_height(Vec3 l, double turn) {
    const Vec3 d = l * (1 / l.length()), v{d.x, d.z, d.y};
    const double z = v.y * std::sin(turn) + v.z * std::cos(turn);
    return std::clamp((z + 0.8) / 1.8, 0.0, 1.0) * 2 - 1;
}
void test_boxing_guard() {
    const double up = 85 * kPi / 180;
    const double level_r = glove_height(held(aim(0, 0, 0, 0.35)), -0.10 * kPi);
    const double guard_r = glove_height(held(hold(0, 0, 0, up, 0.35, false)), -0.10 * kPi);
    const double guard_n = glove_height(held(nunchuk_hold(0, up), kNunchukOneG), -0.14 * kPi);
    std::printf("  glove heights: remote level %.2f, raised %.2f; Nunchuk raised %.2f\n", level_r, guard_r, guard_n);
    check(level_r < -0.9 && guard_r > 0.15 && guard_n > 0.15, "Boxing: tilt back raises both gloves to the guard");
    const Vec3 lean_r = held(hold(0, 0, 0.5, up, 0.35, false)), lean_n = held(nunchuk_hold(0.5, up), kNunchukOneG);
    std::printf("  twisted 0.5 in the guard: remote (%.2f, %.2f, %.2f), Nunchuk (%.2f, %.2f, %.2f)\n", lean_r.x, lean_r.y, lean_r.z,
                lean_n.x, lean_n.y, lean_n.z);
    check(lean_r.x * lean_n.x > 0 && std::fabs(lean_r.x) > 0.3, "Boxing: twisted in the guard, both hands lean the same way");
}

// ---- Wii Play Pose Mii (0x802D67C4, 0x802DFBEC) and Laser Hockey (0x8021E020): the twist is KPAD's
// horizon from the two lights; Pose Mii turns the Mii 4 times it (and needs both lights), and takes it
// within 20 degrees: the remote within 5. Laser Hockey turns the paddle 3 times it.
void test_twist() {
    double worst = 0;
    for (int deg = -60; deg <= 60; deg += 5) {
        const std::array<Dot, 4> d = camera(aim(0.2, -0.1, deg * kPi / 180, 0.35));
        if (!d[0].size || !d[1].size) {
            worst = 99;
            break;
        }
        const double vx = double(d[1].x) - d[0].x, vy = double(d[1].y) - d[0].y;
        // (The lights' line in the picture, y down: turned right, they turn the other way. motion_test checks
        // KPAD's sign; this, how closely each step comes through.)
        const double read = std::atan2(vy, vx) * 180 / kPi;
        worst = std::max(worst, std::fabs(read + deg));
    }
    std::printf("  twist read back from the lights, worst %.2f degrees\n", worst);
    check(worst < 1.25, "Pose Mii: each 5 degree twist is read back to within a quarter of Pose Mii's tolerance");
}

// ---- Wii Sports Golf: the swing (0x802B4794 per sample, oldest first; its parts 0x802B4474, 0x802B3BA0,
// 0x802B2740, 0x802B3FF4, 0x802B36EC, 0x802B34FC, 0x802B2F90; the power 0x802A28DC's vfunc +24). Three
// filtered copies of the pull (RPSysCoreController's ExStatus: 0.1 and 0.044, 0.05, 1.0); the energy is
// the largest decaying sum of the filtered pull's changes times its largest size, by club; a model of
// the club's angle from gravity sets the threshold the energy must pass (higher the further back), and
// smooth motion along gravity's expected line (a backswing) is held down. The club then swings through
// by itself; the energy until 75-100 samples after the strike is the power. The cosmetic parts are left out.
namespace golf {
double bias(double a, double x) {  // 0x802A3CF4: sign(x) |x|^log2(1/a)
    if (std::fabs(x) < 0.001 || a <= 0) return 0;
    const double r = std::exp(std::log(std::fabs(x)) * std::log(1 / a) * 1.4426950216293335);
    return x < 0 ? -r : r;
}
double ibias(double a, double x) {  // 0x802A3BF4
    if (std::fabs(x) < 0.001) return 0;
    if (a <= 0) return 1;
    if (a >= 1) return 0;
    const double r = std::exp(std::log(std::fabs(x)) / (1.4426950216293335 * std::log(1 / a)));
    return x < 0 ? -r : r;
}
struct Ex {  // RPSysCoreController's CalcAcc
    double thr, rate, acc[3] = {0, 0, 0}, value = 0, speed = 0;
    void feed(const double a[3]) {
        double n[3], sp = 0, v = 0;
        for (int i = 0; i < 3; ++i) {
            const double d = a[i] - acc[i], m = std::fabs(d);
            n[i] = acc[i] + (m >= thr ? 1.0 : std::pow(m / thr, 4)) * rate * d;
            sp += (acc[i] - n[i]) * (acc[i] - n[i]), v += n[i] * n[i];
        }
        for (int i = 0; i < 3; ++i) acc[i] = n[i];
        speed = std::sqrt(sp), value = std::sqrt(v);
    }
};
constexpr double kScale[] = {0.037, 0.041, 0.045, 0.15}, kLo[] = {0.08, 0.08, 0.08, 0.1}, kKnee[] = {0.2, 0.2, 0.2, 0.15},
                 kBias[] = {0.6, 0.55, 0.5, 0.42};
double power(int club, double e) {  // on the fairway
    const double lo = kLo[club], k = kKnee[club], b = kBias[club];
    const double yk = lo + (1 - lo) * bias(b, (k - lo) / (1 - lo));
    const double y = e > k ? lo + (1 - lo) * bias(b, (e - lo) / (1 - lo)) : lo + (yk - lo) * bias(0.2, (e - lo) / (k - lo));
    return std::clamp(std::max(y, lo), 0.0, 1.25);
}
struct Swing {
    int club;
    bool p;
    double k72, k76, k84, k88, k92, k96, k104, k108, k112, k116, k120, k124, k128, k132, k136, k80;
    Ex ex1{0.1, 0.044}, ex2{0.1, 0.05}, ex3{0.1, 1.0};
    std::array<std::pair<double, double>, 32> buf{};
    int idx = 0, cls = 0, cnt = 0, state = 0, n396 = 0, f400 = 0;
    double a172 = 0, a176 = 0, a180 = 0, a184 = 0, a188 = 0, ang = 0, out196 = 0, G[3] = {0, 0, 0}, tgt = 0, dev = 0, mindev = 0;
    double d[3] = {0, 0, 0}, vel = 0, acc404 = 0, e8 = 0, e12 = 0, e16 = 0, v24 = 0, v28 = 0, s32 = 0, s36 = 0, m40 = 0, m44 = 0;
    double s48 = 0, s52 = 0, n56 = 0, n60 = 0, de = 0, r416 = 0, k412 = 0, max236 = 0, o240 = 0, o244 = 0, prevx = 0, w248 = 0,
           thr = 1;
    explicit Swing(int c) : club(c), p(c == 3) {
        k72 = p ? -0.1745 : -0.3491, k76 = p ? 0.7854 : 4.7124, k88 = p ? 0.1 : 0.08, k92 = p ? 0.8 : 0.4, k96 = p ? 0.1 : 0.3;
        k84 = p ? 1.5708 : 4.7124, k104 = p ? 0.5 : 0.7, k108 = p ? 0.0 : 0.5236, k112 = p ? 0.001 : 0.005;
        k116 = p ? 0.0016 : 0.0008, k120 = p ? 0.0007 : 0.01, k124 = p ? 0.5 : 0.3, k128 = p ? -0.013 : -0.003;
        k132 = p ? 0.388889 : 0.5, k136 = p ? 0.46 : 0.5, k80 = 0.5 * k76;
    }
    void reset_energy() {  // 0x802B4A14
        buf = {}, idx = 0, e8 = e12 = v24 = v28 = s32 = s36 = m40 = m44 = s48 = s52 = n56 = n60 = de = 0, cls = cnt = 0;
    }
    void reset_state() {  // 0x802B499C
        f400 = 0, r416 = k412 = max236 = o240 = o244 = prevx = w248 = e16 = 0, n396 = 0, thr = 1, state = 0;
        if (p) acc404 = vel = 0;
    }
    // A sample (KPAD's acc, each axis within 3.4 g); true when the club strikes.
    bool sample(Vec3 in) {
        const double a[3] = {std::clamp(in.x, -3.4, 3.4), std::clamp(in.y, -3.4, 3.4), std::clamp(in.z, -3.4, 3.4)};
        ex1.feed(a), ex2.feed(a), ex3.feed(a);
        classify();
        const double v = ex2.value, sp = ex2.speed, sc = kScale[club];
        v24 = std::max(v24, v), v28 = std::max(v28, v);
        s32 = s32 * 0.992 + sp, s36 = s36 * 0.992 + sp;
        m40 = std::max(m40, s32), m44 = std::max(m44, s36);
        const double ne8 = m40 * v24 * sc, ne12 = m44 * v28 * sc;
        de = ne8 - e8;
        e8 = std::max(e8, ne8), e12 = std::max(e12, ne12);
        return club_step(ex3.acc);
    }
    void classify() {  // 0x802B4474 (its sideways classes unread elsewhere; only the stillness reset matters)
        buf[size_t(idx)] = {ex1.acc[0], ex1.acc[1]}, idx = (idx + 1) % 32;
        const auto q1 = buf[size_t((idx + 31) % 32)], q2 = buf[size_t((idx + 21) % 32)];
        const double mx = 0.5 * (q1.first + q2.first), my = 0.5 * (q1.second + q2.second), l = std::hypot(mx, my);
        if (l != 0) n60 = mx / l, n56 = -my / l;
        const double sv = n56 * (q1.first - q2.first) + n60 * (q1.second - q2.second);
        s48 = std::max(s48, sv), s52 = std::min(s52, sv), cls = 0;
        if (de < 0.0003) {
            if (++cnt > int(std::clamp(4 + 26 * (e8 - 0.1) / 0.05, 4.0, 30.0))) cls = 3;
        } else {
            cnt = 0;
        }
    }
    void torque(const double a[3]) {  // 0x802B2740
        const double dt = a[0] * d[0] + a[1] * d[1];
        const double px = a[0] - dt * d[0], py = a[1] - dt * d[1], pz = -dt * d[2], m = std::sqrt(px * px + py * py + pz * pz);
        const double f31 = 0.70710677 - dt, dm = m - a176, dz = a[2] - a172;
        a176 = m, a172 = a[2];
        const double jerk = std::sqrt(dz * dz + (2.2 * dm) * (2.2 * dm));
        const double t = f31 * std::clamp(0.2 * bias(0.5, jerk / 0.2), 0.0, 0.2);
        a180 *= 0.97, a184 *= 0.95;
        if (f31 > 0) {
            a180 += t / (1 + std::clamp(10 * bias(0.4, -a184), 0.0, 10.0));
        } else {
            const double f30 = (1 + std::clamp(20 * bias(0.6, a180), 0.0, 20.0)) *
                               std::clamp(0.97 * bias(0.1, std::fabs(ang) / k80) + 0.03, 0.03, 1.0);
            a184 = std::max(a184 + t / f30, -12.0);
        }
        const double sm = a180 + a184;
        a188 = a188 * 0.9 + 0.1 * (sm > 0 ? 1.0 : -1.0) * std::clamp(bias(0.3, std::fabs(sm)), 0.0, 1.0);
    }
    void orient(const double a[3]) {  // 0x802B3FF4
        const double m = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        double n[3] = {0, 0, 0};
        if (m >= 1.2e-38)
            for (int i = 0; i < 3; ++i) n[i] = a[i] / m;
        dev = std::fabs(1 - m);
        if (dev < mindev) mindev = dev;
        else mindev += 0.03 * (dev - mindev);
        const double al = k96 / (1 + 10 * bias(k92, dev * 0.5));
        double g[3], gm = 0;
        for (int i = 0; i < 3; ++i) g[i] = G[i] * (1 - al) + n[i] * al, gm += g[i] * g[i];
        gm = std::sqrt(gm);
        for (int i = 0; i < 3; ++i) G[i] = gm >= 1.2e-38 ? g[i] / gm : g[i];
        const double f3 = std::fabs(tgt), f2 = std::fabs(ang);
        const double f5 = dev < 1 ? std::clamp(f3 + dev * (f2 - f3), std::min(f3, f2), std::max(f3, f2)) : f2;
        if (p) {
            d[0] = 1, d[1] = 0, d[2] = 0;
        } else {
            const double dx = 1 - f5 / k80, dy = -f5 / k80, dl = std::hypot(dx, dy);
            if (dl >= 1.2e-38) d[0] = dx / dl, d[1] = dy / dl, d[2] = 0;
        }
        double th = p ? std::atan2(-G[0], G[2]) : std::atan2(G[1], G[2]);
        if (th > 0 && tgt < -1.5707964) th -= 2 * kPi;
        else if (!p && th > 0.7853982) th -= 2 * kPi;
        const double x = std::fabs(k108 + th) * k76 / (k76 - k108), c = k76 * (k80 - k108) / (k76 - k108);
        tgt = std::clamp(-k76 * ibias(c / k76, x / k76), -k84, k72);
    }
    double calc196() const {
        if (p && ang < -0.8 * k76) return std::clamp(0.1 * bias(0.2, (ang + k84) / (-0.8 * k76 + k84)), 0.0, 0.1);
        return std::clamp(0.5 * (1 + ang / k76), 0.0, 1.0);
    }
    double raw() const { return state == 1 ? 0 : state == 2 ? e12 : e16; }
    bool club_step(const double in[3]) {  // 0x802B3BA0
        const double a[3] = {in[0], in[1], in[2]};
        torque(a);
        const double dx = a[0] - prevx;
        if (dx > 0 && a[0] > 0) acc404 += dx * k128 / (1 + 6 * bias(0.8, std::fabs(a[2] - 1) * 0.5) + 4 * std::fabs(ang));
        prevx = a[0];
        orient(a);
        if (state == 0) {
            state0();
            return false;
        }
        if (state <= 3) return state123();
        const double f2 = std::max(0.008 * ang, 0.005);  // state 4: back to rest
        vel = (vel - f2) * 0.9, ang += vel;
        reset_energy();
        if (ang < (p ? 0.001745 : 0.0349)) reset_state();
        return false;
    }
    void state0() {  // 0x802B36EC, 0x802B34FC
        if (f400) {
            if (a188 > -k112) {
                f400 = 0, r416 = 0;
            } else {
                const double f4 = e8 < 0.1 ? 0.0 : std::clamp(0.95 + 0.04 * bias(0.95, (e8 - 0.1) / 0.05), 0.95, 0.99);
                v24 *= f4, e8 *= f4, s32 *= f4, m40 *= f4;
            }
        } else if (a188 < -k112) {
            f400 = 1, k412 = 1, acc404 = 0;
        }
        if (f400 && a184 - r416 < 0) {
            const double f31 = a184 - r416;
            r416 = a184;
            acc404 += k116 * f31 * (1 - 0.95 * bias(0.75, std::fabs(acc404) / 0.002));
        }
        vel = std::clamp(vel + acc404, -0.06, 0.12);
        acc404 *= 0.99;
        k412 *= std::clamp(0.99 + 0.009 * dev, 0.99, 0.999);
        vel = (vel + 0.006 * bias(0.3, 1 - k412) * (tgt - ang)) * (0.9 + 0.09 * k412);
        if (ang + vel < k72 || vel < 0) ang += vel;
        const double f1 = std::fabs(ang);
        max236 = f1 > max236 ? f1 : max236 * 0.99;
        const double f3 = std::fabs(k72);
        const double t = std::clamp(k88 + (k124 - k88) * bias(0.4, (max236 - f3) / (k76 - f3)), k88, k124);
        thr = t <= thr ? t : thr + w248 * (t - thr);
        w248 += std::clamp(1e-4 + (k120 - 1e-4) * bias(0.1, (mindev - 0.5) / -0.5), 1e-4, k120) * (1 - w248);
        if (e8 > thr) state = 1;
        if (cls == 3) reset_energy();
        out196 = calc196();
        const double c = k132;
        const double out = p ? out196 : out196 < c ? c * bias(k104, out196 / c) : c + (1 - c) * bias(1 - k104, (out196 - c) / (1 - c));
        if (state == 1) o240 = out196, o244 = out;
    }
    bool state123() {  // 0x802B2F90
        const double t = (k76 - 0.6981317) * std::clamp(power(club, raw()), 0.0, 1.0);
        vel = (vel + 0.005 * (t - ang)) * 0.92, ang += vel;
        if (state == 2) {
            if (++n396 > int(std::clamp(75 + 25 * (power(club, raw()) - 1.25) / -0.25, 75.0, 100.0)) || cls == 3)
                e16 = e12, n396 = 0, state = 3;
        } else if (state == 3 && ++n396 > 70) {
            state = 4, vel = 0;
        }
        out196 = calc196();
        const double out = o240 != 1 ? o244 + (1 - o244) * (out196 - o240) / (1 - o240) : o244;
        if (state == 1 && out > k136) {
            state = 2, n396 = 0;
            return true;
        }
        return false;
    }
};
}  // namespace golf

// A golf stroke as the controls make it (controls.cpp golf_club): pointing down, twisted a quarter for a club
// (square for the putter), A held, the swing drawn back for `held` seconds and let go.
struct GolfShot {
    int strike_sample = -1, struck = -1;
    double power = -1;
};
GolfShot golf_shot(int club, double held) {
    const bool putter = club == 3;
    const Pose rest = hold(0, 0, putter ? 0 : kPi / 2, -80 * kPi / 180, 0.35, false);
    GestureCommand g{Gesture::swing, putter ? -1.0 : 1.0, 0, putter ? 1.0 : 0.78};
    g.back = (putter ? 15 : 60) * kPi / 180, g.wind_time = putter ? 1.2 : 0.8, g.through = (putter ? 30 : 90) * kPi / 180;
    g.slowest = putter ? 0.6 : 0.9, g.by_wound = true;
    Body body;
    body.reset(rest);
    golf::Swing sw(club);
    GolfShot out;
    const int wind_at = 300, strike_at = wind_at + int(held * kSampleHz);
    for (int i = 0; i < strike_at + 400; ++i) {
        if (i >= wind_at && i < strike_at) body.wind(g, (i - wind_at + 1) / kSampleHz);
        if (i == strike_at) body.strike(g), out.strike_sample = i;
        body.step(rest, {});
        int16_t c[3];
        accelerometer_body(body.force_g(), kAccOneG, c);
        const int was = sw.state;
        if (sw.sample(kpad(c, kAccOneG)) && out.struck < 0) out.struck = i;
        if (was == 2 && sw.state == 3 && out.power < 0) out.power = golf::power(club, sw.e16);
    }
    return out;
}
void test_golf() {
    // Addressing the ball (0x802B439C, by 0x802C16A4): the filtered pull's z within 0.3 to 1.2 g, x within 0.5 g.
    for (const double twist : {0.0, kPi / 2}) {
        const Vec3 a = held(hold(0, 0, twist, -80 * kPi / 180, 0.35, false));
        std::printf("  addressing, twisted %.0f degrees: (%.2f, %.2f, %.2f)\n", twist * 180 / kPi, a.x, a.y, a.z);
        check(a.z >= 0.3 && a.z <= 1.2 && std::fabs(a.x) <= 0.5, "Golf: pointing down, the stance the game waits for");
    }
    for (const int club : {0, 1, 2}) {
        double last = 0;
        bool rising = true, early = false;
        for (const double held : {0.4, 0.5, 0.6, 0.7, 0.8}) {
            const GolfShot s = golf_shot(club, held);
            std::printf("  club %d, drawn back %.1f s: struck %+d samples after the stroke began, power %.2f\n", club, held,
                        s.struck - s.strike_sample, s.power);
            rising = rising && s.power > last - 0.02, early = early || s.struck < s.strike_sample, last = s.power;
        }
        check(!early && rising && golf_shot(club, 0.4).power < 0.5 && last > 0.9,
              "Golf: a club's swing strikes in the downswing, from weak to full by how long it is drawn back");
    }
    double last = 0;
    bool rising = true, early = false;
    for (const double held : {0.4, 0.6, 0.8, 0.96}) {
        const GolfShot s = golf_shot(3, held);
        std::printf("  putter, drawn back %.2f s: struck %+d samples after, power %.2f\n", held, s.struck - s.strike_sample, s.power);
        rising = rising && s.power > last - 0.02, early = early || s.struck < s.strike_sample, last = s.power;
    }
    check(!early && rising && golf_shot(3, 0.4).power < 0.3 && last > 1.0, "Golf: the putter's stroke, from a tap to a long putt");
}
}  // namespace

int main() {
    test_tennis();
    test_boxing();
    test_bowling();
    test_charge();
    test_charge_steer();
    test_fishing();
    test_billiards();
    test_baseball();
    test_boxing_guard();
    test_twist();
    test_golf();
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
