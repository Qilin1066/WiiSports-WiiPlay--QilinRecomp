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
#include "input.hpp"
#include "motion.hpp"
#include "os.hpp"
#include "sc.hpp"
#include "sdk.hpp"
#include "speaker.hpp"

namespace wiiplay {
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
constexpr uint8_t kMplsDataValid = 0x80, kMplsExtensionValid = 0x40, kMplsYawSlow = 0x08, kMplsPitchSlow = 0x04,
                  kMplsRollSlow = 0x02, kMplsExtensionConnected = 0x01;
constexpr uint64_t kSampleTicks = kTimerHz / 200;  // the remote reports at 200 Hz
// KPAD's aiming height: the pointer's middle sits this far up the camera's picture (bar below the screen) or down (above).
double sensor_height() { return console_settings().sensor_bar_top ? -0.2 : 0.2; }

struct Channel {
    uint32_t connect_cb = 0, extension_cb = 0, sampling_cb = 0;
    bool connected = false;      // once its connect callback has run
    uint32_t format = 0;
    uint32_t dpd = 0;            // the camera's mode: 0 off, 1 basic, 3 standard, 5 extended
    bool speaker = false;
    uint8_t dev = kDevCore;
    bool nunchuk = false;        // a Nunchuk, as last reported
    uint8_t mpls = kMplsOff;     // MotionPlus's mode (Wii Sports Resort)
    uint8_t mpls_to = kMplsOff;  // WPADiControlMpls under way: to what, when it's done, its callback
    uint64_t mpls_due = 0;
    uint32_t mpls_cb = 0;
    uint64_t next_sample = 0;
    m::Body remote, nunchuk_body;
    uint32_t seen_strike[2] = {0, 0};
    double held[2] = {0, 0};
    RealSample last_real{{0, 0, 1}, {}};
    m::Sample sample;
    uint16_t buttons = 0;  // with the sample
};
Channel g_ch[kRemotes];
bool g_motor_enabled = true;      // (WPADInit: the console's setting)
uint8_t g_speaker_volume = 0x58;  // (WPADInit: the console's setting)
uint64_t g_next_look = 0;  // when to look again for players coming or going
bool g_resort = false;     // the 2009 SDK, and a MotionPlus on every remote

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
        case kMplsNunchuk: return kDevMotionPlusNunchuk;
        case kMplsClassic: return kDevMotionPlusClassic;
        default: return c.nunchuk ? kDevNunchuk : kDevCore;
    }
}

