// The strokes the Wii Remote emulation draws (rp/src/motion.hpp), through
// the games' own tests of them, written out here from their code (Wii Sports
// rev 1 and Wii Play rev 1, USA): the accelerometer's counts as KPAD reads
// them, sample by sample at 200 a second, into each recogniser.
#include "motion.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace wiiplay::motion;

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
        const std::vector<Vec3> still_r = stroke(rest, {}, 0, 3.0, 0, kAccOneG);
        std::vector<Vec3> rp = stroke(rest, {}, 0, 1.5, 0), np = stroke(nunchuk_rest, {}, 0, 1.5, 0, kNunchukOneG);
        const std::vector<Vec3> r = stroke(rest, punch, wind), n = stroke(nunchuk_rest, punch, wind, 0.5, 0.6, kNunchukOneG);
        std::vector<Vec3> remote = rp, nunchuk = np;
        remote.insert(remote.end(), r.begin(), r.end());
        nunchuk.insert(nunchuk.end(), n.size(), np.back());
        std::vector<int> right, left;
        box(remote, nunchuk, right, left);
        std::printf("  right punch (wound %.1f s): %zu right, %zu left, first type %d\n", wind, right.size(), left.size(), right.empty() ? 0 : right[0]);
        check(right.size() == 1 && left.empty() && right[0] == 1, "Boxing: a thrust of the remote is one right straight");
        remote = rp, nunchuk = np;
        remote.insert(remote.end(), n.size(), rp.back());
        nunchuk.insert(nunchuk.end(), n.begin(), n.end());
        right.clear(), left.clear();
        box(remote, nunchuk, right, left);
        std::printf("  left punch: %zu right, %zu left, first type %d\n", right.size(), left.size(), left.empty() ? 0 : left[0]);
        check(left.size() == 1 && right.empty() && left[0] == 1, "Boxing: a thrust of the Nunchuk is one left straight");
        (void)still_r;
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
    const int b_at = 200, wind_at = b_at + 40, strike_at = wind_at + int(hold * kSampleHz),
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
}  // namespace

int main() {
    test_tennis();
    test_boxing();
    test_bowling();
    test_charge();
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
