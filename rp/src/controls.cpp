#include "controls.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include "game.hpp"
#include "input.hpp"
#include "qilin/host/display.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/system.hpp"
#if defined(QILIN_ANDROID)
#include "android_touch.hpp"
#endif

namespace rp {
namespace host = qilin::host;
namespace rt = qilin::rt;

namespace {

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

// Wii Sports Golf (scene 5). Its recogniser (revision 1: 0x802B4794, per sample) follows the club from the remote's
// gravity: pointing down, a club swings about the remote's right-left axis and the putter about the
// axis out of its face (so the hold is twisted a quarter for the clubs and square for the putter, and
// the swing is along the screen). The swing starts once the energy of the downswing (the filtered pull's
// changes times its size) passes a threshold the backswing sets, and the power is that energy: about
// 0.3 to 0.95 for a downswing of 0.9 down to 0.35 s, past 60 degrees back; the putter's from a short
// backswing (15 degrees), 0.15 to full for 0.6 down to 0.3 s. A held 8 frames still before the club
// moves (else it starts again), and over 20 frames by the strike (else it is a practice swing).
bool in_golf() { return is(Family::wii_sports) && scene() == 5; }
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
// Resort 4 to 16 its sports (its scene table at 0x80665470, revision 1).
// What a preset can say: its name (logged as the scene changes); that the game wants the Nunchuk
// there (nunchuk = game); that the remote is held sideways there; and, with no Nunchuk, that the
// left stick (or the touch stick) twists and tilts the remote as far as it is pushed rather than
// being the cross pad: a sport steered by the remote's angle (a plane, a sword, a mallet turned)
// had only the twist and tilt keys, all or nothing (75 and 85 degrees).
enum class Stick : uint8_t { pad, aim };
struct Preset {
    Family family;
    int scene;
    const char* name;
    bool nunchuk = false, sideways = false;
    Stick stick = Stick::pad;
    float twist = 0, tilt = 0;  // degrees at full stick: right side down (pushed right), the nose up (pushed forward; negative: down)
};
constexpr Preset kPresets[] = {
    {Family::wii_sports, 3, "Wii Sports Baseball"},
    {Family::wii_sports, 4, "Wii Sports Bowling"},
    {Family::wii_sports, 5, "Wii Sports Golf"},
    {Family::wii_sports, 6, "Wii Sports Tennis"},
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
    {Family::wii_play, 0x17, "Tanks!"},
    {Family::wii_play, 0x18, "Pose Mii", false, false, Stick::aim, 75, 0},  // (the Mii turned by the twist)
    {Family::wii_play, 0x19, "Wii Play title"},
    {Family::wii_play, 0x1A, "Wii Play menu"},
    {Family::wii_play, 0x1B, "Wii Play menu"},
    {Family::wii_sports_resort, 0, "Wii Sports Resort strap screen"},
    {Family::wii_sports_resort, 1, "Wii Sports Resort save data"},
    {Family::wii_sports_resort, 2, "Wii Sports Resort title"},
    {Family::wii_sports_resort, 3, "Wii Sports Resort Mii select"},
    {Family::wii_sports_resort, 4, "Swordplay", false, false, Stick::aim, 90, 60},  // (the blade's angle)
    {Family::wii_sports_resort, 5, "Power Cruising", true},
    {Family::wii_sports_resort, 6, "Archery", true},
    {Family::wii_sports_resort, 7, "Frisbee Dog"},
    {Family::wii_sports_resort, 8, "Basketball"},
    {Family::wii_sports_resort, 9, "Wii Sports Resort Bowling"},
    {Family::wii_sports_resort, 10, "Canoeing"},
    {Family::wii_sports_resort, 11, "Wii Sports Resort Table Tennis"},
    {Family::wii_sports_resort, 12, "Wakeboarding", false, true},  // held sideways, like the tow rope's handle
    {Family::wii_sports_resort, 13, "Air Sports", false, false, Stick::aim, 75, -45},  // (pushed forward, the nose dives)
    {Family::wii_sports_resort, 14, "Wii Sports Resort Golf"},
    {Family::wii_sports_resort, 15, "Frisbee Golf"},
    {Family::wii_sports_resort, 16, "Cycling", true},
};
const Preset* preset_for(int scene) {
    if (scene < 0) return nullptr;
    for (const Preset& p : kPresets)
        if (p.family == game().family && p.scene == scene) return &p;
    return nullptr;
}

// A motion controller lying still: under this turning (rad/s, about 2.9 degrees a second) with
// its acceleration steady for this long, what its gyroscope still reads is its own offset.
constexpr double kStillRate = 0.05, kStillForce = 0.03, kStillSeconds = 1.5;

}  // namespace

Controls::Controls() {
    // RP_INPUT="A@12,Start@20.5": each pad button held for a fifth of a second at that many seconds of game time;
    // "B@12+1.5" holds it a second and a half. A Wii Remote control by its settings name ("swing_up@14+0.3",
    // "thrust@20", "sideways@3") is held as if its binding were: a stroke drawn back while held, struck when let go.
    const auto presses = [](const char* variable) {
        static constexpr struct {
            const char* name;
            uint32_t bit;
        } kNames[] = {{"Up", host::kPadUp},     {"Down", host::kPadDown}, {"Left", host::kPadLeft}, {"Right", host::kPadRight},
                      {"A", host::kPadA},       {"B", host::kPadB},       {"X", host::kPadX},       {"Y", host::kPadY},
                      {"Start", host::kPadStart}, {"Back", host::kPadBack}, {"Guide", host::kPadGuide}, {"LB", host::kPadLB},
                      {"RB", host::kPadRB},     {"LT", host::kPadLT},     {"RT", host::kPadRT},     {"L3", host::kPadL3},
                      {"R3", host::kPadR3}};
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
            const auto timing = rt::parse_press_timing(std::string_view(item).substr(sep + 1));
            if (!timing) rt::fatal(nullptr, "%s: invalid press start or duration in \"%s\"", variable, item.c_str());
            Press p{timing->start, timing->duration, 0, 0};
            for (const auto& n : kNames)
                if (name == n.name) p.button = n.bit;
            for (unsigned c = 0; c < kControlCount; ++c)
                if (name == control_name(static_cast<Control>(c))) p.controls = bit(static_cast<Control>(c));
            if (!p.button && !p.controls) rt::fatal(nullptr, "%s: no pad button or control called \"%s\"", variable, name.c_str());
            out.push_back(p);
            at = end + 1;
        }
        return out;
    };
    // RP_POINTER="x,y" holds the pointer there (-1 to 1, y up); "x,y;x,y@40" moves it there at 40 s.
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
                if (std::sscanf(at + 1, "%lf%n", &pt.at, &used) != 1) rt::fatal(nullptr, "%s: expected seconds after @", variable);
                at += 1 + used;
            }
            if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || !std::isfinite(pt.at) || pt.at < 0.0)
                rt::fatal(nullptr, "%s: coordinates and times must be finite, with nonnegative times", variable);
            if (!out.empty() && pt.at < out.back().at) rt::fatal(nullptr, "%s: times must increase", variable);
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
    analog_wait_since_.reset();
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
    }
    if (display) display->rumble(false);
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
    }
    const Preset* preset = preset_for(scene_);
    const bool golf = in_golf();
    const bool bowling = is(Family::wii_sports) && scene_ == 4;
    const bool charge = is(Family::wii_play) && scene_ == 0x15;
    const bool sideways_scene = preset && preset->sideways;
    if (sideways_scene != sideways_scene_)
        for (Player& p : players_) p.sideways = sideways_scene;
    sideways_scene_ = sideways_scene;

    // As the game has it: Wii Sports plugs it in for Boxing; Wii Play never. Wii Sports Resort runs its MotionPlus
    // as a pass-through for a Nunchuk the whole time (KPADEnableMpls mode 5, revision 1: 0x80284D2C) and asks for
    // the Nunchuk only in Archery, Cycling and Power Cruising: everywhere else, from its first MotionPlus check
    // after the save is made, it stops at "Disconnect the extension controller" until it is out. So it is plugged
    // in for those three scenes (the scene manager's, kPresets) and out everywhere else; the settings menu's
    // Nunchuk box still plugs it in (always) or keeps it out (never). Before, it was out in all three, which then
    // stopped at "Connect the Nunchuk" until the box was changed by hand (and changed back after).
    const bool game_nunchuk = is(Family::wii_sports) ? sports_nunchuk() : is(Family::wii_sports_resort) && preset && preset->nunchuk;
    const bool nunchuk = s.nunchuk == 1 || (s.nunchuk == 0 && game_nunchuk);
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
        const bool stick_aims = !nunchuk && !pl.sideways && preset && preset->stick == Stick::aim;
        if (nunchuk || stick_holds || stick_aims) pad &= ~ps.stick_buttons;
        uint32_t scripted = 0;
        if (i < 2)
            for (const Press& p : presses_[i])
                if (seconds >= p.at && seconds < p.at + p.length) pad |= p.button, scripted |= p.controls;
