// The OS library's replacements (revolution/os, base, db): start-up, arenas,
// interrupts, caches, time. Arguments arrive in r3..., results go in r3 (and
// r4 for 64-bit values), as the EABI passes them.
#include "os.hpp"
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "audio.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <thread>
#include <cstring>
#include <mutex>
#include <condition_variable>
#include <string>
#include <vector>

#include "boot.hpp"
#include "gpu.hpp"
#include "guest_clock.hpp"
#include "priority.hpp"
#include "rom_font.hpp"
#include "sdk.hpp"
#include "qilin/rt/report.hpp"
#include "qilin/rt/needed_thread.hpp"

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

// ---- start-up
void DBInit(Cpu&) {}  // no debugger

// The arenas as OSInit leaves them on a retail console with no debugger:
// MEM1's from the linker's __ArenaLo (past the BSS and the stacks) to the end
// IOS gives, MEM2's as IOS gives it. Its other work (the caches, the
// interrupt and exception tables, the audio boot, the network's start) is
// the runtime's own or has nothing to do here.
void OSInit(Cpu&) {  // once: the game's constructors call it again
    static bool done = false;
    if (done) return;
    done = true;
    const uint32_t lo1 = sdk_required("__OSArenaLo"), hi1 = sdk_required("__OSArenaHi");
    const uint32_t lo2 = sdk_required("s_mem2ArenaLo"), hi2 = sdk_required("s_mem2ArenaHi");
    rt::poke32(lo1, (sdk_required("__ArenaLo") + 31) & ~31u);
    rt::poke32(hi1, rt::peek32(0x80003110u));  // MEM1 arena end, from IOS
    rt::poke32(lo2, rt::peek32(0x80003124u));
    rt::poke32(hi2, rt::peek32(0x80003128u));
    rt::log("OSInit: MEM1 arena %08X-%08X, MEM2 arena %08X-%08X", rt::peek32(lo1), rt::peek32(hi1), rt::peek32(lo2), rt::peek32(hi2));
    set_interrupts_enabled(true);  // as OSInit ends (OSEnableInterrupts)
}

void returns_zero(Cpu& c) { c.r[3] = 0; }
void OSGetConsoleType(Cpu& c) { c.r[3] = rt::peek32(0x8000002Cu); }  // retail Wii

const uint8_t* guest_bytes(uint32_t a, uint32_t n);  // (below: wholly inside MEM1 or MEM2, else null)

// The C library's console output (printf, puts, and OSReport where a build keeps it). MSL's
// __write_console sends it to the debug serial port (EXI's UART: InitializeUART, WriteUARTN) on a
// development console only; on a retail one, which this port's Wii is (OSGetConsoleType), it goes to
// MetroTRK's __TRK_write_console, the debugger's. That was replaced by a call that dropped it, so
// nothing the game printed reached the log. Both come here: the game's own log, kept as lines with a
// prefix, without the CR of a CR LF. A line said again and again (a warning printed every frame,
// which filled the log) is logged once, then counted: every 1000 more, and the rest when another
// line comes.
std::string g_console, g_console_last;
bool g_console_said = false;  // g_console_last holds a line logged
uint32_t g_console_repeats = 0, g_console_counted = 0;
void console_line(std::string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (g_console_said && line == g_console_last) {
        if (++g_console_repeats - g_console_counted >= 1000) {
            rt::log("game: (the line above %u times more so far)", g_console_repeats);
            g_console_counted = g_console_repeats;
        }
        return;
    }
    if (g_console_repeats != g_console_counted)
        rt::log("game: (the line above %u times more)", g_console_repeats - g_console_counted);
    rt::log("game: %s", line.c_str());
    g_console_last = std::move(line);
    g_console_said = true;
    g_console_repeats = g_console_counted = 0;
}
void console_write(uint32_t buffer, uint32_t count) {
    count = std::min<uint32_t>(count, 1u << 20);
    const uint8_t* const p = count ? guest_bytes(buffer, count) : nullptr;
    if (!p) return;  // (nothing, or a buffer outside memory: not read)
    g_console.append(reinterpret_cast<const char*>(p), count);
    size_t start = 0;
    for (size_t nl; (nl = g_console.find('\n', start)) != std::string::npos; start = nl + 1)
        console_line(g_console.substr(start, nl - start));
    g_console.erase(0, start);
    // Output that never ends its line is logged in pieces, rather than kept for the whole run.
    if (g_console.size() > 4096) {
        console_line(std::move(g_console));
        g_console.clear();
    }
}
void InitializeUART(Cpu& c) { c.r[3] = 0; }  // (baud) -> 0: ready
void WriteUARTN(Cpu& c) {                    // (buffer, count) -> 0
    console_write(c.r[3], c.r[4]);
    c.r[3] = 0;
}
// (file handle, buffer, size_t* count, idle function) -> 0: all of it written (the count left as it is).
void TRKWriteConsole(Cpu& c) {
    if (c.r[5]) console_write(c.r[4], rt::peek32(c.r[5]));
    c.r[3] = 0;
}

void OSRegisterVersion(Cpu& c) { rt::log("%s", guest_string(c.r[3], 256).c_str()); }

void OSPanic(Cpu& c) {  // OSPanic(file, line, format, ...): the message as the console would print it
    const std::string file = guest_string(c.r[3], 256), message = format_guest(c, c.r[5], 6);
    rt::fatal(&c, "OSPanic in %s:%u: %s", file.c_str(), c.r[4], message.c_str());
}

// ---- the reset and power buttons (press_power_button, os.hpp): the window's close is POWER.
// Atomic: the host's thread reads whether there is a callback to press for.
std::atomic<uint32_t> g_reset_cb{0}, g_power_cb{0};
std::atomic<bool> g_reset_pressed{false}, g_power_pressed{false};
void OSSetResetCallback(Cpu& c) { c.r[3] = g_reset_cb.exchange(c.r[3]); }
void OSSetPowerCallback(Cpu& c) { c.r[3] = g_power_cb.exchange(c.r[3]); }
// At a safe point: a press since the last one becomes the button's interrupt, which calls the
// callback set then (none, if the game has taken it away meanwhile).
void post_button(std::atomic<bool>& pressed, std::atomic<uint32_t>& callback) {
    if (!pressed.load(std::memory_order_relaxed) || !pressed.exchange(false, std::memory_order_acq_rel)) return;
    post_interrupt([&callback](Cpu& c) {
        if (const uint32_t fn = callback.load(std::memory_order_relaxed)) guest_callback(c, fn, 0, 0);
    });
}
bool press_button(std::atomic<bool>& pressed, const std::atomic<uint32_t>& callback) {
    if (!callback.load(std::memory_order_relaxed)) return false;
    pressed.store(true, std::memory_order_release);
    wake_idle();  // (every thread may be waiting: the idle loop takes it at once; a busy loop at its next back edge)
    return true;
}

// ---- memory sizes, as IOS left them in low memory
void OSGetPhysicalMem2Size(Cpu& c) { c.r[3] = rt::peek32(0x80003118u); }
void OSGetConsoleSimulatedMem1Size(Cpu& c) { c.r[3] = rt::peek32(0x80003104u); }
void OSGetConsoleSimulatedMem2Size(Cpu& c) { c.r[3] = rt::peek32(0x8000311Cu); }

// ---- error handlers (crash screens for CPU exceptions): kept, never called;
// a fault in the guest stops the runtime with its own report.
uint32_t g_error_handlers[17] = {};
void OSSetErrorHandler(Cpu& c) {  // (error, handler) -> the previous handler
    const uint32_t e = c.r[3];
    if (e >= 17) rt::fatal(&c, "OSSetErrorHandler for error %u", e);
    const uint32_t was = g_error_handlers[e];
    g_error_handlers[e] = c.r[4];
    c.r[3] = was;
}

// ---- CPU registers (base)
uint32_t g_hid2 = 0xA0000000u;  // load/store quantised and paired singles on (__OSPSInit)
void PPCSync(Cpu&) {}
void PPCHalt(Cpu&) {  // where exit() ends
    rt::log("the game exited");
    before_exit();
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // other guest threads are parked on host threads: no static destructors
}
void PPCMfhid2(Cpu& c) { c.r[3] = g_hid2; }
void PPCMthid2(Cpu& c) { g_hid2 = c.r[3]; }

