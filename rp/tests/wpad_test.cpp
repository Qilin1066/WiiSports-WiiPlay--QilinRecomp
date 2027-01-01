// MotionPlus extension changes and sustained virtual gyro through WPAD's public entry points.
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "boot.hpp"
#include "controls.hpp"
#include "hud.hpp"
#include "input.hpp"
#include "motion.hpp"
#include "os.hpp"
#include "sc.hpp"

namespace rt = qilin::rt;

namespace qilin::gen {
extern const rt::FunctionEntry kFunctions[] = {{0, nullptr}};
extern const unsigned kFunctionCount = 0;
extern const rt::ReplacedEntry kReplaced[] = {{0, nullptr, false}};
extern const unsigned kReplacedCount = 0;
}

namespace {
constexpr uint32_t kCallback = 0x80010000, kStatus = 0x80020000;
std::vector<uint32_t> extensions;
int failures = 0;
void extension(rt::Cpu& c) { extensions.push_back(c.r[4]); }
void check(bool ok, const char* what) {
    if (!ok) ++failures;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}
void call(rt::Cpu& c, const char* name, uint32_t arg = 0, uint32_t extra = 0) {
    c.r[3] = 0;
    c.r[4] = arg;
    c.r[5] = extra;
    for (const auto& p : rp::wpad_replacements()) {
        if (std::strcmp(p.name, name) == 0) {
            p.fn(c);
            return;
        }
    }
    rt::fatal(&c, "missing WPAD entry %s", name);
}
void sample(rt::Cpu& c, int milliseconds = 8) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    rp::deliver_interrupts_idle(c);
}
}

