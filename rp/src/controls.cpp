#include "controls.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include <SDL3/SDL_timer.h>

#include "game.hpp"
#include "input.hpp"
#include "qilin/host/display.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/system.hpp"
#if defined(QILIN_ANDROID)
#include "android_touch.hpp"
#include "phone.hpp"
#endif

namespace rp {
namespace host = qilin::host;
namespace rt = qilin::rt;

namespace {
std::atomic<uint64_t> g_try_rumble_until{0};  // (SDL_GetTicks)

// WPAD's core buttons.
enum : uint16_t {
    kLeft = 0x0001, kRight = 0x0002, kDown = 0x0004, kUp = 0x0008, kPlus = 0x0010,
    kTwo = 0x0100, kOne = 0x0200, kB = 0x0400, kA = 0x0800, kMinus = 0x1000, kHome = 0x8000,
};
constexpr uint32_t bit(Control c) { return 1u << c; }
constexpr uint32_t kSwingControls = bit(kCtlSwingLeft) | bit(kCtlSwingRight) | bit(kCtlSwingUp) | bit(kCtlSwingDown);
constexpr double kDeg = motion::kPi / 180;
constexpr float kPointerPerRadian = 4.0f;  // a motion controller's turn to the pointer: the screen is half a radian across
constexpr double kTiltFull = 85 * kDeg;   // a tilt control held: nose up nearly upright (Boxing's guard), or a deep lean

// Whether a guest pointer is to MEM1 or MEM2 (with room for what is read there).
bool guest_pointer(uint32_t p) { return (p >= 0x80000000u && p < 0x817FFFE0u) || (p >= 0x90000000u && p < 0x93FFFFE0u); }

// The scene the game is in: RPSysSceneMgr's current scene's ID (+0x18), the manager's pointer
// where the build's description says (game.hpp's EngineAddresses); -1 elsewhere, or before it's made.
const EngineAddresses& engine() { return game().main_program().engine; }
bool is(Family f) { return game().family == f; }
int scene() {
    if (!rt::guest_base()) return -1;
    const uint32_t at = engine().scene_manager;
    if (!at) return -1;
    const uint32_t mgr = rt::peek32(at);
    return guest_pointer(mgr) ? static_cast<int>(rt::peek32(mgr + 0x18)) : -1;
}
// Wii Sports wants the Nunchuk in Boxing (scene 7) and, Boxing chosen, at the player and Nunchuk
// checks before it (scenes 1 and 2), and out of the way elsewhere: the other sports stop at
// "Unplug the extension controller" until it is. The scene to come after the checks is the one
// the Nunchuk check goes on to (revision 1: 0x801E34B4): with the sport-choice object's +8 at 2 (as
// the main menu leaves it), +8 of the queued scene's object; otherwise the sport at its +4 (3: Boxing).
bool sports_nunchuk() {
    const int s = scene();
    if (s == 7) return true;
    if (s != 1 && s != 2) return false;
    if (!engine().sport_choice || !engine().queued_scene) return false;
    const uint32_t chosen = rt::peek32(engine().sport_choice), next = rt::peek32(engine().queued_scene);
    if (!guest_pointer(chosen)) return false;
    if (rt::peek32(chosen + 8) == 2) return guest_pointer(next) && rt::peek32(next + 8) == 7;
    return rt::peek32(chosen + 4) == 3;
}

// Wii Sports Resort's sport chosen in its menu (game.hpp's chosen_sport: the scene table's sport number), -1
// where it isn't known. The menu (scene 3) asks for the Nunchuk at the player select of the three sports that
// want it, before their own scenes, and for it to be out at the others': so in the menu it is plugged in as one
// of those is chosen (and stays in through its scene), and taken out again as another one is.
int resort_sport() {
    if (!engine().chosen_sport) return -1;
    const uint32_t info = rt::peek32(engine().chosen_sport);
    if (!guest_pointer(info)) return -1;
    const uint32_t sport = rt::peek32(info + 0x14);
    return sport < 32 ? static_cast<int>(sport) : -1;
}
constexpr bool resort_sport_nunchuk(int sport) { return sport == 1 || sport == 2 || sport == 12; }  // Power Cruising, Archery, Cycling

// Wii Sports Golf (scene 5). Its recogniser (revision 1: 0x802B4794, per sample) follows the club from the remote's
// gravity: pointing down, a club swings about the remote's right-left axis and the putter about the
// axis out of its face (so the hold is twisted a quarter for the clubs and square for the putter, and
// the swing is along the screen). The swing starts once the energy of the downswing (the filtered pull's
// changes times its size) passes a threshold the backswing sets, and the power is that energy: about
// 0.3 to 0.95 for a downswing of 0.9 down to 0.35 s, past 60 degrees back; the putter's from a short
// backswing (15 degrees), 0.15 to full for 0.6 down to 0.3 s. A held 8 frames still before the club
// moves (else it starts again), and over 20 frames by the strike (else it is a practice swing).
bool in_golf() { return is(Family::wii_sports) && scene() == 5; }
// The RP engine's HOME Button Menu open, from the game's own manager (game.hpp's home_menu: its bytes that say
// it is taking input or drawn): 1 or 0; -1 where the build's description doesn't know where it is.
int home_menu_open() {
    if (!engine().home_menu) return -1;
    const uint32_t mgr = rt::peek32(engine().home_menu);
    if (!guest_pointer(mgr)) return 0;
    const auto byte = [mgr](uint32_t at) { return (rt::peek32(mgr + (at & ~3u)) >> (24 - 8 * (at & 3u))) & 0xFFu; };
    return byte(engine().home_open_at) != 0 || byte(engine().home_drawn_at) != 0;
}
constexpr double kGolfDown = 80 * kDeg;  // addressing the ball: pointing down
constexpr double kGolfAddress = 0.2;     // A held still before the backswing
motion::GestureCommand golf_club() {
    // The club in hand: 0 wood, 1 iron, 2 wedge, 3 putter (+28 of the golf manager; a wood where it isn't known).
    const uint32_t mgr = engine().golf_manager ? rt::peek32(engine().golf_manager) : 0;
    const bool putter = guest_pointer(mgr) && rt::peek32(mgr + 28) == 3;
    motion::GestureCommand g{motion::Gesture::swing, putter ? -1.0 : 1.0, 0, putter ? 1.0 : 0.78};
    g.back = (putter ? 15 : 60) * kDeg;
    g.wind_time = putter ? 1.2 : 0.8;
    g.through = (putter ? 30 : 90) * kDeg;
    g.slowest = putter ? 0.6 : 0.9;
    g.by_wound = true;
    return g;
}

// ---- each scene's preset: what it asks of a standard controller
// The scenes are the scene manager's IDs, each game's RPSysSceneCreator table (its scenes'
// resource folders, read in its code): Wii Sports 3 Baseball, 4 Bowling, 5 Golf, 6 Tennis, 7 Boxing
// (its getSceneID gives the sports 0-4 those); Wii Play 0x10 to 0x18 its nine games; Wii Sports
// Resort 4 to 17 its sports, 17 Skydiving (its scene table at 0x80665470, revision 1).
// What a preset can say: its name (logged as the scene changes); that the game wants the Nunchuk
// there (nunchuk = game); that the remote is held sideways there; and, with no Nunchuk, that the
// left stick (or the touch stick) twists and tilts the remote as far as it is pushed rather than
// being the cross pad: a sport steered by the remote's angle (a plane, a sword, a mallet turned)
// had only the twist and tilt keys, all or nothing (75 and 85 degrees). `bars`: the remote and the
// Nunchuk held like handlebars (Power Cruising, Cycling), the stick (still the Nunchuk's too)
// turning both together as far as it is pushed, and the twist keys both hands, as a player steers
// them; the Nunchuk stayed level while the remote alone leaned. `strokes`: the right stick swings the
// remote (strokes_from_stick) rather than turning it, in a sport played by swinging it in any
// direction (a pad's buttons are all the remote's: the swing keys are only on the keyboard, so on a
// pad alone Tennis, Baseball and Swordplay had no swing). `grip`: B held through a throw for the
// player, as the game wants it held from the backswing to the moment the ball or disc leaves the
// hand (a key's or a stick's swing can't be timed against a button by hand). `upright`: the remote
// held pointing up, its face to the player, as the game's own instructions show it (Archery's bow,
// Canoeing's paddle in both hands, Cycling's hands with the Nunchuk upright too): the twist leans it
// left and right, the pointer turns it with the body. It was held pointing at the screen, where the
// game's reading of it is of a remote held some other way. `depth`: its swings go to and from the
// screen (Canoeing's stroke, the paddle pulled from front to back) rather than across it. `draw`: the
// Nunchuk drawn back towards the player while Z is held (Archery: "pull the Nunchuk back at the same
// time to draw faster"), let go without a stroke. `pedal`: the right stick pushed forward pedals (Cycling:
// "alternate swinging the Wii Remote and Nunchuk to pedal"), the remote and the Nunchuk swung down in turn, as
// quickly as it is pushed; there was no way to pedal on a pad (the swing keys are only on the keyboard, and
// only the remote's), so the bike never moved.
enum class Stick : uint8_t { pad, aim, bars };
enum class Grip : uint8_t { none, bowling, frisbee };
struct Preset {
    Family family;
    int scene;
    const char* name;
    bool nunchuk = false, sideways = false;
    Stick stick = Stick::pad;
    float twist = 0, tilt = 0;  // degrees at full stick: right side down (pushed right), the nose up (pushed forward; negative: down)
    bool strokes = false;
    Grip grip = Grip::none;
    bool upright = false, depth = false, draw = false, pedal = false;
};
constexpr Preset kPresets[] = {
    {Family::wii_sports, 3, "Wii Sports Baseball", false, false, Stick::pad, 0, 0, true},  // (the bat, and the pitch)
    {Family::wii_sports, 4, "Wii Sports Bowling", false, false, Stick::pad, 0, 0, false, Grip::bowling},
    {Family::wii_sports, 5, "Wii Sports Golf"},
    {Family::wii_sports, 6, "Wii Sports Tennis", false, false, Stick::pad, 0, 0, true},
    {Family::wii_sports, 7, "Wii Sports Boxing"},  // (its Nunchuk: sports_nunchuk, which also sees the checks before it)
    {Family::wii_sports, 8, "Wii Sports title"},
    {Family::wii_sports, 9, "Wii Sports menu"},
    {Family::wii_sports, 10, "Wii Sports Training menu"},
    {Family::wii_sports, 11, "Wii Fitness menu"},
    {Family::wii_sports, 12, "Wii Fitness test"},
    {Family::wii_sports, 13, "Wii Fitness result"},
    {Family::wii_sports, 14, "Wii Sports Golf course select"},
    {Family::wii_play, 0x10, "Fishing"},
    {Family::wii_play, 0x11, "Laser Hockey", false, false, Stick::aim, 75, 0},  // (the mallet turned by the twist)
    {Family::wii_play, 0x12, "Shooting Range"},
    {Family::wii_play, 0x13, "Table Tennis"},
    {Family::wii_play, 0x14, "Billiards"},
    {Family::wii_play, 0x15, "Charge!", false, true},  // held sideways: no Nunchuk, so the left stick steers and leans
    {Family::wii_play, 0x16, "Find Mii"},
    {Family::wii_play, 0x17, "Tanks!", true},  // (the Nunchuk's stick drives the tank: the left stick)
    {Family::wii_play, 0x18, "Pose Mii", false, false, Stick::aim, 75, 0},  // (the Mii turned by the twist)
    {Family::wii_play, 0x19, "Wii Play title"},
    {Family::wii_play, 0x1A, "Wii Play menu"},
    {Family::wii_play, 0x1B, "Wii Play menu"},
    {Family::wii_sports_resort, 0, "Wii Sports Resort strap screen"},
    {Family::wii_sports_resort, 1, "Wii Sports Resort save data"},
    {Family::wii_sports_resort, 2, "Wii Sports Resort title"},
    {Family::wii_sports_resort, 3, "Wii Sports Resort Mii select"},
    // (Swordplay: the blade's angle on the left stick, a slash in eight directions on the right: Speed Slice's
    // diagonals too, and Duel's guard is B held with the blade angled.)
    {Family::wii_sports_resort, 4, "Swordplay", false, false, Stick::aim, 90, 60, true},
    {Family::wii_sports_resort, 5, "Power Cruising", true, false, Stick::bars, 45, 0},
    {Family::wii_sports_resort, 6, "Archery", true, false, Stick::pad, 0, 0, false, Grip::none, true, false, true},
    {Family::wii_sports_resort, 7, "Frisbee Dog", false, false, Stick::aim, 60, 0, true, Grip::frisbee},  // (the disc's tilt)
    // (Tilted down to take the ball with B, swung up over the head to jump and shoot, down to dribble.)
    {Family::wii_sports_resort, 8, "Basketball", false, false, Stick::aim, 45, 60, true},
    {Family::wii_sports_resort, 9, "Wii Sports Resort Bowling", false, false, Stick::pad, 0, 0, false, Grip::bowling},
    // (Upright in both hands, leant to the side to paddle on, and how far out; strokes front to back.)
    {Family::wii_sports_resort, 10, "Canoeing", false, false, Stick::aim, 60, 0, true, Grip::none, true, true},
    // (The paddle's face on the left stick, turned for backhands and spin; strokes on the right.)
    {Family::wii_sports_resort, 11, "Wii Sports Resort Table Tennis", false, false, Stick::aim, 90, 45, true},
    {Family::wii_sports_resort, 12, "Wakeboarding", false, true},  // held sideways, like the tow rope's handle
    {Family::wii_sports_resort, 13, "Air Sports", false, false, Stick::aim, 75, -45},  // (pushed forward, the nose dives)
    {Family::wii_sports_resort, 14, "Wii Sports Resort Golf"},
    {Family::wii_sports_resort, 15, "Frisbee Golf", false, false, Stick::aim, 60, 0, true, Grip::frisbee},
    {Family::wii_sports_resort, 16, "Cycling", true, false, Stick::bars, 45, 0, false, Grip::none, true, false, false, true},
    // (Air Sports' Skydiving, which is also the first start's skydive to the island: steered by the remote's tilt,
    // as the plane is. It was the one sport without a preset, so a pad's left stick was the cross pad there.)
    {Family::wii_sports_resort, 17, "Skydiving", false, false, Stick::aim, 75, -45},
};
const Preset* preset_for(int scene) {
    if (scene < 0) return nullptr;
    for (const Preset& p : kPresets)
        if (p.family == game().family && p.scene == scene) return &p;
    return nullptr;
}

// The right stick as a swing (Preset::strokes): pushed past `out`, it draws the remote back that way (the
// swing goes the other way, snapped to the nearest of eight directions); under `back` again it is let
// go and strikes, as hard as it was pushed; pushed through past the middle to the other side, it
// strikes and draws back again from there (a forehand straight into a backhand).
constexpr float kStrokeOut = 0.5f, kStrokeBack = 0.25f;
// Cycling's pedals on the right stick (Preset::pedal): pushed forward past this, strokes a second from the
// slowest to the fastest as it is pushed further.
constexpr float kPedalFrom = 0.3f;
constexpr double kPedalSlowest = 1.5, kPedalFastest = 4.0;
// Two swing keys pressed together for a diagonal (Swordplay's Speed Slice) are never at quite the same
// moment: a change of direction this soon after the draw began turns it rather than striking.
constexpr double kSwingRedirect = 0.1;
// Frisbee: B let go this far through the throw's stroke (its arm out in front: the disc leaves the hand).
constexpr double kFrisbeeRelease = 0.7;
// HOME pressed from the settings menu: held this long (game time), as a press the game sees.
constexpr double kHomePress = 0.15;
// Archery's draw: the Nunchuk pulled this far back towards the player (metres), over this long.
constexpr double kDrawBack = 0.35, kDrawSeconds = 0.5;
// A paddle stroke (`depth`): reached this far forward (radians) and pulled this far through.
constexpr double kPaddleReach = 35 * kDeg, kPaddleThrough = 60 * kDeg;
// Canoeing's recentre (the cross pad's down, the remote pointing at the screen): the remote is turned
// to the screen first and the button pressed this much later (game time), when it has got there, and
// kept pointing there this long at least.
constexpr double kCentreLead = 0.12, kCentreHold = 0.35;
// The right stick pushed up this far flicks a remote held sideways (Charge!'s and Wakeboarding's jump);
// under `again` it can flick again.
constexpr float kFlickOut = 0.6f, kFlickAgain = 0.3f;
// Resort Bowling's assisted delivery (MotionPlus calls Wii Sports' full-speed swing "too abrupt"): the arm drawn back
// 70 degrees over 0.6 s and swung through at a third of full speed (about half a second, 360 degrees a second at
// most, where Wii Sports' reaches 1,100), B let go this far through the stroke. The game asks for a throwing style
// first (Manual or Automatic); under Automatic it says "do not release B" for this release (not yet followed).
// RP_RESORT_BOWL="back,through,slowest,release" (degrees, degrees, seconds, share of the stroke) tries another in
// test runs.
struct ResortDelivery {
    motion::GestureCommand g{motion::Gesture::swing, 0, 1, 0.3};
    double release = 0.5;
};
const ResortDelivery& resort_delivery() {
    static const ResortDelivery d = [] {
        ResortDelivery r;
        double back = 70, through = 62, slowest = 0.7, release = 0.55;
        if (const char* e = std::getenv("RP_RESORT_BOWL")) {
            double b, t, sl, re;
            if (std::sscanf(e, "%lf,%lf,%lf,%lf", &b, &t, &sl, &re) == 4 && b > 0 && b < 180 && t > 0 && t < 180 && sl > 0.18 && sl < 3 &&
                re > 0 && re <= 1.5)
                back = b, through = t, slowest = sl, release = re;
            else
                rt::log("RP_RESORT_BOWL: expected back,through,slowest,release (\"70,62,0.7,0.55\"): the usual delivery");
        }
        r.g.back = back * kDeg;
        r.g.through = through * kDeg;
        r.g.wind_time = 0.6;
        r.g.slowest = slowest;
        r.release = release;
        return r;
    }();
    return d;
}
// Resort Golf's assisted swing: B tapped for the stance once the remote points down, from and to these
// times after the swing control is pressed; A held from `grip`; the backswing from `draw`.
constexpr double kStanceFrom = 0.08, kStanceTo = 0.18, kResortGrip = 0.25, kResortDraw = 0.35;

// A motion controller lying still: under this turning (rad/s, about 2.9 degrees a second) with
// its acceleration steady for this long, what its gyroscope still reads is its own offset.
constexpr double kStillRate = 0.05, kStillForce = 0.03, kStillSeconds = 1.5;

}  // namespace

Controls::Controls() {
    scene_began_.fill(-1);
    // RP_INPUT="A@12,Start@20.5": each pad button held for a fifth of a second at that many seconds of game time;
    // "B@12+1.5" holds it a second and a half. "A@s12:3" presses it 3 s after the game last began scene 12 (its scene
    // manager's ID, as logged): a sport's play scripted from its start, where the menus before it take longer one
    // run than the next (loads, first-time questions) and fixed times went astray. A Wii Remote control by its settings name ("swing_up@14+0.3",
    // "thrust@20", "sideways@3") is held as if its binding were: a stroke drawn back while held, struck when let go.
    const auto presses = [](const char* variable) {
        static constexpr struct {
            const char* name;
            uint32_t bit;
        } kNames[] = {{"Up", host::kPadUp},     {"Down", host::kPadDown}, {"Left", host::kPadLeft}, {"Right", host::kPadRight},
                      {"A", host::kPadA},       {"B", host::kPadB},       {"X", host::kPadX},       {"Y", host::kPadY},
                      {"Start", host::kPadStart}, {"Back", host::kPadBack}, {"Guide", host::kPadGuide}, {"LB", host::kPadLB},
                      {"RB", host::kPadRB},     {"LT", host::kPadLT},     {"RT", host::kPadRT},     {"L3", host::kPadL3},
                      {"R3", host::kPadR3},     {"Misc", host::kPadMisc}, {"P1", host::kPadP1},     {"P2", host::kPadP2},
                      {"P3", host::kPadP3},     {"P4", host::kPadP4},     {"Touchpad", host::kPadTouchpad}};
        std::vector<Press> out;
        const char* text = std::getenv(variable);
        const std::string all = text ? text : "";
        size_t at = 0;
        while (at < all.size()) {
            const size_t end = std::min(all.find(',', at), all.size());
            const std::string item = all.substr(at, end - at);
            const size_t sep = item.find('@');
            if (sep == std::string::npos) rt::fatal(nullptr, "%s: expected name@seconds at \"%s\"", variable, item.c_str());
            const std::string name = item.substr(0, sep);
            std::string_view when = std::string_view(item).substr(sep + 1);
            int scene = -1;
            if (!when.empty() && when[0] == 's') {
                const size_t colon = when.find(':');
                const auto number = colon == std::string_view::npos ? std::nullopt : rt::parse_integer<int>(when.substr(1, colon - 1));
                if (!number || *number < 0 || *number >= 64)
                    rt::fatal(nullptr, "%s: expected s<scene 0-63>:<seconds> in \"%s\"", variable, item.c_str());
                scene = *number;
                when.remove_prefix(colon + 1);
            }
            const auto timing = rt::parse_press_timing(when);
            if (!timing) rt::fatal(nullptr, "%s: invalid press start or duration in \"%s\"", variable, item.c_str());
            Press p{timing->start, timing->duration, 0, 0};
            p.scene = scene;
            for (const auto& n : kNames)
                if (name == n.name) p.button = n.bit;
            // (A stick pushed all the way: the sports steered, aimed or pedalled with one could not be scripted.)
            static constexpr const char* kSticks[] = {"LeftStickUp",  "LeftStickDown",  "LeftStickLeft",  "LeftStickRight",
                                                      "RightStickUp", "RightStickDown", "RightStickLeft", "RightStickRight"};
            for (size_t k = 0; k < std::size(kSticks); ++k)
                if (name == kSticks[k]) p.stick = static_cast<uint8_t>(k + 1);
            for (unsigned c = 0; c < kControlCount; ++c)
                if (name == control_name(static_cast<Control>(c))) p.controls = bit(static_cast<Control>(c));
            if (!p.button && !p.controls && !p.stick) rt::fatal(nullptr, "%s: no pad button, stick or control called \"%s\"", variable, name.c_str());
            out.push_back(p);
            at = end + 1;
        }
        return out;
    };
    // RP_POINTER="x,y" holds the pointer there (-1 to 1, y up); "x,y;x,y@40" moves it there at 40 s; "x,y@s3:4" 4 s
    // after the game last began scene 3, as RP_INPUT's presses (a menu's icons pointed at whatever its loads took).
    const auto points = [](const char* variable) {
        std::vector<Point> out;
        const char* p = std::getenv(variable);
        if (!p) return out;
        for (const char* at = p; *at;) {
            Point pt{0, 0, 0};
            int used = 0;
            if (std::sscanf(at, "%f,%f%n", &pt.x, &pt.y, &used) != 2) rt::fatal(nullptr, "%s: expected x,y at \"%s\"", variable, at);
            at += used;
            if (*at == '@') {
                ++at;
                if (*at == 's') {
                    int scene = -1;
                    used = 0;
                    if (std::sscanf(at + 1, "%d:%n", &scene, &used) != 1 || used == 0 || scene < 0 || scene >= 64)
                        rt::fatal(nullptr, "%s: expected s<scene 0-63>:<seconds> after @", variable);
                    pt.scene = scene;
                    at += 1 + used;
                }
                if (std::sscanf(at, "%lf%n", &pt.at, &used) != 1) rt::fatal(nullptr, "%s: expected seconds after @", variable);
                at += used;
            }
            if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || !std::isfinite(pt.at) || pt.at < 0.0)
                rt::fatal(nullptr, "%s: coordinates and times must be finite, with nonnegative times", variable);
            // (Increasing among the points timed from the same moment: those from different scenes needn't be.)
            for (auto it = out.rbegin(); it != out.rend(); ++it)
                if (it->scene == pt.scene) {
                    if (pt.at < it->at) rt::fatal(nullptr, "%s: times must increase", variable);
                    break;
                }
            out.push_back(pt);
            if (*at == ';') ++at;
            else if (*at) rt::fatal(nullptr, "%s: unexpected \"%s\"", variable, at);
        }
        return out;
    };
    presses_[0] = presses("RP_INPUT");
    presses_[1] = presses("RP_INPUT2");
    scripted_second_ = std::getenv("RP_INPUT2") != nullptr;  // (the second Wii Remote is there from the start)
    points_[0] = points("RP_POINTER");
    points_[1] = points("RP_POINTER2");
    for (int i = 0; i < 2; ++i)
        if (!points_[i].empty()) players_[static_cast<size_t>(i)].point_x = points_[i][0].x, players_[static_cast<size_t>(i)].point_y = points_[i][0].y;
}