#if defined(QILIN_ANDROID)
        // The touch controls (android_touch.hpp): player one's, as the keyboard's keys. A touch on
        // the picture is the mouse (SDL's), aiming, and clicking unless the overlay's Tap says aim only.
        // (Its stick as a stick, not the cross pad, wherever the pad's left stick is one: the Nunchuk's, or
        // steering and aiming the remote. It was the cross pad there, so Charge! couldn't be steered by touch.)
        TouchHeld touch = keyboard ? android_touch::held(r.nunchuk, stick_holds || stick_aims) : TouchHeld{};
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
        r.sideways = pl.sideways;
        uint16_t b = 0;
        if (pl.sideways) {  // turned a quarter: the player's up is the remote's right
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
            for (const Point& p : points_[i])
                if (seconds >= p.at && seconds < p.at + 0.2) pl.point_x = p.x, pl.point_y = p.y;
        if (!pl.real && !wait_release_) r.turn = {ps.right_y * motion::kPi, 0, -ps.right_x * motion::kPi};
        if (pressed & bit(kCtlRecentre)) {
            pl.point_x = pl.point_y = 0;
            pl.wheel_twist = 0;
            ++pl.recentre_seq;
        }
        r.recentre_seq = pl.recentre_seq;
        r.point_x = pl.point_x, r.point_y = pl.point_y;
        // Charge! expects no IR marks while the remote is held sideways.
        r.pointer_on = !(charge && pl.sideways) && focused &&
                       std::fabs(pl.point_x) <= 1.1f && std::fabs(pl.point_y) <= 1.1f;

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
        if (stick_aims) twist += hold_x * preset->twist * static_cast<float>(kDeg);
        r.twist = pl.real ? pl.real_roll : twist;
        // The tilt: its keys (all the way, about upright), or the left stick held sideways (Charge!: forward to go).
        float tilt = 0;
        if (on(kCtlTiltBack)) tilt += static_cast<float>(kTiltFull);
        if (on(kCtlTiltForward)) tilt -= static_cast<float>(kTiltFull);
        if (stick_holds) tilt -= hold_y * static_cast<float>(kTiltFull);
        if (stick_aims) tilt += hold_y * preset->tilt * static_cast<float>(kDeg);
        r.tilt = pl.real ? 0.0f : std::clamp(tilt, static_cast<float>(-kTiltFull), static_cast<float>(kTiltFull));
        // Wii Sports's Nunchuk hand does as the remote's (Boxing's guard and lean are both hands at once).
        if (is(Family::wii_sports)) r.nunchuk_twist = r.twist, r.nunchuk_tilt = r.tilt;

        // The strokes: swings and thrusts drawn back while held, struck when let go; a flick and a shake at once.
        static_assert(kCtlSwingRight == kCtlSwingLeft + 1 && kCtlSwingUp == kCtlSwingLeft + 2 &&
                      kCtlSwingDown == kCtlSwingLeft + 3 && kCtlThrust == kCtlSwingLeft + 4 &&
                      kCtlNunchukThrust == kCtlSwingLeft + 5);
        static constexpr motion::GestureCommand kinds[] = {
            {motion::Gesture::swing, -1, 0, 1}, {motion::Gesture::swing, 1, 0, 1}, {motion::Gesture::swing, 0, 1, 1},
            {motion::Gesture::swing, 0, -1, 1}, {motion::Gesture::thrust, 0, 0, 1}, {}};
        // The first held Wii Remote gesture wins. With none held, select the empty entry.
        const uint32_t remote_wind = (held & (kSwingControls | bit(kCtlThrust))) | bit(kCtlNunchukThrust);
        constexpr unsigned thrust = kCtlThrust - kCtlSwingLeft;
        constexpr unsigned no_gesture = kCtlNunchukThrust - kCtlSwingLeft;
        motion::GestureCommand wind[2] = {kinds[std::countr_zero(remote_wind) - kCtlSwingLeft],
                                          kinds[on(kCtlNunchukThrust) ? thrust : no_gesture]};
        // The default gamepad maps the right stick click to Thrust. Use it as a swing in Bowling and Golf.
        constexpr uint32_t bowl_controls = bit(kCtlSwingUp) | bit(kCtlThrust);
        bool assisted_bowling = false;
        if (bowling && !r.native) {
            if ((pressed & bowl_controls) && !on(kCtlB) && !pl.bowling_since)
                pl.bowling_since = seconds;
            if (pl.bowling_since) {
                constexpr double delivery = motion::kBowlingGripSeconds + motion::kBowlingWindSeconds;
                const double elapsed = seconds - *pl.bowling_since;
                assisted_bowling = true;
                r.real = false;
                r.turn = {};
                wind[0] = elapsed >= motion::kBowlingGripSeconds && elapsed < delivery ? kinds[2] : motion::GestureCommand{};
                if (elapsed < delivery + motion::kBowlingReleaseSeconds) r.buttons |= kB;
                else r.buttons &= ~kB;
                if (elapsed >= delivery + motion::gesture_length(kinds[2])) pl.bowling_since.reset();
            } else if (held & bowl_controls) {
                wind[0] = on(kCtlB) ? kinds[2] : motion::GestureCommand{};
            }
        } else if (pl.bowling_since) {
            pl.bowling_since.reset();
            pl.wind[0] = {};
        }
        // Wii Sports Golf: a swing key addresses the ball (A held, the remote pointing down) for a moment, then
        // draws the club back (longer, harder), and strikes when let go; A stays held through the shot.
        bool assisted_golf = false;
        if (golf) {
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
                wind[0] = pl.golf_addressing && seconds - pl.golf_since >= kGolfAddress ? pl.golf_stroke : motion::GestureCommand{};
            }
            if (assisted_golf) {
                // The game's swing recogniser reads gravity, so use the addressed pose for these samples.
                r.buttons |= kA;
                r.point_x = r.point_y = 0;
                r.pointer_on = r.sideways = r.real = false;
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
        for (size_t hand = 0; hand < 2; ++hand) {
            const motion::GestureCommand& was = pl.wind[hand];
            const bool same = was.kind == wind[hand].kind && was.dir_x == wind[hand].dir_x && was.dir_y == wind[hand].dir_y;
            if (was.kind != motion::Gesture::none && !same) ++pl.strike_seq[hand], pl.strike[hand] = was;  // let go: it strikes
            pl.wind[hand] = wind[hand];
            r.wind[hand] = wind[hand];
            r.strike[hand] = pl.strike[hand];
            r.strike_seq[hand] = pl.strike_seq[hand];
        }
        pl.held_before = held;
    }
    if (wait_release_) {
        // The buttons must be let go. A stick or trigger still off centre holds the gate too, but
        // only for 1.5 s of wall time after the last button is let go (the game may be paused, so
        // not game time): one that rests off centre (drift past the threshold, a trigger resting
        // at mid-range) would otherwise keep every control from the game until the menu reopened.
        using clock = std::chrono::steady_clock;
        constexpr auto kAnalogWait = std::chrono::milliseconds(1500);
        bool open = focused && !any_held;
        if (!open || !analog_held) {
            analog_wait_since_.reset();
        } else {
            const clock::time_point now = clock::now();
            if (!analog_wait_since_) analog_wait_since_ = now;
            open = now - *analog_wait_since_ >= kAnalogWait;
            if (open) rt::log("controls: a stick or trigger still rests off centre after the menu: the game reads it again");
        }
        if (open) wait_release_ = false, analog_wait_since_.reset();
    }
    {
        std::lock_guard lock(g_input_lock);
        publish_real_motion(out, real_out_, discard_real);
    }
    if (display) {
        if (place[0] == -1) {
            display->rumble(s.rumble && g_rumble[0].load(std::memory_order_relaxed));
        } else {
            for (size_t i = 0; i < kRemotes; ++i)
                if (place[i] >= 0) display->rumble_pad(place[i], s.rumble && g_rumble[i].load(std::memory_order_relaxed));
        }
    }
}

}  // namespace rp