// An extension coming or going: "initializing", then what it is, as WPAD reports a new one.
void announce_extension(Cpu& c, uint32_t ch) {
    Channel& p = g_ch[ch];
    p.dev = device_for(p);
    if (p.extension_cb) {
        guest_callback(c, p.extension_cb, ch, kDevInitializing);
        guest_callback(c, p.extension_cb, ch, p.dev);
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
    post_interrupt([ch](Cpu& c) {
        Channel& p = g_ch[ch];
        if (!p.connected) {
            p.next_sample = 0;
            std::lock_guard lock(g_input_lock);
            p.nunchuk = g_remote_input[ch].nunchuk;
        }
        p.connected = true;
        p.dev = device_for(p);
        if (p.connect_cb) guest_callback(c, p.connect_cb, ch, kErrNone);
        if (p.extension_cb) guest_callback(c, p.extension_cb, ch, p.dev);
    });
}
void disconnect(uint32_t ch) {
    post_interrupt([ch](Cpu& c) {
        Channel& p = g_ch[ch];
        if (!p.connected) return;
        p.connected = false;
        p.dpd = 0, p.speaker = false, p.mpls = kMplsOff, p.mpls_cb = 0, p.mpls_due = 0;
        g_rumble[ch].store(false, std::memory_order_relaxed);
        if (p.connect_cb) guest_callback(c, p.connect_cb, ch, kErrNoController);
    });
}

// One report's data, from the player's input and the motion under way.
void make_sample(Cpu& c, uint32_t ch) {
    Channel& p = g_ch[ch];
    RemoteInput in;
    {
        std::lock_guard lock(g_input_lock);
        in = g_remote_input[ch];
        auto& q = g_real_samples[ch];
        if (!q.empty()) {
            p.last_real = q.front();
            q.pop_front();
        }
        while (q.size() > 8) q.pop_front();  // (more than 40 ms behind: catch up)
    }
    if (in.nunchuk != p.nunchuk) {
        p.nunchuk = in.nunchuk;
        if (!motion_plus_dev(p.dev)) announce_extension(c, ch);
    }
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
    const m::Pose target = in.sideways ? m::sideways(in.twist) : m::aim(in.point_x, -in.point_y, in.twist, sensor_height());
    m::Body::Real real;
    if (in.real) real = {true, p.last_real.force_g, p.last_real.rate};
    const m::Pose& pose = p.remote.step(target, real);
    m::Sample& s = p.sample;
    m::accelerometer_body(p.remote.force_g(), m::kAccOneG, s.acc);
    s.dots = in.pointer_on ? m::camera(pose) : std::array<m::Dot, 4>{};
    m::gyroscope(p.remote.rate(), s.gyro, s.gyro_slow);
    // The Nunchuk: held level in the other hand, pointing ahead.
    m::Pose nunchuk_rest;
    nunchuk_rest.pos = {-0.25, -1.9, -0.2};
    p.nunchuk_body.step(nunchuk_rest, {});
    m::accelerometer_body(p.nunchuk_body.force_g(), m::kNunchukOneG, s.nunchuk_acc);
    s.stick[0] = static_cast<int8_t>(std::lround(std::clamp(in.stick_x, -1.0f, 1.0f) * 82));
    s.stick[1] = static_cast<int8_t>(std::lround(std::clamp(in.stick_y, -1.0f, 1.0f) * 82));
    p.buttons = static_cast<uint16_t>(in.buttons | (in.c ? kButtonC : 0) | (in.z ? kButtonZ : 0));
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
        if (p.mpls_due && now >= p.mpls_due) {  // MotionPlus's change of mode, done
            p.mpls_due = 0;
            const uint32_t cb = p.mpls_cb;
            const uint8_t to = p.mpls_to;
            p.mpls_cb = 0;
            post_interrupt([ch, cb, to](Cpu& c) {
                g_ch[ch].mpls = to;
                announce_extension(c, ch);
                if (cb) guest_callback(c, cb, ch, kErrNone);
            });
        }
        if (p.next_sample == 0) p.next_sample = now;
        while (now >= p.next_sample) {
            p.next_sample += kSampleTicks;
            post_interrupt([ch](Cpu& c) {
                if (!g_ch[ch].connected) return;
                make_sample(c, ch);
                if (g_ch[ch].sampling_cb) guest_callback(c, g_ch[ch].sampling_cb, ch, 0);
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
    if (c.r[4]) rt::poke32(c.r[4], on ? g_ch[c.r[3]].dev : kDevNotFound);
    c.r[3] = on ? kErrNone : kErrNoController;
}
void WPADDisconnect(Cpu& c) { c.r[3] = here(c.r[3]) ? kErrNone : kErrNoController; }  // (the player's controller stays: so does the remote)
void WPADGetDataFormat(Cpu& c) { c.r[3] = g_ch[c.r[3] & 3].format; }
void WPADSetDataFormat(Cpu& c) {
    g_ch[c.r[3] & 3].format = c.r[4];
    c.r[3] = here(c.r[3]) ? kErrNone : kErrNoController;
}
void WPADGetInfoAsync(Cpu& c) {  // (chan, WPADInfo*, cb) -> error
    const uint32_t ch = c.r[3], info = c.r[4], cb = c.r[5];
    if (!here(ch)) {
        c.r[3] = kErrNoController;
        return;
    }
    rt::poke32(info + 0, g_ch[ch].dpd != 0);
    rt::poke32(info + 4, g_ch[ch].speaker);
    rt::poke32(info + 8, g_ch[ch].dev != kDevCore);  // something plugged in
    rt::poke32(info + 12, 0);  // battery not low
    rt::poke32(info + 16, 0);
    rt::poke8(info + 20, 4);   // battery: full
    rt::poke8(info + 21, static_cast<uint8_t>(1u << ch));  // its player's light
    later(cb, ch, kErrNone);
    c.r[3] = kErrNone;
}
void WPADGetAccGravityUnit(Cpu& c) {  // (chan, type, WPADAccGravityUnit*): 1 g on each axis, the remote's or the Nunchuk's
    if (!c.r[5]) return;
    const uint16_t g = c.r[4] == 1 ? m::kNunchukOneG : m::kAccOneG;
    rt::poke16(c.r[5], g), rt::poke16(c.r[5] + 2, g), rt::poke16(c.r[5] + 4, g);
}

// ---- reading. A WPADStatus: buttons (+0), acceleration X, Y, Z (+2), four camera objects of 8
// bytes (+8: x, y, size, trace id), the device type (+0x28) and an error (+0x29); after it, by
// the data format: the Nunchuk's (+0x2A: acceleration, +0x30: stick), and MotionPlus's (+0x36:
// status, +0x38: pitch, yaw, roll).
enum class Layout { core, nunchuk, classic, extended, motion_plus };
Layout layout_of(uint32_t format) {
    if (format <= 2) return Layout::core;
    if (format <= 5) return Layout::nunchuk;
    if (format <= 8) return Layout::classic;
    if (format == 9) return Layout::extended;
    if (g_resort && format == 16) return Layout::motion_plus;
    return Layout::core;
}
uint32_t size_of(Layout l) {
    switch (l) {
        case Layout::core: return 0x2A;
        case Layout::nunchuk: return 0x32;
        case Layout::classic: return 0x36;
        case Layout::extended: return 0x5A;
        case Layout::motion_plus: return 0x3E;
    }
    return 0x2A;
}
void write_dots(uint32_t at, const m::Sample& s) {
    for (uint32_t i = 0; i < 4; ++i) {
        const m::Dot& d = s.dots[i];
        if (!d.size) continue;
        rt::poke16(at + 8 * i, d.x);
        rt::poke16(at + 8 * i + 2, d.y);
        rt::poke16(at + 8 * i + 4, d.size);
        rt::poke8(at + 8 * i + 6, static_cast<uint8_t>(i));
    }
}
void write_nunchuk(uint32_t at, const m::Sample& s) {
    for (uint32_t i = 0; i < 3; ++i) rt::poke16(at + 2 * i, static_cast<uint16_t>(s.nunchuk_acc[i]));
    rt::poke8(at + 6, static_cast<uint8_t>(s.stick[0]));
    rt::poke8(at + 7, static_cast<uint8_t>(s.stick[1]));
}
void WPADRead(Cpu& c) {
    const uint32_t ch = c.r[3], s = c.r[4];
    const Layout l = here(ch) ? layout_of(g_ch[ch].format) : Layout::core;
    std::memset(rt::guest_ptr(s), 0, size_of(l));
    if (!here(ch)) {
        rt::poke8(s + 0x28, kDevNotFound);
        rt::poke8(s + 0x29, 0xFF);  // WPAD_ERR_NO_CONTROLLER
        return;
    }
    const Channel& p = g_ch[ch];
    const m::Sample& d = p.sample;
    const uint32_t format = p.format;
    const bool whole = format == 9 || format == 16;  // (every part)
    const bool acc = whole || format % 3 != 0, dpd = (whole || format % 3 == 2) && p.dpd;
    const bool nunchuk_data = p.nunchuk && (l == Layout::nunchuk || (l == Layout::motion_plus && p.mpls == kMplsNunchuk));
    rt::poke16(s, nunchuk_data ? p.buttons : static_cast<uint16_t>(p.buttons & ~(kButtonC | kButtonZ)));
    if (acc)
        for (uint32_t i = 0; i < 3; ++i) rt::poke16(s + 2 + 2 * i, static_cast<uint16_t>(d.acc[i]));
    if (dpd) write_dots(s + 8, d);
    rt::poke8(s + 0x28, p.dev);
    if (nunchuk_data) write_nunchuk(s + 0x2A, d);
    if (l == Layout::motion_plus) {
        uint8_t stat = kMplsDataValid;
        if (d.gyro_slow[0]) stat |= kMplsPitchSlow;
        if (d.gyro_slow[1]) stat |= kMplsYawSlow;
        if (d.gyro_slow[2]) stat |= kMplsRollSlow;
        if (p.nunchuk) stat |= kMplsExtensionConnected;
        if (nunchuk_data) stat |= kMplsExtensionValid;
        rt::poke8(s + 0x36, stat);
        for (uint32_t i = 0; i < 3; ++i) rt::poke16(s + 0x38 + 2 * i, d.gyro[i]);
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
void WPADSaveConfig(Cpu& c) {  // (cb) -> BOOL
    later(c.r[3], 0, 0);
    c.r[3] = 1;
}

// ---- the speaker: its sound is decoded and mixed into the PC's (speaker.hpp)
void WPADIsSpeakerEnabled(Cpu& c) { c.r[3] = g_ch[c.r[3] & 3].speaker; }
void WPADControlSpeaker(Cpu& c) {  // (chan, cmd, cb)
    const uint32_t ch = c.r[3];
    if (!here(ch)) {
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
    g_speaker_volume = static_cast<uint8_t>(c.r[3]);
    for (Speaker& s : g_speakers) s.set_volume(g_speaker_volume);
}
void WPADCanSendStreamData(Cpu& c) { c.r[3] = here(c.r[3]); }
void WPADSendStreamData(Cpu& c) {  // (chan, data, length): 20 bytes of 4-bit ADPCM, 40 samples at 6 kHz
    const uint32_t ch = c.r[3], n = c.r[5] & 0xFFFF;
    if (!here(ch)) {
        c.r[3] = kErrNoController;
        return;
    }
    if (n > 64) rt::fatal(&c, "WPADSendStreamData(%u, %08X, %u): more than a report holds", ch, c.r[4], n);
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
};

// Wii Sports Resort's, found by reading its code (each WPAD function the rest of the program
// calls, by what it does and whom it calls), where sdk_symbols.inc has no address for it yet;
// and functions of its WPAD with no SDK name: the Balance Board library's weak stand-ins linked
// into it (WBC itself is not in the game) and a one-instruction branch into WUD.
struct Found {
    uint32_t address;
    const char* name;
    rt::Replacement fn;
};
constexpr Found kResortFound[] = {
    {0x8001CD60u, "WPAD: WBC stand-in (0)", returns_zero},
    {0x8001CD70u, "WPAD: WBC stand-in (0)", returns_zero},
    {0x8001CD80u, "WPAD: WBC stand-in (0)", returns_zero},
    {0x8001CD90u, "WPAD: WBC stand-in (-1)", returns_minus_one},
    {0x8001CDA0u, "WPAD: WBC stand-in (-1)", returns_minus_one},
    {0x8001CDB0u, "WPAD: WBC stand-in (-1)", returns_minus_one},
    {0x8001F280u, "WPADInit", WPADInit},
    {0x8001F2F0u, "WPADStartFastSimpleSync", returns_zero},
    {0x8001F300u, "WPADStopSimpleSync", returns_zero},
    {0x8001F310u, "WPADStartClearDevice", returns_zero},
    {0x8001F320u, "WPADSetSimpleSyncCallback", WPADSetSimpleSyncCallback},
    {0x8001F330u, "WPADSetClearDeviceCallback", WPADSetClearDeviceCallback},
    {0x8001F340u, "WPADRegisterAllocator", nothing},
    {0x8001F350u, "WPADGetWorkMemorySize", WPADGetWorkMemorySize},
    {0x8001F360u, "WPADGetStatus", WPADGetStatus},
    {0x8001F370u, "WPADGetRadioSensitivity", WPADGetRadioSensitivity},
    {0x8001F3C0u, "WPADGetSensorBarPosition", WPADGetSensorBarPosition},
    {0x80020460u, "WPADGetAccGravityUnit", WPADGetAccGravityUnit},
    {0x80020570u, "WPADDisconnect", WPADDisconnect},
    {0x80020630u, "WPADSetAutoSleepTime", nothing},
    {0x80020670u, "WPADProbe", WPADProbe},
    {0x80020700u, "WPADSetSamplingCallback", WPADSetSamplingCallback},
    {0x80020790u, "WPADSetConnectCallback", WPADSetConnectCallback},
    {0x80020820u, "WPADSetExtensionCallback", WPADSetExtensionCallback},
    {0x80020880u, "WPADGetDataFormat", WPADGetDataFormat},
    {0x800208D0u, "WPADSetDataFormat", WPADSetDataFormat},
    {0x80020A00u, "WPADGetInfoAsync", WPADGetInfoAsync},
    {0x80020C20u, "WPADControlMotor", WPADControlMotor},
    {0x80020CF0u, "WPADEnableMotor", WPADEnableMotor},
    {0x80020D30u, "WPADIsMotorEnabled", WPADIsMotorEnabled},
    {0x80020F60u, "WPADSaveConfig", WPADSaveConfig},
    {0x80021010u, "WPADRead", WPADRead},
    {0x80021430u, "WPADIsSpeakerEnabled", WPADIsSpeakerEnabled},
    {0x80021480u, "WPADControlSpeaker", WPADControlSpeaker},
    {0x80022A80u, "WPADGetSpeakerVolume", WPADGetSpeakerVolume},
    {0x80022AC0u, "WPADSetSpeakerVolume", WPADSetSpeakerVolume},
    {0x80022C50u, "WPADCanSendStreamData", WPADCanSendStreamData},
    {0x80022CE0u, "WPADSendStreamData", WPADSendStreamData},
    {0x80022EF0u, "WPADGetDpdSensitivity", WPADGetDpdSensitivity},
    {0x80022F30u, "WPADSetSensorBarPower", WPADSetSensorBarPower},
    {0x80022F90u, "WPADIsDpdEnabled", WPADIsDpdEnabled},
    {0x80023020u, "WPADControlDpd", WPADControlDpd},
    {0x800240A0u, "WPADControlBLC", returns_minus_one},
    {0x800242D0u, "WPAD: a WUD setting (one-instruction branch)", returns_one},
    {0x800242E0u, "WPADiGetMplsStatus", WPADiGetMplsStatus},
    {0x800254C0u, "WPADiControlMpls", WPADiControlMpls},
    {0x80025830u, "WPADiGetMplsCalibration", WPADiGetMplsCalibration},
    {0x800261A0u, "WPADSetCallbackByKPAD", nothing},
};

std::span<const rt::Provided> provided() {
    static std::vector<rt::Provided> out;
    if (!out.empty()) return out;
    for (const rt::Provided& p : resolve(kReplacements)) out.push_back(p);
    if (game().sdk == Sdk::rvl_2009) {
        for (const Found& f : kResortFound) {
            const uint32_t listed = sdk_address(f.name);
            if (listed && listed != f.address)
                rt::fatal(nullptr, "%s: sdk_symbols.inc says %08X, its code says %08X", f.name, listed, f.address);
            if (!listed) out.push_back({f.address, f.name, f.fn});
        }
    }
    return out;
}

}  // namespace

std::span<const rt::Provided> wpad_replacements() {
    g_resort = game().sdk == Sdk::rvl_2009;
    return provided();
}

}  // namespace wiiplay