// ---- interrupts: one flag, as MSR[EE] is (os.hpp).
bool g_enabled = false;
// The interrupts posted and not yet taken, in order: a ring that grows and is kept. A std::deque
// allocated for nearly every one under MSVC (its blocks hold 16 bytes: one std::function each),
// so every retrace, alarm, DMA and callback was a heap allocation and a free on the game's thread.
class Pending {
public:
    bool empty() const { return count_ == 0; }
    void push(std::function<void(Cpu&)> work) {
        if (count_ == slots_.size()) grow();
        slots_[(head_ + count_) & (slots_.size() - 1)] = std::move(work);
        ++count_;
    }
    std::function<void(Cpu&)> pop() {  // (not empty)
        std::function<void(Cpu&)> work = std::move(slots_[head_]);
        slots_[head_] = nullptr;
        head_ = (head_ + 1) & (slots_.size() - 1);
        --count_;
        return work;
    }

private:
    void grow() {  // (a power of two, so the ring's index is a mask)
        std::vector<std::function<void(Cpu&)>> bigger(slots_.empty() ? 64 : slots_.size() * 2);
        for (size_t i = 0; i < count_; ++i) bigger[i] = std::move(slots_[(head_ + i) & (slots_.size() - 1)]);
        slots_.swap(bigger);
        head_ = 0;
    }
    std::vector<std::function<void(Cpu&)>> slots_;
    size_t head_ = 0, count_ = 0;
};
Pending g_pending;
struct Timer {
    std::function<void()> poll;
    std::function<uint64_t()> deadline;
    bool exact;
};
std::vector<Timer> g_timers;
bool g_in_interrupt = false;
void OSDisableInterrupts(Cpu& c) {
    c.r[3] = g_enabled;
    g_enabled = false;
}
void OSEnableInterrupts(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = true;
    deliver_restored(c);
    c.r[3] = was;
}
void OSRestoreInterrupts(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = c.r[3] != 0;
    deliver_restored(c);
    c.r[3] = was;
}

// ---- interrupt handlers, by the OS's numbering; a mask bit per interrupt,
// bit 31 for interrupt 0 (as __OSMaskInterrupts takes it). Masked at boot.
uint32_t g_handlers[32] = {};
uint32_t g_mask = 0xFFFFFFFFu;
void __OSSetInterruptHandler(Cpu& c) {  // (interrupt, handler) -> the previous handler
    const uint32_t n = c.r[3];
    if (n >= 32) rt::fatal(&c, "__OSSetInterruptHandler(%u)", n);
    const uint32_t was = g_handlers[n];
    g_handlers[n] = c.r[4];
    c.r[3] = was;
}
void __OSGetInterruptHandler(Cpu& c) { c.r[3] = c.r[3] < 32 ? g_handlers[c.r[3]] : 0; }
// The OS keeps the devices' own enables in step with its mask: for the DSP
// group (5 AI DMA, 6 ARAM, 7 DSP) those are bits of the DSP control register.
void __OSMaskInterrupts(Cpu& c) {  // (mask) -> the mask before
    const uint32_t was = g_mask;
    g_mask |= c.r[3];
    dsp_interrupt_enables(g_mask);
    c.r[3] = was;
}
uint32_t g_held = 0;  // raised while masked: the hardware's line stays up, so they arrive when unmasked
void __OSUnmaskInterrupts(Cpu& c) {
    const uint32_t was = g_mask;
    g_mask &= ~c.r[3];
    dsp_interrupt_enables(g_mask);
    for (uint32_t due = g_held & ~g_mask; due;) {
        const auto n = static_cast<uint32_t>(std::countl_zero(due));
        const uint32_t bit = 0x80000000u >> n;
        due &= ~bit;
        g_held &= ~bit;
        raise_interrupt(n);
    }
    c.r[3] = was;
}
// Contexts: the guest's thread switching is native, so only bookkeeping is left.
void OSSetCurrentContext(Cpu& c) { rt::poke32(0x800000D4u, c.r[3]); rt::poke32(0x800000C0u, c.r[3] & 0x3FFFFFFFu); }
void OSClearContext(Cpu&) {}
void OSRegisterShutdownFunction(Cpu&) {}

// The write-gather pipe's address register: bursts are sent as they fill, so
// its "data not yet sent" bit (0) always reads clear. Writing it resets the
// pipe, as on the hardware (Dolphin: GPFifo::ResetGatherPipe).
uint32_t g_wpar = 0;
void (*g_wpar_reset)() = nullptr;
void PPCMfwpar(Cpu& c) { c.r[3] = g_wpar & ~1u; }
void PPCMtwpar(Cpu& c) {
    g_wpar = c.r[3];
    if (g_wpar_reset) g_wpar_reset();
}

// ---- caches: the host's are coherent, so only dcbz's zeroing is left to do.
void nothing(Cpu&) {}
// (Memory has no cache here. What the game gives up in it the GPU may be about to write.)
void DCInvalidateRange(Cpu& c) { memory_given_to_gpu(c.lr); }
void DCZeroRange(Cpu& c) {
    const uint32_t start = c.r[3] & ~31u;
    const uint64_t end = (uint64_t{c.r[3]} + c.r[4] + 31) & ~uint64_t{31};
    if (!c.r[4]) return;
    // (A range outside MEM1 and MEM2, or one wrapping past 4 GB, was zeroed in the host's memory.)
    if (end - start > 0xFFFFFFFFu || !guest_range_ok(start, uint32_t(end - start)))
        rt::fatal(&c, "DCZeroRange(%08X, %u) is outside the console's memory", c.r[3], c.r[4]);
    std::memset(rt::guest_ptr(cached_view(start)), 0, size_t(end - start));  // (an uncached range at its cached view)
}

// ---- the locked cache: 16 KB at 0xE0000000 (the runtime backs it). Its DMA
// is a copy, done at once, so there's never a queue to wait for.
uint32_t blocks(uint32_t n) { return n == 0 ? 128 : n; }  // 0 means 128 blocks of 32 bytes
// The DMA takes main memory's physical address, as the SDK hands it over (masked to 0x1FFFFFFF): a
// pointer in the uncached mirror (0xC0000000, how the GPU's buffers are often named) works on the
// console, and was used here as it came, past the guest's memory. A range off the end of RAM or
// of the locked cache stops with the call's name rather than overrunning host memory.
uint32_t dma_memory(Cpu& c, const char* call, uint32_t address, uint32_t bytes) {
    const uint32_t a = (address & 0x1FFFFFFFu) | 0x80000000u, physical = a & 0x1FFFFFFFu;
    const bool mem1 = physical + uint64_t{bytes} <= 0x01800000u;
    const bool mem2 = physical >= 0x10000000u && physical + uint64_t{bytes} <= 0x14000000u;
    if (!mem1 && !mem2) rt::fatal(&c, "%s: %u bytes at %08X are outside MEM1 and MEM2", call, bytes, address);
    return a;
}
uint32_t locked_cache(Cpu& c, const char* call, uint32_t address, uint32_t bytes) {
    if (address < 0xE0000000u || address - 0xE0000000u + uint64_t{bytes} > 0x4000u)
        rt::fatal(&c, "%s: %u bytes at %08X are outside the locked cache (16 KB at E0000000)", call, bytes, address);
    return address;
}
void LCLoadBlocks(Cpu& c) {  // (destLC, srcAddr, blocks)
    const uint32_t n = 32 * blocks(c.r[5]);
    std::memmove(rt::guest_ptr(locked_cache(c, "LCLoadBlocks", c.r[3], n)), rt::guest_ptr(dma_memory(c, "LCLoadBlocks", c.r[4], n)), n);
}
void LCStoreBlocks(Cpu& c) {  // (destAddr, srcLC, blocks)
    const uint32_t n = 32 * blocks(c.r[5]);
    std::memmove(rt::guest_ptr(dma_memory(c, "LCStoreBlocks", c.r[3], n)), rt::guest_ptr(locked_cache(c, "LCStoreBlocks", c.r[4], n)), n);
}
void LCStoreData(Cpu& c) {  // (dest, srcLC, bytes) -> DMA transactions issued
    const uint32_t n = uint32_t((uint64_t{c.r[5]} + 31) / 32);  // (a count near 4 GB wrapped to none, past the bounds check)
    std::memmove(rt::guest_ptr(dma_memory(c, "LCStoreData", c.r[3], 32 * n)), rt::guest_ptr(locked_cache(c, "LCStoreData", c.r[4], 32 * n)), 32 * n);
    c.r[3] = (n + 127) / 128;
}