int main() {
    {
        rp::LetGo l;
        check(!l.look(true, 5), "nothing to let go: the game has all");
        l.ask();
        const bool held = l.look(true, 100) && l.look(true, 900), last = l.look(false, 950);
        check(held && last && !l.look(true, 960), "the press that closed the menu isn't the game's");
        l.ask();
        check(l.look(true, 1000) && l.look(true, 2400) && l.look(true, 2500) && !l.look(true, 2510), "a button that never rests is played with after a moment");
        l.ask(), (void)l.look(true, 3000), l.ask();
        check(l.look(true, 9000) && l.waiting(), "the moment begins when the menu has closed");
        rp::Press key;
        const bool first = key.look(true), held_on = key.look(true) || key.look(false);
        check(first && !held_on && key.look(true) && !key.look(true), "a key counts once a press, and again at the next one");
        rp::Motor m;
        check(!m.take(), "a motor at rest");
        m.store(true), m.store(false);
        const bool felt = m.take();
        check(felt && !m.take(), "a knock between two looks is given on, once");
        m.store(true);
        const bool on = m.take() && m.take() && m.load();
        m.store(false);
        check(on && !m.take(), "a long rumble lasts as long as the game's");
    }
    const rt::FunctionEntry functions[] = {{kCallback, extension}};
    rt::init({functions, {}});
    rt::Cpu c = rt::new_cpu();
    c.r[1] = 0x817F0000;
    rp::g_remote_input[0].present = true;
    rp::g_remote_input[0].nunchuk = true;
    call(c, "WPADInit");
    call(c, "WPADSetExtensionCallback", kCallback);
    rt::g_poll_due.store(false);
    call(c, "WPADSetConnectCallback", kCallback);
    // The connect is taken at the game's next chance, not left for the poll clock's next tick (Wii Sports
    // went on meanwhile into code that set the handler up but not yet what it reads: a crash at start).
    check(rt::g_poll_due.load(), "the remote's connect asks for the game's next safe point");
    rp::deliver_interrupts_idle(c);
    call(c, "WPADiControlMpls", 5);
    sample(c, 60);
    call(c, "WPADProbe", kStatus);
    check(rt::peek32(kStatus) == 6, "MotionPlus passes the Nunchuk through");

    extensions.clear();
    rp::g_remote_input[0].nunchuk = false;
    sample(c);
    call(c, "WPADProbe", kStatus);
    check(rt::peek32(kStatus) == 5 && extensions == std::vector<uint32_t>{5},
          "unplugging the Nunchuk from an active MotionPlus reports MotionPlus alone, with no new extension");
    extensions.clear();
    rp::g_remote_input[0].nunchuk = true;
    sample(c);
    call(c, "WPADProbe", kStatus);
    check(rt::peek32(kStatus) == 6 && extensions == std::vector<uint32_t>{6},
          "plugging the Nunchuk back in restores passthrough without reconnecting the remote");

    call(c, "WPADSetDataFormat", 16);
    rp::g_remote_input[0].turn = {0, 0, -rp::motion::kPi};
    for (int i = 0; i < 100; ++i) sample(c);
    call(c, "WPADRead", kStatus);
    check(rt::peek16(kStatus + 0x3A) > rp::motion::kGyroZero + 3000,
          "a held stick keeps producing gyro yaw after the remote turns beyond the screen");
    rp::g_remote_input[0].turn = {};
    for (int i = 0; i < 20; ++i) sample(c);
    call(c, "WPADRead", kStatus);
    check(rt::peek16(kStatus + 0x3A) == rp::motion::kGyroZero, "releasing the stick stops the gyro");
    // Held upright (Archery's bow), the stick turns it about the room's up: about its own nose, MotionPlus's
    // roll, not its yaw (taken about its own axes, it leant the bow over).
    rp::g_remote_input[0].upright = true;
    for (int i = 0; i < 40; ++i) sample(c);
    rp::g_remote_input[0].turn = {0, 0, -rp::motion::kPi};
    for (int i = 0; i < 20; ++i) sample(c);
    call(c, "WPADRead", kStatus);
    const int roll = int(rt::peek16(kStatus + 0x3C)) - rp::motion::kGyroZero, yaw = int(rt::peek16(kStatus + 0x3A)) - rp::motion::kGyroZero;
    check(std::abs(roll) > 3000 && std::abs(yaw) < 300, "held upright, the stick across turns it about its nose (MotionPlus's roll)");
    rp::g_remote_input[0].turn = {};
    rp::g_remote_input[0].upright = false;
    ++rp::g_remote_input[0].recentre_seq;
    for (int i = 0; i < 40; ++i) sample(c);
    // A motion controller whose readings stop (the window unfocused, the menu, a stalled stream): its last
    // turning isn't repeated for ever, MotionPlus reads it still.
    rp::g_remote_input[0].real = true;
    {
        std::lock_guard lock(rp::g_input_lock);
        for (int i = 0; i < 9; ++i) rp::g_real_samples[0].push_back({{0, 0, 1}, {0, 0, -2}});
    }
    sample(c);
    call(c, "WPADRead", kStatus);
    const bool turning = rt::peek16(kStatus + 0x3A) > rp::motion::kGyroZero + 1000;
    for (int i = 0; i < 4; ++i) sample(c, 30);
    call(c, "WPADRead", kStatus);
    check(turning && rt::peek16(kStatus + 0x3A) == rp::motion::kGyroZero,
          "a motion controller's last turning stops once its readings stop coming");
    rp::g_remote_input[0].real = false;
    for (int i = 0; i < 4; ++i) sample(c);
    rp::g_remote_input[0].native = true;
    rp::g_remote_input[0].motion_plus = true;
    rp::g_remote_input[0].dots[0] = {308, 598, 1};
    rp::g_remote_input[0].nunchuk_force = {0.5, 0, 1};
    call(c, "WPADControlDpd", 3);
    sample(c);
    call(c, "WPADRead", kStatus);
    check(rt::peek16(kStatus + 8) == 308 && rt::peek16(kStatus + 10) == 598 && rt::peek16(kStatus + 12) == 1,
          "a physical IR dot reaches the guest without virtual pointer movement");
    check(int16_t(rt::peek16(kStatus + 0x2A)) == -100, "the physical Nunchuk's acceleration reaches the guest");
    // A picture shown half as wide again: the game's own pointer is where the player points on it, half as far
    // out again from the middle, for a virtual remote (the mouse, a pad) and for a real one's own dots.
    {
        auto& in = rp::g_remote_input[0];
        const auto before = in;
        in.dots = {}, in.point_x = 0.3f, in.point_y = 0.2f, in.turn = {}, ++in.recentre_seq;
        const auto pointer = [&](double& x, double& y) {
            for (int i = 0; i < 40; ++i) sample(c);
            call(c, "WPADRead", kStatus);
            std::array<rp::motion::Dot, 4> dots{};
            for (uint32_t i = 0; i < 4; ++i)
                if (rt::peek16(kStatus + 8 + 8 * i + 4)) dots[i] = {rt::peek16(kStatus + 8 + 8 * i), rt::peek16(kStatus + 8 + 8 * i + 2), 1};
            x = y = 9;
            rp::motion::dots_pointer(dots, rp::kpad_sensor_height(0), x, y);
            std::printf("  the game's pointer: %.3f %.3f\n", x, y);
        };
        const auto is = [](double x, double y, double want) { return std::fabs(x - want) < 0.02 && std::fabs(y + 0.2) < 0.02; };
        double x = 0, y = 0;
        in.native = false, pointer(x, y);
        check(is(x, y, 0.3), "the game's pointer is where the player points");
        rp::hud::set_shown(1.5f), pointer(x, y);
        check(is(x, y, 0.45), "... on a wider picture too");
        in.native = true, in.dots = rp::motion::camera(rp::motion::aim(0.3, -0.2, 0, rp::kpad_sensor_height(0))), pointer(x, y);
        check(is(x, y, 0.45), "... and with a real remote");
        float ax = 9, ay = 9;
        const auto hand = [&] { return rp::hud::aim_of(0, ax, ay) && std::fabs(ax - x) < 0.01 && std::fabs(ay + y) < 0.01; };
        check(hand(), "the hand is looked for there");
        rp::hud::set_shown(1.0f), pointer(x, y);
        check(is(x, y, 0.3), "a real remote at the console's own shape: as its camera sees it");
        const auto hand_x = [&] { return rp::hud::aim_of(0, ax, ay) ? ax : 0.0f; };
        // A pad's stick turns the remote itself: the hand is looked for where that points.
        in.native = false, in.point_x = in.point_y = 0, ++in.recentre_seq, pointer(x, y);
        check(hand() && std::fabs(ax) < 0.02, "a pad's pointer in the middle");
        // (It turns by the clock: held until the hand has moved, not for a number of samples, which on a slow
        // computer are long enough to turn it off the screen.)
        in.turn = {0, 0, -0.1};
        for (int i = 0; i < 2000 && hand_x() < 0.15f; ++i) sample(c);
        in.turn = {}, pointer(x, y);
        check(hand() && ax > 0.1f, "... and turned by its stick");
        call(c, "WPADControlDpd", 0), sample(c);
        check(!rp::hud::aim_of(0, ax, ay), "a game that turned the camera off has no hand to look for");
        call(c, "WPADControlDpd", 3), sample(c);
        in = before;
    }
    // WPADGetInfo's battery: a real remote's as it reports it, a remote that tells none full.
    constexpr uint32_t kInfo = kStatus + 0x200;
    rp::g_remote_input[0].battery = 20;
    call(c, "WPADGetInfoAsync", kInfo);
    check(c.r[3] == 0 && (rt::peek16(kInfo + 20) >> 8) == 1 && rt::peek32(kInfo + 12) == 1 && rt::peek32(kInfo + 16) == 0,
          "a real remote at 20% reads one bar, low");
    rp::g_remote_input[0].battery = 50;
    call(c, "WPADGetInfoAsync", kInfo);
    check((rt::peek16(kInfo + 20) >> 8) == 4 && rt::peek32(kInfo + 12) == 0, "at 50% (a status byte of 100) WPAD still shows four bars");
    rp::g_remote_input[0].battery = 30;
    call(c, "WPADGetInfoAsync", kInfo);
    check((rt::peek16(kInfo + 20) >> 8) == 2, "at 30% (60 of 200) two bars, as WPAD's 0x33 to 0x43");
    rp::g_remote_input[0].battery = -1;
    call(c, "WPADGetInfoAsync", kInfo);
    check((rt::peek16(kInfo + 20) >> 8) == 4 && rt::peek32(kInfo + 12) == 0, "a remote that tells no battery reads full");
    rp::g_remote_input[0].motion_plus = false;
    sample(c);
    call(c, "WPADiControlMpls", 4);
    check(c.r[3] == 0xFFFFFFFCu, "a physical remote without MotionPlus reports that hardware limitation");
    rp::Controls controls;
    controls.release_all(nullptr);
    sample(c);
    call(c, "WPADiControlMpls", 4);
    check(c.r[3] == 0xFFFFFFFCu, "releasing controls for F1 preserves the physical remote's capabilities");

    // Without MotionPlus the Nunchuk is the extension; taken out, the remote is bare at once (no
    // "initializing" first, as WPAD reports an extension that has gone).
    call(c, "WPADProbe", kStatus);
    check(rt::peek32(kStatus) == 1, "with MotionPlus gone, the Nunchuk is the extension");
    extensions.clear();
    rp::g_remote_input[0].nunchuk = false;
    sample(c);
    call(c, "WPADProbe", kStatus);
    check(rt::peek32(kStatus) == 0 && extensions == std::vector<uint32_t>{0}, "a Nunchuk taken out reports the bare remote alone");
    extensions.clear();
    rp::g_remote_input[0].nunchuk = true;
    sample(c);
    check(extensions == std::vector<uint32_t>{255, 1}, "one plugged in is initializing first, then a Nunchuk");

    // A request to a remote that isn't there: the error, to the callback as well (WPAD's way).
    extensions.clear();
    c.r[3] = 3, c.r[4] = 3, c.r[5] = kCallback;
    for (const char* name : {"WPADControlDpd", "WPADControlSpeaker"}) {
        for (const auto& p : rp::wpad_replacements())
            if (std::strcmp(p.name, name) == 0) {
                c.r[3] = 3, c.r[4] = 1, c.r[5] = kCallback;
                p.fn(c);
            }
    }
    rp::deliver_interrupts_idle(c);
    check(extensions == std::vector<uint32_t>{0xFFFFFFFFu, 0xFFFFFFFFu}, "no remote: the DPD and speaker callbacks are told so");

    // The speaker's volume within the remote's range, and kept with the rumble setting by WPADSaveConfig.
    call(c, "WPADSetSpeakerVolume", 0);
    c.r[3] = 200;
    for (const auto& p : rp::wpad_replacements())
        if (std::strcmp(p.name, "WPADSetSpeakerVolume") == 0) p.fn(c);
    call(c, "WPADGetSpeakerVolume");
    check(c.r[3] == 127, "a speaker volume over 127 is kept at 127");
    c.r[3] = 0;
    for (const auto& p : rp::wpad_replacements())
        if (std::strcmp(p.name, "WPADEnableMotor") == 0) p.fn(c);
    c.r[3] = 0;
    for (const auto& p : rp::wpad_replacements())
        if (std::strcmp(p.name, "WPADSaveConfig") == 0) p.fn(c);
    check(c.r[3] == 1 && rp::console_settings().speaker_volume == 127 && !rp::console_settings().rumble,
          "WPADSaveConfig keeps the volume and the rumble setting in the console's settings");
    return failures ? 1 : 0;
}
