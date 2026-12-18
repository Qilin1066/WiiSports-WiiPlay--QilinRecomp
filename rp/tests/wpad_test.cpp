// MotionPlus extension changes and sustained virtual gyro through WPAD's public entry points.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "boot.hpp"
#include "controls.hpp"
#include "input.hpp"
#include "os.hpp"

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
    check(rt::peek32(kStatus) == 5 && extensions == std::vector<uint32_t>{255, 5},
          "unplugging the Nunchuk updates the probe and extension callbacks while MotionPlus is active");
    extensions.clear();
    rp::g_remote_input[0].nunchuk = true;
    sample(c);
    call(c, "WPADProbe", kStatus);
    check(rt::peek32(kStatus) == 6 && extensions == std::vector<uint32_t>{255, 6},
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
    // WPADGetInfo's battery: a real remote's as it reports it, a remote that tells none full.
    constexpr uint32_t kInfo = kStatus + 0x200;
    rp::g_remote_input[0].battery = 20;
    call(c, "WPADGetInfoAsync", kInfo);
    check(c.r[3] == 0 && (rt::peek16(kInfo + 20) >> 8) == 1 && rt::peek32(kInfo + 12) == 1 && rt::peek32(kInfo + 16) == 0,
          "a real remote at 20% reads one bar, low");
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
    return failures ? 1 : 0;
}