// ---- time: the time base counts at a quarter of the bus clock, from 1 January 2000 (time_base).
void OSGetTime(Cpu& c) {
    const uint64_t t = date_base();
    c.r[3] = static_cast<uint32_t>(t >> 32);
    c.r[4] = static_cast<uint32_t>(t);
}
void OSGetTick(Cpu& c) { c.r[3] = static_cast<uint32_t>(time_base()); }

// OSTicksToCalendarTime(ticks (r3:r4), OSCalendarTime* (r5)): the time base
// (from 1 January 2000) as a date. OSCalendarTime is ten words: sec, min,
// hour, mday (1-31), mon (0-11), year, wday (0 = Sunday), yday (0-365), msec,
// usec.
void OSTicksToCalendarTime(Cpu& c) {
    const int64_t ticks = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
    if (!guest_range_ok(c.r[5], 40))  // (ten words written through into the host's memory)
        rt::fatal(&c, "OSTicksToCalendarTime into %08X, outside the console's memory", c.r[5]);
    const uint32_t td = cached_view(c.r[5]);
    constexpr int64_t kPerSecond = int64_t(kTimerHz), kPerDay = kPerSecond * 86400;
    int64_t days = ticks / kPerDay, rest = ticks % kPerDay;
    if (rest < 0) rest += kPerDay, --days;
    const int64_t secs = rest / kPerSecond, sub = rest % kPerSecond;
    const int64_t z = days + days_from_civil(2000, 1, 1);
    int64_t year;
    unsigned mon, mday;
    civil_from_days(z, year, mon, mday);
    const auto put = [&](unsigned field, int64_t v) { rt::poke32(td + 4 * field, static_cast<uint32_t>(v)); };
    put(0, secs % 60);
    put(1, secs / 60 % 60);
    put(2, secs / 3600);
    put(3, mday);
    put(4, mon - 1);
    put(5, year);
    put(6, ((z % 7) + 11) % 7);  // 1970-01-01 was a Thursday
    put(7, z - days_from_civil(year, 1, 1));
    put(8, sub * 1000 / kPerSecond);
    put(9, sub * 1000000 / kPerSecond % 1000);
}

// NETGetUniversalCalendar(OSCalendarTime*) fills the local calendar and returns false when network time is unavailable.
void NETGetUniversalCalendar(Cpu& c) {
    c.r[5] = c.r[3];
    OSGetTime(c);
    OSTicksToCalendarTime(c);
    c.r[3] = 0;
}

// OSCalendarTimeToTicks(OSCalendarTime*) -> OSTime (r3:r4): the other way.
// As the OS does, a month outside 0-11 carries into the year, and the other
// fields count as far as they say (a 32nd day is the next month's first).
void OSCalendarTimeToTicks(Cpu& c) {
    const uint32_t td = c.r[3];
    const auto get = [&](unsigned field) { return int64_t(static_cast<int32_t>(rt::peek32(td + 4 * field))); };
    int64_t year = get(5), mon = get(4);
    year += mon >= 0 ? mon / 12 : -((11 - mon) / 12);
    mon -= (mon >= 0 ? mon / 12 : -((11 - mon) / 12)) * 12;
    const int64_t days = days_from_civil(year, unsigned(mon + 1), 1) - days_from_civil(2000, 1, 1) + get(3) - 1;
    const int64_t secs = ((days * 24 + get(2)) * 60 + get(1)) * 60 + get(0);
    const int64_t ticks = secs * int64_t(kTimerHz) + get(8) * int64_t(kTimerHz / 1000) + get(9) * int64_t(kTimerHz / 1000) / 1000;
    c.r[3] = static_cast<uint32_t>(uint64_t(ticks) >> 32);
    c.r[4] = static_cast<uint32_t>(ticks);
}

// ---- the serial interface (GameCube controller ports): nothing plugged in.
void SIGetType(Cpu& c) { c.r[3] = 0x08; }  // SI_ERROR_NO_RESPONSE
void PADControlMotor(Cpu&) {}            // (port, command): no GameCube controller to rumble

// ---- the system font (the boot ROM's, for nw4r::ut::RomFont): made from an
// open bitmap font (rom_font.hpp), in the ROM's ANSI format, as a USA
// console's (Windows-1252). The RP engine writes "Now Loading" with it.
uint32_t g_font = 0;  // the buffer OSInitFont filled
void OSGetFontEncode(Cpu& c) { c.r[3] = 0; }  // OS_FONT_ENCODE_ANSI
void OSInitFont(Cpu& c) {  // (OSFontHeader* buffer, 32-byte aligned) -> TRUE
    g_font = c.r[3];
    rom_font::write(rt::guest_ptr(g_font));
    c.r[3] = 1;
}
// One character of an ANSI string: its code (0 at the end), and the string past it.
uint32_t font_char(Cpu& c, uint32_t string, uint32_t& code) {
    if (!g_font) rt::fatal(&c, "the system font is read before OSInitFont");
    code = *rt::guest_ptr(string);
    return code ? string + 1 : string;
}
// OSGetFontTexture(string, void** image, s32* x, s32* y, s32* width) -> the string past the character.
void OSGetFontTexture(Cpu& c) {
    uint32_t code;
    const uint32_t next = font_char(c, c.r[3], code);
    const uint32_t cell = rom_font::cell(code);
    rt::poke32(c.r[4], g_font + rom_font::kSheetImage);  // one sheet holds every character
    rt::poke32(c.r[5], cell % rom_font::kColumns * rom_font::kCellWidth);
    rt::poke32(c.r[6], cell / rom_font::kColumns * rom_font::kCellHeight);
    rt::poke32(c.r[7], *rt::guest_ptr(g_font + rom_font::kWidthTable + cell));
    c.r[3] = next;
}
// OSGetFontWidth(string, s32* width) -> the string past the character.
void OSGetFontWidth(Cpu& c) {
    uint32_t code;
    const uint32_t next = font_char(c, c.r[3], code);
    rt::poke32(c.r[4], *rt::guest_ptr(g_font + rom_font::kWidthTable + rom_font::cell(code)));
    c.r[3] = next;
}

// ---- leaving the game. The RP engine's shut-down (RPSysSystem::systemShutDown,
// after the HOME Button Menu or the power and reset buttons) blanks the screen and
// calls one of these: on the console they never return. Here the Wii Menu, data
// management and power off close the program; reset starts it again.
[[noreturn]] void leave(const char* why) {
    rt::log("the game chose %s: closing", why);
    before_exit();
    qilin::rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(0);  // guest threads are parked on host threads: no static destructors
}
void OSReturnToMenu(Cpu&) { leave("the Wii Menu"); }
void OSReturnToDataManager(Cpu&) { leave("Data Management"); }
void OSShutdownSystem(Cpu&) { leave("to power off"); }
void OSRestart(Cpu&) {  // (reset code): the game starts again
    rt::log("the game chose to reset: starting again");
    qilin::rt::flush_log();
    std::fflush(nullptr);
    restart_program();
}

