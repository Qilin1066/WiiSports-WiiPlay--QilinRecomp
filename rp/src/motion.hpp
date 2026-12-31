// The Wii Remote as a body in space, and the raw data its sensors report:
// the accelerometer's counts, the pointer camera's dots and the MotionPlus
// gyroscope's counts, all from one pose that moves, so the three agree as on
// the real remote (KPAD checks the camera's tilt against the accelerometer's,
// and MotionPlus's sums against both). wpad.cpp turns a Sample into WPAD's
// status structures; KPAD, lifted, does the rest as on the console.
//
// The world: x to the player's right, y towards the television, z up, in
// metres; the sensor bar's two lights at (+-0.1, 0, 0). The remote's own axes,
// as vectors in the world: r its right side, f where it points, u its face
// (the buttons). Its pose q turns (1,0,0), (0,1,0), (0,0,1) into r, f, u.
//
// The hardware's numbers:
//   accelerometer  X towards the remote's left, Y towards its back (the player
//                  holding it), Z out of the face (a right-handed set),
//                  counts of the force it feels other than gravity's pull
//                  (at rest: 1 g up), 104 counts a g, zero point taken off
//                  (WPAD reports it so); the Nunchuk's alike at 200 counts a g
//   camera         1024 by 768, the view 2 * atan(0.383864) = 42 degrees across
//                  (KPAD's own figure), square pixels; x grows to the right of
//                  the picture, y downwards
//   MotionPlus     three 14-bit counts about the remote's right (pitch: nose
//                  up), down (yaw: nose right) and forward (roll: right side
//                  down) axes, zero at 8192: 20 counts a degree a second in its
//                  slow mode (to 400 degrees a second), 1200/5333 in its fast
//                  mode, as the calibration wpad.cpp reports says
// The signs are the games' own: KPAD's acceleration is (-X, -Z, Y), so its x
// is the remote's right, y down, z back: a swing's pull in towards the elbow
// reads positive z (Wii Sports Tennis starts a swing on it). KMPLS turns its
// pose about the right, down and forward axes by its pitch, yaw and roll
// (motion_test.cpp checks both).
#pragma once

#include <array>
#include <cstddef>
#include <cmath>
#include <cstdint>

