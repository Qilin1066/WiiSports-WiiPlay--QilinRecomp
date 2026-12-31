// The recompiled game: wiisports, wiiplay or wiisportsresort, one program per
// game, each this file and the shared runtime with its own lifted code and its
// game's description (game.hpp).
//
//   <exe> [--headless | --offscreen] <folder with the extracted disc: sys/main.dol, sys/boot.bin, files/>
//
// The guest runs on threads of its own (threads.cpp); this thread owns the
// window and the GPU: it handles the window's events, draws the frames the
// guest records (renderer.cpp) and shows the frame buffer VI names.
// --headless runs without a window, GPU or sound; --offscreen draws without a
// window (with RP_DUMP=<folder>, every 60th frame shown is saved there as
// PPM; RP_DUMP_EVERY=n changes the 60).
// <exe>.ini in the game's data folder (qilin/<exe>) holds the settings (settings.hpp),
// which the settings menu (F1 or Esc, menu.hpp) changes; RP_SCALE
// overrides the internal resolution.
// RP_INPUT presses buttons on a schedule, for runs without a player:
// "A@12,Start@20.5" holds each for a fifth of a second at that many seconds
// of game time (the game's frames over 60, so a slow GPU doesn't shift them);
// RP_POINTER="x,y" holds the pointer there (-1 to 1, y up);
// "x,y;x,y@40;x,y@52" moves it there at those many seconds.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <mutex>
#include <span>
#include <thread>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "background.hpp"
#include "boot.hpp"
#include "audio.hpp"
#include "enhance.hpp"
#include "between_clock.hpp"
#include "between_load.hpp"
#include "interp.hpp"
#include "limits.hpp"
#include "phone.hpp"
#include "hw.hpp"
#include "gx.hpp"
#include "gpu.hpp"
#include "hud.hpp"
#include "controls.hpp"
#include "input.hpp"
#include "menu.hpp"
#include "os.hpp"
#include "priority.hpp"
#include "profile.hpp"
#include "settings.hpp"
#include "mii_db.hpp"
#include "save_history.hpp"
#include "sc.hpp"
#include "speaker.hpp"
#include "game.hpp"
#include "qilin/rt/lifted_build.hpp"
#include "qilin/command_line.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/player_language.hpp"
#include "qilin/host/session_end.hpp"
#include "qilin/disc_assets.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/report.hpp"
#include "renderer.hpp"
#include "texture.hpp"
#include "recorder.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/display.hpp"
#include "qilin/host/pacing.hpp"
#include "qilin/host/screen_rest.hpp"
#include "qilin/host/refresh_rate.hpp"
#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_power.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include "threads.hpp"
#include "video.hpp"

#if defined(QILIN_IOS)
// iPadOS and iOS: SDL's own main starts UIKit and calls this file's main
// (renamed SDL_main) on the main thread, as Toy Commander's.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <exception>
#include "qilin/host/ios.hpp"
#include "qilin/rt/memory.hpp"
#endif
#if defined(QILIN_ANDROID)
#include <malloc.h>  // (mallopt)
// Android: SDL's Java activity (tools/player-kit/android, GameActivity) loads
// the game's library and calls this file's main (renamed SDL_main) on a
// thread of its own, with the extracted disc's folder as its argument.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <pthread.h>
#include <exception>
#include "android_touch.hpp"
#endif
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
#elif !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
#include <signal.h>
#include <unistd.h>
#endif
#include "qilin/rt/needed_thread.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/host/sleep_watch.hpp"  // (after windows.h as it is asked for above)

#ifndef RP_VERSION  // (CMake's project version)
#define RP_VERSION "?"
#endif

// The lifted code's tables (qilin lift's table.cpp and replaced.cpp), declared
// here rather than through its functions.hpp, so this file builds without the
// lifted code (the Windows download's prebuilt part, tools/player-kit).
namespace qilin::gen {
extern const ::qilin::rt::FunctionEntry kFunctions[];
extern const unsigned kFunctionCount;
extern const ::qilin::rt::ReplacedEntry kReplaced[];
extern const unsigned kReplacedCount;
// The build lifted (its build_record.cpp, lifted_build.hpp): what game() describes.
extern const ::qilin::lifted::Build kLiftedBuild;
}  // namespace qilin::gen
namespace {
[[maybe_unused]] const bool g_lifted_build_known = (qilin::lifted::g_build = &qilin::gen::kLiftedBuild, true);
}  // namespace

namespace {
// RP_DUMP's pictures, written beside the game. The main thread reads each back (that needs the renderer) and
// hands it here; this thread writes the PPM and its line in frames.csv, in order. Written on the main thread,
// a dump took 110 to 400 ms on a busy disk: the renderer took no frame meanwhile, so the GPU thread and the game
// behind it waited too, and the game's sound skipped, once a second at RP_DUMP_EVERY=60 (and scripted runs'
// timings moved with them). At most four wait; the main thread waits only past that.
class DumpWriter {
public:
    struct Job {
        std::filesystem::path path;
        std::vector<uint8_t> pixels;
        std::string index_line, said;
    };
    // Never destroyed: its thread (detached) may still be writing at exit.
    static DumpWriter& open(const std::filesystem::path& index) {
        auto* w = new DumpWriter;
        w->index_.open(index, std::ios::app);
        if (!w->index_) qilin::rt::fatal(nullptr, "cannot open capture frame index %s", qilin::utf8_path(index).c_str());
        std::thread([w] { w->run(); }).detach();
        return *w;
    }
    void push(Job job) {
        std::unique_lock l(lock_);
        room_.wait(l, [this] { return jobs_.size() < 4; });
        jobs_.push_back(std::move(job));
        work_.notify_one();
    }

private:
    void run() {
        for (;;) {
            Job job;
            {
                std::unique_lock l(lock_);
                work_.wait(l, [this] { return !jobs_.empty(); });
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            room_.notify_one();
            if (!qilin::rt::write_ppm(job.path, job.pixels, 1280, 720, 1280, 720))
                qilin::rt::fatal(nullptr, "cannot write capture frame %s", qilin::utf8_path(job.path).c_str());
            index_ << job.index_line;
            index_.flush();
            if (!index_) qilin::rt::fatal(nullptr, "capture frame index write failed");
            qilin::rt::log("%s", job.said.c_str());
        }
    }
    std::mutex lock_;
    std::condition_variable work_, room_;
    std::deque<Job> jobs_;
    std::ofstream index_;
};
}  // namespace

namespace {
// The host asking the program to end other than at the window's close button: Ctrl+C, Ctrl+Break, the
// console window closed, the session ending (Windows), or SIGINT, SIGTERM or SIGHUP where SDL doesn't
// turn them into its quit event (elsewhere). They ended the process on the spot: no pipeline cache
// saved, queued texture dumps lost, a pad left rumbling, and the game's own power-off never run.
// Counted here, and taken by the main loop as the window's close is (the game's power-off first; a
// second request: at once). `g_host_quit_soon`: the system ends the process itself in about 5 s.
std::atomic<int> g_host_quit{0};
std::atomic<bool> g_host_quit_soon{false};
#if defined(_WIN32)
BOOL WINAPI on_console_event(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) {
        g_host_quit.fetch_add(1);
        return TRUE;  // (handled: the main loop ends the program)
    }
    g_host_quit_soon.store(true);
    g_host_quit.fetch_add(1);
    // Windows ends the process as soon as this returns: wait for the main loop to end it (it doesn't
    // return from that), within the 5 s the system gives.
    Sleep(4800);
    return TRUE;
}
#elif !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
void on_quit_signal(int) {
    if (g_host_quit.fetch_add(1) >= 2) _exit(130);  // a third: the main loop isn't answering
}
void catch_quit_signal(int number) {
    struct sigaction action {}, before {};
    // (nohup's, or a shell's for a program in the background: left ignored)
    if (sigaction(number, nullptr, &before) == 0 && before.sa_handler == SIG_IGN) return;
    action.sa_handler = on_quit_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;  // (a read or write under way goes on)
    sigaction(number, &action, nullptr);
}
#endif

bool g_display_locked = false;  // the retraces run at the display's refresh (or a whole fraction of it)

// Vblank steering (Beat the Beat's, Windows): with the retraces locked to the
// display, nudge their speed (within 0.2%) so each frame is presented a few
// ms before a vblank, every frame alike: shown as soon after it's drawn as the
// display allows, without the slow drift between the two clocks bringing
// spells where a frame waits most of a refresh. A PI loop on the time from
// the present to the next vblank (the slack), against a target of 1 ms plus
// four standard deviations of its spread, with a 3 ms floor capped at half a refresh.
struct VblankSteer {
    double mean = 0, var = 0, integral = 0, delta = 0;
    uint64_t last = 0, frames = 0, late = 0, slack_count = 0;
    double slack_sum = 0, target = 0;
} g_vbl;
void steer_to_vblank() {
    uint64_t vblank = 0, period = 0;
    if (!g_display_locked || !rp::display_vblank(vblank, period) || !period) return;
    const auto now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    const double dt = g_vbl.last ? double(now - g_vbl.last) : 0;
    g_vbl.last = now;
    if (dt <= 0 || dt > 4.0 * 1e9 / 59.0) {  // a long gap (loading, the menu): start the averages again
        g_vbl.frames = 0;
        return;
    }
    const double p = double(period);
    const int64_t elapsed = int64_t(now - vblank);
    // Use exact integer nanoseconds while both arguments fit a double's precision.
    constexpr int64_t exact_limit = 1ll << 53;
    double since;
    if (period <= uint64_t(exact_limit) && elapsed >= -exact_limit && elapsed <= exact_limit) {
        since = elapsed >= 0 && uint64_t(elapsed) < period ? double(elapsed) : double(elapsed % int64_t(period));
    } else {
        since = std::fmod(double(elapsed), p);
    }
    if (since < 0) since += p;
    const double slack = p - since;  // to the next vblank
    g_vbl.target = qilin::host::vblank_slack_target(g_vbl.var, period);
    double e = slack - g_vbl.target;
    if (e > p / 2) e -= p;
    if (e < -p / 2) e += p;
    if (g_vbl.frames >= 16 && std::abs(g_vbl.mean) < 0.5e6 && slack > p - 0.5e6) ++g_vbl.late;  // just missed one
    ++g_vbl.frames;
    constexpr double a = 1.0 / 16;  // about a quarter of a second
    if (g_vbl.frames == 1) g_vbl.mean = e, g_vbl.var = 0;
    const double d = e - g_vbl.mean;
    g_vbl.mean += a * d;
    g_vbl.var = (1 - a) * (g_vbl.var + a * d * d);
    if (g_vbl.frames < 16) return;
    g_vbl.slack_sum += slack, ++g_vbl.slack_count;
    // Presenting early (slack above the target) slows the game a little. Kp 1/s, Ki 0.25/s^2.
    const double es = g_vbl.mean / 1e9, dts = dt / 1e9;
    g_vbl.integral = std::clamp(g_vbl.integral + 0.25 * es * dts, -0.001, 0.001);
    g_vbl.delta = std::clamp(-(1.0 * es + g_vbl.integral), -0.002, 0.002);
    if (g_vbl.frames % 4 == 0) rp::set_retrace_speed(1.0 + g_vbl.delta);
}

// The retrace rate for the display the window is on (video.hpp's
// set_retrace_rate): its refresh, or a whole fraction of it (up to an eighth),
// when that is within half a percent of 59.94 or 60 Hz, as host/pacing.hpp
// chooses it (the same test fullscreen picks an even mode by); otherwise, and
// without vsync, a free 60 Hz (a VRR display follows that on its own). Logged
// when it changes.
void match_retrace_to_display(qilin::host::Display& display) {
    namespace rt = qilin::rt;
    static uint64_t chosen = 0;  // num << 32 | den
    const uint32_t hz = rp::retrace_hz();  // 60, or 50 on a European console set to 50 Hz (sc.hpp)
    uint32_t num = hz, den = 1;
    double display_hz = 0;
    bool matched = false;
    // The game's retraces and the display's refresh are separate clocks.
    // Interpolation still needs the display rate with VRR or with vsync off.
    const bool fixed_sync = display.picture().vsync && !display.picture().variable_refresh;
    auto* window = static_cast<SDL_Window*>(display.sdl_window());
    const SDL_DisplayMode* mode = window ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window)) : nullptr;
    if (mode) {
        const auto refresh = qilin::host::display_refresh(mode->refresh_rate_numerator, mode->refresh_rate_denominator, mode->refresh_rate);
        const uint32_t n = refresh.num, d = refresh.den;
        display_hz = d ? double(n) / double(d) : 0;
        if (fixed_sync) {
            // (Fullscreen may pick a 300, 360 or 480 Hz mode as even: locking only to
            // multiples up to 4 left such a mode free-running, with uneven frames.)
            if (hz == 60) {
                if (const qilin::host::RetraceRate r = qilin::host::retrace_rate(n, d, true, false); r.locked) {
                    num = r.num, den = r.den;
                    matched = true;
                }
            } else {  // 50 Hz: a refresh within half a percent of 50 Hz or a multiple of it (up to eight)
                for (uint32_t k = 1; k <= 8 && !matched && n && d; ++k)
                    if (const double each = display_hz / k; each >= 49.75 && each <= 50.25) num = n, den = d * k, matched = true;
            }
        }
    }
    const uint64_t key = uint64_t(num) << 32 | den;
    const double previous_hz = rp::g_display_hz.exchange(display_hz, std::memory_order_relaxed);
    if (g_display_locked != matched || previous_hz != display_hz || key != chosen) {
        rp::set_retrace_speed(1.0);
        g_vbl = {};
    }
    g_display_locked = matched;
    if (key == chosen) return;
    chosen = key;
    rp::set_retrace_rate(num, den);
    if (num == hz && den == 1)
        rt::log("retraces at %u Hz%s", hz, fixed_sync && !matched && display_hz > 0 ? (hz == 60 ? " (the display's refresh isn't near a multiple of 60 Hz)"
                                                                     : " (the display's refresh isn't near a multiple of 50 Hz)")
                                                           : "");
    else
        rt::log("retraces at %.3f Hz, matching the display's %.3f Hz refresh", double(num) / double(den), display_hz);
}
#if defined(QILIN_ANDROID)
// Once a second: tells GameActivity the rate the screen is asked to follow (host/pacing.hpp's wished_refresh), when it changed.
static void wish_refresh(bool between_frames, double own_hz, double game_hz) {
    static int told = 0;
    if (const int rate = qilin::host::wished_refresh(between_frames, own_hz, game_hz); rate != told && SDL_SendAndroidMessage(0x8001, rate)) {
        told = rate;
        qilin::rt::log("display: asked Android for %d pictures a second (0: as the screen does)", rate);
    }
}
#endif
}  // namespace

// F9's pictures at the shape they were shown at: the frame buffer holds the console's 640 pixels
// across whatever the picture's shape (16:9 shown, or wider still), and a capture of it, written
// as it is, was squashed sideways (a 16:9 picture saved 4:3). Stretched across to `width` (each
// row linearly between its two nearest pixels), up to the PNG writer's 16384.
static void stretch_across(std::vector<uint8_t>& px, uint32_t& width, uint32_t height, float aspect) {
    if (!width || !height || !(aspect > 0) || px.size() != size_t{width} * height * 4) return;
    const auto to = uint32_t(std::clamp(std::lround(double(height) * aspect), 1l, 16384l));
    if (to == width) return;
    std::vector<uint8_t> out(size_t{to} * height * 4);
    const double step = double(width) / double(to);
    for (uint32_t x = 0; x < to; ++x) {
        const double at = std::clamp((x + 0.5) * step - 0.5, 0.0, double(width - 1));
        const auto a = uint32_t(at), b = std::min(a + 1, width - 1);
        const auto t = uint32_t(std::lround((at - a) * 256.0));
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* row = px.data() + size_t{y} * width * 4;
            uint8_t* o = out.data() + (size_t{y} * to + x) * 4;
            for (int c = 0; c < 4; ++c) o[c] = uint8_t((row[a * 4 + c] * (256 - t) + row[b * 4 + c] * t + 128) >> 8);
        }
    }
    px = std::move(out), width = to;
}