// By the SDK's names; each game's addresses come from sdk.hpp.
const Hle kReplacements[] = {
    {"DBInit", DBInit},
    {"OSInit", OSInit},
    {"OSRegisterVersion", OSRegisterVersion},
    {"OSGetConsoleType", OSGetConsoleType},
    {"InitializeUART", InitializeUART},
    {"WriteUARTN", WriteUARTN},
    {"__TRK_write_console", TRKWriteConsole},  // (a retail console's console output: no debugger, the log)
    {"OSPanic", OSPanic},
    {"OSSetErrorHandler", OSSetErrorHandler},
    {"PPCSync", PPCSync},
    {"PPCHalt", PPCHalt},
    {"PPCMfhid2", PPCMfhid2},
    {"PPCMthid2", PPCMthid2},
    {"OSDisableInterrupts", OSDisableInterrupts},
    {"OSEnableInterrupts", OSEnableInterrupts},
    {"OSRestoreInterrupts", OSRestoreInterrupts},
    {"DCEnable", nothing},
    {"DCInvalidateRange", DCInvalidateRange},
    {"DCFlushRange", nothing},
    {"DCStoreRange", nothing},
    {"DCFlushRangeNoSync", nothing},
    {"DCStoreRangeNoSync", nothing},
    {"DCZeroRange", DCZeroRange},
    {"ICInvalidateRange", nothing},
    {"ICFlashInvalidate", nothing},
    {"ICEnable", nothing},
    {"OSGetPhysicalMem2Size", OSGetPhysicalMem2Size},
    {"OSGetConsoleSimulatedMem1Size", OSGetConsoleSimulatedMem1Size},
    {"OSGetConsoleSimulatedMem2Size", OSGetConsoleSimulatedMem2Size},
    {"OSSetResetCallback", OSSetResetCallback},
    {"OSSetPowerCallback", OSSetPowerCallback},
    {"LCEnable", nothing},
    {"LCDisable", nothing},
    {"LCLoadBlocks", LCLoadBlocks},
    {"LCStoreBlocks", LCStoreBlocks},
    {"LCStoreData", LCStoreData},
    {"LCQueueLength", returns_zero},  // every DMA is done at once
    {"LCQueueWait", nothing},
    {"__OSSetInterruptHandler", __OSSetInterruptHandler},
    {"__OSGetInterruptHandler", __OSGetInterruptHandler},
    {"__OSMaskInterrupts", __OSMaskInterrupts},
    {"__OSUnmaskInterrupts", __OSUnmaskInterrupts},
    {"OSSetCurrentContext", OSSetCurrentContext},
    {"OSClearContext", OSClearContext},
    {"OSRegisterShutdownFunction", OSRegisterShutdownFunction},
    {"PPCMfwpar", PPCMfwpar},
    {"PPCMtwpar", PPCMtwpar},
    {"OSGetTime", OSGetTime},
    {"OSGetTick", OSGetTick},
    {"OSTicksToCalendarTime", OSTicksToCalendarTime},
    {"NETGetUniversalCalendar", NETGetUniversalCalendar},
    {"OSCalendarTimeToTicks", OSCalendarTimeToTicks},
    {"SIGetType", SIGetType},
    {"PADControlMotor", PADControlMotor},
    {"OSGetFontEncode", OSGetFontEncode},
    {"OSInitFont", OSInitFont},
    {"OSGetFontTexture", OSGetFontTexture},
    {"OSGetFontWidth", OSGetFontWidth},
    {"OSReturnToMenu", OSReturnToMenu},
    {"OSReturnToDataManager", OSReturnToDataManager},
    {"OSShutdownSystem", OSShutdownSystem},
    {"OSRestart", OSRestart},
};

// ---- Wii Sports Resort's 2009 OS: what it calls that the older games don't.
void OSGetPhysicalMem1Size(Cpu& c) { c.r[3] = rt::peek32(0x80003100u); }
void OSReturnToSetting(Cpu&) { leave("the Wii Settings"); }  // (which page)
// The machine state register: only its interrupt enable (EE, 0x8000) means
// anything here; the rest reads as the OS runs (FP, ME, IR, DR, RI).
void PPCMfmsr(Cpu& c) { c.r[3] = 0x2032u | (interrupts_enabled() ? 0x8000u : 0u); }
void PPCMtmsr(Cpu& c) {
    set_interrupts_enabled((c.r[3] & 0x8000u) != 0);
    deliver_interrupts(c);
}
// NETCalcCRC32(data, length) -> the CRC-32 (zlib's: reflected 0xEDB88320, from
// and to all ones) that the save data carries.
constexpr auto kCrcTables = [] {
    std::array<std::array<uint32_t, 256>, 8> tables{};
    for (uint32_t byte = 0; byte < tables[0].size(); ++byte) {
        uint32_t crc = byte;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        tables[0][byte] = crc;
    }
    for (size_t i = 1; i < tables.size(); ++i)
        for (uint32_t byte = 0; byte < tables[i].size(); ++byte) {
            const uint32_t crc = tables[i - 1][byte];
            tables[i][byte] = tables[0][crc & 0xFFu] ^ (crc >> 8);
        }
    return tables;
}();

void NETCalcCRC32(Cpu& c) {
    const auto read_le32 = [](const uint8_t* p) {
        uint32_t word;
        std::memcpy(&word, p, sizeof word);
        if constexpr (std::endian::native == std::endian::little) return word;
        else if constexpr (std::endian::native == std::endian::big) return std::byteswap(word);
        else return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24;
    };
    uint32_t crc = 0xFFFFFFFFu;
    if (c.r[4] && !guest_range_ok(c.r[3], c.r[4]))  // (read on into the host's memory)
        rt::fatal(&c, "NETCalcCRC32 of %u bytes at %08X, outside the console's memory", c.r[4], c.r[3]);
    const uint8_t* p = rt::guest_ptr(cached_view(c.r[3]));
    uint32_t remaining = c.r[4];
    // Each table combines one byte at its position in an eight-byte block.
    for (; remaining >= 8; remaining -= 8, p += 8) {
        const uint32_t first = crc ^ read_le32(p);
        const uint32_t second = read_le32(p + 4);
        crc = kCrcTables[7][first & 0xFFu] ^ kCrcTables[6][(first >> 8) & 0xFFu] ^
              kCrcTables[5][(first >> 16) & 0xFFu] ^ kCrcTables[4][first >> 24] ^
              kCrcTables[3][second & 0xFFu] ^ kCrcTables[2][(second >> 8) & 0xFFu] ^
              kCrcTables[1][(second >> 16) & 0xFFu] ^ kCrcTables[0][second >> 24];
    }
    for (; remaining; --remaining, ++p) crc = kCrcTables[0][(crc ^ *p) & 0xFFu] ^ (crc >> 8);
    c.r[3] = ~crc;
}
// OSFillFPUContext and OSProtectRange are the crash handler's: nothing to do here.
const Hle kResortReplacements[] = {
    {"OSGetPhysicalMem1Size", OSGetPhysicalMem1Size},
    {"OSReturnToSetting", OSReturnToSetting},
    {"OSFillFPUContext", nothing},
    {"OSProtectRange", nothing},
    {"PPCMfmsr", PPCMfmsr},
    {"PPCMtmsr", PPCMtmsr},
    {"NETCalcCRC32", NETCalcCRC32},
};

}  // namespace

std::span<const rt::Provided> os_replacements() {
    static const auto list = [] {
        std::vector<Hle> all(std::begin(kReplacements), std::end(kReplacements));
        if (game().sdk == Sdk::rvl_2009) all.insert(all.end(), std::begin(kResortReplacements), std::end(kResortReplacements));
        return resolve(all);
    }();
    return list;
}

uint32_t os_error_handler(uint32_t error) { return error < 17 ? g_error_handlers[error] : 0; }

bool press_power_button() { return press_button(g_power_pressed, g_power_cb); }
bool press_reset_button() { return press_button(g_reset_pressed, g_reset_cb); }

void post_interrupt(std::function<void(Cpu&)> work) { g_pending.push(std::move(work)); }

bool call_interrupt_handler(Cpu& c, uint32_t n) {
    if (g_mask & (0x80000000u >> n)) return false;
    const uint32_t h = g_handlers[n];
    if (!h) {
        // Unmasked with no handler set: dropped, as the console's OS returns from one it has nothing
        // for. Stopping the game for it helped nobody. Said once for each interrupt.
        static uint32_t said = 0;
        if (!(said & (0x80000000u >> n))) rt::log("interrupt %u came with no handler set: dropped", n);
        said |= 0x80000000u >> n;
        return true;
    }
    guest_callback(c, h, n, rt::peek32(0x800000D4u));
    return true;
}
void raise_interrupt(uint32_t n) {
    post_interrupt([n](Cpu& c) {
        if (!call_interrupt_handler(c, n)) g_held |= 0x80000000u >> n;  // masked: held until it's unmasked
    });
}
bool interrupts_enabled() { return g_enabled; }
uint32_t interrupt_mask() { return g_mask; }

bool replay() {
    static const bool on = [] {
        const char* e = std::getenv("RP_REPLAY");
        return e && *e && *e != '0';
    }();
    return on;
}