void Controls::look_up(const Settings& s, const host::Display* display) {
    pad_controls_.fill(0);
    mouse_controls_.fill(0);
    analog_triggers_.fill(0);
    key_controls_.clear();
    const auto bind_buttons = [](auto& controls, uint32_t mask, uint32_t control) {
        for (; mask; mask &= mask - 1) controls[std::countr_zero(mask)] |= control;
    };
    for (unsigned c = 0; c < kControlCount; ++c) {
        for (const Binding& b : s.controls[c]) {
            int key = -1;
            if (b.kind == Binding::kKey && display && (key = display->key_code(b.key.c_str())) < 0) {
                // (A key this keyboard layout or SDL version doesn't name: left out, not a reason to stop.)
                rt::log("%s.ini: %s = key:%s, but there's no key called '%s' here: left out", game().exe,
                        control_name(static_cast<Control>(c)), b.key.c_str(), b.key.c_str());
                continue;
            }
            const uint32_t control = bit(static_cast<Control>(c));
            if (b.kind == Binding::kPad) {
                bind_buttons(pad_controls_, b.pad, control);
                // Analog twists use the first plain trigger binding, in settings order.
                if (!analog_triggers_[c] && (b.pad == host::kPadLT || b.pad == host::kPadRT)) analog_triggers_[c] = b.pad;
            } else if (b.kind == Binding::kMouse) {
                bind_buttons(mouse_controls_, b.pad ? b.pad : host::kPadClick, control);
            } else if (key >= 0) {
                key_controls_.push_back({key, control});
            }
        }
    }
}

