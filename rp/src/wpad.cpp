// The Wii Remote library's replacements (revolution/wpad): up to four Wii
// Remotes, one for each player (input.hpp, controls.cpp), reporting what a
// real one does 200 times a second: its buttons, its accelerometer's counts,
// what its camera sees of the sensor bar, a Nunchuk's stick, buttons and
// accelerometer, and in Wii Sports Resort a Wii MotionPlus's gyroscope, all
// from one moving pose (motion.hpp), so they agree as a real remote's do.
// KPAD (and Resort's KMPLS), lifted, work out the pointer, the twist and the
// motion from that raw data as on the console.
//
// WPAD itself (the Bluetooth link, the HID reports, the extension and
// MotionPlus handshakes, the speaker's stream) is replaced whole: each
// function the rest of the program calls is here, for each game's build. Wii
// Sports and Wii Play link the same 2007 build (Wii Play's sits 0x5C8 further
// on); Wii Sports Resort links 2009's, whose structures add MotionPlus.
//
// Each sample is made just before the sampling callback that KPAD installs
// runs, so every one KPAD reads is new (a swing's peak isn't lost to a
// catch-up). The connect and extension callbacks run as the Bluetooth stack's
// interrupts would: a remote connects as soon as a callback is set on its
// channel and its player is there, with its Nunchuk (if any) after.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <vector>

#include "boot.hpp"
#include "game.hpp"
#include "hud.hpp"
#include "input.hpp"
#include "motion.hpp"
#include "os.hpp"
#include "sc.hpp"
#include "sdk.hpp"
#include "speaker.hpp"

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;
namespace m = motion;

namespace {

// WPAD's numbers (wpad.h).
constexpr uint32_t kErrNone = 0, kErrNoController = 0xFFFFFFFFu, kErrBusy = 0xFFFFFFFEu, kErrInvalid = 0xFFFFFFFCu;
enum : uint8_t {
    kDevCore = 0, kDevNunchuk = 1, kDevMotionPlus = 5, kDevMotionPlusNunchuk = 6, kDevMotionPlusClassic = 7,
    kDevNotFound = 253, kDevInitializing = 255,
};
constexpr uint32_t kStateSetup = 3;
constexpr uint16_t kButtonZ = 0x2000, kButtonC = 0x4000;
// MotionPlus's modes (WPADiControlMpls) and its status byte.
constexpr uint8_t kMplsOff = 0, kMplsAlone = 4, kMplsNunchuk = 5, kMplsClassic = 7, kMplsCheck = 0x80;
constexpr uint64_t kMplsCompletionQueued = UINT64_MAX;
constexpr uint64_t kSampleTicks = kTimerHz / 200;  // the remote reports at 200 Hz
constexpr uint64_t kQueuedSamples = 8;  // At most 40 ms of reports await guest interrupt delivery.
constexpr RealSample kStillRemote{{0, 0, 1}, {}};
// A motion controller's readings come with each poll (60 or more a second), turned into reports at 200 a
// second with up to 45 ms queued: this many reports (50 ms) without one is a stop, not a late poll.
constexpr unsigned kStarvedReports = 10;
// KPAD's aiming height: the pointer's middle sits this far up the camera's picture (bar below the screen) or down (above).
// The games set their own (KPADSetSensorHeight: RP's engine asks 0.35 with the bar below, -0.15 above), and the pose that
// puts the pointer where the player points has to use the same: it is read from KPAD's channel (the level KPADSetSensorHeight
// keeps, negated, after the zero it keeps for x), else the console's usual 0.2.
double sensor_height(uint32_t ch) {
    // (KPAD's channels: where the build's description says, game.hpp's KpadLayout.)
    const KpadLayout& k = game().main_program().kpad;
    if (const auto* memory = k.base ? rt::guest_base() : nullptr) {
        uint32_t value;
        std::memcpy(&value, memory + (k.base + ch * k.stride + k.height), sizeof value);
        const float h = std::bit_cast<float>(std::byteswap(value));
        if (std::isfinite(h) && std::fabs(h) < 0.7f) return h;
    }
    return console_settings().sensor_bar_top ? -0.2 : 0.2;
}

}  // namespace

double kpad_sensor_height(unsigned remote) { return sensor_height(remote & 3); }

namespace {

// Reuse the target poses for repeated reports. Only the target is cached:
// the accumulated rotation and both bodies still advance for every sample.
struct PoseTargets {
    std::array<uint64_t, 6> remote_key{};
    std::array<uint32_t, 2> nunchuk_key{};
    m::Pose remote_pose, nunchuk_pose;
    bool remote_valid = false, nunchuk_valid = false;

    m::Pose remote(const RemoteInput& in, double height) {
        // Bit keys preserve signed zero in the angles and coordinates.
        const std::array<uint64_t, 6> key{std::bit_cast<uint32_t>(in.point_x), std::bit_cast<uint32_t>(in.point_y),
            std::bit_cast<uint32_t>(in.twist), std::bit_cast<uint32_t>(in.tilt), std::bit_cast<uint64_t>(height),
            uint64_t{in.sideways} | uint64_t{in.upright} << 1};
        if (!remote_valid || key != remote_key) {
            remote_pose = in.upright && !in.sideways ? m::upright(in.point_x, -in.point_y, in.twist, in.tilt, height)
                                                     : m::hold(in.point_x, -in.point_y, in.twist, in.tilt, height, in.sideways);
            remote_key = key;
            remote_valid = true;
        }
        return remote_pose;
    }