namespace {
const auto g_boot = std::chrono::steady_clock::now();
// Cache the boot setting for time_base(), which runs after this initialization.
const bool g_clock_replay = replay();
// On the Wii the time base counts from 1 January 2000, 00:00 local time (the
// OS sets it from the console's clock at boot), so OSGetTime is the date.
// Here: the PC's local time at start-up, then a steady clock.
const uint64_t g_epoch = [] {
    if (g_clock_replay) return static_cast<uint64_t>(days_from_civil(2026, 1, 1) - days_from_civil(2000, 1, 1)) * 86400 * kTimerHz;
    const std::time_t now = std::time(nullptr);
    // (Null for a time it can't convert: a clock that failed (time_t -1, which MSVC's localtime
    // refuses) or one set far outside its range. The console's clock starts at 2000 then.)
    const std::tm* const converted = now == std::time_t(-1) ? nullptr : std::localtime(&now);  // before any other thread
    if (!converted) return uint64_t{0};
    const std::tm local = *converted;
    const int64_t days = days_from_civil(local.tm_year + 1900, unsigned(local.tm_mon + 1), unsigned(local.tm_mday)) -
                         days_from_civil(2000, 1, 1);
    const int64_t seconds = days * 86400 + local.tm_hour * 3600 + local.tm_min * 60 + std::min(local.tm_sec, 59);
    return static_cast<uint64_t>(std::max<int64_t>(seconds, 0)) * kTimerHz;
}();
}  // namespace

// Days since 1970-01-01 of a date in the proleptic Gregorian calendar, and back
// (Howard Hinnant's algorithms: exact for every date, no tables).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}
void civil_from_days(int64_t z, int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<int64_t>(yoe) + era * 400 + (m <= 2);
}

namespace {
// The time base's clock: the host's, less the menu's pauses and the stretches
// the host didn't run us (guest_clock.hpp).
GuestClock g_clock;
[[maybe_unused]] const bool g_clock_logged = (g_clock.on_gap = [](int64_t gap_ns) {
    rt::log("the host's clock moved %.1f s with nothing of the game running (the PC asleep, or the program stopped): "
            "the game's clock goes on from where it was", double(gap_ns) / 1e9);
}, true);
int64_t host_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - g_boot).count(); }
std::atomic<bool> g_pause_asked{false};
// Never destroyed: a guest thread parked on them at exit (the window closed
// from the menu) would block glibc's pthread_cond_destroy (see gpu.cpp).
std::mutex& g_pause_lock = *new std::mutex;
std::condition_variable& g_pause_cv = *new std::condition_variable;
bool g_parked = false;  // under g_pause_lock
bool g_menu_pause = false, g_background_pause = false, g_focus_pause = false;  // who asks; under g_pause_lock
}  // namespace

namespace {
// RP_REPLAY's clock (os.hpp): ticks since boot, moved on by the guest's
// threads alone (one runs at a time), and the safe points it brings due.
std::atomic<uint64_t> g_replay_ticks{0};
void replay_due(uint64_t now);
}  // namespace

uint64_t replay_clock() { return g_replay_ticks.load(std::memory_order_relaxed); }

uint64_t time_base() {
    if (g_clock_replay) {
        const uint64_t t = g_replay_ticks.fetch_add(kReplayReadTicks, std::memory_order_relaxed) + kReplayReadTicks;
        const uint64_t now = g_epoch + t;
        replay_due(now);
        return now;
    }
    const auto ns = static_cast<uint64_t>(g_clock.read(host_ns));
    if (ns <= UINT64_MAX / 243u) return g_epoch + ns * 243u / 4000u;
    // At 60.75 MHz, split the quotient and remainder once the product would overflow.
    return g_epoch + ns / 4000u * 243u + ns % 4000u * 243u / 4000u;
}

uint64_t date_base() {
    const uint64_t t = time_base();
    return t + date_offset();
}

uint64_t date_offset() {
    if (replay()) return 0;
    // The time left out of the guest's clock (the menu's pauses, the PC asleep) is the date's all the same:
    // put back once it reaches a minute, in one step, as a console's clock moves on under a long HOME Menu.
    // Without it the game's date fell behind (a Mii's records and a day's fitness test on the wrong day after
    // a night asleep with the game open); OSGetTick and the alarms keep the steady clock.
    static std::atomic<int64_t> applied{0};
    int64_t ns = applied.load(std::memory_order_relaxed);
    if (const int64_t left = g_clock.host_at(0); left - ns >= int64_t{60'000'000'000}) {
        if (applied.compare_exchange_strong(ns, left, std::memory_order_relaxed)) {
            rt::log("the game's date moves on %.0f s, the time it didn't run (its clock for timing stays as it was)",
                    double(left - ns) / 1e9);
            ns = left;
        }
    }
    const auto u = static_cast<uint64_t>(std::max<int64_t>(ns, 0));
    return u / 4000u * 243u + u % 4000u * 243u / 4000u;
}

namespace {
// Lifted mftb/mftbu read the same clock as OSGetTime (set before main: the hook is
// constant-initialised to null, so this dynamic initialiser always runs after it).
[[maybe_unused]] const bool g_time_base_hooked = (qilin::rt::g_time_base = &time_base, true);
}  // namespace

namespace {
void wake_clock();
void ask_pause(bool& reason, bool on) {
    bool asked;
    {
        std::lock_guard l(g_pause_lock);
        reason = on;
        asked = g_menu_pause || g_background_pause || g_focus_pause;
        g_pause_asked.store(asked, std::memory_order_relaxed);
    }
    g_pause_cv.notify_all();
    if (!asked) wake_clock();  // (the poll clock idles while the game is parked: back at once)
}
}  // namespace

void request_pause(bool on) { ask_pause(g_menu_pause, on); }
void request_background_pause(bool on) { ask_pause(g_background_pause, on); }
void request_focus_pause(bool on) { ask_pause(g_focus_pause, on); }

bool game_parked() {
    std::lock_guard l(g_pause_lock);
    return g_parked;
}

void park_if_requested() {
    if (!g_pause_asked.load(std::memory_order_relaxed)) return;
    std::unique_lock l(g_pause_lock);
    const bool froze = g_clock.freeze(host_ns());  // the time base stands still meanwhile
    g_parked = true;
    g_pause_cv.wait(l, [] { return !g_pause_asked.load(std::memory_order_relaxed); });
    g_parked = false;
    if (froze) g_clock.thaw(host_ns());
}

void add_timer_source(std::function<void()> poll, std::function<uint64_t()> deadline, bool exact) {
    g_timers.push_back({std::move(poll), std::move(deadline), exact});
}
void on_wpar_write(void (*reset)()) { g_wpar_reset = reset; }

namespace {
// The yielding before an exact deadline, timed for the report (idle_spin_ns).
std::atomic<uint64_t> g_spin_ns{0};
struct Spin {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Spin() {
        g_spin_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                            std::memory_order_relaxed);
    }
};
}  // namespace
uint64_t idle_spin_ns() { return g_spin_ns.load(std::memory_order_relaxed); }