uint32_t Controls::controls_held(uint32_t pad_buttons, const host::Display* display, bool keys) const {
    uint32_t held = 0;
    for (; pad_buttons; pad_buttons &= pad_buttons - 1) {
        const int button = std::countr_zero(pad_buttons);
        held |= pad_controls_[button];
        if (keys) held |= mouse_controls_[button];
    }
    if (keys && display && !key_controls_.empty()) {
        int key_count = 0;
        if (const bool* down = display->keys_down(key_count))
            for (const KeyInput& in : key_controls_)
                if (in.key < key_count && down[in.key]) held |= in.controls;
    }
    return held;
}

void Controls::release_all(host::Display* display) {
    wait_release_ = true;
    let_go_.ask();
    {
        std::lock_guard lock(g_input_lock);
        for (auto& samples : g_real_samples) samples.clear();
        for (RemoteInput& r : g_remote_input) {
            const bool was = r.present;
            const uint32_t seq[2] = {r.strike_seq[0], r.strike_seq[1]};
            const uint32_t recentre = r.recentre_seq;
            const bool nunchuk = r.nunchuk;
            const bool native = r.native, motion_plus = r.motion_plus;
            r = RemoteInput{};
            r.present = was;
            r.nunchuk = nunchuk;
            r.native = native;
            r.motion_plus = motion_plus;
            r.recentre_seq = recentre;
            r.strike_seq[0] = seq[0], r.strike_seq[1] = seq[1];
        }
    }
    for (Player& p : players_) {
        p.wind[0] = p.wind[1] = {};
        p.bowling_since.reset();
        p.golf_addressing = false;
        p.golf_until = 0;
        p.stroke_out = p.swing_lock = p.flick_out = false;
        p.grip_until = 0;
        p.centre_since = -1;
    }
    // (The menu is open, or the game is out of sight: still but for a try from the menu.)
    if (display) display->rumble(SDL_GetTicks() < g_try_rumble_until.load(std::memory_order_relaxed));
}