// <exe>.starting in the data folder: made as a windowed start begins, removed at the first picture
// (and at an ordinary end). There at the next start, that one leaves other programs' Vulkan overlays
// out. (From Ridge Racer 7 QilinRecomp.)
static std::filesystem::path g_starting_file;
static void starting_done() {
    static std::atomic<bool> done{false};
    if (g_starting_file.empty() || done.exchange(true)) return;
    std::error_code ec;
    std::filesystem::remove(g_starting_file, ec);
}

// Passes of the main loop, for the watchdog.
static std::atomic<uint64_t> g_main_passes{0};
// What it is doing, for the watchdog's lines.
static std::atomic<const char*> g_main_doing{"starting"};
static void main_doing(const char* what) { g_main_doing.store(what, std::memory_order_relaxed); }

// A thread that only watches: says in the log when the game draws no new
// frame for 10 s while not paused (stuck, or a long load), and when the main
// loop (input, drawing, presenting) stops for 5 s, and when each goes again.
// It changes nothing: the log is for working out what happened.
static void start_watchdog() {
    qilin::rt::needed_thread([] {
        namespace rt = qilin::rt;
        rp::set_this_thread_priority(rp::Priority::background);
        rt::set_thread_role("the watchdog");
        uint32_t frames = rp::frame_count();
        uint64_t passes = g_main_passes.load(std::memory_order_relaxed);
        unsigned game_still = 0, main_still = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const uint32_t f = rp::frame_count();
            if (f != frames || rp::game_parked()) {
                if (game_still >= 10) rt::log("watchdog: the game draws again, after %u s without a new frame", game_still);
                frames = f, game_still = 0;
            } else if (++game_still == 10) {
                rt::log("watchdog: the game has drawn no new frame for 10 s (stuck, or a long load); the main loop: %s",
                        g_main_doing.load(std::memory_order_relaxed));
                if (rp::replay())
                    for (int i = 0; i < 3; ++i) {  // (RP_REPLAY: whether its clock moves, and where the game is)
                        rt::log("watchdog: guest clock %.6f s, %s", double(rp::replay_clock()) / double(rp::kTimerHz),
                                rp::describe_running_thread().c_str());
                        std::this_thread::sleep_for(std::chrono::milliseconds(700));
                    }
            }
            const uint64_t p = g_main_passes.load(std::memory_order_relaxed);
            if (p != passes) {
                if (main_still >= 5) rt::log("watchdog: the main loop runs again, after %u s stopped", main_still);
                passes = p, main_still = 0;
            } else if (++main_still == 5) {
                rt::log("watchdog: the main loop has been stopped for 5 s: %s", g_main_doing.load(std::memory_order_relaxed));
            }
        }
    }).detach();
}

// RP_PICTURE_HASHES=<file> (--offscreen; the family's MKDD_PICTURE_HASHES): each frame's own
// picture, read back as drawn, and the sound of each retrace, hashed (FNV-1a, by 64-bit words) into the file by
// retrace number, to compare two runs byte for byte; with RP_REPLAY (os.hpp) a run gives the
// same file every time (tools/replay.py). "1": into the log instead. The lines come from two
// threads (pictures from this one, sound from the guest's), so a file is compared sorted.
class HashLog {
public:
    explicit HashLog(const char* where) : to_log_(std::strcmp(where, "1") == 0) {
        if (!to_log_) out_.open(where, std::ios::trunc);
        if (!to_log_ && !out_) qilin::rt::fatal(nullptr, "RP_PICTURE_HASHES: cannot write %s", where);
    }
    void picture(uint32_t retrace, uint64_t serial, std::span<const uint8_t> rgba) {
        line("%08u picture %06llu %016llX", retrace, static_cast<unsigned long long>(serial), static_cast<unsigned long long>(fnv(kStart, rgba)));
    }
    // The guest's thread: the sound since the last retrace, hashed as it comes, written at the next.
    void sound(std::span<const int16_t> lr) {
        sound_ = fnv(sound_, {reinterpret_cast<const uint8_t*>(lr.data()), lr.size_bytes()});
        sound_frames_ += lr.size() / 2;
    }
    void retrace(uint32_t retrace) {
        if (sound_frames_) line("%08u sound %llu %016llX", retrace - 1, static_cast<unsigned long long>(sound_frames_), static_cast<unsigned long long>(sound_));
        sound_ = kStart, sound_frames_ = 0;
    }

private:
    static constexpr uint64_t kStart = 0xCBF29CE484222325ull;
    static uint64_t fnv(uint64_t h, std::span<const uint8_t> bytes) {  // (eight bytes a step: a picture is 3.7 MB)
        size_t i = 0;
        for (uint64_t w; i + 8 <= bytes.size(); i += 8) std::memcpy(&w, bytes.data() + i, 8), h = (h ^ w) * 0x100000001B3ull;
        for (; i < bytes.size(); ++i) h = (h ^ bytes[i]) * 0x100000001B3ull;
        return h;
    }
    template <class... A>
    void line(const char* format, A... a) {
        char text[96];
        std::snprintf(text, sizeof text, format, a...);
        if (to_log_) return qilin::rt::log("hash %s", text);
        const std::lock_guard l(lock_);
        out_ << text << '\n';
        out_.flush();
    }
    bool to_log_;
    std::ofstream out_;
    std::mutex lock_;
    uint64_t sound_ = kStart, sound_frames_ = 0;  // (the guest's thread alone)
};


// The F3 readout's details (each second) and the timing log (each 5 s).
// Pictures between frames that the GPU can't keep up with (between_load.hpp), with a window; as the main loop
// last saw them. On the main thread.
static uint64_t g_pictures_shown = 0;
static rp::interp::BetweenLoad g_between_load;
static double g_between_ms = 0;  // the GPU's time for them in the last second, for each of the game's frames
static struct {
    const rp::Renderer* renderer = nullptr;  // (null: nothing to watch)
    double picture_hz = 0;                     // their full rate
} g_between_asked;
// Each second, with the game's frames drawn in it and the GPU's time for one.
static void watch_between_load(unsigned frames, double gpu_ms) {
    static uint64_t shown_before = 0, ns_before = 0, timed_before = 0;
    const rp::Renderer* r = g_between_asked.renderer;
    const uint64_t shown = std::exchange(shown_before, g_pictures_shown), ns = std::exchange(ns_before, r ? r->between_gpu_ns() : 0),
                   timed = std::exchange(timed_before, r ? r->between_timed() : 0);
    rp::interp::BetweenLoad::Second s;
    s.between = r && ns_before >= ns && timed_before >= timed;
    s.frames = frames, s.tick_hz = 1e9 / rp::interp::tick_ns(), s.picture_hz = g_between_asked.picture_hz, s.pictures = unsigned(g_pictures_shown - shown);
    g_between_ms = s.between && frames ? double(ns_before - ns) / 1e6 / frames : 0.0;
    if (s.between) {
        s.gpu_ms = gpu_ms + g_between_ms;
        s.picture_ms = timed_before > timed ? double(ns_before - ns) / 1e6 / double(timed_before - timed) : 0.0;
    }
    if (!g_between_load.second(s)) return;
    if (g_between_load.off()) qilin::rt::log("GPU load: %u frames in the last second, %.1f ms of GPU each: no pictures between frames for now (the settings stay)", frames, s.gpu_ms);
    else qilin::rt::log("GPU load: %u frames and %u pictures in the last second, %.1f ms of GPU a frame, %.1f of them a picture between: 1 in %u of these for now (the settings stay)",
                        frames, s.pictures, s.gpu_ms, s.picture_ms, g_between_load.share());
}

static void report_timing(qilin::host::Display* display, rp::Menu* menu, qilin::host::AudioOut* audio,
                          std::chrono::steady_clock::time_point t) {
    namespace rt = qilin::rt;
    static auto next = t + std::chrono::seconds(1);
    static unsigned seconds = 0;
    if (t < next) return;
    next = t + std::chrono::seconds(1);
    // Per frame over the last second: the game's recording, the main thread's
    // drawing, the GPU's own time, and waiting to present.
    struct Totals {
        uint64_t frames, record, rendered, render, gpu_ns, gpu_timed;
    };
    const rp::gx::RecorderStats& g = rp::gx::recorder_stats();
    const auto rd = [](const std::atomic<uint64_t>& v) { return v.load(std::memory_order_relaxed); };
    const Totals now{rd(g.frames), rd(g.record_ns), rd(g.rendered), rd(g.render_ns), rd(g.gpu_ns), rd(g.gpu_timed)};
    static Totals last = now;
    const auto per = [](uint64_t a, uint64_t b, uint64_t n) { return n ? double(a - b) / 1e6 / double(n) : 0.0; };
    const double record = per(now.record, last.record, now.frames - last.frames);
    const double draw = per(now.render, last.render, now.rendered - last.rendered);
    const double gpu_ms = per(now.gpu_ns, last.gpu_ns, now.gpu_timed - last.gpu_timed);
    const unsigned frames_drawn = unsigned(now.rendered - last.rendered);
    last = now;
    watch_between_load(frames_drawn, gpu_ms);
    if (rp::phone::look())
        qilin::rt::log(rp::phone::hot() ? "the phone is hot (thermal status %d): only the game's own frames for now" : "the phone has cooled (thermal status %d)", rp::phone::thermal_status());
    double present_wait = 0.0;
    if (display) {
        const auto ps = display->take_present_stats();
        present_wait = ps.presents ? ps.wait_ms / ps.presents : 0.0;
    }
    // Sound: kept over the 5 s for the log.
    static qilin::host::AudioOut::Stats sound{};
    static uint64_t sound_pushes = 0;
    static double sound_sum = 0;
    double sound_now = 0;
    if (audio) {
        const auto a = audio->take_stats();
        sound_now = a.average_ms;
        sound_sum += a.average_ms * a.pushes, sound_pushes += a.pushes;
        sound.max_ms = std::max(sound.max_ms, a.max_ms);
        sound.empty += a.empty, sound.dropped += a.dropped, sound.dropped_ms += a.dropped_ms, sound.ratio = a.ratio;
        // No sound device, or one that failed: the game goes on without, and the output is tried again each second.
        static bool sound_missing = false;  // (said once, not every second)
        if (a.outage_ms > 0 && !sound_missing) {
            rt::log("sound: no working output device: the game goes on without sound, and tries again each second");
            sound_missing = true;
        }
        if (a.recoveries) {
            rt::log("sound: the output device is back");
            sound_missing = false;
        }
    }
    if (menu && menu->frame_times_shown()) {
        char a[96], b[96];
        std::snprintf(a, sizeof a, "game %.1f ms  draw %.1f ms  GPU %.1f ms", record, draw, gpu_ms);
        std::snprintf(b, sizeof b, "present wait %.1f ms  sound %.0f ms queued", present_wait, sound_now);
        std::vector<std::string> lines{a, b};
        const double between_ms = frames_drawn && g_between_asked.renderer ? g_between_ms : 0.0;
        if (const auto l = rp::what_limits(frames_drawn, 1e9 / rp::interp::tick_ns(), gpu_ms + between_ms, record, draw); l != rp::Limit::none)
            lines.emplace_back(rp::limit_text(l));
        menu->set_frame_details(std::move(lines));
    }
    if (++seconds % 5) return;
    const auto ft = display ? display->frame_times().summary() : qilin::host::FrameTimes::Summary{};
    if (ft.frames)
        rt::log("  frame times (last %.0f s): %.1f fps (%.2f ms), 1%% low %.1f fps, 0.1%% low %.1f fps, worst %.1f ms; waiting to present %.2f ms a frame",
                ft.average_ms * double(ft.frames) / 1000.0, ft.fps, ft.average_ms, ft.low1_fps, ft.low01_fps, ft.worst_ms, present_wait);
    if (g_vbl.slack_count) {
        rt::log("  vblank steering: presented %.2f ms before the vblank on average (target %.2f), %llu just missed; game clock %+.3f%%",
                g_vbl.slack_sum / double(g_vbl.slack_count) / 1e6, g_vbl.target / 1e6, static_cast<unsigned long long>(g_vbl.late),
                g_vbl.delta * 100.0);
        g_vbl.slack_sum = 0, g_vbl.slack_count = 0, g_vbl.late = 0;
    }
    // (Said whenever the device ran dry, pushes or not: a game stalled for the whole 5 s too.)
    if (audio && (sound_pushes || sound.empty || sound.dropped)) {
        const double queued = sound_pushes ? sound_sum / double(sound_pushes) : 0.0, period = audio->device_period_ms();
        rt::log("  sound: %.1f ms queued on average (aiming for %.0f), %.1f at most, then the device's %.1f ms: about %.0f ms behind the game; "
                "played at %.4fx; ran dry %u times, dropped %.0f ms in %u times%s",
                queued, audio->target_ms(), sound.max_ms, period, queued + period, sound.ratio, sound.empty, sound.dropped_ms, sound.dropped,
                sound.empty ? " (ran dry: a gap heard each time; a larger sound_latency avoids them)" : "");
        sound = {}, sound_sum = 0, sound_pushes = 0;
    }
}