    const m::Pose& nunchuk(const RemoteInput& in) {
        const std::array key{std::bit_cast<uint32_t>(in.nunchuk_twist), std::bit_cast<uint32_t>(in.nunchuk_tilt)};
        if (!nunchuk_valid || key != nunchuk_key) {
            nunchuk_pose = m::nunchuk_hold(in.nunchuk_twist, in.nunchuk_tilt);
            nunchuk_key = key;
            nunchuk_valid = true;
        }
        return nunchuk_pose;
    }
};

struct Channel {
    uint32_t connect_cb = 0, extension_cb = 0, sampling_cb = 0;
    bool connected = false;      // once its connect callback has run
    bool connecting = false, disconnecting = false;  // transitions awaiting delivery
    uint32_t format = 0;
    uint32_t dpd = 0;            // the camera's mode: 0 off, 1 basic, 3 standard, 5 extended
    bool speaker = false;
    uint8_t dev = kDevCore;
    bool nunchuk = false;        // a Nunchuk, as last reported
    bool motion_plus_available = true;  // virtual remotes have it; a physical one reports its hardware
    uint8_t mpls = kMplsOff;     // MotionPlus's mode (Wii Sports Resort)
    uint8_t mpls_to = kMplsOff;  // WPADiControlMpls under way: to what, when it's done, its callback
    uint64_t mpls_due = 0;
    uint32_t mpls_cb = 0;
    uint64_t next_sample = 0;
    uint64_t pending_samples = 0, sample_epoch = 0;
    m::Body remote, nunchuk_body;
    PoseTargets targets;
    // The right stick's turning, summed: about the room's up (nose right for more) and its level
    // across (nose up), radians.
    double turn_yaw = 0, turn_pitch = 0;
    uint32_t recentre_seq = 0;
    uint32_t seen_strike[2] = {0, 0};
    double held[2] = {0, 0};
    RealSample last_real = kStillRemote;
    unsigned real_starved = 0;  // reports in a row with no new reading of a motion controller's
    uint32_t motion_instance = 0;
    m::Sample sample;
    m::LightPair lights;   // a real remote's, for widen_dots
    m::LightPair aimed;    // ... and those the game is given, for its pointer (hud.hpp's set_aim)
    uint16_t buttons = 0;  // with the sample
};
Channel g_ch[kRemotes];
bool g_motor_enabled = true;      // (WPADInit: the console's setting)
uint8_t g_speaker_volume = 0x58;  // (WPADInit: the console's setting)
uint64_t g_next_look = 0;  // when to look again for players coming or going
bool g_resort = false;     // the 2009 SDK, and a MotionPlus on every remote (its status in WPADRead's)

bool here(uint32_t ch) { return ch < kRemotes && g_ch[ch].connected; }

// Run a guest callback (chan, result) as the Bluetooth stack's interrupt would.
void later(uint32_t cb, uint32_t a0, uint32_t a1) {
    if (cb) post_interrupt([cb, a0, a1](Cpu& c) { guest_callback(c, cb, a0, a1); });
}

bool motion_plus_dev(uint8_t dev) { return dev == kDevMotionPlus || dev == kDevMotionPlusNunchuk || dev == kDevMotionPlusClassic; }

// The device type for what's plugged in, MotionPlus's mode first.
uint8_t device_for(const Channel& c) {
    switch (c.mpls) {
        case kMplsAlone: return kDevMotionPlus;
        // Passing an extension through with none plugged in: MotionPlus alone, as far as the game sees.
        case kMplsNunchuk: return c.nunchuk ? kDevMotionPlusNunchuk : kDevMotionPlus;
        case kMplsClassic: return kDevMotionPlus;
        default: return c.nunchuk ? kDevNunchuk : kDevCore;
    }
}

// An extension coming or going, as WPAD's status and MotionPlus reports tell the extension callback:
// one plugged in (or MotionPlus switched on) is "initializing" first, then what it is once its
// type has been read; one taken out is the bare remote at once, with no "initializing" before it
// (the status report's attach bit gone); and a Nunchuk plugged into or out of a MotionPlus that is
// on only changes the device between MotionPlus and MotionPlus with the Nunchuk, without the
// MotionPlus going away (its reports carry the "extension connected" bit). Every change was
// announced as a new extension, the bare remote included.
void announce_extension(Cpu& c, uint32_t ch) {
    Channel& p = g_ch[ch];
    const uint8_t was = p.dev;
    p.dev = device_for(p);
    const bool initializing = p.dev != kDevCore && !(motion_plus_dev(was) && motion_plus_dev(p.dev));
    if (const uint32_t cb = p.extension_cb) {
        if (initializing) guest_callback(c, cb, ch, kDevInitializing);
        // The guest may unregister or replace the callback while handling initialization.
        if (p.extension_cb == cb) guest_callback(c, cb, ch, p.dev);
    }
}

bool present(uint32_t ch) {
    if (ch == 0) return true;
    std::lock_guard lock(g_input_lock);
    return g_remote_input[ch].present;
}

// A remote comes on: its connect callback, then its extension callback. Also when a callback is set
// on a remote that is already on: the console's remotes take seconds to connect, after everything
// has set its callback, so each one set learns of the remote.
void connect(uint32_t ch) {
    if (g_ch[ch].connecting) return;
    g_ch[ch].connecting = true;
    post_interrupt([ch](Cpu& c) {
        Channel& p = g_ch[ch];
        p.connecting = false;
        if (!p.connect_cb || !present(ch)) return;
        if (!p.connected) {
            p.next_sample = 0;
            std::lock_guard lock(g_input_lock);
            p.nunchuk = g_remote_input[ch].nunchuk;
            p.motion_plus_available = !g_remote_input[ch].native || g_remote_input[ch].motion_plus;
        }
        p.connected = true;
        p.dev = device_for(p);
        if (p.connect_cb) guest_callback(c, p.connect_cb, ch, kErrNone);
        if (p.extension_cb) guest_callback(c, p.extension_cb, ch, p.dev);
    });
    // Taken at the game's next chance (a loop going round, interrupts let in), as a raised line is: left
    // for the poll clock's next tick, it waited a varying while, and now and then the game had gone on
    // into the code that set the callback's handler up and not yet what the handler reads. Wii Sports
    // sets its handler in RPSysCoreControllerMgr::create (revision 1: 0x801A6D54) and creates the sound
    // manager the handler reads only after: taken in between, the connect crashed the game at start.
    rt::g_poll_due.store(true, std::memory_order_relaxed);
}
void disconnect(uint32_t ch) {
    if (g_ch[ch].disconnecting) return;
    g_ch[ch].disconnecting = true;
    post_interrupt([ch](Cpu& c) {
        Channel& p = g_ch[ch];
        p.disconnecting = false;
        if (!p.connected || present(ch)) return;
        const uint32_t mpls_cb = p.mpls_cb;
        p.connected = false;
        ++p.sample_epoch;
        p.pending_samples = 0;
        g_speakers[ch].reset();
        g_speakers[ch].set_muted(false);
        p.dpd = 0, p.speaker = false, p.mpls = kMplsOff, p.mpls_cb = 0, p.mpls_due = 0;
        // A new controller on this channel starts without the previous one's input or motion.
        p.buttons = 0;
        p.sample = {};
        p.lights = p.aimed = {};
        hud::set_aim(ch, 0, 0, false);
        p.remote = {};
        p.nunchuk_body = {};
        p.held[0] = p.held[1] = 0;
        p.last_real = kStillRemote;
        p.motion_instance = 0;
        p.turn_yaw = p.turn_pitch = 0;
        {
            std::lock_guard lock(g_input_lock);
            g_real_samples[ch].clear();
        }
        g_rumble[ch].store(false, std::memory_order_relaxed);
        if (p.connect_cb) guest_callback(c, p.connect_cb, ch, kErrNoController);
        if (mpls_cb) guest_callback(c, mpls_cb, ch, kErrNoController);
    });
}

// One report's data, from the player's input and the motion under way.
void make_sample(Cpu& c, uint32_t ch) {
    Channel& p = g_ch[ch];
    RemoteInput in;
    {
        std::lock_guard lock(g_input_lock);
        in = g_remote_input[ch];
        if (in.motion_instance != p.motion_instance) {
            p.last_real = kStillRemote;
            p.motion_instance = in.motion_instance;
        }
        auto& q = g_real_samples[ch];
        if (!q.empty()) {
            p.last_real = q.front();
            q.pop_front();
            p.real_starved = 0;
        } else if (p.real_starved < kStarvedReports && ++p.real_starved == kStarvedReports) {
            // No reading for a while (the window lost the focus, the settings menu, a controller whose
            // sensors stopped reporting): held still where it is, its gravity kept. Its last reading,
            // repeated, kept MotionPlus turning at the rate it last had for as long as none came, so
            // Resort's pose spun away by itself (and a swing's pull stayed felt).
            p.last_real.rate = {};
            const double g = p.last_real.force_g.length();
            p.last_real.force_g = g > 1e-6 ? p.last_real.force_g * (1 / g) : m::Vec3{0, 0, 1};
        }
    }
    p.nunchuk = in.nunchuk;
    const bool motion_plus_available = !in.native || in.motion_plus;
    if (motion_plus_available != p.motion_plus_available) {
        p.motion_plus_available = motion_plus_available;
        if (!motion_plus_available) {
            p.mpls = kMplsOff;
            p.mpls_due = 0;
            later(p.mpls_cb, ch, kErrInvalid);
            p.mpls_cb = 0;
        }
    }
    // (The extension is announced once the report below is complete.)
    // The strokes: drawn back while held, struck when let go.
    m::Body* bodies[2] = {&p.remote, &p.nunchuk_body};
    for (size_t k = 0; k < 2; ++k) {
        if (in.strike_seq[k] != p.seen_strike[k]) {
            p.seen_strike[k] = in.strike_seq[k];
            bodies[k]->strike(in.strike[k]);
            p.held[k] = 0;
        } else if (in.wind[k].kind != m::Gesture::none) {
            p.held[k] += 1 / m::kSampleHz;
            bodies[k]->wind(in.wind[k], p.held[k]);
        } else if (p.held[k] > 0) {
            p.held[k] = 0;
            bodies[k]->unwind();
        }
    }
    // The right stick turns the remote as a player turns it: about the room's up and across, from the
    // way it is held. (Its turns about the remote's own axes put on after the hold: a remote held
    // upright, Archery's bow, was leant over by the stick across rather than turned, and one twisted
    // or tipped turned askew.) Its nose up and down is kept short of straight up or down.
    if (in.real || in.recentre_seq != p.recentre_seq) p.turn_yaw = p.turn_pitch = 0;
    p.recentre_seq = in.recentre_seq;
    p.turn_yaw = std::remainder(p.turn_yaw - in.turn.z / m::kSampleHz, 2 * m::kPi);
    p.turn_pitch = std::clamp(p.turn_pitch + in.turn.x / m::kSampleHz, -80 * m::kPi / 180, 80 * m::kPi / 180);
    // The pointer is where the player points on the picture as it is shown (the mouse, a touch, a
    // motion controller's turns); the remote is aimed at that place in the game's own picture,
    // which a widened frame shows w times narrower about the middle (hud.hpp's picture_to_guest).
    // Aimed at the picture's place itself, a widened scene had the game's pointer (and what it
    // picks or hits) w times nearer the middle than the mouse.
    {
        float gx = in.point_x, gy = in.point_y;
        hud::picture_to_guest(in.point_x, in.point_y, gx, gy);
        in.point_x = gx, in.point_y = gy;
    }
    const double widening = hud::shown_widening();
    m::Pose target = p.targets.remote(in, sensor_height(ch));
    if (p.turn_yaw != 0 || p.turn_pitch != 0)
        target.q = (m::Quat::axis_angle({0, 0, -1}, p.turn_yaw) * m::Quat::axis_angle({1, 0, 0}, p.turn_pitch) * target.q).normalized();
    m::Body::Real real;
    if (in.real) real = {true, p.last_real.force_g, p.last_real.rate};
    const m::Pose& pose = p.remote.step(target, real);
    m::Sample& s = p.sample;
    m::accelerometer_body(p.remote.force_g(), m::kAccOneG, s.acc);
    // A real remote's camera sees the sensor bar by the physical screen: in a widened frame its
    // dots are moved as if the game's own picture filled the screen (motion.hpp's widen_dots).
    s.dots = in.native && !in.native_idle ? m::widen_dots(in.dots, widening, &p.lights)
             : in.pointer_on                ? m::camera(pose)
                                            : std::array<m::Dot, 4>{};
    if (!in.native || in.native_idle) p.lights = {};  // (picked up again, it starts from what it sees then)
    // Where the game's pointer is, for the hand it draws there: from the dots it is given, so a mouse, a
    // pad's stick (which turns the remote here) and a real remote alike. Its camera off, there is none.
    {
        double x = 0, y = 0;
        const bool on = p.dpd != 0 && m::dots_pointer(s.dots, sensor_height(ch), x, y, p.remote.force_g(), &p.aimed);
        hud::set_aim(ch, static_cast<float>(x), static_cast<float>(-y), on);  // (KPAD's y is down)
    }
    m::gyroscope(p.remote.rate(), s.gyro, s.gyro_slow);
    // The Nunchuk: in the other hand, pointing ahead (level unless the player tilts or twists it).
    p.nunchuk_body.step(p.targets.nunchuk(in), {});
    const auto nunchuk_force = in.native && !in.native_idle ? in.nunchuk_force : p.nunchuk_body.force_g();
    m::accelerometer_body(nunchuk_force, m::kNunchukOneG, s.nunchuk_acc);
    if (in.stick_x == 0.0f && in.stick_y == 0.0f) {
        s.stick[0] = s.stick[1] = 0;
    } else {
        s.stick[0] = static_cast<int8_t>(std::lround(std::clamp(in.stick_x, -1.0f, 1.0f) * 82));
        s.stick[1] = static_cast<int8_t>(std::lround(std::clamp(in.stick_y, -1.0f, 1.0f) * 82));
    }
    p.buttons = static_cast<uint16_t>(in.buttons | (in.c ? kButtonC : 0) | (in.z ? kButtonZ : 0));
    // The extension callback can read this report before the sampling callback runs.
    if (device_for(p) != p.dev) announce_extension(c, ch);
}

void poll_remotes() {
    const uint64_t now = time_base();
    // Players coming or going (looked for 20 times a second).
    if (now >= g_next_look) {
        g_next_look = now + kTimerHz / 20;
        for (uint32_t ch = 1; ch < kRemotes; ++ch) {
            const bool there = present(ch);
            if (there && !g_ch[ch].connected && g_ch[ch].connect_cb) connect(ch);
            if (!there && g_ch[ch].connected) disconnect(ch);
        }
    }
    for (uint32_t ch = 0; ch < kRemotes; ++ch) {
        Channel& p = g_ch[ch];
        if (!p.connected) continue;
        if (p.mpls_due && now >= p.mpls_due) {
            // Keep the request pending until delivery. A disconnect queued ahead of it can cancel it.
            p.mpls_due = kMplsCompletionQueued;
            post_interrupt([ch](Cpu& c) {
                Channel& remote = g_ch[ch];
                if (remote.mpls_due != kMplsCompletionQueued) return;
                const uint32_t cb = remote.mpls_cb;
                remote.mpls_cb = 0;
                remote.mpls_due = 0;
                remote.mpls = remote.mpls_to;
                announce_extension(c, ch);
                if (cb) guest_callback(c, cb, ch, kErrNone);
            });
        }
        if (p.next_sample == 0) p.next_sample = now;
        if (now < p.next_sample) continue;
        const uint64_t elapsed = (now - p.next_sample) / kSampleTicks + 1;
        p.next_sample += elapsed * kSampleTicks;
        const uint64_t count = std::min(elapsed, kQueuedSamples - p.pending_samples);
        p.pending_samples += count;
        for (uint64_t i = 0; i < count; ++i) {
            post_interrupt([ch, epoch = p.sample_epoch](Cpu& c) {
                Channel& remote = g_ch[ch];
                if (remote.sample_epoch != epoch) return;
                --remote.pending_samples;
                if (!remote.connected) return;
                make_sample(c, ch);
                if (remote.sampling_cb) guest_callback(c, remote.sampling_cb, ch, 0);
            });
        }
    }
}
uint64_t remotes_deadline() {
    uint64_t t = g_next_look;
    for (const Channel& p : g_ch) {
        if (!p.connected) continue;
        t = std::min(t, p.next_sample);
        if (p.mpls_due) t = std::min(t, p.mpls_due);
    }
    return t;
}

// ---- set-up
void WPADInit(Cpu&) {
    static bool done = false;
    if (done) return;
    done = true;
    const ConsoleSettings& sc = console_settings();
    g_motor_enabled = sc.rumble;
    g_speaker_volume = sc.speaker_volume;
    for (Speaker& s : g_speakers) s.set_volume(g_speaker_volume);
    add_timer_source(poll_remotes, remotes_deadline);
}
void WPADGetStatus(Cpu& c) { c.r[3] = kStateSetup; }
void returns_zero(Cpu& c) { c.r[3] = 0; }
void returns_one(Cpu& c) { c.r[3] = 1; }
void returns_minus_one(Cpu& c) { c.r[3] = kErrNoController; }
void nothing(Cpu&) {}
uint32_t g_simple_sync_cb = 0, g_clear_cb = 0;
void WPADSetSimpleSyncCallback(Cpu& c) {
    const uint32_t was = g_simple_sync_cb;
    g_simple_sync_cb = c.r[3];
    c.r[3] = was;
}
void WPADSetClearDeviceCallback(Cpu& c) {
    const uint32_t was = g_clear_cb;
    g_clear_cb = c.r[3];
    c.r[3] = was;
}
void WPADGetWorkMemorySize(Cpu& c) { c.r[3] = 0x14A78; }  // WUD's, as the 2009 build returns it
void WPADGetRadioSensitivity(Cpu& c) { c.r[3] = here(c.r[3]) ? 100 : 0; }  // (chan): a strong signal
void WPADGetSensorBarPosition(Cpu& c) { c.r[3] = console_settings().sensor_bar_top; }
void WPADGetAddress(Cpu& c) {  // (chan, u8 addr[6]): one made up for each
    static constexpr uint8_t kAddress[6] = {0x00, 0x19, 0x1D, 0x52, 0x10, 0x00};
    for (uint32_t i = 0; i < 6; ++i) rt::poke8(c.r[4] + i, static_cast<uint8_t>(kAddress[i] + (i == 5 ? c.r[3] : 0)));
}

// ---- connection
void WPADSetConnectCallback(Cpu& c) {  // (chan, cb) -> the previous one
    const uint32_t ch = c.r[3] & 3, was = g_ch[ch].connect_cb;
    g_ch[ch].connect_cb = c.r[4];
    c.r[3] = was;
    if (g_ch[ch].connect_cb && present(ch)) connect(ch);
}
void WPADSetExtensionCallback(Cpu& c) {
    const uint32_t ch = c.r[3] & 3, was = g_ch[ch].extension_cb;
    g_ch[ch].extension_cb = c.r[4];
    c.r[3] = was;
}
void WPADSetSamplingCallback(Cpu& c) {
    const uint32_t ch = c.r[3] & 3, was = g_ch[ch].sampling_cb;
    g_ch[ch].sampling_cb = c.r[4];
    c.r[3] = was;
}
void WPADProbe(Cpu& c) {  // (chan, s32* type) -> error
    const bool on = here(c.r[3]);
    if (c.r[4]) rt::poke32(c.r[4], on ? uint32_t{g_ch[c.r[3]].dev} : uint32_t{kDevNotFound});
    c.r[3] = on ? kErrNone : kErrNoController;
}
void WPADDisconnect(Cpu& c) {  // (the player's controller stays: so does the remote)
    // A disconnected remote's motor stops (the game does this before leaving for the Wii Menu):
    // a rumble on at that moment kept the player's controller buzzing.
    if (here(c.r[3])) g_rumble[c.r[3] & 3].store(false, std::memory_order_relaxed);
    c.r[3] = here(c.r[3]) ? kErrNone : kErrNoController;
}
void WPADGetDataFormat(Cpu& c) { c.r[3] = g_ch[c.r[3] & 3].format; }
void WPADSetDataFormat(Cpu& c) {
    g_ch[c.r[3] & 3].format = c.r[4];
    c.r[3] = here(c.r[3]) ? kErrNone : kErrNoController;
}
void WPADGetInfoAsync(Cpu& c) {  // (chan, WPADInfo*, cb) -> error
    const uint32_t ch = c.r[3], info = c.r[4], cb = c.r[5];
    if (!here(ch)) {
        // As WPAD answers any request it can't send: the callback too, with the error. KPAD and the
        // HOME Button Menu wait for it to clear their request (it was never run: a remote gone
        // between asking and the answer left the request pending for good).
        later(cb, ch, kErrNoController);
        c.r[3] = kErrNoController;
        return;
    }
    rt::poke32(info + 0, g_ch[ch].dpd != 0);
    rt::poke32(info + 4, g_ch[ch].speaker);
    rt::poke32(info + 8, g_ch[ch].dev != kDevCore);  // something plugged in
    // The battery: a real remote's as it reports it (the HOME Menu's bars, the low-battery warning);
    // a virtual one's full. It was full for a real remote too, whose batteries then died unwarned.
    int percent = -1;
    {
        std::lock_guard lock(g_input_lock);
        percent = g_remote_input[ch & 3].battery;
    }
    // The remote's status report gives its battery as a byte, 200 when full; WPAD makes the bars of
    // it at 0x55, 0x44, 0x33 and 3 (four bars down to about 42%, none only when it is all but
    // flat). SDL's percent is that byte over 2: taken in quarters, the HOME Button Menu showed two
    // bars at 40% and an empty battery at 9%, and the low-battery warning came early.
    const int raw = percent < 0 ? 200 : std::clamp(percent, 0, 100) * 2;
    const uint8_t level = raw >= 0x55 ? 4 : raw >= 0x44 ? 3 : raw >= 0x33 ? 2 : raw >= 0x03 ? 1 : 0;
    rt::poke32(info + 12, level <= 1);  // low
    rt::poke32(info + 16, level == 0);  // nearly empty
    rt::poke8(info + 20, level);        // 0 to 4
    rt::poke8(info + 21, static_cast<uint8_t>(1u << ch));  // its player's light
    later(cb, ch, kErrNone);
    c.r[3] = kErrNone;
}
void WPADGetAccGravityUnit(Cpu& c) {  // (chan, type, WPADAccGravityUnit*): 1 g on each axis, the remote's or the Nunchuk's
    if (!c.r[5]) return;
    const uint16_t g = c.r[4] == 1 ? m::kNunchukOneG : m::kAccOneG;
    rt::poke16(c.r[5], g), rt::poke16(c.r[5] + 2, g), rt::poke16(c.r[5] + 4, g);
}

// ---- reading: WPADStatus and the larger ones after it, as motion::pack_status lays them out.
void WPADRead(Cpu& c) {
    const uint32_t ch = c.r[3], s = c.r[4];
    if (here(ch)) {
        const Channel& p = g_ch[ch];
        m::StatusInfo info{p.format, p.dev, p.buttons, p.dpd != 0, p.nunchuk, p.mpls == kMplsNunchuk, g_resort};
        info.motion_plus_on = p.mpls != kMplsOff;
        info.dpd = static_cast<uint8_t>(p.dpd);
        m::pack_status(info, p.sample, rt::guest_ptr(s));
    } else {
        m::StatusInfo info;
        info.dev = kDevNotFound, info.present = false;
        static constexpr m::Sample disconnected{};
        m::pack_status(info, disconnected, rt::guest_ptr(s));
    }
}

// ---- rumble
void WPADControlMotor(Cpu& c) {  // (chan, cmd): 1 on, 0 off
    if (here(c.r[3])) g_rumble[c.r[3]].store(g_motor_enabled && c.r[4] == 1, std::memory_order_relaxed);
}
void WPADEnableMotor(Cpu& c) {
    g_motor_enabled = c.r[3] != 0;
    if (!g_motor_enabled)
        for (auto& r : g_rumble) r.store(false, std::memory_order_relaxed);
}
void WPADIsMotorEnabled(Cpu& c) { c.r[3] = g_motor_enabled; }
// One of SC's setters (sc.cpp's replacements, which keep what is set in wii-remote.txt), by name;
// false where this game's SC has none (Wii Sports Resort's WPADSaveConfig has them inlined).
bool sc_set(Cpu& c, const char* name, uint32_t value) {
    for (const rt::Provided& p : sc_replacements()) {
        if (std::strcmp(p.name, name) != 0) continue;
        const uint32_t r3 = c.r[3];
        c.r[3] = value;
        p.fn(c);
        const bool ok = c.r[3] != 0;
        c.r[3] = r3;
        return ok;
    }
    return false;
}
// (cb) -> BOOL: as the SDK's, the speaker's volume and the rumble setting written to the console's
// settings (SCSetWpadSpeakerVolume, SCSetWpadMotorMode), then flushed, the callback told how that
// went. The callback was all it did: what the HOME Button Menu set this way was forgotten.
void WPADSaveConfig(Cpu& c) {
    const uint32_t cb = c.r[3];
    bool kept = sc_set(c, "SCSetWpadSpeakerVolume", g_speaker_volume);
    kept = sc_set(c, "SCSetWpadMotorMode", g_motor_enabled ? 1 : 0) && kept;
    if (!kept) {  // (no SC setters to call: the settings the game reads back, for this run)
        ConsoleSettings now = console_settings();
        now.speaker_volume = g_speaker_volume;
        now.rumble = g_motor_enabled;
        set_console_settings(now);
        // Kept in wii-remote.txt too, as a console keeps them in its SYSCONF (Resort's SC setters are
        // inlined into its WPADSaveConfig: the HOME Button Menu's volume and rumble lasted the run only).
        save_wii_remote_settings();
    }
    later(cb, 0, 0);  // SC_STATUS_OK
    c.r[3] = 1;
}

// ---- the speaker: its sound is decoded and mixed into the PC's (speaker.hpp)
void WPADIsSpeakerEnabled(Cpu& c) { c.r[3] = g_ch[c.r[3] & 3].speaker; }
void WPADControlSpeaker(Cpu& c) {  // (chan, cmd, cb)
    const uint32_t ch = c.r[3];
    if (!here(ch)) {
        later(c.r[5], ch, kErrNoController);  // (WPAD runs the callback with the error)
        c.r[3] = kErrNoController;
        return;
    }
    // WPAD's commands: 0 off, 1 on, 2 mute, 3 unmute, 4 play, 5 (a register write). On, the remote's
    // decoder starts afresh, as the game's encoder does with the first block it sends after.
    switch (c.r[4]) {
        case 0: g_ch[ch].speaker = false, g_speakers[ch].reset(); break;
        case 1: g_ch[ch].speaker = true, g_speakers[ch].reset(); break;
        case 2: g_speakers[ch].set_muted(true); break;
        case 3: g_speakers[ch].set_muted(false); break;
        default: break;
    }
    later(c.r[5], ch, kErrNone);
    c.r[3] = kErrNone;
}
void WPADGetSpeakerVolume(Cpu& c) { c.r[3] = g_speaker_volume; }
void WPADSetSpeakerVolume(Cpu& c) {
    // Kept within the speaker's 0 to 127, as WPAD does (WPADGetSpeakerVolume, and the volume saved
    // to the console's settings, read back more than the remote has).
    g_speaker_volume = static_cast<uint8_t>(std::min<uint32_t>(c.r[3] & 0xFF, 127));
    for (Speaker& s : g_speakers) s.set_volume(g_speaker_volume);
}
void WPADCanSendStreamData(Cpu& c) { c.r[3] = here(c.r[3]); }
void WPADSendStreamData(Cpu& c) {  // (chan, data, length): 20 bytes of 4-bit ADPCM, 40 samples at 6 kHz
    const uint32_t ch = c.r[3], n = c.r[5] & 0xFFFF;
    if (!here(ch)) {
        c.r[3] = kErrNoController;
        return;
    }
    if (n > 64) rt::fatal(&c, "WPADSendStreamData(%u, %08X, %u): more than 64 bytes (a speaker report holds 20)", ch, c.r[4], n);
    if (g_ch[ch].speaker) g_speakers[ch].send(rt::guest_ptr(c.r[4]), n);
    c.r[3] = kErrNone;
}

// ---- the camera
void WPADGetDpdSensitivity(Cpu& c) { c.r[3] = console_settings().ir_sensitivity; }
void WPADSetSensorBarPower(Cpu& c) { c.r[3] = 1; }  // (on) -> it was on
void WPADIsDpdEnabled(Cpu& c) { c.r[3] = g_ch[c.r[3] & 3].dpd != 0; }
void WPADControlDpd(Cpu& c) {  // (chan, cmd, cb)
    const uint32_t ch = c.r[3];
    if (!here(ch)) {
        later(c.r[5], ch, kErrNoController);  // (WPAD runs the callback with the error)
        c.r[3] = kErrNoController;
        return;
    }
    g_ch[ch].dpd = c.r[4];
    later(c.r[5], ch, kErrNone);
    c.r[3] = kErrNone;
}

// ---- Mii data kept in the remote: an empty memory (RFL finds no valid block and goes on without)
void WPADReadFaceData(Cpu& c) {  // (chan, dst, size, src, cb) -> error
    const uint32_t ch = c.r[3];
    if (!here(ch)) {
        later(c.r[7], ch, kErrNoController);  // (WPAD runs the callback with the error)
        c.r[3] = kErrNoController;
        return;
    }
    std::memset(rt::guest_ptr(c.r[4]), 0, c.r[5] & 0xFFFF);
    later(c.r[7], ch, kErrNone);
    c.r[3] = kErrNone;
}

// ---- MotionPlus (Wii Sports Resort): on every remote, off until KPAD turns it on. A change of mode
// takes a few reports, then the extension callback says what the remote is now, then the
// caller's callback. From one on mode to another, it goes off first (as WPAD insists).
void WPADiGetMplsStatus(Cpu& c) {
    const uint32_t ch = c.r[3] & 3;
    c.r[3] = here(ch) && motion_plus_dev(g_ch[ch].dev) ? g_ch[ch].mpls : 0;
}
void WPADiControlMpls(Cpu& c) {  // (chan, mode, cb) -> error
    const uint32_t ch = c.r[3] & 3, mode = c.r[4] & 0xFF, cb = c.r[5];
    Channel& p = g_ch[ch];
    uint32_t result = kErrNone;
    const bool known = mode == kMplsOff || mode == kMplsAlone || mode == kMplsNunchuk || mode == kMplsClassic;
    if (!here(ch)) {
        result = kErrNoController;
    } else if (!p.motion_plus_available && mode != kMplsOff && mode != kMplsCheck) {
        result = kErrInvalid;
    } else if (p.mpls_due) {
        result = kErrBusy;
    } else if (mode == p.mpls || mode == kMplsCheck) {
        result = kErrNone;
    } else if (!known || (p.mpls != kMplsOff && mode != kMplsOff)) {
        result = kErrInvalid;
    } else {
        p.mpls_to = static_cast<uint8_t>(mode);
        p.mpls_cb = cb;
        p.mpls_due = time_base() + kTimerHz / 20;  // 50 ms
        c.r[3] = kErrNone;
        return;
    }
    later(cb, ch, result);
    c.r[3] = result;
}
void WPADiGetMplsCalibration(Cpu& c) {  // (chan, WPADMplsCalibration* fast, * slow): zero, scale for pitch, yaw, roll; degrees
    const auto put = [](uint32_t at, float scale, int degrees) {
        if (!at) return;
        for (uint32_t i = 0; i < 3; ++i) {
            rt::poke32(at + 8 * i, std::bit_cast<uint32_t>(static_cast<float>(m::kGyroZero)));
            rt::poke32(at + 8 * i + 4, std::bit_cast<uint32_t>(scale));
        }
        rt::poke32(at + 24, static_cast<uint32_t>(degrees));
    };
    put(c.r[4], m::kGyroFastScale, m::kGyroFastDegrees);
    put(c.r[5], m::kGyroSlowScale, m::kGyroSlowDegrees);
}

// ---- the tables: by SDK name (sdk.hpp: each game's addresses from sdk_symbols.inc).
constexpr Hle kReplacements[] = {
    {"WPADInit", WPADInit},
    {"WPADStartSimpleSync", returns_zero},
    {"WPADStartFastSimpleSync", returns_zero},
    {"WPADStopSimpleSync", returns_zero},
    {"WPADStartClearDevice", returns_zero},
    {"WPADSetSimpleSyncCallback", WPADSetSimpleSyncCallback},
    {"WPADSetClearDeviceCallback", WPADSetClearDeviceCallback},
    {"WPADRegisterAllocator", nothing},
    {"WPADGetWorkMemorySize", WPADGetWorkMemorySize},
    {"WPADGetStatus", WPADGetStatus},
    {"WPADGetAddress", WPADGetAddress},
    {"WPADGetSensorBarPosition", WPADGetSensorBarPosition},
    {"WPADGetAccGravityUnit", WPADGetAccGravityUnit},
    {"WPADDisconnect", WPADDisconnect},
    {"WPADProbe", WPADProbe},
    {"WPADSetSamplingCallback", WPADSetSamplingCallback},
    {"WPADSetConnectCallback", WPADSetConnectCallback},
    {"WPADSetExtensionCallback", WPADSetExtensionCallback},
    {"WPADGetDataFormat", WPADGetDataFormat},
    {"WPADSetDataFormat", WPADSetDataFormat},
    {"WPADGetInfoAsync", WPADGetInfoAsync},
    {"WPADControlMotor", WPADControlMotor},
    {"WPADEnableMotor", WPADEnableMotor},
    {"WPADIsMotorEnabled", WPADIsMotorEnabled},
    {"WPADSaveConfig", WPADSaveConfig},
    {"WPADRead", WPADRead},
    {"WPADIsSpeakerEnabled", WPADIsSpeakerEnabled},
    {"WPADControlSpeaker", WPADControlSpeaker},
    {"WPADGetSpeakerVolume", WPADGetSpeakerVolume},
    {"WPADSetSpeakerVolume", WPADSetSpeakerVolume},
    {"WPADCanSendStreamData", WPADCanSendStreamData},
    {"WPADSendStreamData", WPADSendStreamData},
    {"WPADGetDpdSensitivity", WPADGetDpdSensitivity},
    {"WPADSetSensorBarPower", WPADSetSensorBarPower},
    {"WPADIsDpdEnabled", WPADIsDpdEnabled},
    {"WPADControlDpd", WPADControlDpd},
    {"WPADReadFaceData", WPADReadFaceData},
    {"WPADGetRadioSensitivity", WPADGetRadioSensitivity},
    {"WPADSetAutoSleepTime", nothing},
    {"WPADiGetMplsStatus", WPADiGetMplsStatus},
    {"WPADiControlMpls", WPADiControlMpls},
    {"WPADiGetMplsCalibration", WPADiGetMplsCalibration},
    {"WPADSetCallbackByKPAD", nothing},
    {"WPADControlBLC", returns_minus_one},
    {"WPAD_WUDSettingBranch", returns_one},  // Wii Sports Resort's: a one-instruction branch into WUD
};

std::span<const rt::Provided> provided() {
    static const auto list = resolve(kReplacements);
    return list;
}

}  // namespace

std::span<const rt::Provided> wpad_replacements() {
    g_resort = game().sdk == Sdk::rvl_2009;
    return provided();
}

}  // namespace rp