namespace rp::motion {

struct Vec3 {
    double x = 0, y = 0, z = 0;
    friend Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    friend Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    friend Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
    friend Vec3 operator*(double s, Vec3 a) { return a * s; }
    friend double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    friend Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
    double length() const { return std::sqrt(x * x + y * y + z * z); }
};

// A rotation, as a unit quaternion.
struct Quat {
    double w = 1, x = 0, y = 0, z = 0;
    static Quat axis_angle(Vec3 axis, double angle);  // (axis: unit)
    friend Quat operator*(Quat a, Quat b);
    Quat conj() const { return {w, -x, -y, -z}; }
    Vec3 rotate(Vec3 v) const;
    Quat normalized() const;
    // The rotation vector (axis times angle, the shorter way round).
    Vec3 log() const;
    static Quat exp(Vec3 rotation);
};

constexpr double kPi = 3.14159265358979323846;
constexpr double kGravity = 9.80665;  // m/s^2 a g
constexpr double kSampleHz = 200;     // the remote's reports a second

// ---- the hardware's numbers
constexpr int kAccOneG = 104, kNunchukOneG = 200;
constexpr int kAccMin = -512, kAccMax = 511;  // 10 bits about the zero point
constexpr double kCameraTan = 0.383864;       // tan(21 degrees): the camera's half width
constexpr double kFocal = 512.0 / kCameraTan; // in pixels
constexpr double kLedHalfSeparation = 0.1;
constexpr double kRestDistance = 2.0;          // the player from the sensor bar, metres
constexpr int kGyroZero = 8192, kGyroMax = 16383;
constexpr double kGyroSlowCounts = 20.0;              // a degree a second
constexpr double kGyroFastCounts = 5333.0 / 1200.0;
constexpr double kGyroSlowLimit = 400.0;              // degrees a second
// The calibration wpad.cpp reports (WPADMplsCalibration: zero, scale per
// axis; `degrees` a second make `scale` counts): fast mode, slow mode.
constexpr float kGyroFastScale = 5333.0f, kGyroSlowScale = 5400.0f;
constexpr int kGyroFastDegrees = 1200, kGyroSlowDegrees = 270;

struct Dot {
    uint16_t x = 0, y = 0;
    uint8_t size = 0;  // 0: no object
};

// One report's raw data.
struct Sample {
    int16_t acc[3] = {0, 0, kAccOneG};     // X Y Z
    std::array<Dot, 4> dots{};
    int16_t nunchuk_acc[3] = {0, 0, kNunchukOneG};
    int8_t stick[2] = {0, 0};
    uint16_t gyro[3] = {kGyroZero, kGyroZero, kGyroZero};  // pitch, yaw, roll
    bool gyro_slow[3] = {true, true, true};
};

struct Pose {
    Quat q;                                 // body to world
    Vec3 pos{0, -kRestDistance, 0};
    Vec3 right() const { return q.rotate({1, 0, 0}); }
    Vec3 forward() const { return q.rotate({0, 1, 0}); }
    Vec3 up() const { return q.rotate({0, 0, 1}); }
};

// ---- the sensors, for a pose
// The camera's view of the sensor bar's lights.
std::array<Dot, 4> camera(const Pose& p);
// The accelerometer's counts for an acceleration (world, m/s^2), gravity's included.
void accelerometer(const Pose& p, Vec3 accel, int one_g, int16_t out[3]);
// The same from a force already in the remote's own axes (r, f, u; in g, gravity's included).
void accelerometer_body(Vec3 force_g, int one_g, int16_t out[3]);
// MotionPlus's counts for an angular velocity in the remote's own axes (r, f, u; rad/s,
// right-handed).
void gyroscope(Vec3 body_rate, uint16_t out[3], bool slow[3]);

// ---- WPAD's status structures (WPADRead), big-endian as the guest reads
// them: buttons (+0), acceleration X, Y, Z (+2), four camera objects of 8
// bytes (+8: x, y, size, trace id), the device type (+0x28) and an error
// (+0x29); after it, by the data format: the Nunchuk's (+0x2A: acceleration,
// +0x30: stick), and MotionPlus's (2009's format 16; +0x36: status, +0x38:
// pitch, yaw, roll).
struct StatusInfo {
    uint32_t format = 0;        // WPAD's data format (0-2 the remote, 3-5 with a Nunchuk, 9 extended, 16 MotionPlus)
    uint8_t dev = 0;            // the device type reported
    uint16_t buttons = 0;       // the remote's, and the Nunchuk's C (0x4000) and Z (0x2000)
    bool camera = false;        // the camera on
    bool nunchuk = false;       // a Nunchuk plugged in
    bool through = false;       // MotionPlus passing the Nunchuk's data through (mode 5)
    bool sdk_2009 = false;      // MotionPlus's format known
    bool present = true;        // false: no remote (error -1, nothing else)
    bool motion_plus_on = true; // MotionPlus switched on (WPADiControlMpls): its data is valid in format 16
    uint8_t dpd = 3;            // the camera's mode (WPADControlDpd): 1 basic, 3 standard, 5 extended (full)
};
constexpr size_t kStatusMax = 0x5A;
constexpr uint8_t kMplsDataValid = 0x80, kMplsExtensionValid = 0x40, kMplsYawSlow = 0x08, kMplsPitchSlow = 0x04,
                  kMplsRollSlow = 0x02, kMplsExtensionConnected = 0x01;
// Writes the status for a sample into `out` (kStatusMax bytes); the size the format has.
// The camera's objects as its mode reports them: in the standard mode a size of 1 to 15; in the
// extended (full) mode WPAD's size is the dot's area (its radius squared times pi), and format 9
// (WPADStatusEx, +0x2A) adds each one's bounding box, pixel count and radius.
size_t pack_status(const StatusInfo& info, const Sample& s, uint8_t* out);

// A real remote's camera dots, for a frame shown `widening` times wider than the game drew it
// (hud.hpp): the remote points at the physical screen, where the game's own picture now sits w
// times narrower about the middle. Both lights are moved together (their spacing, so KPAD's
// distance and twist, kept) so that the middle KPAD reads, turned back by the dots' own tilt,
// is w times as far across: the pointer lands where the remote points on the picture shown. A
// light moved out of the camera's picture is lost, as the camera would lose it. With fewer than
// two lights seen (or no widening), as they are: but with `pair`, one light left of two is moved as
// the two were, so the pointer, which KPAD goes on with from the one, doesn't jump.
struct LightPair;
std::array<Dot, 4> widen_dots(const std::array<Dot, 4>& dots, double widening, LightPair* pair = nullptr);

// ---- the pointer: KPAD's view of the dots
// Where KPAD puts the middle of the two lights in its own units (x right, y
// down, 2/1024 a pixel, 0 at the picture's middle) for a pose, and the
// pointer position it works out from that (KPADStatus pos: x right, y down,
// -1 to 1 about the screen) with its sensor height (+0.2 with the bar below
// the screen, -0.2 above). False if either light is out of view.
bool dots_centre(const Pose& p, double& cx, double& cy);
double pointer_scale(double sensor_height);
// KPAD's pointer (x right, y down, -1 to 1 about the screen) from a camera's dots, as KPAD works it
// out: the first two dots seen, the bar's left light first, their middle turned back by their tilt,
// from the aiming point, scaled. For a real remote, whose dots are the camera's own: where the game's
// pointer is. Which light is the left one KPAD takes from the accelerometer: `up`, which way is up in
// the remote's axes (r, f, u). By the camera's picture alone, a remote held upside down had them the
// wrong way round. False with fewer than two dots; with `pair`, one light left of two is followed, as
// KPAD does, until it is lost too.
bool dots_pointer(const std::array<Dot, 4>& dots, double sensor_height, double& x, double& y, Vec3 up = {0, 0, 1}, LightPair* pair = nullptr);
// The two lights as last seen, in pixels, to go on from with one of them.
struct LightPair {
    bool known = false;
    double ax = 0, ay = 0, bx = 0, by = 0;
    // From this report's dots; false (and forgotten) with none, or with one and no pair before it.
    bool see(const std::array<Dot, 4>& dots);
};
// The pose (at the rest position) whose dots put KPAD's pointer at (x, y),
// turned `roll` radians about where it points (right side down for more).
Pose aim(double x, double y, double roll, double sensor_height);
// Held sideways, like a NES pad: pointing left, the buttons up, the 1 and 2
// end on the right; `roll` turns it like a steering wheel (clockwise, the
// right end down, for more).
Pose sideways(double roll);
// A pose tipped about the player's left-right line (the world's x) by `tilt`
// radians, its top towards the player for more: pointing ahead, the nose
// lifts; held sideways, it leans back.
Pose tilted(Pose p, double tilt);
// The remote as the player holds it: pointing at (x, y) twisted by `twist`
// (aim), or sideways and turned (sideways), then tilted. Tilted back (the
// nose up), the twist is about the line towards the television, so a remote
// held up still leans left or right (Boxing's guard and its lean); tilted
// forward, it turns about where it points (Golf's grip).
Pose hold(double x, double y, double twist, double tilt, double sensor_height, bool sideways);
// Held upright (Archery's bow, Canoeing's paddle, Cycling's hands): pointing up, its face (the
// buttons) towards the player, tipped by `tilt` more (its top towards the player for more), leant
// `lean` radians about the line towards the television (its top to the right for more), and turned
// with the player's body about the room's up as far as aiming at (x, y), as aim's, turns a remote
// pointing ahead (x) and tips it (y, up the screen: its back, towards the television, rising). A remote held up this way
// sees no sensor bar. Taken from hold(), aiming turned an upright remote about its own nose's old
// direction, so moving the aim right leant it over instead of turning it.
Pose upright(double x, double y, double lean, double tilt, double sensor_height);
// The Nunchuk in the other hand, level and pointing ahead, tilted and twisted
// as the remote is.
Pose nunchuk_hold(double twist, double tilt);

// ---- movement
// What a hand does now and then: a stroke drawn by the remote over a
// fraction of a second, from its rest pose and back to it. A swing or a
// thrust can be wound up first (drawn back, slowly, as long as its control
// is held: a backswing, a cue drawn back) and strikes when let go; a tap
// strikes at once, from rest.
enum class Gesture : uint8_t {
    none,
    swing,    // an arc about a pivot behind the hand, in the direction given (tennis, bat, golf, sword, bowling)
    thrust,   // a straight push where it points (punch, cue, stab)
    flick,    // a quick tip of the nose up and back (fishing pull, a jump)
    shake,    // shaken side to side
};
struct GestureCommand {
    Gesture kind = Gesture::none;
    double dir_x = 0, dir_y = 0;  // swing: the direction it moves, in the screen's plane (x right, y up)
    double strength = 1;          // 0 to 1: slow to as fast as a player swings
    double wound = 0;             // 0 to 1: how far it was drawn back before the stroke
    // A swing's shape where a game wants its own (0: the usual): how far back it is drawn (radians),
    // how long drawing it all the way back takes (seconds), how far through it goes (radians), how long
    // the stroke takes at strength 0 (seconds; at 1 it takes 0.18 s).
    // (A thrust's `back`: how far it is drawn back, metres.)
    double back = 0, wind_time = 0, through = 0, slowest = 0;
    bool by_wound = false;  // struck as hard as it was drawn back (strength times the part drawn back)
    // A swing's direction towards the television (with dir_x and dir_y): a remote held upright swung
    // so that its top goes towards the screen (a paddle pulled through the water: its blade, below the
    // hands, goes back). In the screen's plane alone, an upright remote couldn't be swung that way.
    double dir_depth = 0;
};
constexpr double kWindSeconds = 0.35;  // to draw all the way back

// Wii Sports Bowling reads B while the remote is still, through the backswing, and into the delivery.
constexpr double kBowlingGripSeconds = 0.2;
constexpr double kBowlingWindSeconds = 0.8;
constexpr double kBowlingReleaseSeconds = 0.15;

// Where a gesture has the remote at time t (seconds since it began), as an
// offset from the rest pose: a rotation (world) about the hand and a move.
// Done once it has run its length. wound_at: drawn back that far (0 to 1).
struct Offset {
    Quat turn;
    Vec3 move;
};
double gesture_length(const GestureCommand& g);
// The stroke itself (to where it has gone furthest), without the return to rest after it.
double stroke_length(const GestureCommand& g);
Offset gesture_at(const GestureCommand& g, Vec3 rest_forward, double t);
Offset wound_at(const GestureCommand& g, Vec3 rest_forward, double wound);

// One remote (or Nunchuk) through time: each step, a target pose (from the
// pointer, the twist and the hold) and the gestures under way, followed
// closely enough to look like a hand (a few milliseconds' smoothing, so a
// jump of the mouse is a fast turn, not an infinite one); the sensors' data
// worked out from the poses it takes: acceleration from its path, angular
// velocity from its turns.
class Body {
public:
    // A real controller's motion (SDL's sensors, in the remote's own axes):
    // its acceleration in g and its turning in rad/s, used for this step in
    // place of what the path gives (gestures still add theirs).
    struct Real {
        bool present = false;
        Vec3 force_g, rate;
    };
    // Draw back for `g` (a swing or a thrust) while its control is held: call
    // every step with how long it has been held. strike() lets it go.
    void wind(const GestureCommand& g, double held);
    // Strike now: from as far as it was wound for that gesture, else from rest.
    void strike(GestureCommand g);
    // Let a drawn-back stroke go without striking: eased back to rest over
    // about a third of a second, so the return reads as no stroke.
    void unwind() {
        wind_target_ = 0;
        if (!unwinding_) unwind_from_ = wind_.wound, unwind_left_ = 1;
        unwinding_ = true;
    }
    bool busy() const { return gesture_.kind != Gesture::none || wind_.kind != Gesture::none; }
    // Advance by one report (1/200 s) towards `target`; the pose it has now.
    const Pose& step(const Pose& target, const Real& real);
    // The sensors for the pose reached: acceleration (g, the remote's axes,
    // gravity's included) and angular velocity (rad/s, the remote's axes).
    Vec3 force_g() const { return force_; }
    Vec3 rate() const { return rate_; }
    const Pose& pose() const { return pose_; }
    void reset(const Pose& p);

private:
    Pose base_, pose_;
    Vec3 prev_pos_[2];
    Quat prev_q_;
    bool primed_ = false;
    int history_ = 0;
    GestureCommand gesture_, wind_;
    double gesture_t_ = 0;
    double wind_target_ = 0;   // how far the control held asks it to be drawn back (wind_ follows)
    bool unwinding_ = false;   // let go without a stroke: easing back to rest
    double unwind_from_ = 0, unwind_left_ = 0;  // how far drawn back when let go; the ease's part still to go (1 to 0)
    GestureCommand pending_;   // a stroke asked for during another's stroke: struck when that one is through
    Offset from_;              // where a stroke that interrupted another's return started from
    double from_left_ = 0;     // seconds left of blending from `from_`
    Offset prev_off_;
    Vec3 force_{0, 0, 1}, rate_;
};

}  // namespace rp::motion