// --check-speaker: the remote speaker's decoder (speaker.hpp) against the encoder in the game's
// own code (the SDK's WENC, lifted: (state, 0 first or 1 going on, samples, count, bytes out)).
// The encoder keeps the signal as the remote will decode it, and its step, in its state: after
// every block of every test signal both must be exactly the decoder's, and they are looked for
// there (wherever the SDK keeps them). No game runs: only that one function.
static int check_speaker_decoder() {
    namespace rt = qilin::rt;
    const rp::Program& program = rp::game().main_program();
    const uint32_t kEncode = program.wenc_get_encode_data;
    constexpr uint32_t kState = 0x80F00000u, kPcm = 0x80F00100u, kOut = 0x80F00200u;
    if (!kEncode || !program.boot.known()) {
        std::printf("--check-speaker: the game's description has no WENC encoder or start-up addresses yet (game.hpp)\n");
        return 2;
    }
    rt::Cpu c = rt::new_cpu();
    rt::set_thread_cpu(&c);
    unsigned blocks = 0, exact = 0;
    double worst = 0;
    int where_signal = -1, where_step = -1;
    for (int signal = 0; signal < 5; ++signal) {
        rp::SpeakerDecoder d;
        std::memset(rt::guest_ptr(kState), 0, 0x100);
        uint32_t noise = 12345;
        for (int block = 0; block < 400; ++block) {
            int16_t pcm[40];
            for (int i = 0; i < 40; ++i) {
                const double t = (block * 40 + i) / 6000.0;
                noise = noise * 1664525u + 1013904223u;
                const double v = signal == 0   ? 20000 * std::sin(6.283185307179586 * 440 * t)
                                 : signal == 1 ? 32767 * std::sin(6.283185307179586 * (100 + 2000 * t) * t)
                                 : signal == 2 ? (int32_t(noise >> 16) - 32768) * 0.9
                                 : signal == 3 ? ((block / 3) % 2 ? 32767.0 : -32768.0)
                                               : 0.0;
                pcm[i] = static_cast<int16_t>(std::clamp(v, -32768.0, 32767.0));
                rt::poke16(kPcm + 2 * uint32_t(i), static_cast<uint16_t>(pcm[i]));
            }
            c.r[1] = program.boot.stack_top - 0x100, c.r[2] = program.boot.sda2_base, c.r[13] = program.boot.sda_base;
            c.r[3] = kState, c.r[4] = block == 0 ? 0 : 1, c.r[5] = kPcm, c.r[6] = 40, c.r[7] = kOut;
            rt::call(c, kEncode);
            int16_t out[40];
            d.decode(rt::guest_ptr(kOut), 20, out);
            for (int i = 0; i < 40; ++i) worst = std::max(worst, std::fabs(double(out[i]) - pcm[i]));
            // The decoder's signal and step, somewhere in the encoder's state (32-bit words).
            ++blocks;
            bool has_signal = false, has_step = false;
            for (int at = 0; at < 0x40; at += 4) {
                const auto word = static_cast<int32_t>(rt::peek32(kState + uint32_t(at)));
                if (word == d.signal && (where_signal < 0 || where_signal == at) && !has_signal) {
                    if (d.signal != 0) where_signal = at;
                    has_signal = true;
                }
                if (word == d.step && (where_step < 0 || where_step == at)) where_step = at, has_step = true;
            }
            if (has_signal && has_step) ++exact;
            else if (blocks - exact <= 3)
                std::printf("  signal %d, block %d: the decoder has signal %d and step %d; the encoder's state: %08X %08X %08X %08X %08X %08X %08X %08X\n",
                            signal, block, d.signal, d.step, rt::peek32(kState), rt::peek32(kState + 4), rt::peek32(kState + 8),
                            rt::peek32(kState + 12), rt::peek32(kState + 16), rt::peek32(kState + 20), rt::peek32(kState + 24), rt::peek32(kState + 28));
        }
    }
    std::printf("the speaker's decoder against the game's encoder: %u blocks of 40 samples, %u with the encoder's signal and step exactly the "
                "decoder's (kept at +%d and +%d of its state); the codec's own largest error, on a full-scale square wave: %.0f\n",
                blocks, exact, where_signal, where_step, worst);
    qilin::rt::flush_log();
    std::fflush(nullptr);
    return blocks == exact ? 0 : 1;
}

#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
static int run(int argc, char** argv) {  // (main is at the end: iOS's disc from Documents, on a big stack; Android's thread)
#else
int main(int argc, char** argv) {
#endif
    namespace rt = qilin::rt;
    qilin::host::set_app(rp::game().exe, rp::game().title);  // the data folder, qilin/<exe>
    // The build (rt::build: the game, its version and the platform): first in the log, named in a
    // fatal error's or a crash's report (which may be sent on its own, or be all that is left of a
    // log past its 64 MiB), and before a usage error.
    rt::set_build((std::string(rp::game().title) + " QilinRecomp " RP_VERSION).c_str());
    // Windows: the arguments in UTF-8 from the UTF-16 command line, not the
    // ANSI code page (a disc folder named in Japanese, or one with accents on a Japanese system).
    const qilin::CommandLine command_line(argc, argv);
    argc = command_line.count();
    argv = command_line.values();
    rp::set_command_line(argc, argv);  // for the game's reset
    rp::start_profiler();              // RP_PROFILE, for development
#if defined(_WIN32)
    // Windows' timers tick every 15.6 ms unless a program asks for finer: then a
    // sleep to a retrace could end a whole frame late. Ended with the process.
    timeBeginPeriod(1);
#endif
    rp::tune_process();  // Windows: above-normal priority; no throttling when the window is hidden or covered
    qilin::host::raise_through_desktop();  // (Linux: where the player has no right to one)
    // The main loop presents frames: ahead of shader compiles and cache saves.
    rp::set_this_thread_priority(rp::Priority::high);
    bool headless = false, offscreen = false;
    const auto scale_override = rt::env_integer<int>("RP_SCALE");
    const char* folder = nullptr;
    // --bench-record <file.dff> [times]: time the recorder on a captured frame (gpu.hpp).
    const char* bench_dff = nullptr;
    unsigned bench_times = 200;
    if (argc >= 3 && std::strcmp(argv[1], "--bench-record") == 0) {
        bench_dff = argv[2];
        if (argc >= 4) {
            const auto times = rt::parse_integer<int>(argv[3]);
            if (!times) {
                std::fprintf(stderr, "%s\n--bench-record: invalid count: %s\n", rt::build(), argv[3]);
                return 2;
            }
            bench_times = static_cast<unsigned>(std::max(1, *times));
        }
        folder = argv[2];
        argc = 1;  // nothing else to read
    }
    // --render-dff <file.dff> <out.ppm> [loops]: draw a captured frame with our renderer (below).
    const char* render_dff = nullptr;
    const char* render_out = nullptr;
    unsigned render_loops = 1;
    if (argc >= 4 && std::strcmp(argv[1], "--render-dff") == 0) {
        render_dff = argv[2], render_out = argv[3];
        if (argc >= 5) {
            const auto loops = rt::parse_integer<int>(argv[4]);
            if (!loops) {
                std::fprintf(stderr, "%s\n--render-dff: invalid count: %s\n", rt::build(), argv[4]);
                return 2;
            }
            render_loops = static_cast<unsigned>(std::max(1, *loops));
        }
        folder = argv[2];
        argc = 1;
    }
    // --check-speaker <disc>: the Wii Remote speaker's decoder against the game's own encoder (below).
    bool check_speaker = false;
    const char* unknown = nullptr;  // an option this program hasn't (a mistyped --offscreen, --bench-record alone)
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--check-speaker") == 0) check_speaker = headless = true;
        else if (std::strcmp(argv[i], "--headless") == 0) headless = true;
        else if (std::strcmp(argv[i], "--offscreen") == 0) offscreen = true;
        else if (std::strncmp(argv[i], "--", 2) == 0 && !folder) unknown = argv[i], i = argc;  // (taken for the disc's folder, it said that "doesn't exist")
        else if (!folder) folder = argv[i];
        else folder = nullptr, i = argc;  // too many: usage
    }
    const char* exe = rp::game().exe;
    if (!folder || unknown) {
        std::fprintf(stderr, "%s\n", rt::build());
        if (unknown) std::fprintf(stderr, "%s: unknown option %s (or one missing what follows it)\n", exe, unknown), folder = nullptr;
        std::fprintf(stderr, "usage: %s [--headless | --offscreen] <folder with the extracted disc: sys/main.dol, sys/boot.bin, files/>\n"
                             "       %s --bench-record <file.dff> [times] | --render-dff <file.dff> <out.ppm> [loops]\n"
                             "       %s --check-speaker <folder>\n", exe, exe, exe);
        return 2;
    }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // (an app runs once, in a container of its own)
    // One copy of the game to a data folder (paths.hpp), taken before the log is turned over: two
    // would overwrite each other's saves, settings and log. A copy started again by the game's
    // reset (restart.cpp) waits for the old one to let go. (Side-by-side runs: RP_SAVE_DIR.)
    if (!bench_dff && !render_dff && !check_speaker && !qilin::host::lock_user_folder(3000)) {
        const std::string text = std::string(qilin::host::app_title()) + " is already running with the data folder " + qilin::utf8_path(qilin::host::user_folder()) +
                                 ". Close it first: two copies would overwrite each other's saves and settings.";
        std::fprintf(stderr, "%s\n%s: %s\n", rt::build(), exe, text.c_str());
        if (!headless && !offscreen) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, qilin::host::app_title(), text.c_str(), nullptr);
        return 3;
    }
    rp::g_before_restart = [] { qilin::host::unlock_user_folder(); };
#endif
    // The log, beside the settings: <exe>.log for this run, <exe>.old.log
    // the run before. On Windows the console closes with the game, so after
    // a crash the file is what's left to read (or send).
    rt::install_crash_handler();
    rt::set_thread_role("the main thread (the window, drawing, presenting)");
    [[maybe_unused]] void (*shown_fatal)(const char*) = nullptr;  // how a fatal error is shown, where that is set here (below)
    // The host layer's fatal errors (Vulkan, SDL, the sound device) go through rt::fatal: into the log too.
    qilin::host::set_fatal_handler([](const char* message) { rt::fatal(nullptr, "%s", message); });
#if defined(QILIN_IOS)
    // stderr is the log already (ios::start: in the data folder as on the
    // desktops, <exe>.log, and the start before's <exe>.old.log).
    static const std::string ios_log_path = qilin::utf8_path(qilin::host::ios::log_file());
    if (!ios_log_path.empty()) rt::set_log_path(ios_log_path.c_str());
#else
    if (!bench_dff && !render_dff) {  // (a benchmark or a replay leaves the game's log alone)
        const std::filesystem::path dir = qilin::host::user_folder(), log = dir / (std::string(exe) + ".log");
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        // The run before's log is kept even when that run is still ending: a reset (restart.cpp)
        // starts this copy before the old one has closed its log, and a rename then fails while it
        // is open (SHARING_VIOLATION), so the "w" below emptied the old run's log, the reset's
        // reason with it. rename_file waits up to a second for it to be let go.
        qilin::rt::rename_file(log, dir / (std::string(exe) + ".old.log"), ec);
        static const std::string log_path = qilin::utf8_path(log);
        if (std::FILE* f = rt::open_file(log, "w")) {
            rt::set_log_file(f);  // open until the process ends
            rt::set_log_path(log_path.c_str());
        } else {
            std::fprintf(stderr, "%s: the log %s can't be written: only here\n", exe, log_path.c_str());
        }
    }
#endif
#if defined(_WIN32)
    // A fatal error (a disc folder that isn't one, a file that can't be read) in a box too, when
    // the game has a window and nobody reads its output: started from Explorer, a shortcut or the
    // Play .bat files, its console closes with it and takes the message along. Not when stderr
    // goes to a file or a pipe: the launcher shows run-errors.log itself, and the tests read it.
    // (From Wii Fit QilinRecomp.)
    if (!headless && !offscreen && !bench_dff && !render_dff && !check_speaker) {
        const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
        if (err == nullptr || err == INVALID_HANDLE_VALUE || GetFileType(err) == FILE_TYPE_CHAR) {
            // A crash too (report.hpp: not into a command prompt somebody else has open).
            rt::tell_stops(rp::game().title, ("The game has stopped because of a fault. Its log says more: " +
                                              qilin::utf8_path(qilin::host::user_folder() / (std::string(exe) + ".log"))).c_str());
            static const std::string where = "\n\nThe log has more: " + qilin::utf8_path(qilin::host::user_folder() / (std::string(exe) + ".log"));
            shown_fatal = [](const char* message) {
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, rp::game().title, (message + where).c_str(), nullptr);
            };
            rt::on_fatal(shown_fatal);
        }
    }