#if defined(_WIN32)
// Windows: an event for wakes and, per thread, a high-resolution waitable
// timer (Windows 10 1803 and later) for the deadline: it ends within about
// half a millisecond of the time asked, where a condition variable's wait
// ends on the 1 ms timer tick, up to 2 ms late. So the yielding before a
// retrace is 0.5 ms of a core instead of 1.5.
namespace {
std::atomic<bool> g_idle_woken{false};
HANDLE idle_event() {
    static const HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // auto-reset
    return e;
}
struct IdleTimer {
    HANDLE h = nullptr;
    bool fine = false;
    IdleTimer() {
        h = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        fine = h != nullptr;
        if (!h) h = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);  // older Windows: the 1 ms tick's
    }
    // (One per host thread that idles: let go with the thread, not kept until the program ends.)
    ~IdleTimer() {
        if (h) CloseHandle(h);
    }
    IdleTimer(const IdleTimer&) = delete;
    IdleTimer& operator=(const IdleTimer&) = delete;
};
}  // namespace
static void idle_sleep_for(uint64_t ns, bool on_time) {
    using clock = std::chrono::steady_clock;
    const auto end = clock::now() + std::chrono::nanoseconds(ns);
    if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
    thread_local IdleTimer timer;
    const auto slack = timer.fine ? std::chrono::microseconds(500) : std::chrono::microseconds(1500);
    const auto os_end = on_time ? end - slack : end;
    const HANDLE event = idle_event();
    for (auto now = clock::now(); now < os_end && timer.h && event; now = clock::now()) {
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(os_end - now).count() / 100);
        if (!SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) break;
        const HANDLE both[2] = {event, timer.h};
        const DWORD r = WaitForMultipleObjects(2, both, FALSE, INFINITE);
        if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
        if (r != WAIT_OBJECT_0) break;  // the timer (or a failure): on to the last stretch
        // The event without the flag: a wake already taken. Wait on.
    }
    if (!on_time) return;
    const Spin spin;
    while (clock::now() < end) {  // the last stretch, as below
        if (g_idle_woken.exchange(false, std::memory_order_acq_rel)) return;
        std::this_thread::yield();
    }
}
void wake_idle() {
    rt::g_poll_due.store(true, std::memory_order_relaxed);  // (a guest thread busy in a loop sees it at its next back edge)
    g_idle_woken.store(true, std::memory_order_release);
    if (const HANDLE e = idle_event()) SetEvent(e);
}
void sleep_shortly_before(uint64_t ns) {
    thread_local IdleTimer timer;  // (the calling thread's own)
    const uint64_t slack = timer.fine ? 500'000 : 1'500'000;
    if (ns <= slack) return;
    LARGE_INTEGER due;
    due.QuadPart = -std::max<LONGLONG>(1, static_cast<LONGLONG>((ns - slack) / 100));
    if (timer.h && SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE) && WaitForSingleObject(timer.h, INFINITE) == WAIT_OBJECT_0)
        return;
    if (ns > 1'500'000) std::this_thread::sleep_for(std::chrono::nanoseconds(ns - 1'500'000));  // (no timer: a plain sleep's lateness)
}
#else
namespace {
// Never destroyed: a guest thread idling at exit waits on them (see gpu.cpp).
std::mutex& g_idle_lock = *new std::mutex;
std::condition_variable& g_idle_cv = *new std::condition_variable;
std::atomic<bool> g_idle_woken{false};  // written under g_idle_lock; read without it while yielding
// How early an OS sleep may end up late: within ~100 us.
constexpr auto kSleepSlack = std::chrono::microseconds(250);
}  // namespace
static void idle_sleep_for(uint64_t ns, bool on_time) {
    using clock = std::chrono::steady_clock;
    const auto end = clock::now() + std::chrono::nanoseconds(ns);
    {
        std::unique_lock l(g_idle_lock);
        const auto os_end = on_time ? end - kSleepSlack : end;
        if (clock::now() < os_end)
            g_idle_cv.wait_until(l, os_end, [] { return g_idle_woken.load(std::memory_order_relaxed); });
        if (g_idle_woken.exchange(false, std::memory_order_relaxed) || !on_time) return;
    }
    // The last stretch: yield until the deadline or a wake. A retrace posted
    // a millisecond late is a frame paced a millisecond late; this costs at
    // most kSleepSlack of a core per deadline.
    const Spin spin;
    while (clock::now() < end) {
        if (g_idle_woken.load(std::memory_order_relaxed)) {
            std::lock_guard l(g_idle_lock);
            g_idle_woken.store(false, std::memory_order_relaxed);
            return;
        }
        std::this_thread::yield();
    }
}
void wake_idle() {
    rt::g_poll_due.store(true, std::memory_order_relaxed);  // (a guest thread busy in a loop sees it at its next back edge)
    {
        std::lock_guard l(g_idle_lock);
        g_idle_woken.store(true, std::memory_order_relaxed);
    }
    g_idle_cv.notify_all();
}
void sleep_shortly_before(uint64_t ns) {
    const auto slack = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(kSleepSlack).count());
    if (ns > slack) std::this_thread::sleep_for(std::chrono::nanoseconds(ns - slack));
}
#endif

namespace {
std::atomic<uint64_t> g_idle_ns{0};
}
void idle_sleep(uint64_t ns, bool on_time) {
    if (replay()) {  // no waiting: the clock jumps to the deadline (rounded up to a tick, so it's reached)
        g_replay_ticks.fetch_add((ns * 243 + 3999) / 4000, std::memory_order_relaxed);
        rt::g_poll_due.store(true, std::memory_order_relaxed);
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    idle_sleep_for(ns, on_time);
    g_idle_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                        std::memory_order_relaxed);
}
uint64_t idle_time_ns() { return g_idle_ns.load(std::memory_order_relaxed); }

namespace {
std::atomic<uint64_t> g_host_wait_ns[2]{};
uint64_t steady_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
}  // namespace
void note_host_wait(HostWait kind, uint64_t ns) { g_host_wait_ns[static_cast<size_t>(kind)].fetch_add(ns, std::memory_order_relaxed); }
uint64_t host_wait_ns(HostWait kind) { return g_host_wait_ns[static_cast<size_t>(kind)].load(std::memory_order_relaxed); }
HostWaitTimer::HostWaitTimer(HostWait kind) : kind_(kind), began_(steady_ns()) {}
HostWaitTimer::~HostWaitTimer() { note_host_wait(kind_, steady_ns() - began_); }

// ---- the poll clock (start_poll_clock): its thread sets rt::g_poll_due for
// lifted loops when the next deadline comes. The guest's thread publishes the
// deadline wherever it works it out; the clock waits for it, woken early if a
// sooner one is published.
namespace {
std::atomic<uint64_t> g_poll_points{0}, g_clock_sets{0}, g_clock_turns{0};
std::atomic<uint64_t> g_due_at{UINT64_MAX};  // the next deadline, as the guest's thread last published it
std::atomic<uint64_t> g_published_at{0};     // when (time base)
std::atomic<uint64_t> g_clock_until{0};      // what the clock waits for
std::atomic<bool> g_clock_running{false};
#if defined(_WIN32)
HANDLE clock_event() {
    static const HANDLE e = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // auto-reset
    return e;
}
void wake_clock() {
    if (const HANDLE e = clock_event()) SetEvent(e);
}
#else
// Never destroyed: the clock thread is detached and may be waiting on them at
// exit, where glibc's pthread_cond_destroy would block (see gpu.cpp).
std::mutex& g_clock_lock = *new std::mutex;
std::condition_variable& g_clock_cv = *new std::condition_variable;
bool g_clock_woken = false;  // under g_clock_lock
void wake_clock() {
    {
        std::lock_guard l(g_clock_lock);
        g_clock_woken = true;
    }
    g_clock_cv.notify_one();
}
#endif
// RP_REPLAY: what the poll clock's thread does, from the clock's own
// readings: a safe point when the published deadline has come, and every 4 ms
// of guest time in case a timer was set without a word (as clock_main's kStale).
std::atomic<uint64_t> g_replay_stale{0};
void replay_due(uint64_t now) {
    if (now < g_due_at.load(std::memory_order_relaxed) && now < g_replay_stale.load(std::memory_order_relaxed)) return;
    g_replay_stale.store(now + kTimerHz / 250, std::memory_order_relaxed);
    rt::g_poll_due.store(true, std::memory_order_relaxed);
}
void publish_deadline(uint64_t t) {
    // Woken only for a deadline sooner than its wait. The clock stores its wait and then reads
    // the deadline again, this exchanges the deadline and then reads the wait (all four
    // sequentially consistent): one of the two sees the other's, so no sooner deadline is
    // missed. A wake made before the clock's wait starts stays set.
    // Only the guest's thread publishes. A repeated deadline still refreshes the
    // timestamp, but needs no new handshake with the poll clock.
    const uint64_t was = g_due_at.load(std::memory_order_relaxed) == t ? t : g_due_at.exchange(t);
    // In replay, reading the clock itself checks the published deadline.
    g_published_at.store(time_base(), std::memory_order_relaxed);
    if (t < was && t < g_clock_until.load() && g_clock_running.load(std::memory_order_relaxed)) wake_clock();
}
}  // namespace

namespace {
std::atomic<uint64_t> g_register_change{UINT64_MAX};  // note_register_change's, until a poll_loop takes it
}
void note_register_change(uint64_t t) {
    if (t < g_register_change.load(std::memory_order_relaxed)) g_register_change.store(t, std::memory_order_relaxed);
}

void note_deadline(uint64_t t) {
    if (t < g_due_at.load(std::memory_order_relaxed)) publish_deadline(t);
}