void Controls::update(const Settings& s, host::Display* display, double seconds) {
    const unsigned mode = scripted_second_ ? 1 : s.second_player;
    // The window losing the focus reads as every control let go (display.cpp): a stroke drawn back then
    // is dropped, not struck, as when the menu opens (release_all).
    const bool focused = !display || !display->sdl_window() || display->focused();
    const bool focus_lost = focused_ && !focused;
    focused_ = focused;
    if (focus_lost) release_all(display);
    // Which controller (a place in the order they joined, display.hpp) is whose: -1 every one, -2 none.
    int place[4] = {-2, -2, -2, -2};
    if (display) {
        // Keep storage for controller IDs across polls. Display still compares every request with
        // its current selection, which can also change while the settings menu is open.
        thread_local std::array<std::string, 4> requested;
        if (mode == 2) {
            requested[0] = s.controller2;
            requested[1] = s.controller3;
            requested[2] = s.controller4;
            requested[3].clear();
        } else {
            requested[0] = s.controller1;
            if (mode == 1) {
                requested[1] = s.controller2;
                requested[2] = s.controller3;
                requested[3] = s.controller4;
            } else {
                for (size_t i = 1; i < requested.size(); ++i) requested[i].clear();
            }
        }
        display->set_player_controllers(requested);
        display->set_input_thresholds(s.stick_threshold, s.trigger_threshold, s.pointer_deadzone);
        display->set_rumble_strength(s.rumble_strength);
    }
    // (One player whose chosen controller is unplugged: every controller plays, as with none chosen,
    // rather than none at all until that one comes back.)
    if (mode == 0) place[0] = !s.controller1.empty() && display && display->pad_connected(0) ? 0 : -1;
    else if (mode == 1) place[0] = 0, place[1] = 1, place[2] = 2, place[3] = 3;
    else place[1] = 0, place[2] = 1, place[3] = 2;

    // The scene, and its preset (kPresets). Into a scene held sideways (Charge!, Wakeboarding) the remotes
    // turn sideways, and back out of it (the sideways control still switches).
    if (const int now_scene = scene(); now_scene != scene_) {
        if (now_scene >= 0) {
            const Preset* named = preset_for(now_scene);
            rt::log("scene %d (0x%X)%s%s", now_scene, static_cast<unsigned>(now_scene), named ? ": " : "", named ? named->name : "");
        }
        scene_ = now_scene;
        if (now_scene >= 0 && now_scene < int(scene_began_.size())) scene_began_[size_t(now_scene)] = seconds;
        // (A new scene: the HOME Button Menu left by its Reset or Wii Menu, the game's own controls again.)
        for (Player& p : players_) p.home_pointer = false, p.centre_since = -1;
    }
    const Preset* preset = preset_for(scene_);
    // Golf's assisted swing: Wii Sports's, and Resort's (scene 14), whose stance is B pressed pointing down
    // and whose swing is A held ("Hold A to step up to the ball and then swing the club").
    const bool resort_golf = is(Family::wii_sports_resort) && scene_ == 14;
    const bool golf = in_golf() || resort_golf;
    // Bowling's assisted delivery: Wii Sports's, and Resort's, which holds B through the swing as well.
    const bool bowling = preset && preset->grip == Grip::bowling;
    const bool frisbee = preset && preset->grip == Grip::frisbee;
    const bool charge = is(Family::wii_play) && scene_ == 0x15;
    // The sticks' style: the scene's preset, or one the player chose (the settings, the stick_style control).
    if (int(s.sticks) != sticks_setting_) sticks_setting_ = int(s.sticks), sticks_ = unsigned(s.sticks);
    const Sticks style = Sticks(sticks_);
    const bool preset_aims = preset && preset->stick == Stick::aim;
    const bool want_aim = style == Sticks::game ? preset_aims : style == Sticks::angle || style == Sticks::angle_strokes;
    const bool want_bars = style == Sticks::game && preset && preset->stick == Stick::bars;
    const bool strokes = style == Sticks::game ? preset && preset->strokes : style == Sticks::strokes || style == Sticks::angle_strokes;
    const float aim_twist = preset_aims ? preset->twist : 75.0f, aim_tilt = preset_aims ? preset->tilt : 60.0f;
    const float bars_twist = want_bars ? preset->twist : 0.0f;
    bool cycle_sticks = false;
    const bool sideways_scene = preset && preset->sideways;
    const int home_open = home_menu_open();
    if (home_open != home_open_) {
        if (home_open >= 0 && home_open_ >= 0) rt::log("HOME Button Menu %s", home_open ? "open" : "closed");
        home_open_ = home_open;
    }
    if (sideways_scene != sideways_scene_)
        for (Player& p : players_) p.sideways = sideways_scene;
    sideways_scene_ = sideways_scene;

    // As the game has it: Wii Sports plugs it in for Boxing; Wii Play never. Wii Sports Resort runs its MotionPlus
    // as a pass-through for a Nunchuk the whole time (KPADEnableMpls mode 5, revision 1: 0x80284D2C) and asks for
    // the Nunchuk only in Archery, Cycling and Power Cruising (and at their player select in the menu, scene 3: by
    // the sport chosen there, resort_sport): everywhere else, from its first MotionPlus check
    // after the save is made, it stops at "Disconnect the extension controller" until it is out. So it is plugged
    // in for those three scenes (the scene manager's, kPresets) and out everywhere else; the settings menu's
    // Nunchuk box still plugs it in (always) or keeps it out (never). Before, it was out in all three, which then
    // stopped at "Connect the Nunchuk" until the box was changed by hand (and changed back after).
    // Wii Play's Tanks! drives with the Nunchuk's stick: plugged in for its scene. (It was never plugged in
    // for Wii Play, so the tank couldn't move on a pad without the settings' Nunchuk box.)
    const int chosen = is(Family::wii_sports_resort) ? resort_sport() : -1;
    if (chosen != chosen_sport_) {
        if (chosen >= 0) rt::log("menu: sport %d chosen%s", chosen, resort_sport_nunchuk(chosen) ? " (with the Nunchuk)" : "");
        chosen_sport_ = chosen;
    }
    const bool game_nunchuk = is(Family::wii_sports) ? sports_nunchuk()
                              : (preset && preset->nunchuk) || (is(Family::wii_sports_resort) && scene_ == 3 && resort_sport_nunchuk(chosen));
    const bool nunchuk = s.nunchuk == 1 || (s.nunchuk == 0 && game_nunchuk);
    if (nunchuk != nunchuk_) {
        rt::log("Nunchuk %s", nunchuk ? "plugged in" : "taken out");
        nunchuk_ = nunchuk;
    }
    const uint32_t all = display ? display->buttons() : 0;
    const uint32_t mouse = all & (host::kPadClick | host::kPadMouseRight | host::kPadMouseMiddle);
    float mx = 0, my = 0;
    const bool mouse_moved = display && display->mouse_moved(mx, my);
    const float wheel = display ? display->take_wheel() : 0;

    // The merged read discards every controller's queue, including
    // samples generated while the menu held the game paused.
    if (wait_release_ && display) display->take_motion(-1);

    std::array<RemoteInput, kRemotes> out;
    // Reuse the sensor batches across polls instead of growing new vectors.
    for (auto& samples : real_out_) samples.clear();
    std::array<bool, kRemotes> discard_real{};
    bool analog_held = false;
    // The press thresholds (analog.hpp's axis_pressed) in the units PadState carries: a stick's axes have
    // the pointer dead zone taken out first, the triggers are raw.
    const float stick_zone = static_cast<float>(std::min(s.pointer_deadzone, 95u)) / 100.0f;
    const float stick_press = static_cast<float>(std::clamp(s.stick_threshold, 5u, 95u)) / 100.0f;
    const float stick_held = std::max(0.0f, (stick_press - stick_zone) / (1.0f - stick_zone));
    const float trigger_held = static_cast<float>(std::clamp(s.trigger_threshold, 5u, 95u)) / 100.0f;
    uint32_t any_held = 0;
    for (size_t i = 0; i < kRemotes; ++i) {
        Player& pl = players_[i];
        RemoteInput& r = out[i];
        const int at = place[i];
        const bool keyboard = i == 0;  // the keyboard and mouse are player one's
        host::PadState ps = display && at != -2 ? display->pad_state(at) : host::PadState{};
        host::WiiRemoteState wii = display && at != -2 ? display->wii_remote(at) : host::WiiRemoteState{};
        const host::WiiRemoteState real = wii;  // (what's plugged in: the game's remote has its Nunchuk and MotionPlus)
        // Every controller together: a real remote lying idle doesn't take the others' pointer, stick and motion.
        if (at == -1 && wii.present && !display->wii_remote_leads()) wii = {};
        r.present = i == 0 || (i == 1 && scripted_second_) || (display && at >= 0 && display->pad_connected(at));
        const uint32_t controller_instance = display && at >= 0 ? display->player_controller_instance(at) : 0;
        const bool controller_changed = pl.controller_instance != controller_instance;
        pl.controller_instance = controller_instance;
        if (!r.present || focus_lost || controller_changed) {
            pl.wind[0] = pl.wind[1] = {};
            pl.bowling_since.reset();
            pl.golf_addressing = false;
            pl.golf_until = 0;
        }
        if (!r.present) {  // (a controller gone: what it held is let go of, and a stroke it drew back dropped)
            pl.held_before = 0;
            continue;
        }
        r.native = real.present;
        r.battery = real.present ? real.battery : -1;
        r.native_idle = real.present && !wii.present;
        r.motion_plus = real.motion_plus;
        // (A real remote lying idle while another controller plays: the Nunchuk is the virtual one, as its data is.)
        r.nunchuk = real.present && !r.native_idle ? real.nunchuk : nunchuk;
        uint32_t pad = wii.present && at >= 0 ? 0 : ps.buttons;  // (-1: the others' buttons as well as the remote's)
        // (The left stick is the Nunchuk's; with none, held sideways, it turns and tilts the remote, and in a
        // scene whose preset aims with it, it twists and tilts the remote as far as it is pushed.)
        const bool stick_holds = !nunchuk && pl.sideways;
        const bool stick_aims = !nunchuk && !pl.sideways && want_aim;
        const bool stick_bars = want_bars && !pl.sideways;  // (the Nunchuk's stick as well, where it is plugged in)
        if (nunchuk || stick_holds || stick_aims || stick_bars) pad &= ~ps.stick_buttons;
        uint32_t scripted = 0;
        if (i < 2)
            for (const Press& p : presses_[i]) {
                const double from = p.scene < 0 ? 0.0 : scene_began_[size_t(p.scene)];
                if (from < 0) continue;  // (that scene not begun yet)
                if (seconds >= from + p.at && seconds < from + p.at + p.length) {
                    pad |= p.button, scripted |= p.controls;
                    if (p.stick) {
                        float& x = p.stick <= 4 ? ps.left_x : ps.right_x;
                        float& y = p.stick <= 4 ? ps.left_y : ps.right_y;
                        switch ((p.stick - 1) % 4) {
                            case 0: y = 1; break;
                            case 1: y = -1; break;
                            case 2: x = -1; break;
                            default: x = 1; break;
                        }
                    }
                }
            }
#if defined(QILIN_ANDROID)
        // The touch controls (android_touch.hpp): player one's, as the keyboard's keys. A touch on
        // the picture is the mouse (SDL's), aiming, and clicking unless the overlay's Tap says aim only.
        // (Its stick as a stick, not the cross pad, wherever the pad's left stick is one: the Nunchuk's, or
        // steering and aiming the remote. It was the cross pad there, so Charge! couldn't be steered by touch.)
        TouchHeld touch = keyboard ? android_touch::held(r.nunchuk, stick_holds || stick_aims || stick_bars, stick_holds) : TouchHeld{};
        if (keyboard) pad |= android_touch::tap_clicks() ? mouse : mouse & ~host::kPadClick;
        uint32_t held = controls_held(pad, display, keyboard) | scripted | touch.controls;
#else
        if (keyboard) pad |= mouse;
        uint32_t held = controls_held(pad, display, keyboard) | scripted;
#endif
        any_held |= held;
        any_held |= wii.buttons;
        if (wait_release_) {
            // Held means past the player's own press thresholds, as for the D-pad and LT/RT: a resting
            // trigger or a stick drifting under them never reads as pressed, so it can't keep the gate shut.
            const auto moved = [&](float x, float y) { return std::max(std::fabs(x), std::fabs(y)) > stick_held; };
            analog_held |= moved(ps.left_x, ps.left_y) || moved(ps.right_x, ps.right_y) || moved(wii.stick_x, wii.stick_y) ||
                           ps.left_trigger > trigger_held || ps.right_trigger > trigger_held;
#if defined(QILIN_ANDROID)
            analog_held |= moved(touch.stick_x, touch.stick_y);
            touch = {};
#endif
            held = 0;
            ps = {};
            wii = {};
        }
        const uint32_t pressed = held & ~pl.held_before;  // (pressed since the last update)
        // What is held by anything but LT and RT, whose own press bit comes once they pass the
        // trigger threshold: a control bound to a trigger reads as far as it is pressed (the twist).
        constexpr uint32_t kTriggers = host::kPadLT | host::kPadRT;
        uint32_t held_not_triggers = held;
        if (held && (pad & kTriggers)) {
            held_not_triggers = controls_held(pad & ~kTriggers, display, keyboard) | scripted;
#if defined(QILIN_ANDROID)
            held_not_triggers |= touch.controls;
#endif
        }

        // The buttons: the cross pad as the player sees it.
        const auto on = [&](Control c) { return (held & bit(c)) != 0; };
        if (pressed & bit(kCtlSideways)) pl.sideways = !pl.sideways;
        if (pressed & bit(kCtlSticks)) cycle_sticks = true;
        r.sideways = pl.sideways;
        uint16_t b = 0;
        // (Pointing at the screen for the HOME Button Menu, the cross pad is as it lies.)
        if (pl.sideways && !(pl.home_pointer && !wii.present)) {  // turned a quarter: the player's up is the remote's right
            if (on(kCtlUp)) b |= kRight;
            if (on(kCtlDown)) b |= kLeft;
            if (on(kCtlLeft)) b |= kUp;
            if (on(kCtlRight)) b |= kDown;
        } else {
            if (on(kCtlUp)) b |= kUp;
            if (on(kCtlDown)) b |= kDown;
            if (on(kCtlLeft)) b |= kLeft;
            if (on(kCtlRight)) b |= kRight;
        }
        if (on(kCtlA)) b |= kA;
        if (on(kCtlB)) b |= kB;
        if (on(kCtlOne)) b |= kOne;
        if (on(kCtlTwo)) b |= kTwo;
        if (on(kCtlPlus)) b |= kPlus;
        if (on(kCtlMinus)) b |= kMinus;
        if (on(kCtlHome)) b |= kHome;
        // HOME from the settings menu (input.hpp's ControlRequests), once the controls held to work it are let go.
        if (keyboard && g_control_requests.press_home && !wait_release_) {
            g_control_requests.press_home = false;
            home_until_ = seconds + kHomePress;
        }
        if (keyboard && seconds < home_until_) b |= kHome;
        // The HOME Button Menu is worked with the pointer: on HOME, a pad's remote is held pointing at the
        // screen and its right stick turns it, until HOME again or a new scene (its Reset, its Wii Menu).
        // Held sideways or upright it saw no sensor bar, and where the right stick swings (Swordplay,
        // Tennis, Table Tennis, Frisbee) it couldn't be pointed at all: the menu couldn't be used or closed.
        // Where the game's description knows the engine's menu manager, the pointer follows the menu
        // itself: one closed by its own "Close" or B, or refused (the ban icon), left the pad pointing
        // until HOME was pressed again, the game's controls gone meanwhile.
        if (home_open >= 0) {
            if (!wii.present && bool(home_open) != pl.home_pointer) {
                pl.home_pointer = home_open != 0;
                if (strokes || sideways_scene || (preset && preset->upright))
                    g_control_requests.notice = pl.home_pointer ? "HOME Button Menu: the right stick points" : "The game's controls again";
            }
            pl.home_before = (b & kHome) != 0;
        } else {
            const bool home = (b & kHome) != 0;
            if (home && !pl.home_before && !wii.present && !wait_release_) {
                pl.home_pointer = !pl.home_pointer;
                if (strokes || sideways_scene || (preset && preset->upright))
                    g_control_requests.notice = pl.home_pointer ? "HOME Button Menu: the right stick points (HOME again: the game's controls)"
                                                                : "The game's controls again";
            }
            pl.home_before = home;
        }
        const bool pointing_home = pl.home_pointer && !wii.present;
        // Canoeing's recentre: the cross pad's down with the remote pointing at the screen (the game's own
        // instructions), so it isn't held upright while it is pressed; the press reaches the game once the
        // remote has turned there. (Upright, the recentre was taken with the paddle pointing up.)
        if (preset && preset->depth && !pl.sideways && (pressed & bit(kCtlDown))) pl.centre_since = seconds;
        const bool centring = pl.centre_since >= 0 && (on(kCtlDown) || seconds - pl.centre_since < kCentreHold);
        if (!centring) pl.centre_since = -1;
        else if (seconds - pl.centre_since < kCentreLead) b &= static_cast<uint16_t>(~kDown);
        const bool upright = preset && preset->upright && !pointing_home && !centring && !pl.sideways;
        const bool player_strokes = strokes && !pointing_home;
        r.buttons = b;
        r.c = on(kCtlC), r.z = on(kCtlZ);
        if (wii.present) {
            const uint16_t buttons = wait_release_ ? 0 : wii.buttons;
            r.buttons |= buttons & ~0x6000u;
            r.c |= (buttons & 0x4000) != 0;
            r.z |= (buttons & 0x2000) != 0;
            for (size_t dot = 0; dot < r.dots.size(); ++dot)
                r.dots[dot] = {wii.dots[dot].x, wii.dots[dot].y, uint8_t(wii.dots[dot].size)};
            r.nunchuk_force = {wii.nunchuk_accel[0] / motion::kGravity, -wii.nunchuk_accel[2] / motion::kGravity,
                               wii.nunchuk_accel[1] / motion::kGravity};
        }
        // The Nunchuk's stick: the left stick, or its keys.
        float sx = nunchuk ? ps.left_x : 0, sy = nunchuk ? ps.left_y : 0;
        if (wii.present) sx = wii.stick_x, sy = wii.stick_y;
        if (on(kCtlStickLeft)) sx = -1;
        if (on(kCtlStickRight)) sx = 1;
        if (on(kCtlStickUp)) sy = 1;
        if (on(kCtlStickDown)) sy = -1;
#if defined(QILIN_ANDROID)
        if (std::fabs(touch.stick_x) > std::fabs(sx)) sx = touch.stick_x;
        if (std::fabs(touch.stick_y) > std::fabs(sy)) sy = touch.stick_y;
#endif
        // The stick that steers or aims the remote with no Nunchuk: the pad's left stick, or the touch stick.
        float hold_x = ps.left_x, hold_y = ps.left_y;
#if defined(QILIN_ANDROID)
        if (std::fabs(touch.stick_x) > std::fabs(hold_x)) hold_x = touch.stick_x;
        if (std::fabs(touch.stick_y) > std::fabs(hold_y)) hold_y = touch.stick_y;
#endif
        const float len = std::sqrt(sx * sx + sy * sy);
        if (len > 1) sx /= len, sy /= len;
        r.stick_x = sx, r.stick_y = sy;

        // A motion controller: its sensors are the remote's (turned into the remote's axes as it's held:
        // pointing ahead, or sideways), and its turning points.
        const bool read_motion = (s.motion_controls || wii.present) && ps.motion && display && at != -2 && focused;
        uint32_t motion_instance = 0;
        const auto readings = read_motion ? display->take_motion(at, &motion_instance) : std::vector<host::MotionReading>{};
        if (pl.motion_instance != motion_instance) {
            pl.motion_instance = motion_instance;
            pl.real_ns = 0;
            pl.real_due = 0;
            pl.real_force = {0, 0, 1};
            pl.real_rate = {};
            pl.real_roll = 0;
            pl.real_up = {0, 0, 1};
            pl.gyro_bias = pl.still_sum = pl.still_force = {};
            pl.still_time = 0;
        }
        pl.real = motion_instance != 0;
        if (pl.real) {
            double readings_time = 0;  // the time the readings of this poll span
            for (const host::MotionReading& m : readings) {
                const motion::Vec3 a{m.accel[0], m.accel[1], m.accel[2]}, g{m.gyro[0], m.gyro[1], m.gyro[2]};
                const auto remote = [&](motion::Vec3 v) {
                    return pl.sideways && !wii.present ? motion::Vec3{-v.z, -v.x, v.y} : motion::Vec3{v.x, -v.z, v.y};
                };
                constexpr uint64_t kMaxMotionGapNs = 100'000'000;
                const bool restart_motion = !pl.real_ns || m.ns < pl.real_ns || m.ns - pl.real_ns > kMaxMotionGapNs;
                // The first reading after a gap gives a new pose. Its rate
                // says nothing about the time when no readings arrived.
                const double step = restart_motion ? 0.0 : std::min((m.ns - pl.real_ns) * 1e-9, 0.05);
                pl.real_ns = m.ns;
                if (restart_motion) {
                    pl.real_due = 0;
                    real_out_[i].clear();
                    discard_real[i] = true;
                }
                pl.real_force = remote(a) * (1 / motion::kGravity);
                const motion::Vec3 raw_rate = remote(g);
                // Its gyroscope's offset at rest, learnt while it lies still and taken off: a pad's
                // gyroscope reads a degree or two a second lying on a table, which walked the pointer
                // off the screen and turned a MotionPlus (KMPLS sums the turns) away by itself.
                const motion::Vec3 force_change = pl.real_force - pl.still_force;
                if (raw_rate.length() < kStillRate && std::fabs(pl.real_force.length() - 1) < 0.1 && pl.still_time > 0 &&
                    force_change.length() < kStillForce) {
                    pl.still_sum = pl.still_sum + raw_rate * step;
                    pl.still_time += step;
                    if (pl.still_time >= kStillSeconds) {
                        pl.gyro_bias = pl.still_sum * (1 / pl.still_time);
                        pl.still_sum = {};
                        pl.still_time = 1e-9;  // (still: the next window starts at once)
                    }
                } else {
                    pl.still_sum = {};
                    pl.still_time = 1e-9;  // (a window starts here, from this acceleration)
                    pl.still_force = pl.real_force;
                }
                pl.real_rate = raw_rate - pl.gyro_bias;
                if (restart_motion) real_out_[i].push_back({pl.real_force, pl.real_rate});
                pl.real_due += step;
                while (pl.real_due >= 1 / motion::kSampleHz) {
                    pl.real_due -= 1 / motion::kSampleHz;
                    real_out_[i].push_back({pl.real_force, pl.real_rate});
                }
                // Which way is up in its axes: carried through its turns, drawn towards what its
                // accelerometer feels of gravity while that is near 1 g (a half-second blend).
                const motion::Vec3 rate = pl.real_rate;
                const double felt = pl.real_force.length();
                if (restart_motion && felt > 0.5) {
                    pl.real_up = pl.real_force * (1 / felt);
                } else {
                    motion::Vec3 up = pl.real_up - cross(rate, pl.real_up) * step;
                    if (felt > 0.7 && felt < 1.3) {
                        const double k = 1 - std::exp(-step / 0.5);
                        up = up * (1 - k) + pl.real_force * (k / felt);
                    }
                    const double n = up.length();
                    if (n > 1e-6) pl.real_up = up * (1 / n);
                }
                // The pointer follows its turns about the room's up (nose right) and its level across
                // (nose up). Taken about the pad's own axes, a pad held rolled or tipped moved the pointer
                // the wrong way: held on its side, turning it right moved the pointer up.
                motion::Vec3 across = motion::Vec3{1, 0, 0} - pl.real_up * pl.real_up.x;
                if (across.length() < 0.3) across = cross(motion::Vec3{0, 1, 0}, pl.real_up);
                const double across_length = across.length();
                if (across_length > 1e-6) across = across * (1 / across_length);
                const double yaw = dot(rate, pl.real_up), pitch = across_length > 1e-6 ? dot(rate, across) : rate.x;
                pl.point_x = std::clamp(pl.point_x + static_cast<float>(-yaw * step) * kPointerPerRadian, -1.5f, 1.5f);
                pl.point_y = std::clamp(pl.point_y + static_cast<float>(pitch * step) * kPointerPerRadian, -1.5f, 1.5f);
                readings_time += step;
            }
            // Its tilt, from gravity while it's fairly still: the twist. Followed over the time its readings
            // span (30% each sixtieth of a second): taken as 30% of each poll, it followed twice as fast at
            // 120 polls a second as at 60, and not at all between readings that came late.
            const motion::Vec3 f = pl.real_force;
            const double n = f.length();
            if (n > 0.7 && n < 1.3 && readings_time > 0) {
                const float roll = static_cast<float>(pl.sideways ? std::atan2(f.y, f.z) : std::atan2(-f.x, f.z));
                const double full_turn = 2 * motion::kPi;
                const double delta = std::remainder(roll - pl.real_roll, full_turn);
                const double follow = 1 - std::pow(0.7, std::min(readings_time, 0.25) * 60);
                pl.real_roll = static_cast<float>(std::remainder(pl.real_roll + delta * follow, full_turn));
            }
        }
        r.real = pl.real;
        r.motion_instance = motion_instance;

        // The mouse aims directly. The right stick turns the virtual remote at up to 180 degrees/s.
        if (keyboard && !wait_release_ && mouse_moved) pl.point_x = mx, pl.point_y = my;
        if (i < 2)
            for (const Point& p : points_[i]) {
                const double from = p.scene < 0 ? 0.0 : scene_began_[size_t(p.scene)];
                if (from >= 0 && seconds >= from + p.at && seconds < from + p.at + 0.2) pl.point_x = p.x, pl.point_y = p.y;
            }
        // (Not where the right stick swings the remote instead: Preset::strokes.)
        // (Nor, held sideways in a scene that holds it so, where it flicks: Charge!'s and Wakeboarding's jump.)
        r.sideways = pl.sideways && !pointing_home;
        r.upright = upright;
        const bool stick_flicks = sideways_scene && r.sideways && !pl.real && !wii.present;
        const bool stick_pedals = preset && preset->pedal && !pl.real && !wii.present && !pointing_home;
        if (!pl.real && !wait_release_ && !player_strokes && !stick_flicks && !stick_pedals) r.turn = {ps.right_y * motion::kPi, 0, -ps.right_x * motion::kPi};
        if (pressed & bit(kCtlRecentre)) {
            pl.point_x = pl.point_y = 0;
            pl.wheel_twist = 0;
            ++pl.recentre_seq;
        }
        r.recentre_seq = pl.recentre_seq;
        // A real remote points where its own camera sees the sensor bar: its pointer is KPAD's from those
        // dots (the cursor the game draws there is placed by it: hud.hpp's set_aim, and a motion controller's
        // turns go on from it where the bar is lost). It was the gyroscope's sum, which drifts and starts
        // wherever the remote did, so a widened scene's cursor sat away from the game's own pointer.
        bool real_aim = false;
        if (wii.present && !wait_release_) {
            double kx = 0, ky = 0;
            const motion::Vec3 up = pl.real ? pl.real_up : motion::Vec3{0, 0, 1};
            if (motion::dots_pointer(r.dots, kpad_sensor_height(unsigned(i)), kx, ky, up, &pl.lights) && std::isfinite(kx) && std::isfinite(ky)) {
                pl.point_x = std::clamp(static_cast<float>(kx), -1.5f, 1.5f);
                pl.point_y = std::clamp(static_cast<float>(-ky), -1.5f, 1.5f);  // (KPAD's y is down)
                real_aim = true;
            }
        } else {
            pl.lights = {};
        }
        r.point_x = pl.point_x, r.point_y = pl.point_y;
        // Charge! expects no IR marks while the remote is held sideways.
        r.pointer_on = !(charge && r.sideways) && focused &&
                       std::fabs(pl.point_x) <= 1.1f && std::fabs(pl.point_y) <= 1.1f;
        if (wii.present) r.pointer_on = real_aim && focused;

        // The twist: a motion controller's own tilt, or the triggers (as far as pressed), the keys, the wheel.
        // (A wheel's notch is 5 degrees: Pose Mii turns the Mii four times the remote's twist, and wants it within 20.)
        if (keyboard && !wait_release_) pl.wheel_twist = std::clamp(pl.wheel_twist + wheel * 5.0f * static_cast<float>(kDeg), -1.6f, 1.6f);
        float twist = pl.wheel_twist;
        const auto analog = [&](Control c, float value) {
            const uint32_t trigger = analog_triggers_[c];
            return trigger == host::kPadLT ? ps.left_trigger : trigger == host::kPadRT ? ps.right_trigger : value;
        };
        // As far as pressed: all the way when a key or a button holds it, else its trigger's travel (the
        // trigger's own press bit, past the threshold, jumped it to all the way: a twist was 0 or 75 degrees).
        const auto level = [&](Control c) {
            if (held_not_triggers & bit(c)) return 1.0f;
            return analog(c, on(c) ? 1.0f : 0.0f);
        };
        const float left = level(kCtlTwistLeft), right = level(kCtlTwistRight);
        twist += (right - left) * static_cast<float>(75 * kDeg);
        if (stick_holds) twist += hold_x * static_cast<float>(75 * kDeg);
        if (stick_aims) twist += hold_x * aim_twist * static_cast<float>(kDeg);
        if (stick_bars) twist += hold_x * bars_twist * static_cast<float>(kDeg);
        r.twist = pl.real ? pl.real_roll : twist;
        // The tilt: its keys (all the way, about upright), or the left stick held sideways (Charge!: forward to go).
        float tilt = 0;
        if (on(kCtlTiltBack)) tilt += static_cast<float>(kTiltFull);
        if (on(kCtlTiltForward)) tilt -= static_cast<float>(kTiltFull);
        if (stick_holds) tilt -= hold_y * static_cast<float>(kTiltFull);
        if (stick_aims) tilt += hold_y * aim_tilt * static_cast<float>(kDeg);
        r.tilt = pl.real ? 0.0f : std::clamp(tilt, static_cast<float>(-kTiltFull), static_cast<float>(kTiltFull));
        // Wii Sports's Nunchuk hand does as the remote's (Boxing's guard and lean are both hands at once); so
        // does it on Resort's handlebars, turned together to steer (the remote's own tilt is its throttle).
        if (is(Family::wii_sports)) r.nunchuk_twist = r.twist, r.nunchuk_tilt = r.tilt;
        else if (want_bars) r.nunchuk_twist = r.twist;
        // (Cycling's hands both upright: the Nunchuk's too, leant with the remote to steer.)
        if (upright && want_bars) r.nunchuk_tilt = static_cast<float>(motion::kPi / 2);

        // The strokes: swings and thrusts drawn back while held, struck when let go; a flick and a shake at once.
        static_assert(kCtlSwingRight == kCtlSwingLeft + 1 && kCtlSwingUp == kCtlSwingLeft + 2 &&
                      kCtlSwingDown == kCtlSwingLeft + 3 && kCtlThrust == kCtlSwingLeft + 4 &&
                      kCtlNunchukThrust == kCtlSwingLeft + 5);
        static constexpr motion::GestureCommand kinds[] = {
            {motion::Gesture::swing, -1, 0, 1}, {motion::Gesture::swing, 1, 0, 1}, {motion::Gesture::swing, 0, 1, 1},
            {motion::Gesture::swing, 0, -1, 1}, {motion::Gesture::thrust, 0, 0, 1}, {}};
        constexpr unsigned thrust = kCtlThrust - kCtlSwingLeft;
        constexpr unsigned no_gesture = kCtlNunchukThrust - kCtlSwingLeft;
        // The swing keys: one alone, or two at right angles together for a diagonal (up and left: up to the
        // left); else a thrust. (The first held one won: there was no diagonal swing, which Swordplay's Speed
        // Slice asks for.)
        motion::GestureCommand wind[2] = {kinds[no_gesture], kinds[on(kCtlNunchukThrust) ? thrust : no_gesture]};
        {
            const int across = (on(kCtlSwingRight) ? 1 : 0) - (on(kCtlSwingLeft) ? 1 : 0);
            const int upward = (on(kCtlSwingUp) ? 1 : 0) - (on(kCtlSwingDown) ? 1 : 0);
            if (across || upward) {
                const double n = std::sqrt(double(across * across + upward * upward));
                wind[0] = {motion::Gesture::swing, across / n, upward / n, 1};
            } else if (held & kSwingControls) {  // (left and right, or up and down, together: the first)
                wind[0] = kinds[std::countr_zero(held & kSwingControls) - kCtlSwingLeft];
            } else if (on(kCtlThrust)) {
                wind[0] = kinds[thrust];
            }
        }
        const bool key_stroke = wind[0].kind != motion::Gesture::none;
        // A key stroke struck by a change of keys (another pressed, or one of a diagonal let go first) leaves
        // the rest held: they draw nothing back until every one is let go (they struck a second stroke when
        // they were, so one diagonal slash was two).
        if (!(held & (kSwingControls | bit(kCtlThrust)))) pl.swing_lock = false;
        if (pl.swing_lock) wind[0] = {};
        // The right stick's swing (Preset::strokes), where no key draws one.
        if (player_strokes && !wait_release_ && !key_stroke && !pl.swing_lock) {
            const float rx = ps.right_x, ry = ps.right_y, reach = std::sqrt(rx * rx + ry * ry);
            const auto aim_stroke = [&] {
                const double eighth = motion::kPi / 4;
                const double a = std::round(std::atan2(double(ry), double(rx)) / eighth) * eighth;
                pl.stroke_x = static_cast<float>(std::cos(a)), pl.stroke_y = static_cast<float>(std::sin(a));
                pl.stroke_peak = reach;
            };
            if (!pl.stroke_out) {
                if (reach > kStrokeOut) pl.stroke_out = true, aim_stroke();
            } else if (reach < kStrokeBack) {
                pl.stroke_out = false;  // let go: it strikes (below, as a key let go)
            } else if (reach > kStrokeOut && rx * pl.stroke_x + ry * pl.stroke_y < -0.5f * reach) {
                aim_stroke();  // through to the other side: struck, and drawn back from there
            } else {
                pl.stroke_peak = std::max(pl.stroke_peak, reach);
            }
            if (pl.stroke_out)
                wind[0] = {motion::Gesture::swing, -double(pl.stroke_x), -double(pl.stroke_y), std::min(double(pl.stroke_peak), 1.0)};
        } else {
            pl.stroke_out = false;
        }
        // A paddle's strokes (Preset::depth): up and down, the stick's or the keys', go to and from the screen
        // instead: pushed forward, the paddle reaches forward (its top back) and is pulled through when let
        // go (its top forward, its blade back); pushed back, a backstroke. Across, as ever, a sweep.
        if (preset && preset->depth && wind[0].kind == motion::Gesture::swing && upright) {
            wind[0].dir_depth = -wind[0].dir_y;
            wind[0].dir_y = 0;
            wind[0].back = kPaddleReach;
            wind[0].through = kPaddleThrough;
        }
        // Archery's draw: Z held pulls the Nunchuk back towards the player (the game draws faster for it);
        // let go, the arrow flies and the hand eases back, no stroke struck.
        if (preset && preset->draw && !r.native && !wait_release_ && r.z && wind[1].kind == motion::Gesture::none) {
            wind[1] = {motion::Gesture::thrust, 0, 0, 1};
            wind[1].back = kDrawBack;
            wind[1].wind_time = kDrawSeconds;
        } else if (pl.wind[1].kind == motion::Gesture::thrust && pl.wind[1].back == kDrawBack && wind[1].kind == motion::Gesture::none) {
            pl.wind[1] = {};
        }
        // The default gamepad maps the right stick click to Thrust. Use it as a swing in Bowling and Golf.
        constexpr uint32_t bowl_controls = bit(kCtlSwingUp) | bit(kCtlThrust);
        // Resort's Bowling reads the delivery from MotionPlus and refuses a full-speed one: every assisted delivery
        // (Wii Sports' swing, 135 degrees in 0.18 s) got "Try not to swing the ball too abruptly." Its delivery is a
        // bowler's unhurried arm instead (resort_delivery), B let go as the arm comes forward past the bottom of its swing.
        const motion::GestureCommand& bowl = is(Family::wii_sports_resort) ? resort_delivery().g : kinds[2];
        const double release =
            is(Family::wii_sports_resort) ? resort_delivery().release * motion::stroke_length(bowl) : motion::kBowlingReleaseSeconds;
        bool assisted_bowling = false;
        if (bowling && !r.native && !pointing_home) {
            if ((pressed & bowl_controls) && !on(kCtlB) && !pl.bowling_since)
                pl.bowling_since = seconds;
            if (pl.bowling_since) {
                constexpr double delivery = motion::kBowlingGripSeconds + motion::kBowlingWindSeconds;
                const double elapsed = seconds - *pl.bowling_since;
                assisted_bowling = true;
                r.real = false;
                r.turn = {};
                wind[0] = elapsed >= motion::kBowlingGripSeconds && elapsed < delivery ? bowl : motion::GestureCommand{};
                if (elapsed < delivery + release) r.buttons |= kB;
                else r.buttons &= ~kB;
                if (elapsed >= delivery + motion::gesture_length(bowl)) pl.bowling_since.reset();
            } else if (held & bowl_controls) {
                wind[0] = on(kCtlB) ? bowl : motion::GestureCommand{};
            }
        } else if (pl.bowling_since) {
            pl.bowling_since.reset();
            pl.wind[0] = {};
        }
        // Wii Sports Golf: a swing key addresses the ball (A held, the remote pointing down) for a moment, then
        // draws the club back (longer, harder), and strikes when let go; A stays held through the shot.
        bool assisted_golf = false;
        if (golf && !pointing_home) {
            const uint32_t swing_controls = kSwingControls | (r.native ? 0u : bit(kCtlThrust));
            const bool swing = (held & swing_controls) != 0;
            if (swing && !(pl.held_before & swing_controls) && seconds >= pl.golf_until) {
                pl.golf_addressing = true;
                pl.golf_since = seconds;
                pl.golf_stroke = golf_club();
                pl.wind[0] = {};
            }
            if (pl.golf_addressing && !swing) {
                pl.golf_addressing = false;
                if (pl.wind[0].kind == motion::Gesture::swing) {
                    // WPAD measures how far the club was drawn back. Keep the grip through even the slowest recovery.
                    auto slowest = pl.golf_stroke;
                    slowest.strength = 0;
                    pl.golf_until = seconds + motion::gesture_length(slowest);
                }
            }
            assisted_golf = pl.golf_addressing || seconds < pl.golf_until;
            if (swing || assisted_golf) {
                const double draw_from = resort_golf ? kResortDraw : kGolfAddress;
                wind[0] = pl.golf_addressing && seconds - pl.golf_since >= draw_from ? pl.golf_stroke : motion::GestureCommand{};
            }
            if (assisted_golf) {
                // The game's swing recogniser reads gravity, so use the addressed pose for these samples.
                // Resort's: B tapped for the stance once pointing down, then A held through the swing.
                const double since = seconds - pl.golf_since;
                if (!resort_golf || !pl.golf_addressing || since >= kResortGrip) r.buttons |= kA;
                if (resort_golf && pl.golf_addressing && since >= kStanceFrom && since < kStanceTo) r.buttons |= kB;
                r.point_x = r.point_y = 0;
                r.pointer_on = r.sideways = r.upright = r.real = false;
                r.turn = {};  // (nor the right stick's turning of the virtual remote)
                r.tilt = static_cast<float>(-kGolfDown);
                r.twist = static_cast<float>(pl.golf_stroke.dir_x < 0 ? 0.0 : motion::kPi / 2);
            }
        } else {
            if (pl.golf_addressing) pl.wind[0] = {};
            pl.golf_addressing = false;
            pl.golf_until = 0;
        }
        // A flick or a shake shares the remote's stroke with swings: not while one is drawn back or let go this
        // poll (it would take its place, the drawn-back swing dropped and never struck).
        const bool stroke_busy = pl.wind[0].kind != motion::Gesture::none || wind[0].kind != motion::Gesture::none;
        if (!assisted_golf && !assisted_bowling && !stroke_busy && (pressed & bit(kCtlFlick))) ++pl.strike_seq[0], pl.strike[0] = {motion::Gesture::flick, 0, 0, 1};
        else if (!assisted_golf && !assisted_bowling && !stroke_busy && (pressed & bit(kCtlShake))) ++pl.strike_seq[0], pl.strike[0] = {motion::Gesture::shake, 0, 0, 1};
        // A pad's flick, held sideways where the scene holds it so (the flick key is the keyboard's alone, and
        // every pad button a remote's: Charge! and Wakeboarding couldn't jump on a pad): the right stick pushed
        // up, as hard as it's pushed.
        if (stick_flicks && !wait_release_) {
            if (!pl.flick_out && ps.right_y > kFlickOut) {
                pl.flick_out = true;
                if (!assisted_golf && !assisted_bowling && !stroke_busy) {
                    const double strength = std::clamp(0.5 + (ps.right_y - kFlickOut) / (1 - kFlickOut) * 0.5, 0.5, 1.0);
                    ++pl.strike_seq[0], pl.strike[0] = {motion::Gesture::flick, 0, 0, strength};
                }
            } else if (pl.flick_out && ps.right_y < kFlickAgain) {
                pl.flick_out = false;
            }
        } else {
            pl.flick_out = false;
        }
        // Cycling's pedals (Preset::pedal): the right stick forward strikes the remote and the Nunchuk down in
        // turn, from 1.5 strokes a second just past the dead zone to 4 pushed all the way.
        if (stick_pedals && !wait_release_ && ps.right_y > kPedalFrom) {
            const double push = std::min(1.0, double(ps.right_y - kPedalFrom) / (1 - kPedalFrom));
            if (seconds >= pl.pedal_next) {
                const size_t hand = pl.pedal_hand;
                if (pl.wind[hand].kind == motion::Gesture::none && wind[hand].kind == motion::Gesture::none) {
                    ++pl.strike_seq[hand], pl.strike[hand] = {motion::Gesture::swing, 0, -1, 0.5 + 0.5 * push};
                    pl.pedal_hand ^= 1u;
                }
                pl.pedal_next = seconds + 1 / (kPedalSlowest + (kPedalFastest - kPedalSlowest) * push);
            }
        } else {
            pl.pedal_next = 0;
        }
        for (size_t hand = 0; hand < 2; ++hand) {
            const motion::GestureCommand was = pl.wind[hand];
            bool same = was.kind == wind[hand].kind && was.dir_x == wind[hand].dir_x && was.dir_y == wind[hand].dir_y &&
                        was.dir_depth == wind[hand].dir_depth;
            // (A key swing turned in its first moments: a diagonal's second key, drawn back along the diagonal.)
            if (hand == 0 && !same && key_stroke && pl.wind_keys && was.kind == motion::Gesture::swing &&
                wind[0].kind == motion::Gesture::swing && seconds - pl.wind_since < kSwingRedirect)
                same = true;
            if (was.kind != motion::Gesture::none && !same) {  // let go: it strikes
                ++pl.strike_seq[hand], pl.strike[hand] = was;
                if (hand == 0 && key_stroke && pl.wind_keys && wind[0].kind != motion::Gesture::none) pl.swing_lock = true, wind[0] = {};
                if (hand == 0 && frisbee) pl.grip_until = seconds + kFrisbeeRelease * motion::stroke_length(was);
            }
            if (hand == 0 && (wind[0].kind == motion::Gesture::none || !same)) pl.wind_since = seconds, pl.wind_keys = key_stroke;
            pl.wind[hand] = wind[hand];
            r.wind[hand] = wind[hand];
            r.strike[hand] = pl.strike[hand];
            r.strike_seq[hand] = pl.strike_seq[hand];
        }
        // Frisbee: B held from the draw back to the throw's release point (and the player's own B as ever).
        if (frisbee && !wait_release_ && !pointing_home && (pl.wind[0].kind != motion::Gesture::none || seconds < pl.grip_until)) r.buttons |= kB;
        else if (!frisbee) pl.grip_until = 0;
        pl.held_before = held;
    }
    if (cycle_sticks) {
        sticks_ = (sticks_ + 1) % kSticksCount;
        std::string notice = std::string("Sticks: ") + sticks_label(Sticks(sticks_));
        if (sticks_ == 0 && preset) notice += std::string(" (") + preset->name + ")";
        rt::log("controls: %s", notice.c_str());
        g_control_requests.notice = std::move(notice);
    }
    if (wait_release_) {
        // All must be let go, but what is still held 1.5 s of wall time after the menu closed (the game may
        // be paused, so not game time) counts as it is: a stick that rests off centre, a trigger at mid-range,
        // a worn button or a key held for another program would otherwise keep every control from the game
        // until the menu reopened.
        if (!focused) let_go_.ask();
        const bool held = any_held || analog_held;
        (void)let_go_.look(!focused || held, SDL_GetTicks());
        const bool open = focused && !let_go_.waiting();
        if (open && held) rt::log("controls: something is still held a moment after the menu: the game reads it again");
        if (open) wait_release_ = false;
    }
    {
        std::lock_guard lock(g_input_lock);
        publish_real_motion(out, real_out_, discard_real);
    }
    // The rumble, while the window has the focus: losing it stopped the motors (release_all), but this
    // put them on again in the same update, so a controller rumbling then (a long rumble, one the game
    // never stopped) went on buzzing in the player's hands while they were in another window.
    std::array<bool, kRemotes> motors{};
    for (size_t i = 0; i < kRemotes; ++i) motors[i] = g_rumble[i].take();
    if (display) {
        const bool rumble = s.rumble && focused;
#if defined(QILIN_ANDROID)
        phone::rumble(rumble && motors[0] && s.phone_rumble && display->controllers().empty(), s.rumble_strength);
#endif
        if (place[0] == -1) {
            display->rumble(rumble && motors[0]);
        } else {
            for (size_t i = 0; i < kRemotes; ++i)
                if (place[i] >= 0) display->rumble_pad(place[i], rumble && motors[i]);
        }
    }
}

void try_rumble() { g_try_rumble_until.store(SDL_GetTicks() + 500, std::memory_order_relaxed); }

}  // namespace rp