#endif
    rt::log("%s", rt::build());  // (the build, first in the log)
    rt::init({std::span(qilin::gen::kFunctions, qilin::gen::kFunctionCount),
              std::span(qilin::gen::kReplaced, qilin::gen::kReplacedCount)});
    rt::provide(rp::os_replacements());
    rt::provide(rp::dvd_replacements());
    rt::provide(rp::vi_replacements());
    rt::provide(rp::thread_replacements());
    rt::provide(rp::sc_replacements());
    rt::provide(rp::wpad_replacements());
    rt::provide(rp::nand_replacements());
    rt::provide(rp::nwc24_replacements());
    rt::provide(rp::exec_replacements());
    rt::provide(rp::mtxtag::replacements());  // the tagged matrix loader: pictures between frames (interp.hpp)
    rt::provide(rp::game().main_program().hooks);  // the game's own (game.hpp)
    rp::enhance::install_draw_distance(rp::game().main_program().camera_set_perspective,
                                       std::span(qilin::gen::kReplaced, qilin::gen::kReplacedCount));
    rp::init_hardware();
    if (bench_dff) {  // then out at once: the GPU thread is waiting, and exit's destructors would wait for it
        const int code = rp::bench_recording(bench_dff, bench_times);
        qilin::rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(code);
    }
    if (render_dff) {
        // A frame captured with RP_DFF, replayed through the recorder and drawn by the
        // renderer with no game running: our picture of the very commands Dolphin's FIFO player
        // draws from the same file (tools/check/picture_check.py compares the two), starting as
        // the player starts and looping as it loops (replay_dff).
        qilin::host::Display::Options o;
        o.title = rp::game().title;
        o.headless = true;
        o.picture.scaling = qilin::host::Scaling::integer;  // a pixel for a pixel
        o.picture.smooth = false;
        qilin::host::Display display(o);
        unsigned scale = 1;
        if (scale_override) scale = static_cast<unsigned>(std::clamp(*scale_override, 1, 8));
        rp::Renderer renderer(display.gpu(), scale, 1);
        renderer.set_true_color(std::getenv("RP_TRUE_COLOR") != nullptr);  // (the console's 18 bits unless asked)
        // Shown at its own size, a pixel for a pixel (4:3 for a 640x480 picture, in the middle of
        // the 1280x720 read back), and written so: Dolphin dumps the same pixels at its raw
        // resolution, and the two compare without either being resampled.
        // RP_ASPECT=w:h[,edges|middle|stretched]: the frame as a picture that much wider than
        // the console's 16:9 shows it (enhance.hpp), stretched to that shape (for judging a wider
        // picture from a captured frame, without the game).
        float wide_shape = 0;
        if (const char* a = std::getenv("RP_ASPECT")) {
            const auto aspect = rt::parse_diagnostic_aspect(a);
            if (!aspect) rt::fatal(nullptr, "RP_ASPECT: expected w:h[,edges|middle|stretched], got %s", a);
            const rp::Hud place = aspect->hud == "middle" ? rp::Hud::middle
                                       : aspect->hud == "stretched" ? rp::Hud::stretched : rp::Hud::edges;
            wide_shape = float(aspect->width) / float(aspect->height);
            rp::enhance::set_aspect(wide_shape, 16.0f / 9.0f, place);
        }
        uint32_t shown_w = 0, shown_h = 0;
        // (The costs counted from the fourth frame: the first three make each frame slot's buffers.)
        struct Costs {
            double upload, upload_bytes, decode_cpu, decode_frames;
        };
        const auto costs_now = [] {
            const rp::gx::RecorderStats& g = rp::gx::recorder_stats();
            const auto rd = [](const std::atomic<uint64_t>& v) { return double(v.load(std::memory_order_relaxed)); };
            return Costs{rd(g.upload_ns), rd(g.upload_bytes), rd(g.decode_cpu_ns), rd(g.decode_frames)};
        };
        uint64_t drawn = 0;
        Costs from{};
        rp::replay_dff(render_dff, render_loops, [&](rp::gx::Frame& f) {
            f.captured = true;  // (RP_PROBE follows a pixel through a replayed frame too)
            if (drawn == 3) from = costs_now();
            renderer.render(f);
            ++drawn;
            for (const auto& c : f.copies)
                if (const qilin::host::Image* x = c.to_xfb ? renderer.xfb(c.dest) : nullptr) {
                    shown_w = x->width / scale, shown_h = x->height / scale;
                    if (wide_shape > 0) shown_w = uint32_t(std::lround(float(shown_h) * 16.0f / 9.0f * f.widening));
                    display.present_image(x->image, x->view, x->width, x->height, float(shown_w) / float(shown_h), shown_h, rp::kXfbLayout);
                }
        });
        if (!shown_w) rt::fatal(nullptr, "--render-dff: %s has no copy to the screen", render_dff);
        if (shown_w > 1280 || shown_h > 720) rt::fatal(nullptr, "--render-dff: a %ux%u picture doesn't fit the 1280x720 read back", shown_w, shown_h);
        const std::vector<uint8_t> px = display.read_back();
        {  // What drawing the frames cost the renderer: its uploads, the vertex decode pass's part, the GPU's times.
            renderer.collect_times();
            const rp::gx::RecorderStats& g = rp::gx::recorder_stats();
            const Costs to = costs_now();
            const auto per = [](double total, double n) { return n > 0 ? total / n : 0.0; };
            const double counted = drawn > 3 ? double(drawn - 3) : 0.0;
            const auto timed = [](const std::atomic<uint64_t>& v) { return double(v.load(std::memory_order_relaxed)); };
            std::printf("render-dff: %llu frames; a frame (from the fourth): the renderer's uploads %.3f ms (%.0f KB), of which the vertex decode "
                        "pass %.3f ms (%.0f frames with one); the GPU's own time (every frame) %.3f ms (%.0f timed), of which the decode pass %.3f ms "
                        "(%.0f timed)\n",
                        static_cast<unsigned long long>(drawn), per((to.upload - from.upload) / 1e6, counted),
                        per((to.upload_bytes - from.upload_bytes) / 1024.0, counted),
                        per((to.decode_cpu - from.decode_cpu) / 1e6, to.decode_frames - from.decode_frames), to.decode_frames - from.decode_frames,
                        per(timed(g.gpu_ns) / 1e6, timed(g.gpu_timed)), timed(g.gpu_timed), per(timed(g.decode_gpu_ns) / 1e6, timed(g.decode_gpu_timed)),
                        timed(g.decode_gpu_timed));
        }
        if (!rt::write_ppm(qilin::native_path(render_out), px, 1280, 720, shown_w, shown_h))
            rt::fatal(nullptr, "--render-dff: %s can't be written", render_out);
        qilin::rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(0);
    }
    std::string restore_error;
    std::filesystem::path restored_file;
    // A restore that can't be carried out now is said, and the game starts with the save as it is: it
    // stopped every start before (a read-only save, a sync program holding it), with nothing to do
    // but find and delete the request by hand. One that can be tried again is, at the next start.
    if (!rp::apply_save_restore(qilin::host::user_folder(), restore_error, &restored_file)) {
        rt::log("save recovery: %s; the game starts with the current save", restore_error.c_str());
        restore_error = "The save you chose couldn't be restored (" + restore_error +
                        "). The game goes on with the current save; the log has more.";
    } else {
        restore_error.clear();
        // The Miis restored: shared by the three games from now (nand_init's mii::prepare), not put back.
        std::error_code same_error;
        if (!restored_file.empty() &&
            std::filesystem::equivalent(restored_file, rp::mii::database_file(qilin::host::user_folder() / "nand"), same_error))
            rp::mii::restored_from_history();
    }
    // The settings first: the console's (sc.cpp) are in the low memory load_game writes (its TV format).
    const std::filesystem::path data = qilin::host::user_folder();
    std::vector<std::string> settings_problems;
    rp::Settings settings = rp::load_settings(data, &settings_problems);
    // No settings yet: the game in the computer's own language, if this disc has it.
    if (settings.first_start && !headless && !offscreen) {
        const int own = qilin::host::players_language({"ja", "en", "de", "fr", "es", "it", "nl"}, [](unsigned code) {
            const auto has = rp::game().languages;
            return std::find(has.begin(), has.end(), code) != has.end();
        });
        if (own >= 0 && unsigned(own) != settings.language) {
            settings.language = unsigned(own);
            rp::save_settings(data, settings);
            rt::log("settings: the first start, in this computer's language (%d)", own);
        }
    }
    rp::set_console(settings.language, settings.widescreen, settings.sound, settings.eurgb60);
    rp::set_retrace_rate(rp::retrace_hz(), 1);  // 50 Hz on a European console set to it, until the display is matched
    rp::set_guest_rate(rp::retrace_hz());       // (full screen's even mode: multiples of 50 Hz then)
    rp::interp::set_tick_rate(rp::retrace_hz());
    rp::load_game(qilin::native_path(folder));
    rp::nand_init();  // the flash and the shared Miis: the games open NAND files without NANDInit
    if (check_speaker) std::_Exit(check_speaker_decoder());

    // The console's own shape, as it tells the game (sc.cpp); a frame with a scene is shown wider
    // where the settings ask (enhance.hpp): each frame buffer keeps the shape of the frame copied to it.
    const float console_shape = rp::console_aspect(settings);
    rp::enhance::set_aspect(rp::aspect_ratio(settings, console_shape), console_shape, settings.hud);
    rp::enhance::set_hud_insets(settings);
    rp::enhance::set_draw_distance(settings.draw_distance);
    std::unordered_map<uint32_t, float> xfb_widening;
    // The VI usually rotates through only a few external framebuffers.
    // References survive rehashing, and no entry is erased during the run.
    struct RecentXfb { uint32_t address = ~0u; float* widening = nullptr; };
    std::array<RecentXfb, 16> recent_xfb{};
    const auto xfb_slot = [&](uint32_t address) -> RecentXfb& {
        return recent_xfb[((address >> 5) ^ (address >> 13)) & (recent_xfb.size() - 1)];
    };
    const auto remember_widening = [&](uint32_t xfb, float widening) {
        const uint32_t address = xfb & 0x1FFFFFFFu;
        auto& slot = xfb_slot(address);
        if (slot.address != address) slot = {address, &xfb_widening[address]};
        *slot.widening = widening;
    };
    const auto aspect_for = [&](uint32_t xfb) {
        const uint32_t address = xfb & 0x1FFFFFFFu;
        auto& slot = xfb_slot(address);
        if (slot.address != address) {
            const auto it = xfb_widening.find(address);
            if (it == xfb_widening.end()) return console_shape * 1.0f;
            slot = {address, &it->second};
        }
        return console_shape * *slot.widening;
    };
    std::unique_ptr<qilin::host::Display> display;
    std::unique_ptr<rp::Renderer> renderer;
    std::unique_ptr<rp::Menu> menu;
    // Texture packs (texture.hpp): textures/load and textures/dump in the data folder, as the settings
    // say; told again only when they change or `again` (the menu's Reload): telling reads the load folder again.
    auto apply_texture_packs = [&, told = -1](bool again = false) mutable {
        const int now = (settings.texture_load ? 1 : 0) | (settings.texture_dump ? 2 : 0);
        if (!renderer || (now == told && !again)) return;
        told = now;
        rp::gx::set_texture_packs(settings.texture_load ? data / "textures" / "load" : std::filesystem::path{},
                                        settings.texture_dump ? data / "textures" / "dump" : std::filesystem::path{});
    };
    unsigned renderer_scale = 1;
    // What the computer is and which settings aren't the defaults, for a report (no names of devices).
    {
        int percent = -1;
        const SDL_PowerState power = SDL_GetPowerInfo(nullptr, &percent);
        rt::log("computer: %d processor threads, %d MB of memory%s", SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM(),
                power == SDL_POWERSTATE_ON_BATTERY ? ", on battery" : "");
        rt::log("settings changed from the defaults: %s", rp::changed_settings(settings).c_str());
    }
    std::string layers_note;
    if (!headless) {
        // An implicit Vulkan layer that misbehaves (an overlay, a recorder) can keep a window black with
        // nothing said: QILIN_VULKAN_LAYERS=off leaves those out, =on never does, and a start after one
        // that didn't come to a picture leaves them out by itself.
        const char* const layers_asked = std::getenv("QILIN_VULKAN_LAYERS");
        if (layers_asked && *layers_asked && std::strcmp(layers_asked, "on") != 0 && std::strcmp(layers_asked, "off") != 0)
            rt::fatal(nullptr, "QILIN_VULKAN_LAYERS is on or off, not \"%s\"", layers_asked);
        if (layers_asked && std::strcmp(layers_asked, "off") == 0) {
            qilin::host::Gpu::leave_out_overlays();
            layers_note = "QILIN_VULKAN_LAYERS=off";
        }
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        if (!offscreen) {
            const std::filesystem::path starting = data / (std::string(rp::game().exe) + ".starting");
            std::error_code ec;
            if (!(layers_asked && *layers_asked) && std::filesystem::exists(starting, ec)) {
                qilin::host::Gpu::leave_out_overlays();
                layers_note = "the last start didn't get as far as the game's first picture";
                settings_problems.push_back("The last start didn't get as far as the game's first picture, so this one leaves other programs' overlays\n"
                                            "(Steam's, OBS's, RivaTuner's...) out of the game. If this start works, one of those was the cause.");
            }
            if (std::FILE* f = rt::open_file(starting, "wb")) {
                std::fprintf(f, "%s started and hasn't shown its first picture yet (or it never did: then the next start leaves other programs' "
                                "Vulkan overlays out of the game). The game deletes this file at its first picture.\n", rp::game().title);
                std::fclose(f);
                g_starting_file = starting;
            }
        }
#endif
    }
    // What was compiled since the last save, kept for next time (g_before_exit, from any thread).
    static std::atomic<rp::Renderer*> pipelines_of{nullptr};
    // The window, the device and what draws with it: at the start, and again after the device was lost
    // (draw_again, below), when `again`.
    const auto start_drawing = [&](bool again) {
        qilin::host::Gpu::prefer(settings.gpu);
        qilin::host::Display::Options o;
        o.title = rp::game().title;
        o.headless = offscreen;
        if (!offscreen) o.controller_history = data / "controller-paths";
        o.fullscreen = settings.fullscreen;
        o.monitor = settings.monitor;
        if (settings.window_width && settings.window_height) o.width = settings.window_width, o.height = settings.window_height;
        o.x = settings.window_x == rp::kWindowCentered ? o.kCentered : settings.window_x;
        o.y = settings.window_y == rp::kWindowCentered ? o.kCentered : settings.window_y;
        o.maximized = settings.window_maximized;
        o.picture = rp::picture_of(settings);
        display = std::make_unique<qilin::host::Display>(o);
        {  // what the GPU's driver is and what layers Vulkan loads with the game, for a report
            const qilin::host::Gpu& gpu = display->gpu();
            rt::log("graphics driver: %s", gpu.driver.c_str());
            std::string offered;
            for (const std::string& layer : gpu.layers) offered += (offered.empty() ? "" : "; ") + layer;
            rt::log("Vulkan layers the loader offers (another program's implicit ones load into the game unasked): %s", offered.empty() ? "none" : offered.c_str());
            for (const char* variable : {"VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_LOADER_LAYERS_DISABLE"})
                if (const char* value = std::getenv(variable); value && *value) rt::log("Vulkan: %s=%s", variable, value);
            if (qilin::host::Gpu::overlays_left_out())
                rt::log("Vulkan: other programs' overlay layers (Steam's, OBS's, RivaTuner's...) are left out of this run: %s", layers_note.c_str());
        }
        if (auto* w = static_cast<SDL_Window*>(display->sdl_window()))
            if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)))
                rt::log("display: %dx%d at %.2f Hz%s", m->w, m->h, double(m->refresh_rate), settings.variable_refresh ? " (variable refresh)" : "");
        unsigned scale = settings.scale;
        if (scale == 0) {  // auto: the smallest whole multiple whose 480 picture lines fill the screen's height
            int h = 0;
            if (auto* w = static_cast<SDL_Window*>(display->sdl_window())) {
                if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)))
                    h = int(float(m->h) * (m->pixel_density > 0 ? m->pixel_density : 1.0f));
            }
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
            // An iPad's or a phone's GPU and battery: 3x at most (an iPad Pro's 2048 lines would ask for 5x); the menu goes higher.
            scale = h > 0 ? unsigned(std::clamp((h + 479) / 480, 1, 3)) : 2u;
#else
            scale = h > 0 ? unsigned(std::clamp((h + 479) / 480, 1, 8)) : 3u;
#endif
            rt::log("internal resolution auto: %ux for a screen %d pixels high", scale, h);
        }
        if (scale_override) scale = static_cast<unsigned>(std::clamp(*scale_override, 1, 8));
        const std::span<const uint8_t> seed = rp::pipeline_seed(rp::game().family);  // (this game's, compiled as it starts)
        rp::set_pipeline_seed(seed.data(), seed.size());
        renderer = std::make_unique<rp::Renderer>(display->gpu(), scale, settings.anisotropy, settings.msaa);
        scale = renderer->scale();  // (less where the graphics memory hadn't room for it)
        renderer->set_fsr3(settings.fsr3, settings.fsr3_frame_generation, float(settings.sharpness) / 100.0f);
        pipelines_of = renderer.get();
        display->set_pipeline_cache(renderer->pipeline_cache());  // (the window's own pipelines kept with the game's)
        // The game leaving (its menu, a reset) ends the program without SDL running again: a pad
        // rumbling then was never told to stop, and some (XInput, HIDAPI) kept buzzing. Stopped
        // first, through SDL's own lock (this runs on a game thread).
        rp::g_before_exit = [] {
            int n = 0;
            if (SDL_JoystickID* ids = SDL_GetGamepads(&n)) {
                for (int i = 0; i < n; ++i)
                    if (SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i])) SDL_RumbleGamepad(pad, 0, 0, 0);
                SDL_free(ids);
            }
            if (rp::Renderer* r = pipelines_of) r->save_now();
            // Texture dumps still queued (up to 64 MB of them) written before the program ends or the
            // game restarts itself; they were dropped.
            rp::gx::wait_texture_packs();
            starting_done();
        };
        rp::gx::set_rendering(true);
        rt::log("drawing with %s, the EFB at %ux%s%s", display->device_name().c_str(), scale,
                display->gpu().dynamic_blend ? "; blend state set per draw (no pipeline to build for a new one)" : "",
                display->gpu().present_wait ? "; waits for each frame to reach the screen" : "");
        renderer_scale = scale;
        if (!offscreen) {
            menu = std::make_unique<rp::Menu>(*display, settings, data);
            display->set_pad_filter([m = menu.get()](uint32_t id, uint32_t buttons) { return m->game_pad_buttons(id, buttons); });
            menu->set_running_scale(scale);
            if (!again && !restore_error.empty()) settings_problems.insert(settings_problems.begin(), restore_error);
            if (!again && !settings_problems.empty()) {  // (said on screen: the log is where few players look)
                std::string text;
                for (const std::string& line : settings_problems) text += (text.empty() ? "" : "\n") + line;
                menu->notify(text);
            }
        }
        if (!again) apply_texture_packs();
    };
    if (!headless) start_drawing(false);
    std::unique_ptr<qilin::host::AudioOut> audio;
    // (RP_AUDIO=1: sound without a window too, to test its queue; SDL_AUDIO_DRIVER=dummy plays to nowhere.)
    if ((!headless && !offscreen) || std::getenv("RP_AUDIO")) {
        // (With no window nothing reads SDL's events, so SDL mustn't turn Ctrl+C or a kill into one:
        // --offscreen has no window either, and with RP_AUDIO its Ctrl+C was swallowed, the program
        // left running until it was killed outright.)
        if (headless || offscreen) SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        audio = std::make_unique<qilin::host::AudioOut>(settings.sound_device, settings.sound_latency_ms);
        rt::log("sound: %.0f ms queued ahead of a %.1f ms device period%s", audio->target_ms(), audio->device_period_ms(),
                audio->latency_raised() ? " (the latency asked for is less than this device can be kept fed with: raised)" : "");
        rp::set_audio_sink([](const int16_t* lr, size_t frames, unsigned rate, void* out) {
            static_cast<qilin::host::AudioOut*>(out)->push(lr, frames, rate);
        }, audio.get());
    }
    // RP_PICTURE_HASHES (offscreen): each frame's picture and each retrace's sound, hashed (HashLog).
    static std::unique_ptr<HashLog> hashes;
    if (const char* where = offscreen ? std::getenv("RP_PICTURE_HASHES") : nullptr) hashes = std::make_unique<HashLog>(where);
    if (!audio && hashes)
        rp::set_audio_sink([](const int16_t* lr, size_t frames, unsigned, void*) { hashes->sound({lr, frames * 2}); }, nullptr);

    // The players' controls (controls.hpp), with each key's name looked up once (again when the menu changes them).
    // RP_REPLAY (os.hpp): only the scripted input, sampled at each retrace on the guest's thread
    // (the same point of the game every run), at the game time then, as without it (see the top).
    rp::Controls controls;
    controls.look_up(settings, display.get());
    // RP_REPLAY_RETRACES=n: the run ends at retrace n: the game stops there, every frame it
    // drew before is shown (and hashed), and the program exits (the same end every time).
    static std::atomic<bool> replay_ended{false};
    static const uint32_t replay_end = [] {
        return rt::env_integer<uint32_t>("RP_REPLAY_RETRACES").value_or(0);
    }();
    if (rp::replay() || hashes)
        rp::g_on_retrace = [&controls, &settings](uint32_t retrace) {
            if (rp::replay()) controls.update(settings, nullptr, rp::frame_count() / double(rp::retrace_hz()));
            if (hashes) hashes->retrace(retrace);
            if (replay_end && retrace >= replay_end) {
                rt::log("RP_REPLAY_RETRACES: retrace %u, the end", retrace);
                replay_ended.store(true, std::memory_order_release);
                for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));  // (the main thread exits)
            }
        };
    if (rp::replay()) rt::log("RP_REPLAY: guest time, as fast as it runs; the scripted input sampled at each retrace");
    // The host's other ways of asking the program to end (g_host_quit): from now, the main loop takes them.