uint64_t next_timer_deadline(bool& exact) {
    uint64_t t = UINT64_MAX, t_exact = UINT64_MAX;
    for (const auto& timer : g_timers) {
        const uint64_t d = timer.deadline();
        t = std::min(t, d);
        if (timer.exact) t_exact = std::min(t_exact, d);
    }
    // An inexact one just before an exact one is met on time too: a wake as late as the OS's
    // slack (up to a couple of milliseconds) would make the exact one late with it.
    exact = t_exact != UINT64_MAX && t_exact - t <= kTimerHz / 500;
    publish_deadline(t);
    return t;
}
uint64_t next_timer_deadline() {
    bool exact;
    return next_timer_deadline(exact);
}
bool has_pending_interrupts() { return !g_pending.empty(); }
void set_interrupts_enabled(bool on) { g_enabled = on; }
bool in_interrupt() { return g_in_interrupt; }

namespace {
void poll_timers() {
    for (const auto& timer : g_timers) timer.poll();
    post_button(g_power_pressed, g_power_cb);
    post_button(g_reset_pressed, g_reset_cb);
}

bool run_pending(Cpu& c) {
    poll_timers();
    bool ran = false;
    while (!g_pending.empty()) {
        auto work = g_pending.pop();
        g_enabled = false;  // handlers run with interrupts off
        g_in_interrupt = true;
        work(c);
        g_in_interrupt = false;
        g_enabled = true;
        ran = true;
    }
    if (ran) next_timer_deadline();  // handlers set timers (the next audio DMA): published for the poll clock
    return ran;
}
}  // namespace

void deliver_interrupts(Cpu& c) {
    if (!g_enabled || g_in_interrupt) return;
    if (run_pending(c)) preempt(c);
}

// The timer sources publish when the next of them is due, and whatever comes from another thread
// sets g_poll_due (wake_idle). Before the one and without the other there is nothing to ask them,
// but for something set without a word: hence once in a quarter of a millisecond all the same.
// (Asking them reads the host's clock several times, which was a fifth of a sound thread's work.)
// A replay asks every time: there each reading of the clock moves it on.
namespace {
void (*g_between_polls)() = nullptr;
uint64_t g_sources_asked = 0;  // when deliver_restored last asked them (the guest's threads run one at a time)
}  // namespace
void set_between_polls(void (*work)()) { g_between_polls = work; }
void deliver_restored(Cpu& c) {
    if (!g_enabled || g_in_interrupt) return;
    if (replay() || rt::g_poll_due.load(std::memory_order_relaxed) || has_pending_interrupts()) return deliver_interrupts(c);
    const uint64_t now = time_base();
    if (now < g_due_at.load(std::memory_order_relaxed) && now - g_sources_asked < kTimerHz / 4000) {
        if (g_between_polls) g_between_polls();
        return;
    }
    g_sources_asked = now;
    if (run_pending(c)) preempt(c);
    else next_timer_deadline();  // (published anew: the next calls go by it)
}

void poll_loop(Cpu& c) {
    if (g_enabled && !g_in_interrupt) {
        if (run_pending(c)) {
            preempt(c);
            return;
        }
    } else {
        poll_timers();  // the hardware's state moves on; delivery waits
    }
    // Nothing came: wait for the next timed event, a millisecond at most, rather than spin.
    // Only a timer's own deadline needs meeting on time; the millisecond is a bound. Every
    // timer's, exact or not: a loop polling the hardware may be timing it (the SDK's AI
    // initialisation measures the sample counter's steps, and retries for seconds while
    // they come late).
    // RP_REPLAY: a microsecond at most, the clock stepping on rather than jumping: the AI's
    // initialisation times one step of the sample counter (31 us at 32 kHz) to within 3 us, and
    // a millisecond's jump made every measurement fail (it retried for good).
    const uint64_t now = time_base(), timer = next_timer_deadline(),
                   change = g_register_change.exchange(UINT64_MAX, std::memory_order_relaxed);
    // A register the loop reads changes within 100 us (note_register_change): round again at once,
    // as the console's loop would, rather than sleep (at least half a millisecond) past the change.
    // (RP_REPLAY: the clock only moves by sleeping, so the sleep goes to the change instead.)
    if (!replay() && change <= now + kTimerHz / 10000) return;
    const uint64_t next = std::min({timer, change, now + (replay() ? kTimerHz / 1000000 : kTimerHz / 1000)});
    if (next > now) idle_sleep((next - now) * 4000 / 243, next == timer || next == change);
}

uint64_t poll_point_count() { return g_poll_points.load(std::memory_order_relaxed); }
uint64_t poll_clock_count() { return g_clock_sets.load(std::memory_order_relaxed); }
uint64_t poll_clock_turns() { return g_clock_turns.load(std::memory_order_relaxed); }

void poll_point(Cpu& c) {
    rt::g_poll_due.store(false, std::memory_order_relaxed);
    g_poll_points.fetch_add(1, std::memory_order_relaxed);
    if (g_enabled && !g_in_interrupt) deliver_interrupts(c);
    else poll_timers();
    next_timer_deadline();  // published: the clock's next wait
}

namespace {
// Wait until the time base reaches `until`, or wake_clock.
void clock_wait(uint64_t until) {
    const uint64_t now = time_base();
    if (until <= now) return;
    const int64_t ns = static_cast<int64_t>(std::min<uint64_t>(until - now, kTimerHz) * 4000 / 243);
#if defined(_WIN32)
    // A high-resolution waitable timer (as idle_sleep_for's): within half a
    // millisecond of the deadline, where a sleep ends on the 1 ms tick.
    thread_local IdleTimer timer;
    const HANDLE event = clock_event();
    LARGE_INTEGER due;
    due.QuadPart = -std::max<int64_t>(1, ns / 100);
    if (timer.h && event && SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) {
        const HANDLE both[2] = {event, timer.h};
        if (WaitForMultipleObjects(2, both, FALSE, INFINITE) != WAIT_FAILED) return;
    }
    // A normal event wait still notices a new deadline if the timer is unavailable.
    const auto milliseconds = static_cast<DWORD>((ns + 999999) / 1000000);
    if (event && WaitForSingleObject(event, milliseconds) != WAIT_FAILED) return;
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
#else
    std::unique_lock l(g_clock_lock);
    g_clock_cv.wait_for(l, std::chrono::nanoseconds(ns), [] { return g_clock_woken; });
    g_clock_woken = false;
#endif
}

void clock_main() {
    set_this_thread_priority(Priority::clock);  // late, it makes a deadline late
    rt::set_thread_role("the poll clock");
    constexpr uint64_t kRetry = kTimerHz / 1000, kStale = kTimerHz / 250;  // 1 ms, 4 ms
    const auto set = [] {
        rt::g_poll_due.store(true, std::memory_order_relaxed);
        g_clock_sets.fetch_add(1, std::memory_order_relaxed);
    };
    for (uint64_t flagged_stale = UINT64_MAX;;) {
        g_clock_turns.fetch_add(1, std::memory_order_relaxed);
        // The game parked (the menu open, the app in the background): its time stands still, so
        // a deadline already due stayed due and this woke every 4 ms, 250 times a second, for
        // nothing the whole pause. It waits for the pause to end instead (ask_pause wakes it).
        if (g_pause_asked.load(std::memory_order_relaxed) && game_parked()) {
#if defined(_WIN32)
            if (const HANDLE event = clock_event()) WaitForSingleObject(event, 250);
#else
            std::unique_lock l(g_clock_lock);
            g_clock_cv.wait_for(l, std::chrono::milliseconds(250), [] { return g_clock_woken; });
            g_clock_woken = false;
#endif
            continue;
        }
        const uint64_t now = time_base(), due = g_due_at.load(std::memory_order_relaxed);
        const uint64_t published = g_published_at.load(std::memory_order_relaxed);
        uint64_t until;
        if (now >= due) {
            // Due: the flag, and again a millisecond after the guest takes it
            // while it stays undelivered (the guest has interrupts off). Not
            // taken: the guest's thread is asleep or parked, and wakes itself.
            if (rt::g_poll_due.load(std::memory_order_relaxed)) {
                until = now + kStale;
            } else {
                set();
                until = now + kRetry;
            }
        } else if (now >= published + kStale && flagged_stale != published) {
            // Nothing published for 4 ms: a timer may have been set since
            // without a word (an audio DMA started by the game's own code).
            set();
            flagged_stale = published;
            until = due;
        } else {
            until = flagged_stale == published ? due : std::min(due, published + kStale);
        }
        g_clock_until.store(until);
        // A deadline published meanwhile that ends the wait sooner (publish_deadline). Against
        // `until`, not `due`: when already due the wait runs past it.
        if (const uint64_t d = g_due_at.load(); d != due && d < until) continue;
        clock_wait(until);
    }
}
}  // namespace

void start_poll_clock() {
    // RP_POLL=0: no safe points in loops, as before them; RP_POLL=ms:
    // the flag every millisecond, deadline or not (development: to measure against).
    const char* mode = std::getenv("RP_POLL");
    if ((mode && *mode == '0') || replay()) return;  // (RP_REPLAY: the clock's readings set the flag, replay_due)
    if (mode && std::strcmp(mode, "ms") == 0) {
        std::thread([] {
            rt::set_thread_role("the poll clock");
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                rt::g_poll_due.store(true, std::memory_order_relaxed);
                g_clock_sets.fetch_add(1, std::memory_order_relaxed);
            }
        }).detach();
        return;
    }
    g_clock_running.store(true, std::memory_order_relaxed);
    rt::needed_thread(clock_main).detach();
}

bool deliver_interrupts_idle(Cpu& c) {
    const bool was = g_enabled;
    g_enabled = true;
    const bool ran = run_pending(c);
    g_enabled = was;
    return ran;
}

void guest_callback(Cpu& c, uint32_t fn, uint32_t a0, uint32_t a1) {
    const Cpu saved = c;
    // A frame of its own below the interrupted code's, chained to it for backtraces.
    c.r[1] = (saved.r[1] - 0x100u) & ~15u;
    rt::poke32(c.r[1], saved.r[1]);
    c.r[3] = a0;
    c.r[4] = a1;
    c.lr = 0;
    rt::call(c, fn);
    c = saved;
}

namespace {
std::filesystem::path g_folder;

// Guest bytes for a report: MEM1, MEM2 or their uncached mirrors, wholly inside; else none (a
// wild pointer handed to OSPanic mustn't fault while the error is being reported).
const uint8_t* guest_bytes(uint32_t a, uint32_t n) {
    const auto inside = [&](uint32_t base, uint32_t size) { return a >= base && a - base <= size && n <= size - (a - base); };
    if (inside(0xC0000000u, 0x01800000u) || inside(0xD0000000u, 0x04000000u)) a -= 0x40000000u;
    else if (!inside(0x80000000u, 0x01800000u) && !inside(0x90000000u, 0x04000000u)) return nullptr;
    return rt::guest_ptr(a);
}
uint32_t guest_word(uint32_t a) {
    const uint8_t* p = guest_bytes(a, 4);
    return p ? uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3] : 0;
}

// The EABI's variable arguments, as va_arg takes them: words from r3-r10, a 64-bit integer from
// the next odd-even pair (r3:r4 ... r9:r10), doubles from f1-f8, and the rest from the caller's
// parameter area (8 bytes above its stack pointer, which a replacement is entered with), 64-bit
// values aligned to 8 there.
struct GuestArgs {
    const Cpu& c;
    unsigned gpr, fpr;
    uint32_t stack;
    uint32_t word() {
        if (gpr <= 10) return c.r[gpr++];
        const uint32_t v = guest_word(stack);
        stack += 4;
        return v;
    }
    uint64_t dword() {
        if (!(gpr & 1)) ++gpr;
        if (gpr <= 9) {
            const uint64_t v = uint64_t{c.r[gpr]} << 32 | c.r[gpr + 1];
            gpr += 2;
            return v;
        }
        gpr = 11;
        stack = (stack + 7) & ~7u;
        const uint64_t v = uint64_t{guest_word(stack)} << 32 | guest_word(stack + 4);
        stack += 8;
        return v;
    }
    double real() {
        if (fpr <= 8) return c.ps0[fpr++];
        stack = (stack + 7) & ~7u;
        const uint64_t v = uint64_t{guest_word(stack)} << 32 | guest_word(stack + 4);
        stack += 8;
        return std::bit_cast<double>(v);
    }
};
}  // namespace

std::string guest_string(uint32_t a, size_t most) {
    if (a == 0) return "(null)";
    std::string s;
    for (const uint8_t* p; s.size() < most && (p = guest_bytes(a + uint32_t(s.size()), 1)) && *p;) s += char(*p);
    if (s.empty() && !guest_bytes(a, 1)) {
        char text[48];
        std::snprintf(text, sizeof text, "(a string at %08X, outside memory)", a);
        return text;
    }
    return s;
}

std::string format_guest(const Cpu& c, uint32_t format, unsigned first_gpr, unsigned first_fpr) {
    const std::string f = guest_string(format, 2048);
    if (format == 0 || !guest_bytes(format, 1)) return f;
    GuestArgs args{c, first_gpr, first_fpr, c.r[1] + 8};
    std::string out;
    char piece[512];
    for (size_t i = 0; i < f.size();) {
        if (f[i] != '%') {
            out += f[i++];
            continue;
        }
        const size_t start = i++;
        std::string spec = "%";
        while (i < f.size() && std::strchr("-+ #0", f[i])) spec += f[i++];
        // A width or precision of its own, or from the arguments ('*'), kept within what a report needs.
        const auto number = [&](bool negative_allowed) {
            int n = 0;
            if (i < f.size() && f[i] == '*') {
                ++i;
                n = static_cast<int32_t>(args.word());
                if (n < 0 && !negative_allowed) return -1;
            } else {
                while (i < f.size() && f[i] >= '0' && f[i] <= '9') n = std::min(n * 10 + (f[i++] - '0'), 1000);
            }
            return std::clamp(n, -200, 200);
        };
        if (i < f.size() && (f[i] == '*' || (f[i] >= '1' && f[i] <= '9'))) spec += std::to_string(number(true));
        if (i < f.size() && f[i] == '.') {
            ++i;
            if (const int p = number(false); p >= 0) spec += "." + std::to_string(p);
        }
        // Lengths: hh, h, l (32 bits here), ll and j (64), z and t (32), L (a double: the compiler's long double).
        int bits = 32;
        bool narrow = false, byte = false;
        while (i < f.size() && std::strchr("hlLjzt", f[i])) {
            if (f[i] == 'h') (narrow ? byte : narrow) = true;
            if (f[i] == 'j' || (f[i] == 'l' && i + 1 < f.size() && f[i + 1] == 'l')) bits = 64;
            i += (f[i] == 'l' && i + 1 < f.size() && f[i + 1] == 'l') ? 2 : 1;
        }
        if (i >= f.size()) {
            out += f.substr(start);
            break;
        }
        const char conv = f[i++];
        piece[0] = 0;
        switch (conv) {
            case 'd': case 'i': {
                int64_t v = bits == 64 ? static_cast<int64_t>(args.dword()) : static_cast<int32_t>(args.word());
                if (byte) v = static_cast<int8_t>(v);
                else if (narrow) v = static_cast<int16_t>(v);
                std::snprintf(piece, sizeof piece, (spec + "lld").c_str(), static_cast<long long>(v));
                break;
            }
            case 'u': case 'o': case 'x': case 'X': {
                uint64_t v = bits == 64 ? args.dword() : args.word();
                if (byte) v = static_cast<uint8_t>(v);
                else if (narrow) v = static_cast<uint16_t>(v);
                std::snprintf(piece, sizeof piece, (spec + "ll" + conv).c_str(), static_cast<unsigned long long>(v));
                break;
            }
            case 'c': std::snprintf(piece, sizeof piece, (spec + "c").c_str(), static_cast<int>(static_cast<uint8_t>(args.word()))); break;
            case 's': {
                const std::string s = guest_string(args.word(), 1024);
                std::snprintf(piece, sizeof piece, (spec + "s").c_str(), s.c_str());
                break;
            }
            case 'p': std::snprintf(piece, sizeof piece, "0x%08X", args.word()); break;
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
                std::snprintf(piece, sizeof piece, (spec + conv).c_str(), args.real());
                break;
            case 'n': (void)args.word(); break;  // (where printf would store the count: nothing is written to the guest)
            case '%': out += '%'; break;
            default: out += f.substr(start, i - start); break;  // not a conversion: as written
        }
        out += piece;
    }
    return out;
}
const std::filesystem::path& game_folder() { return g_folder; }
void set_game_folder(std::filesystem::path folder) { g_folder = std::move(folder); }

}  // namespace rp