#if defined(_WIN32)
    SetConsoleCtrlHandler(on_console_event, TRUE);
    // (Signing out and shutting down come to a program with windows as a message instead.)
    if (display && !headless && !offscreen)
        qilin::host::watch_session_end([] {
            g_host_quit_soon.store(true);
            g_host_quit.fetch_add(1);
        });
#elif !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
    // With a window SDL makes SIGINT and SIGTERM its quit event, the window's close; without one, here.
    if (headless || offscreen) catch_quit_signal(SIGINT), catch_quit_signal(SIGTERM);
    catch_quit_signal(SIGHUP);  // (the terminal it was started from closing)
#endif
    rp::run_on_host_thread([](void*) { rp::start_game(); }, nullptr);

    const auto dump_root = offscreen ? rt::environment_path("RP_DUMP") : std::filesystem::path{};
    std::filesystem::path dump;
    DumpWriter* dump_writer = nullptr;
    if (!dump_root.empty()) {
        std::error_code error;
        dump = rt::open_frame_dump(dump_root, error);
        if (error) rt::fatal(nullptr, "cannot prepare capture folder %s: %s", qilin::utf8_path(dump_root).c_str(),
                             error.message().c_str());
        dump_writer = &DumpWriter::open(dump / "frames.csv");
        rt::log("writing frame dumps to %s", qilin::utf8_path(dump).c_str());
    }
    const uint64_t every = std::max<uint64_t>(1, rt::env_integer<uint64_t>("RP_DUMP_EVERY").value_or(60));
    uint64_t sequence = 0, shown = 0;
    // The wait for a frame to draw ends at VI's next retrace too, which is then shown at once: a
    // retrace while the main thread waited showed its picture only when a frame came or the
    // wait's 4 ms ran out, so pictures reached the screen 0-5 ms after their retrace (as measured
    // in Punch-Out!! QilinRecomp, whose fights' 1% low went from 47 to 54-57 fps with this).
    static const uint64_t* vi_seen = nullptr;
    vi_seen = &sequence;
    const auto vi_ahead = +[] { return rp::xfb_sequence() != *vi_seen; };
    // Pictures between frames (interp.hpp): when the newest frame came, what VI shows, and the
    // clock for presents that nothing else paces. RP_PRESENT_HZ stands in for a display's
    // refresh where there is none (--offscreen), for tests; RP_DUMP_BURST: see the dump.
    const double present_hz_override = [] {
        const auto hz = rt::env_finite_real("RP_PRESENT_HZ");
        return hz ? std::clamp(*hz, 1.0, 1000.0) : 0.0;
    }();
    const uint32_t dump_burst = [] {
        return static_cast<uint32_t>(std::clamp(rt::env_integer<int>("RP_DUMP_BURST").value_or(1), 1, 16));
    }();
    const auto clock_ns = [] {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    uint64_t looked_ns = 0, next_present_ns = 0;  // when the queue was last looked at for a frame; the next present by the clock
    rp::interp::BetweenClock beat;  // the moment of the game each picture between shows
    rp::interp::SeenAt seen_at;
    uint32_t vi_xfb = 0, vi_h = 0;
    std::optional<uint32_t> held_last_xfb;
    bool was_between = false, was_unlimited = false;
    double shown_phase = 1.0;
    std::unique_ptr<rp::gx::Frame> waiting_frame;  // taken while waiting to present, drawn next pass
    std::vector<uint8_t> rgba;
    // F9's pictures (menu.hpp): the picture last shown, as the display was given it: the XFB's
    // image read back, or the frame drawn on the processor (rgba, until the next).
    const qilin::host::Image* shown_image = nullptr;
    uint32_t shown_w = 0, shown_h = 0;
    float shown_aspect = console_shape;  // the shape the picture last shown was shown at
    // The picture shown: its frame's widening for the pointer (hud.hpp), its shape for F9.
    const auto now_shown = [&](float aspect) {
        shown_aspect = aspect;
        rp::hud::set_shown(console_shape > 0 ? aspect / console_shape : 1.0f);
        starting_done();
    };
    const auto give_pictures = [&] {
        if (!menu) return;
        menu->set_frame_source([&](std::vector<uint8_t>& out, uint32_t& width, uint32_t& height) {
            if (shown_image) {
                out = qilin::host::read_image(display->gpu(), *shown_image, rp::kXfbLayout);
                width = shown_image->width, height = shown_image->height;
            } else {
                out = rgba, width = shown_w, height = shown_h;
            }
            if (out.empty() || out.size() != size_t{width} * height * 4) return false;
            stretch_across(out, width, height, shown_aspect);
            return true;
        });
    };
    give_pictures();
    if (display) start_watchdog();
    int joined_pads = 0;  // the controllers playing at the last pass (pause_on_disconnect)
    [[maybe_unused]] qilin::host::SleepWatch sleep_watch;
    bool sound_rests = false;  // the sound device stopped for a menu left alone
    [[maybe_unused]] bool focus_paused = false;  // pause_unfocused: the game parked while the window hasn't the focus
    if (display && display->sdl_window())
        for (const std::string& name : display->refused_pads())
            rt::log("%s is connected, but this account may not read it, so it isn't used; the steam-devices package has the udev rules "
                    "that allow it", name.c_str());
    if (display && display->sdl_window())
        for (const std::string& name : display->unread_switch2_pads())
#if defined(__linux__) && !defined(QILIN_ANDROID)
            rt::log("%s is connected, but SDL can't read it: a Switch 2 controller needs its USB cable, the system's libusb-1.0 and the "
                    "steam-devices udev rules", name.c_str());
#else
            rt::log("%s is connected, but SDL can't read it this way: Switch 2 controllers work by USB cable on Linux only", name.c_str());
#endif
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
    rp::Background background;  // the app in the background: its sound paused, and the game parked once its save is done
    bool closing_away = false;    // closed there (Android: swiped away): it ends once that is so
#endif
    std::deque<std::unique_ptr<rp::gx::Frame>> away_frames;  // the frames of a save finished in the background, to be drawn first
    const auto take_away = [&] {
        auto f = std::move(away_frames.front());
        away_frames.pop_front();
        return f;
    };
    // Put away, the app may be ended without another word (iPadOS, Android): the menu's changes and the log's last lines
    // are written before the system hears that it is ready for it, and iPadOS is asked for the time a save under way needs.
    const auto put_away_step = [&] {
#if defined(QILIN_IOS)
        qilin::host::ios::background_time(true);
#endif
        if (menu) menu->save_if_open();
        (void)rt::wait_for_files(std::chrono::seconds(1));
        rt::flush_log();
    };
    if (display) display->set_background_step(put_away_step);
    struct RendererSettings {
        unsigned anisotropy;
        int lod_bias;
        bool true_color;
        unsigned msaa;
        rp::Fsr3 fsr3;
        bool frame_generation;
        unsigned sharpness;
        bool operator==(const RendererSettings&) const = default;
    };
    // The renderer lives for the run, including across swapchain rebuilds (a lost device's successor is told anew).
    std::optional<RendererSettings> applied_renderer_settings;
    struct HudSettings {
        float shape;
        rp::Hud place;
        rp::HudPlacement placement;
        unsigned inset_x, inset_y;
        bool operator==(const HudSettings&) const = default;
    };
    std::optional<HudSettings> applied_hud_settings;
    // The matrix loader was installed at startup and its tagging support is fixed for this run.
    const bool can_interpolate = rp::interp::supported();
    // Leaving at the player's or the host's asking (the window's close, the menu's Quit, g_host_quit) is
    // the console's POWER button: the game's power callback runs (os.hpp), and the game shuts itself
    // down as on the console: its scene fades out, it waits up to 300 retraces for what it has in hand
    // (a save being written among it) and calls OSShutdownSystem, which ends the program (os.cpp). The
    // program had ended at once, cutting off whatever the game was in the middle of. Bounded: with no
    // callback set (the game still starting) it ends at once, as before; one that hasn't shut down in
    // 10 s (4 s when the system is about to end the process itself) is closed all the same; asked
    // again meanwhile, at once. The settings menu, if open, is closed (its changes kept) so the game
    // runs on to its end.
    using steady = std::chrono::steady_clock;
    std::optional<steady::time_point> power_off_since;
    int host_quits_taken = 0;
    bool menu_quit_taken = false;
    // The window as it's left (its size, place and whether maximized), for the next start: looked at once
    // a second, and written once it has stayed as it is for one (not while it's being dragged); `now`: at once.
    struct WindowPlace {
        int x = 0, y = 0;
        uint32_t w = 0, h = 0;
        bool maximized = false;
        bool operator==(const WindowPlace&) const = default;
    };
    std::optional<WindowPlace> window_seen;
    const auto follow_window = [&](bool now) {
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        (void)now;
        return;  // (the whole screen, always)
#endif
        if (!display) return;
        const WindowPlace kept{settings.window_x, settings.window_y, settings.window_width, settings.window_height, settings.window_maximized};
        WindowPlace p = kept;
        if (!display->window_geometry(p.x, p.y, p.w, p.h, p.maximized)) return;
        if (p == kept) return window_seen.reset();
        if (!now && window_seen != p) return void(window_seen = p);
        window_seen.reset();
        settings.window_x = std::clamp(p.x, -32767, 32767), settings.window_y = std::clamp(p.y, -32767, 32767);
        if (p.x == rp::kWindowCentered) settings.window_x = rp::kWindowCentered;
        if (p.y == rp::kWindowCentered) settings.window_y = rp::kWindowCentered;
        if (p.w && p.h) settings.window_width = std::clamp(p.w, 240u, 9999u), settings.window_height = std::clamp(p.h, 240u, 9999u);
        settings.window_maximized = p.maximized;
        rt::file_worker().post([settings_folder = data, settings_copy = settings] {
            if (!rp::save_settings(settings_folder, settings_copy)) rt::log("the settings can't be saved");
        });
    };
    const auto close_now = [&](const char* why) {
        rt::log("%s", why);
        if (menu) menu->save_if_open();  // (the menu's changes were lost when the window closed over it)
        if (menu) menu->finish_pending_capture();
        follow_window(true);
        // The window goes at once: what is still written (a save, the compiled pipelines) is finished behind it.
        if (display && display->sdl_window()) SDL_HideWindow(static_cast<SDL_Window*>(display->sdl_window()));
        rp::before_exit();
        (void)rt::wait_for_files(std::chrono::seconds(2));
        qilin::rt::flush_log();
        std::fflush(nullptr);
        std::_Exit(0);  // guest threads are parked on host threads: no static destructors
    };
    const auto leave = [&](const char* why) {
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        // Swiped away while it is in the background (Android gives it some five seconds then): no power-off, which the
        // game parked there couldn't answer. A save under way is let finish, and the program ends (below).
        if (display && display->in_background()) {
            closing_away = true;
            return;
        }
#endif
        if (power_off_since) close_now("asked again while the game powers off: closing now");
        if (!rp::press_power_button()) close_now(why);
        rt::log("%s: the game powers off first, as at the console's POWER button", why);
        if (menu && (menu->is_active() || menu->restarting())) menu->close_now();
        follow_window(true);  // (the game's own end doesn't come back here)
        power_off_since = steady::now();
    };
    // RP_EXIT_AFTER=<seconds> (test runs): the program ends itself that long after the game starts, as
    // close_now does, so what is written through C's streams (a Vulkan layer's messages among it) is
    // flushed; a run stopped from outside lost it.
    const double exit_after = rt::env_finite_real("RP_EXIT_AFTER").value_or(0.0);
    const steady::time_point loop_start = steady::now();
    uint64_t main_passes = 0;
    // A frame recorded before the device was lost, with the textures of then: it goes back undrawn.
    const auto of_lost_device = [](std::unique_ptr<rp::gx::Frame>& f) {
        if (f->textures_age == rp::gx::textures_age()) return false;
        rp::gx::recycle_frame(std::move(f));
        return true;
    };
    // While the window is moved or resized (Display::set_live_resize: Windows holds poll meanwhile),
    // the frames the game sends are drawn in order and what VI shows is presented, as a pass would:
    // the game, its pictures and its sound stood still for as long as the window was held.
    // Run from inside SDL's event pump, which no exception may cross: a lost device waits for the poll's end.
    const char* lost_while_held = nullptr;  // the device lost during it
    const std::function<void()> live_step = [&] {
        if (!display || !renderer || lost_while_held) return;
        g_main_passes.store(++main_passes, std::memory_order_relaxed);
        try {
            if (menu && menu->is_open()) {
                display->present_again();
                return;
            }
            for (int k = 0; k < 2; ++k) {
                std::unique_ptr<rp::gx::Frame> f = waiting_frame ? std::move(waiting_frame) : rp::gx::next_frame(0);
                if (!f) break;
                if (of_lost_device(f)) continue;
                for (const auto& c : f->copies)
                    if (c.to_xfb) remember_widening(c.dest, f->widening);
                if (was_between) {
                    const auto last = std::find_if(f->copies.rbegin(), f->copies.rend(), [](const auto& c) { return c.to_xfb; });
                    held_last_xfb = last == f->copies.rend() ? std::nullopt : std::optional{last->dest};
                    const uint64_t ended_ns = f->ended_ns;
                    renderer->render_held(std::move(f));
                    beat.frame(ended_ns, rp::interp::tick_ns());
                } else {
                    renderer->render(*f);
                    renderer->finished(std::move(f));
                }
            }
            uint32_t xfb = 0, w = 0, h = 0;
            if (rp::take_xfb(&sequence, 0, xfb, w, h)) vi_xfb = xfb, vi_h = h;
            if (const qilin::host::Image* x = vi_xfb ? renderer->xfb(vi_xfb) : nullptr) {
                renderer->set_shown(x);
                const float aspect = aspect_for(vi_xfb);
                if (display->present_image(x->image, x->view, x->width, x->height, aspect, vi_h ? vi_h : x->height / renderer_scale, rp::kXfbLayout)) {
                    shown_image = x;
                    now_shown(aspect);
                }
            }
        } catch (const qilin::host::DeviceLost& lost) {
            lost_while_held = lost.call;
        }
    };
    if (display && renderer) display->set_live_resize(live_step);
    // The device lost while the game runs (the driver stopped or reset the GPU: a driver's fault or
    // update, a graphics card overheating, the PC woken from sleep). Any call that draws throws
    // host::DeviceLost on this thread, which ends the loop's pass; here a save under way is let finish,
    // the game is parked at its next retrace, everything that drew is made again on a new device, and
    // the game goes on. Its textures are decoded again and the kept vertices sent again, both from
    // memory, and so are the pictures the game copied from the EFB once, to show for long (the Miis' faces):
    // the renderer keeps those in the computer's memory (gx::keep_copy). What was only on the graphics card is
    // gone: such a picture made in the last second or so, or a very large one, is missing until the game copies
    // it again. While no card is there, the window waits for one. Lost again and again (kLosses in two
    // minutes): the player is told, and the program ends. (Billy Hatcher QilinRecomp's.)
    constexpr size_t kLosses = 3;
    std::vector<std::chrono::steady_clock::time_point> losses;
    uint32_t drawing_again_at = 0;  // the retrace it went on at
    const auto drop_frames = [] {
        while (auto f = rp::gx::next_frame(0)) rp::gx::recycle_frame(std::move(f));
    };
    const auto draw_again = [&](const char* call) {
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(losses, [now](auto t) { return now - t > std::chrono::minutes(2); });
        losses.push_back(now);
        rt::log("%s: VK_ERROR_DEVICE_LOST: the graphics driver stopped or reset the GPU (%zu in the last two minutes)", call, losses.size());
        main_doing("starting to draw again after the graphics device was lost");
        qilin::host::throw_lost(false);  // (no second one is caught while what is left of the first is cleared)
        rp::gx::set_rendering(false);   // the game's frames are dropped, so nothing of it waits here
        rp::gx::recycle_frame(std::move(waiting_frame));
        while (!away_frames.empty()) rp::gx::recycle_frame(take_away());
        controls.release_all(display.get());
        // (A player who had paused finds the menu open over the game, not the game gone on without them.)
        const bool was_paused = menu && (menu->is_active());
        const bool restarting = menu && menu->restarting();  // (the game's save is waited for below)
        if (menu && (menu->is_active() || restarting)) menu->close_now();
        const auto pass_until = [&](std::chrono::seconds most, const auto& done) {
            const auto end = std::chrono::steady_clock::now() + most;
            while (!done() && std::chrono::steady_clock::now() < end) {
                drop_frames();
                g_main_passes.store(++main_passes, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        };
        pass_until(std::chrono::seconds(5), [] { return !rp::save_under_way(std::chrono::milliseconds(500)); });
        rp::request_background_pause(true);
        if (audio) audio->set_paused(true);
        pass_until(std::chrono::seconds(2), [] { return rp::game_parked(); });
        if (!rp::wait_for_saves(std::chrono::seconds(1))) rt::log("the game's save is still being written");
        drop_frames();
        [[maybe_unused]] const bool windowed = display && display->sdl_window();
        pipelines_of = nullptr, g_between_asked = {};
        shown_image = nullptr;
        menu.reset();
        if (display) display->set_pipeline_cache(VK_NULL_HANDLE);
        renderer.reset();
        if (restarting) rp::restart_program();
        // The driver may be away for a while (being updated): the window waits for it, and can be closed.
        if (display && losses.size() < kLosses) {
            main_doing("waiting for a graphics card after the device was lost");
            unsigned told = 0;
            const auto waited = display->wait_for_card([&](unsigned none_yet) {
                drop_frames();
                g_main_passes.store(++main_passes, std::memory_order_relaxed);
                if (none_yet && !std::exchange(told, none_yet)) rt::log("no graphics card can be drawn with just now: the game waits until one can");
                return g_host_quit.load() == 0;
            });
            if (waited == qilin::host::Display::CardWait::Closed) {
                rt::log("closed, or asked to end, while waiting for the graphics driver");
                close_now("the game ends here (saves are kept)");
            }
            if (waited == qilin::host::Display::CardWait::None) rt::log("no graphics card in 90 seconds");
        }
        follow_window(true);  // (the window is made again as large, where it was)
        if (display) display->leave_pads();  // (the players keep their controllers and places)
        display.reset();
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // (these show every fatal error already)
        // No device, or one lost as it is made: the end, by rt::fatal; the player sees why.
        if (windowed)
            rt::on_fatal([](const char* message) {
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, rp::game().title,
                                         (std::string("The graphics driver stopped, and the game can't go on drawing. Your saves are safe: start the "
                                                      "game again. If it keeps happening, update the graphics driver, or lower the internal "
                                                      "resolution in the settings.\n\n") + message).c_str(), nullptr);
            });
#endif
        if (losses.size() >= kLosses) {
            rp::before_exit();
            rt::fatal(nullptr, "the graphics device was lost %zu times in two minutes: the game ends here (saves are kept)", losses.size());
        }
        start_drawing(true);
        rp::gx::textures_lost();  // (after it, so that no frame bringing the textures anew is dropped before frames are taken again)
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)
        rt::on_fatal(shown_fatal);
#endif
        give_pictures();
        display->set_live_resize(live_step);
        display->set_background_step(put_away_step);
        lost_while_held = nullptr;
        controls.look_up(settings, display.get());
        applied_renderer_settings.reset();  // (the new renderer is told them all)
        held_last_xfb.reset();
        vi_xfb = 0;
        was_between = was_unlimited = false;
        beat.forget(), seen_at.forget(), next_present_ns = 0;
        drawing_again_at = rp::frame_count();
        if (audio && !focus_paused) audio->set_paused(false);
        rp::request_background_pause(false);
        if (menu && was_paused) menu->request_toggle();
        if (menu) menu->notify("The graphics driver stopped and was started again. The game goes on where it was.", 10000);
        rt::log("drawing again after the lost device, %.1f s later", std::chrono::duration<double>(std::chrono::steady_clock::now() - now).count());
        qilin::host::throw_lost(true);
    };
    // RP_TEST_DEVICE_LOST=<seconds of game time>[,<seconds>...] (tests): there, the driver's answer to a frame is
    // taken for a lost device.
    std::deque<double> lose_at;
    if (const char* at = std::getenv("RP_TEST_DEVICE_LOST"))
        for (char* end = nullptr; *at; at = *end == ',' ? end + 1 : end) {
            const double seconds = std::strtod(at, &end);
            if (end == at) break;
            lose_at.push_back(seconds);
        }
    // The player's key or button for the sound: true once a press, not while the menu is open (it has its own box).
    auto mute_pressed = [&, key = rp::Press()]() mutable {
        bool on = false;
        if (display && menu && !settings.controls[rp::kCtlMute].empty()) {
            const uint32_t held = display->buttons();
            for (const rp::Binding& b : settings.controls[rp::kCtlMute])
                on |= b.kind == rp::Binding::kPad ? (held & b.pad) != 0
                      : b.kind == rp::Binding::kKey ? display->key_down(display->key_code(b.key.c_str()))
                                                 : (held & (b.pad ? b.pad : qilin::host::kPadClick)) != 0;
        }
        const bool now = key.look(on);  // (at every look: it is to see the key let go as well)
        return now && !menu->is_active();
    };
    if (display) qilin::host::throw_lost(true);
    for (;;) try {
        if (!lose_at.empty() && renderer && rp::frame_count() / double(rp::retrace_hz()) >= lose_at.front()) lose_at.pop_front(), renderer->lose_device();
        g_main_passes.store(++main_passes, std::memory_order_relaxed);  // this thread is the only writer
        if (exit_after > 0 && steady::now() - loop_start >= std::chrono::duration<double>(exit_after)) close_now("RP_EXIT_AFTER: the time is up, closing");
        if (mute_pressed()) menu->toggle_mute();
        if (audio) audio->set_shape({settings.mono, settings.night_mode, int(settings.balance) - 100});
        if (audio) audio->set_volume(settings.volume, settings.muted || (settings.mute_unfocused && display && display->sdl_window() && !display->focused()));
        main_doing("the window's events");
        if (display && !display->poll()) leave("window closed");
        if (lost_while_held) throw qilin::host::DeviceLost{lost_while_held};
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        // The system is short of memory (Android asks at each way into the background too), and ends the apps that
        // hold the most: what is only kept for later goes back to it.
        if (display && display->take_low_memory()) {
            if (renderer) renderer->give_back_memory();
#if defined(QILIN_ANDROID)
            (void)mallopt(M_PURGE, 0);  // (what the game's own allocations left free)
#endif
        }
#endif
        main_doing("input and settings");
        if (const int asked = g_host_quit.load(); asked != host_quits_taken) {
            host_quits_taken = asked;
            leave("the system asked the program to end (Ctrl+C, the console closed, a signal)");
        }
        if (power_off_since &&
            steady::now() - *power_off_since >= (g_host_quit_soon.load() ? std::chrono::seconds(4) : std::chrono::seconds(10)))
            close_now("the game hasn't finished powering off: closing");
#if defined(QILIN_IOS) || defined(QILIN_ANDROID)
        // The app in the background (the display saw it at its poll): its sound pauses, the controls let go and
        // nothing is drawn (the system allows no GPU work there). A save under way is let finish first, three
        // seconds at the most (background.hpp); then the game parks at its next retrace with its time stopped
        // (os.hpp). In front again, it goes on where it was (the display makes its images again at the next
        // present). The settings menu, if open, keeps its own pause.
        if (display) {
            const rp::Background::Act act = background.look(
                {display->in_background(), rp::save_under_way(std::chrono::milliseconds(500)), rp::game_parked(), SDL_GetTicks()});
            if (act.enter) {  // (the menu's changes are saved already: set_background_step)
                controls.release_all(display.get());
                if (audio) audio->set_paused(true);
            }
            if (act.go_on) rt::log("the app is in the background while the game is saving: it finishes first");
            if (act.park) rp::request_background_pause(true);
            if (act.finish) {
                if (!rp::wait_for_saves(std::chrono::seconds(1))) rt::log("in the background: the game's save is still being written");
                if (renderer) renderer->save_now();  // (the pipelines made since the cache was last written)
                rt::flush_log();
            }
#if defined(QILIN_IOS)
            // (Also with the app gone and back within one poll, which nothing here saw.)
            if (act.over || !display->in_background()) qilin::host::ios::background_time(false);
#endif
            if (act.back) {
                rp::request_background_pause(false);
                if (audio && !focus_paused) audio->set_paused(false);
            }
            if (power_off_since && display->in_background()) closing_away = true;  // (that end would wait for a game that is parked)
            if (closing_away && !background.going_on()) close_now("closed in the background");
            if (display->in_background()) {
                // The save's frames are taken, as the game waits once two are queued, and drawn on the
                // way back: textures and copies later frames use come with them.
                if (!away_frames.empty() || background.going_on())
                    while (auto f = rp::gx::next_frame(0)) away_frames.push_back(std::move(f));
                SDL_Delay(background.going_on() ? 5 : 50);  // the system suspends the app meanwhile: this only runs on the way in and out
                continue;
            }
        }
#endif
        // A controller that was playing unplugged (its battery, a cable), or the computer slept (a laptop's
        // lid): the settings menu opens over the paused game, rather than the game going on without the
        // player ([controls] pause_on_disconnect, pause_asleep). (From Punch-Out!! QilinRecomp.)
        if (display && menu) {
            const int joined = display->joined_pads();
            if (joined < joined_pads && settings.pause_on_disconnect && !menu->is_active() && !rp::replay()) {
                rt::log("a controller that was playing was disconnected: the settings menu opens (pause_on_disconnect)");
                menu->request_toggle();
                menu->notify("A controller was disconnected: the game is paused. Connect it again, then close this menu (Esc).");
            }
            joined_pads = joined;
#if !defined(QILIN_IOS) && !defined(QILIN_ANDROID)  // (there the app's own pause and resume do it)
            const bool slept = sleep_watch.woke(qilin::host::slept_ms()), dark = qilin::host::screen_went_dark();
            if ((slept || dark) && settings.pause_asleep && !menu->is_active() && !rp::replay()) {
                rt::log("%s: the settings menu opens (pause_asleep)", slept ? "the computer slept" : "the screen went dark");
                menu->request_toggle();
                menu->notify(slept ? "The computer slept: the game is paused. Close this menu (Esc) to go on."
                                   : "The screen went dark: the game is paused. Close this menu (Esc) to go on.");
            }
#endif
        }
        // Full screen as last left (F11, Alt+Enter), kept for the next start.
        if (display && display->take_fullscreen_changed() && display->fullscreen() != settings.fullscreen) {
            settings.fullscreen = display->fullscreen();
            // (By the file worker: its sync held up this thread, which presents.)
            qilin::rt::file_worker().post([settings_folder = data, settings_copy = settings] {
                if (!rp::save_settings(settings_folder, settings_copy)) qilin::rt::log("the settings can't be saved");
            });
        }
        if (menu) {
#if defined(QILIN_ANDROID)
            if (rp::android_touch::take_menu_request()) menu->request_toggle();  // (the app's Settings button)
#endif
            menu->tick();
            // A save that couldn't be written (nand.cpp): on screen, with what to do about it.
            if (const std::string warning = rp::take_save_warning(); !warning.empty()) menu->notify(warning, 30000);
            menu->disc_away(rp::disc_folder_away());
#if defined(QILIN_ANDROID)
            // The open menu has every touch: the overlay hides, and holds nothing for the game.
            rp::android_touch::update_ui(menu->is_active(), menu->is_active());
#endif
            if (menu->quit_requested() && !std::exchange(menu_quit_taken, true)) leave("quit from the settings menu");
            if (menu->take_controls_changed()) controls.look_up(settings, display.get());
            if (menu->take_reload_textures()) apply_texture_packs(true);  // (read now; drawn from once the menu closes)
            qilin::host::rest_screen(menu->is_open() || focus_paused);  // (the game and its sound wait: the screen may go off)
            // (The device asked for silence for as long as the menu stood open, and kept the sound chip awake.
            // The first touch starts it again, before the menu can be closed.)
            if (const bool alone = menu->left_alone() || focus_paused; menu->is_open() ? alone != sound_rests : sound_rests) {
                sound_rests = menu->is_open() && alone;
                if (audio) audio->set_paused(sound_rests || focus_paused);
            }
            if (menu->is_open()) {  // the game is parked: the last picture, with the menu over it
                controls.release_all(display.get());
                if (menu->resting()) {  // nothing to show anew: until the next input, or its next look
                    display->rest(100);
                    continue;
                }
                display->present_again();
                report_timing(display.get(), menu.get(), audio.get(), std::chrono::steady_clock::now());  // (F3's lines, live under the menu too)
                if (!settings.vsync) SDL_Delay(8);  // without vsync the menu needn't spin
                continue;
            }
        }
#if !defined(QILIN_IOS)  // (iPadOS: out of the front is the background, above)
        // [display] pause_unfocused: another window (Android: another app) has the focus, the game parks (its time stopped,
        // its sound paused) as for the menu, the last picture kept on screen; back when it has the focus again.
        if (display && display->sdl_window()) {
            // (Not while the game powers off, or finishes a save before a restart: it never would.)
            // (Not before the first picture: it would stand on a black screen, with nothing to say why.)
            const bool away = settings.pause_unfocused && !display->focused() && !rp::replay() && !power_off_since && !(menu && menu->restarting()) &&
                              (focus_paused || g_pictures_shown);
            if (away != focus_paused) {
                focus_paused = away;
                rp::request_focus_pause(away);
                if (audio) audio->set_paused(away);
#if defined(QILIN_ANDROID)
                if (menu) menu->pause_note(away ? "Paused: another app is in front. Touch the picture to go on." : "");
#else
                if (menu) menu->pause_note(away ? "Paused: another window is in front." : "");
#endif
                rt::log(away ? "the window lost the focus: the game is paused (pause_unfocused)" : "the window has the focus: the game goes on");
            }
            if (focus_paused) {
                controls.release_all(display.get());
                display->present_again();
                display->rest(500);  // (a still picture: twice a second, and at once when something comes)
                continue;
            }
        }
#endif
        if (renderer) {
            const RendererSettings current{settings.anisotropy, settings.lod_bias, settings.true_color, settings.msaa,
                                           settings.fsr3, settings.fsr3_frame_generation, settings.sharpness};
            if (applied_renderer_settings != current) {
                renderer->set_anisotropy(current.anisotropy);
                renderer->set_lod_bias(float(current.lod_bias) / 4.0f);
                renderer->set_true_color(current.true_color);
                renderer->set_msaa(current.msaa);
                renderer->set_fsr3(current.fsr3, current.frame_generation, float(current.sharpness) / 100.0f);
                applied_renderer_settings = current;
            }
        }
        apply_texture_packs();
        rp::enhance::set_draw_distance(settings.draw_distance);
        if (display) {  // the picture's shape and the HUD's place, as they are now (auto: the window's own)
            float screen_shape = console_shape;
            if (settings.aspect_auto) {
                int ww = 0, wh = 0;
                if (auto* w = static_cast<SDL_Window*>(display->sdl_window())) SDL_GetWindowSizeInPixels(w, &ww, &wh);
                if (wh > 0) screen_shape = float(ww) / float(wh);
            }
            const HudSettings current{rp::aspect_ratio(settings, screen_shape, console_shape), settings.hud,
                                      settings.hud_placement, settings.hud_inset_x, settings.hud_inset_y};
            if (applied_hud_settings != current) {
                rp::enhance::set_aspect(current.shape, console_shape, current.place);
                rp::enhance::set_hud_insets(settings);
                applied_hud_settings = current;
            }
        }
        rp::g_speakers_spread = settings.speaker_spread;
        rp::g_speakers_on = settings.speaker;  // (read by the guest's sound thread: a bool, set from here alone)
        // The players' Wii Remotes (without a display, --headless: the scripted presses and pointer alone).
        if (!rp::replay()) controls.update(settings, display.get(), rp::frame_count() / double(rp::retrace_hz()));  // (game time: see the top)
        {  // where the remotes point, for the cursor the game draws there (hud.hpp's set_aim)
            std::array<rp::RemoteInput, rp::kRemotes> aims;
            {
                const std::lock_guard l(rp::g_input_lock);
                aims = rp::g_remote_input;
            }
            for (unsigned i = 0; i < rp::kRemotes; ++i) {
                float gx = 0, gy = 0;
                rp::hud::picture_to_guest(aims[i].point_x, aims[i].point_y, gx, gy);
                rp::hud::set_aim(i, gx, gy, aims[i].present && aims[i].pointer_on);
            }
        }
        if (!renderer) {  // headless: nothing shows the frames, so they're only waited for, not converted
            if (replay_ended.load(std::memory_order_acquire)) {  // RP_REPLAY_RETRACES: nothing left to show, so out (it went on for ever)
                rp::before_exit();
                rt::flush_log();
                std::fflush(nullptr);
                std::_Exit(0);
            }
            if (audio) report_timing(nullptr, nullptr, audio.get(), std::chrono::steady_clock::now());  // (RP_AUDIO: the sound queue's numbers)
            uint32_t xfb, w, h;
            rp::take_xfb(&sequence, 10, xfb, w, h);
            continue;
        }
        // RP_SPECIALIZE_FROM=<seconds of game time>: the ubershader until
        // then (for comparing the two on the same scene).
        static const double specialize_from = [] {
            return rt::env_finite_real("RP_SPECIALIZE_FROM").value_or(-1.0);
        }();
        if (specialize_from >= 0) renderer->set_specialization(rp::frame_count() / double(rp::retrace_hz()) >= specialize_from);
        // The frame rate (interp.hpp): the game's own, or pictures between its frames at the
        // display's rate (or as fast as they draw, without vsync). The display's refresh as last
        // looked at (below), or RP_PRESENT_HZ's stand-in.
        double present_hz = 0;
        bool unlimited = false, between = false, own_rate = false;
        if (can_interpolate) {
            present_hz = present_hz_override > 0 ? present_hz_override : rp::g_display_hz.load(std::memory_order_relaxed);
            // The player's own number: paced by the clock below, and with vsync no more than the display's.
            own_rate = settings.frame_rate == rp::FrameRate::own && present_hz_override <= 0 &&
                       (present_hz <= 0 || !display->picture().vsync || double(settings.frame_rate_hz) < present_hz - 0.5);
            if (own_rate) present_hz = double(settings.frame_rate_hz);
            {  // (what the GPU can't do of them is given up for a while: between_load.hpp)
                static std::pair<rp::FrameRate, unsigned> chosen{settings.frame_rate, settings.frame_rate_hz};
                if (const std::pair now{settings.frame_rate, unsigned(settings.frame_rate_hz)}; now != chosen) chosen = now, g_between_load.reset();
            }
            const double full_hz = settings.frame_rate == rp::FrameRate::unlimited ? 2.0 * rp::retrace_hz() : present_hz;
            const bool asked = !rp::phone::ease_off() && settings.frame_rate != rp::FrameRate::original && display->sdl_window() && !rp::replay() && full_hz > double(rp::retrace_hz()) + 0.5;
            g_between_asked = {asked ? renderer.get() : nullptr, full_hz};
            const unsigned share = settings.frame_rate == rp::FrameRate::unlimited ? 1 : g_between_load.share();
            if (share > 1) present_hz /= share, own_rate = true;  // (by the clock below, as a number of the player's own)
            const rp::FrameRate rate = g_between_load.off() || rp::phone::ease_off() ? rp::FrameRate::original : settings.frame_rate == rp::FrameRate::own ? rp::FrameRate::display : settings.frame_rate;
            rp::interp::set_frame_rate(rate, present_hz);
            unlimited = rate == rp::FrameRate::unlimited;
            // At the display's rate on a display no faster than the game, there is no picture to insert.
            between = !rp::replay() && (unlimited || (rate == rp::FrameRate::display && present_hz > double(rp::retrace_hz()) + 0.5));
        }
        if (between != was_between) {
            renderer->discard_held();
            beat.forget(), seen_at.forget(), next_present_ns = 0;
            rt::log(between ? "frame rate: pictures between the game's frames (%s)" : "frame rate: the game's own%s",
                    !between ? "" : unlimited ? "unlimited, no vsync" : own_rate && settings.frame_rate == rp::FrameRate::own ? "the player's own number" : "the display's refresh rate");
            was_between = between;
        }
        if (unlimited && display->sdl_window() && display->picture().vsync) {  // unlimited presents without waiting for the retrace
            qilin::host::Picture p = display->picture();
            p.vsync = false;
            display->set_picture(p);
            was_unlimited = true;
        } else if (!unlimited && was_unlimited) {  // and back to the settings' own
            display->set_picture(rp::picture_of(settings));
            was_unlimited = false;
        }
        bool frame_came = false;
        // Draw what the guest recorded, then show what VI shows.
        // A frame drawn by `draw`, timed: one taking 100 ms or more is said (also one kept for
        // pictures between frames, which was drawn untimed).
        const auto draw_timed = [&](bool kept, auto&& draw) {
            // A frame that takes long to draw holds the GPU thread up (two frames queue at most), and with
            // it a game waiting for that thread to catch up, and the game's sound: said, with the GPU's share.
            const auto& rs = rp::gx::recorder_stats();
            const uint64_t t0 = clock_ns(), gpu0 = rs.gpu_wait_ns.load(std::memory_order_relaxed),
                           images0 = rs.images_made.load(std::memory_order_relaxed),
                           images_ns0 = rs.images_ns.load(std::memory_order_relaxed),
                           textures0 = rs.textures_made.load(std::memory_order_relaxed),
                           textures_ns0 = rs.textures_ns.load(std::memory_order_relaxed),
                           composites0 = rs.composites_made.load(std::memory_order_relaxed),
                           other_size0 = rs.images_other_size.load(std::memory_order_relaxed),
                           spares0 = rs.gpu_spares.load(std::memory_order_relaxed);
            const qilin::host::ImageCreateTimes parts0 = qilin::host::image_create_times();
            draw();
            if (const uint64_t took = clock_ns() - t0; took >= 100'000'000u) {
                const qilin::host::ImageCreateTimes parts = qilin::host::image_create_times();
                const auto ms = [](uint64_t ns) { return static_cast<unsigned long long>(ns / 1000000); };
                rt::log("renderer: a frame took %llu ms to draw%s (%llu of them waiting for the GPU; %llu images made, "
                        "in %llu ms; %llu of them textures, in %llu ms; %llu textures with copies drawn over them; "
                        "%llu made with a spare of another size there, of %llu spares; the driver's images %llu ms, "
                        "their memory %llu ms (%llu MB; %llu with memory of their own, %llu shared blocks made), their views %llu ms; %llu images destroyed, in %llu ms)",
                        ms(took), kept ? " (kept for pictures between frames)" : "", ms(rs.gpu_wait_ns.load(std::memory_order_relaxed) - gpu0),
                        static_cast<unsigned long long>(rs.images_made.load(std::memory_order_relaxed) - images0),
                        ms(rs.images_ns.load(std::memory_order_relaxed) - images_ns0),
                        static_cast<unsigned long long>(rs.textures_made.load(std::memory_order_relaxed) - textures0),
                        ms(rs.textures_ns.load(std::memory_order_relaxed) - textures_ns0),
                        static_cast<unsigned long long>(rs.composites_made.load(std::memory_order_relaxed) - composites0),
                        static_cast<unsigned long long>(rs.images_other_size.load(std::memory_order_relaxed) - other_size0),
                        static_cast<unsigned long long>(spares0), ms(parts.image_ns - parts0.image_ns),
                        ms(parts.memory_ns - parts0.memory_ns), static_cast<unsigned long long>((parts.bytes - parts0.bytes) >> 20),
                        static_cast<unsigned long long>(parts.own - parts0.own), static_cast<unsigned long long>(parts.blocks - parts0.blocks),
                        ms(parts.view_ns - parts0.view_ns), static_cast<unsigned long long>(parts.destroyed - parts0.destroyed),
                        ms(parts.destroy_ns - parts0.destroy_ns));
            }
        };
        main_doing("waiting for the game's frame, or drawing it");
        looked_ns = clock_ns();
        for (int i = 0; i < 2; ++i)  // what's queued (two at most), then on to showing
            if (auto f = waiting_frame ? std::move(waiting_frame) : !away_frames.empty() ? take_away() : rp::gx::next_frame(between ? 0 : i == 0 ? 4 : 0, vi_ahead)) {
                if (of_lost_device(f)) continue;
                for (const auto& c : f->copies)
                    if (c.to_xfb) remember_widening(c.dest, f->widening);
                if (between) {  // drawn as ever, and kept: the pictures until the next one are blended towards it
                    if (f->captured) rt::log("RP_DFF: no picture of the captured frame while pictures between frames are on (frame_rate)");
                    const auto last = std::find_if(f->copies.rbegin(), f->copies.rend(), [](const auto& c) { return c.to_xfb; });
                    held_last_xfb = last == f->copies.rend() ? std::nullopt : std::optional{last->dest};
                    const uint64_t ended_ns = f->ended_ns;
                    draw_timed(true, [&] { renderer->render_held(std::move(f)); });
                    beat.frame(ended_ns, rp::interp::tick_ns()), frame_came = true;
                    continue;
                }
                draw_timed(false, [&] { renderer->render(*f); });
                if (hashes && display) {  // RP_PICTURE_HASHES: each frame's own picture (its last copy to an XFB)
                    const rp::gx::Copy* last = nullptr;
                    for (const auto& c : f->copies)
                        if (c.to_xfb) last = &c;
                    if (const qilin::host::Image* x = last ? renderer->xfb(last->dest) : nullptr) {
                        renderer->set_shown(x);
                        display->present_image(x->image, x->view, x->width, x->height, aspect_for(last->dest), x->height / renderer_scale, rp::kXfbLayout);
                        hashes->picture(f->retrace, f->serial, display->read_back());
                    }
                }
                if (f->captured && display) {  // RP_DFF: our picture of the captured frame, beside it
                    for (const auto& c : f->copies)
                        if (const qilin::host::Image* x = c.to_xfb ? renderer->xfb(c.dest) : nullptr) {
                            renderer->set_shown(x);
                            display->present_image(x->image, x->view, x->width, x->height, aspect_for(c.dest), x->height / renderer_scale, rp::kXfbLayout);
                            const std::vector<uint8_t> px = display->read_back();
                            std::string name = qilin::utf8_path(rt::environment_path("RP_DFF"));
                            name = name.substr(0, name.rfind('@')) + ".ppm";
                            if (rt::write_ppm(qilin::native_path(name), px, 1280, 720, 1280, 720))
                                rt::log("RP_DFF: our picture of the frame: %s", name.c_str());
                            else
                                rt::log("RP_DFF: can't write %s", name.c_str());
                        }
                }
                renderer->finished(std::move(f));  // (kept for FSR 3's motion, else back to the recorder)
            }
            else break;
        if (replay_ended.load(std::memory_order_acquire)) {  // the frames drawn before the end, then out
            if ((waiting_frame = rp::gx::next_frame(500))) continue;
            rt::log("RP_REPLAY_RETRACES: every frame shown");
            if (menu) menu->finish_pending_capture();
            rp::before_exit();
            qilin::rt::flush_log();
            std::fflush(nullptr);
            std::_Exit(0);
        }
        // Every second: the retrace rate follows the display (it may have moved, or changed mode).
        if (display) {
            static auto next_match = std::chrono::steady_clock::time_point{};
            auto t = std::chrono::steady_clock::now();
            if (t >= next_match) {
                next_match = t + std::chrono::seconds(1);
#if defined(QILIN_ANDROID)
                wish_refresh(settings.frame_rate != rp::FrameRate::original,
                             settings.frame_rate == rp::FrameRate::own ? double(settings.frame_rate_hz) : 0.0, rp::retrace_hz());
#endif
                match_retrace_to_display(*display);
                follow_window(false);
                t = std::chrono::steady_clock::now();
            }
            // Every second: frame timing for F3, also logged every five seconds.
            report_timing(display.get(), menu.get(), audio.get(), t);
        }
        main_doing("showing the picture");
        uint32_t xfb, w, h;
        const bool vi_new = rp::take_xfb(&sequence, 0, xfb, w, h);
        if (vi_new) vi_xfb = xfb, vi_h = h;
        // Pictures between frames (Mario Kart's pacing): one a pass, each at the phase of the
        // moment it will be seen, from the frame before (just above 0) to the newest (1, a tick
        // after it came). Not while VI shows nothing or before a frame is held: then, and at the
        // game's own rate, the path below, which shows each frame as VI shows it and nothing else.
        const rp::gx::Frame* newest = between ? renderer->held() : nullptr;
        bool presented = false;
        if (newest && vi_xfb) {
            const bool vsynced = !own_rate && display->sdl_window() && display->picture().vsync && !display->picture().variable_refresh;
            uint64_t now = clock_ns(), seen = now;
            const rp::interp::SeenAt seen_before = seen_at;  // (a pass that shows nothing takes no vblank)
            if (unlimited) {
                // as fast as they draw
            } else if (vsynced) {
                // The present itself waits for the display; the picture is seen at the next vblank.
                uint64_t vblank = 0, period = 0;
                // The first vblank from now: DWM's may be one still ahead (priority.cpp), which is that one
                // itself, not a refresh after it (that put every picture's phase a whole refresh late).
                // Elsewhere (Linux, macOS), the display's own clock from when the last present reached
                // the screen: the picture's phase was taken as of now, up to a refresh before it's seen.
                if ((rp::display_vblank(vblank, period) || display->vblank_estimate(vblank, period)) && period)
                    seen = seen_at(now >= vblank ? vblank + ((now - vblank) / period + 1) * period : vblank - (vblank - now) / period * period, period);
            } else {
                // No vsync, or no window: a clock at the display's rate (60 if that isn't known). With
                // variable refresh, 3% under its fastest: presented at the fastest itself, a picture
                // now and then came before the display was ready and waited a whole refresh (or tore),
                // the stutter variable refresh is there to take away.
                const bool vrr = !own_rate && display->sdl_window() && display->picture().variable_refresh;
                const double rate = (present_hz > 0 ? present_hz : 60.0) * (vrr ? 0.97 : 1.0);
                const uint64_t period = static_cast<uint64_t>(1e9 / rate);
                if (next_present_ns == 0 || now > next_present_ns + 4 * period) next_present_ns = now;  // the start, or after a stall
                // Until the present: a frame that comes meanwhile is drawn at once (the pass
                // again, the present still at its time). That wait may end half a millisecond late.
                if (now + 1'500'000 < next_present_ns && (waiting_frame = rp::gx::next_frame(unsigned((next_present_ns - now - 500'000) / 1'000'000)))) continue;
                looked_ns = now = clock_ns();
                // Slept to shortly before it, then yielded to it: at 144 Hz and up a plain sleep made the
                // pictures uneven. By a high-resolution timer on Windows, to within half a millisecond
                // (a quarter elsewhere): the plain sleep's millisecond and a half of yielding at each
                // picture kept a core busy a fifth of the time at 144 Hz.
                if (now < next_present_ns) rp::sleep_shortly_before(next_present_ns - now);
                while (clock_ns() < next_present_ns) std::this_thread::yield();
                seen = next_present_ns;
                next_present_ns += period;
            }
            // (At the frame before itself, or before that: just past it.)
            const double phase = std::max(1.0 / 64.0, beat.phase(std::min(looked_ns, seen), seen, rp::interp::tick_ns(), rp::interp::steps()));
            const qilin::host::Image* x = phase < 1.0 ? renderer->render_between(float(phase)) : nullptr;
            float picture_aspect = console_shape * newest->widening;
            if (!x) {  // the newest frame itself (its phase has come, or it can't be blended): its own picture
                x = renderer->xfb(held_last_xfb.value_or(vi_xfb));
                if (!x) x = renderer->xfb(vi_xfb), picture_aspect = aspect_for(vi_xfb);
                shown_phase = 1.0;
            } else {
                shown_phase = phase;
            }
            if (!x) {  // (no picture of it yet)
                seen_at = seen_before;
                continue;
            }
            renderer->set_shown(x);  // (kept for the menu: renderer.hpp)
            presented = display->present_image(x->image, x->view, x->width, x->height, picture_aspect, vi_h ? vi_h : x->height / renderer_scale, rp::kXfbLayout);
            shown_image = x;
            if (presented) now_shown(picture_aspect);
            if (presented) ++g_pictures_shown;
            else seen_at = seen_before;
            if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
            if (presented && frame_came) steer_to_vblank();
        } else {
            if (!vi_new) {
                if (between) std::this_thread::sleep_for(std::chrono::milliseconds(1));  // (frames aren't waited for above)
                continue;
            }
            shown_phase = 1.0;
            if (const qilin::host::Image* x = xfb ? renderer->xfb(xfb) : nullptr) {
                renderer->set_shown(x);  // (kept for the menu: renderer.hpp)
                const float aspect = aspect_for(xfb);
                presented = display->present_image(x->image, x->view, x->width, x->height, aspect, h, rp::kXfbLayout);
                shown_image = x;
                if (presented) now_shown(aspect);
                if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
                if (presented) steer_to_vblank();
            } else {
                // (Just after a lost device: this frame buffer's picture isn't drawn again yet, and memory has none of it.)
                if (!losses.empty() && rp::frame_count() - drawing_again_at < 60) continue;
                uint64_t s2 = sequence - 1;
                if (rp::take_frame(&s2, 0, rgba, w, h)) {
                    if (renderer) renderer->set_shown(nullptr);
                    presented = display->present(w, h, rgba.data(), console_shape, h);
                    shown_image = nullptr, shown_w = w, shown_h = h;
                    if (presented) now_shown(console_shape);
                    if (menu && presented) menu->frame_shown();  // (F9: a capture takes it)
                }
            }
        }
        if (presented && !dump.empty() && ++shown % every == 0) {
            const auto write = [&](const char* name, std::vector<uint8_t> px, double phase) {
                char said[160];
                std::snprintf(said, sizeof said, "dumped %s at %.1f s of game time (phase %.3f)", name,
                              rp::frame_count() / double(rp::retrace_hz()), phase);
                dump_writer->push({dump / name, std::move(px), std::string(name) + ',' + std::to_string(sequence) + '\n', said});
            };
            char name[80];
            std::snprintf(name, sizeof name, "frame%05llu.ppm", static_cast<unsigned long long>(shown / every));
            write(name, display->read_back(), shown_phase);
            // RP_DUMP_BURST=n, with pictures between frames: the same two frames at phases 1/n
            // to n/n as well (whatever the clock says), for comparing a picture between with its
            // neighbours: frame00012_1of4.ppm ... The last is the newest frame itself. (Mario Kart's.)
            if (const rp::gx::Frame* kept = between && dump_burst > 1 && vi_xfb ? renderer->held() : nullptr) {
                for (uint32_t k = 1; k <= dump_burst; ++k) {
                    const double phase = double(k) / double(dump_burst);
                    const qilin::host::Image* x = k < dump_burst ? renderer->render_between(float(phase)) : nullptr;
                    const bool blended = x != nullptr;
                    if (!x) {
                        x = renderer->xfb(held_last_xfb.value_or(vi_xfb));
                    }
                    if (!x) break;
                    renderer->set_shown(x);
                    if (!display->present_image(x->image, x->view, x->width, x->height, console_shape * kept->widening,
                                                vi_h ? vi_h : x->height / renderer_scale, rp::kXfbLayout)) continue;
                    std::snprintf(name, sizeof name, "frame%05llu_%uof%u%s.ppm", static_cast<unsigned long long>(shown / every), k,
                                  dump_burst, blended || k == dump_burst ? "" : "_unblended");
                    write(name, display->read_back(), phase);
                }
            }
        }
    } catch (const qilin::host::DeviceLost& lost) {
        draw_again(lost.call);
    }
}

#if defined(QILIN_IOS)
namespace {
namespace fs = std::filesystem;

// The game's data on iPadOS. There's no command line: it's the one extracted
// disc in the app's Documents, where the Mac app's "Play on iPad" copies the
// folder the player chose (as Documents/<its name>/...) and the Files app
// shows it (On My iPad, the game's name). A folder is one if `qilin identify` would
// take it: sys/main.dol in it. Also taken: the folder of a disc's partitions
// (DATA/sys/main.dol inside: Dolphin's "Extract Entire Disc" makes one), and
// the disc's own sys and files copied straight into Documents. Names
// starting with a dot (the Mac's "._" files) are skipped. None, more than
// one, or one without the rest of the disc: a message saying what to do,
// and "Check again". Empty in the self test.
fs::path disc_folder_in(const fs::path& dir) {
    std::error_code ec;
    if (fs::is_regular_file(dir / "sys" / "main.dol", ec)) return dir;
    if (fs::is_regular_file(dir / "DATA" / "sys" / "main.dol", ec)) return dir / "DATA";
    return {};
}

std::string disc_in_documents() {
    const fs::path documents = qilin::host::ios::documents();
    for (;;) {
        std::vector<fs::path> found;
        std::error_code ec;
        if (const fs::path here = disc_folder_in(documents); !here.empty()) found.push_back(here);
        for (fs::directory_iterator it(documents, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = qilin::utf8_path(it->path().filename());
            if (name.empty() || name[0] == '.' || name == "sys" || name == "files" || name == "root" || name == "DATA") continue;
            std::error_code type_ec;
            if (!it->is_directory(type_ec)) continue;
            if (const fs::path disc = disc_folder_in(it->path()); !disc.empty()) found.push_back(disc);
        }
        std::sort(found.begin(), found.end());
        const auto shown = [&](const fs::path& p) {
            const fs::path rel = p.lexically_relative(documents);
            return rel.empty() || rel == "." ? std::string("the app's own folder") : qilin::utf8_path(rel);
        };
        std::string title, text;
        const rp::Game& g = rp::game();
        const std::string app = std::string("On My iPad, ") + g.title;
        if (found.size() == 1) {
            const fs::path& disc = found[0];
            std::error_code e1, e2, e3;
            if (fs::is_regular_file(disc / "sys" / "boot.bin", e1) && fs::is_regular_file(disc / "sys" / "fst.bin", e2) &&
                fs::is_directory(qilin::disc_assets(disc), e3))
                return qilin::utf8_path(disc);
            title = "The disc isn't all there";
            text = shown(disc) + " has the game's main.dol but not the rest of the disc (sys/boot.bin, sys/fst.bin and files). Copy "
                   "the whole folder you extracted the disc into (the Files app: " + app + "; a copy may still be on its "
                   "way), then press Check again.";
        } else if (found.empty()) {
            title = "No game data";
            text = std::string("No extracted disc here yet. ") + g.title + " is built from your own disc (" + g.region + ", " + g.id +
                   ", revision " + std::to_string(g.revision) + "): the folder you extracted it into with Dolphin, the one holding sys "
                   "and files, goes in this app's folder. The Mac app's \"Play on iPad\" copies it there; or use the Files app (" + app +
                   "). Then press Check again.";
        } else {
            title = "More than one disc";
            text = "There's more than one extracted disc in this app's folder:";
            for (const fs::path& f : found) text += " " + shown(f) + ",";
            text.back() = '.';
            text += " Leave only one there (the Files app: " + app + "), then press Check again.";
        }
        if (qilin::host::ios::self_test()) {
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: no game data: %s\n", text.c_str());
            return {};
        }
        if (!qilin::host::ios::ask(title.c_str(), text.c_str(), "Check again", "Quit")) {
            qilin::rt::flush_log();
            std::fflush(nullptr);
            std::_Exit(0);
        }
    }
}

std::string g_program, g_disc;
char* g_args[3];

}  // namespace

int main(int argc, char** argv) {
    qilin::host::set_app(rp::game().exe, rp::game().title);
    static const std::string log_name = std::string(rp::game().exe) + ".log", old_log_name = std::string(rp::game().exe) + ".old.log";
    qilin::host::ios::start(log_name.c_str(), old_log_name.c_str());
    qilin::rt::on_fatal(qilin::host::ios::show_fatal);
    g_disc = disc_in_documents();
    if (qilin::host::ios::self_test()) {
        // What the game needs of the system before its window: the guest's
        // 4 GB of address space (rt::init's), MEM1 and MEM2 backed in it.
        qilin::rt::GuestMemory memory;
        if (memory.reserve() && memory.commit(0x80000000u, 24u << 20) && memory.commit(0x90000000u, 64u << 20))
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: 4 GB reserved, MEM1 and MEM2 backed\n");
        else
            std::fprintf(stderr, "QILIN_IOS_SELFTEST: guest memory: can't reserve 4 GB of address space\n");
        qilin::host::ios::self_test_display();
    }
    g_program = argc > 0 && argv[0] ? argv[0] : rp::game().exe;
    g_args[0] = g_program.data(), g_args[1] = g_disc.data(), g_args[2] = nullptr;
    // On a stack as large as Windows gives the desktop game (iOS gives the
    // main thread 1 MB): the renderer, the menu and MoltenVK's shader
    // translation run there.
    return qilin::host::ios::run_on_big_stack([](void*) {
        try {
            return run(2, g_args);
        } catch (const std::exception& e) {  // nothing may be thrown past the stack's switch
            qilin::rt::fatal(nullptr, "%s", e.what());
        } catch (...) {
            qilin::rt::fatal(nullptr, "an exception nobody caught");
        }
    }, nullptr, 16u << 20);
}
#endif

#if defined(QILIN_ANDROID)
// Android: GameActivity (tools/player-kit/android) passes the extracted disc's
// folder, which its launcher copied into the app's files. The game in
// landscape; the main loop's own pause in the background (SDL's would block
// this thread inside its event poll); a touch is the mouse too (the pointer,
// and the settings menu's clicks); a fatal error in a dialog before the app
// closes. Android starts this on a thread with a small stack: the game runs on
// one of 16 MB, as Windows gives the desktop game, with SDL's video started
// there (its window and Vulkan surface stay on that thread).
int main(int argc, char** argv) {
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
    qilin::rt::on_fatal([](const char* message) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, rp::game().title, message, nullptr); });
    struct Start {
        int argc;
        char** argv;
        int result;
    } start{argc, argv, 1};
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) qilin::rt::fatal(nullptr, "can't set up the game's thread");
    const int sized = pthread_attr_setstacksize(&attr, 16u << 20);
    pthread_t thread;
    const int created = sized == 0 ? pthread_create(&thread, &attr, [](void* arg) -> void* {
        auto& s = *static_cast<Start*>(arg);
        try {
            if (!SDL_Init(SDL_INIT_VIDEO)) qilin::rt::fatal(nullptr, "SDL can't start: %s", SDL_GetError());
            s.result = run(s.argc, s.argv);
        } catch (const std::exception& e) {
            qilin::rt::fatal(nullptr, "%s", e.what());
        } catch (...) {
            qilin::rt::fatal(nullptr, "an exception nobody caught");
        }
        return nullptr;
    }, &start) : sized;
    pthread_attr_destroy(&attr);
    if (created != 0) qilin::rt::fatal(nullptr, "can't start the game's thread (error %d)", created);
    if (pthread_join(thread, nullptr) != 0) qilin::rt::fatal(nullptr, "can't wait for the game's thread");
    return start.result;
}
#endif
