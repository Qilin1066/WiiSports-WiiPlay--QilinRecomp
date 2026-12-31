// The thread model (rp/src/threads.cpp, os.cpp) without the game.
//
// The real scheduler and interrupt layer run "guest" functions written here
// in C++, entered through a function table as lifted code would be. Each test
// is a small program in the OS's API, and the order of events it records is
// checked against what the Wii's OS does: priorities and preemption, blocking
// on message queues, mutexes and condition variables, suspend counts, joins
// and exit values, alarms and OSSleepTicks.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "audio.hpp"
#include "boot.hpp"
#include "os.hpp"
#include "sdk.hpp"
#include "threads.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/report.hpp"

namespace rt = qilin::rt;
using rt::Cpu;

namespace rp {
void dsp_interrupt_enables(uint32_t) {}  // no DSP here
void memory_given_to_gpu(uint32_t) {}  // nor a GPU
}  // namespace rp

namespace {

// The OS functions, at their addresses in the supported build (threads.cpp).
constexpr uint32_t kCreateThread = 0x802085CCu, kResumeThread = 0x80208C3Cu, kSuspendThread = 0x80208ED4u,
                   kCancelThread = 0x8020891Cu, kYieldThread = 0x80208590u, kExitThread = 0x80208838u, kJoinThread = 0x80208AFCu,
                   kGetCurrentThread = 0x80208024u, kInitMutex = 0x802064A4u, kLockMutex = 0x802064DCu,
                   kUnlockMutex = 0x802065B8u, kInitCond = 0x802066ECu, kWaitCond = 0x802066F0u,
                   kSignalCond = 0x802067CCu, kInitMessageQueue = 0x80205A98u, kSendMessage = 0x80205AF8u,
                   kReceiveMessage = 0x80205BC0u, kJamMessage = 0x80205C9Cu, kCreateAlarm = 0x801FFCE4u,
                   kSetAlarm = 0x801FFF44u, kSleepTicks = 0x802092C8u, kGetTime = 0x80209370u,
                   kTicksToCalendarTime = 0x802095BCu, kShutdownSystem = 0x80206B84u, kRestart = 0x80206CA0u,
                   kDisableInterrupts = 0x802052FCu, kRestoreInterrupts = 0x80205324u;
constexpr uint32_t kSetPeriodicAlarm = 0x801FFFB4u, kCancelAlarm = 0x80200038u, kSetInterruptHandler = 0x80205348u,
                   kMaskInterrupts = 0x8020568Cu, kUnmaskInterrupts = 0x8020570Cu;

// The OS's own, at made-up addresses: its default thread and main stack.
constexpr uint32_t kDefaultThread = 0x803CB098u, kMainStackTop = 0x804292E8u, kMainStackEnd = 0x804192E4u;
// New thread priorities, detaching and the switch callback.
constexpr uint32_t kDetachThread = 0x80208D00u, kIsThreadTerminated = 0x80208D10u, kSetThreadPriority = 0x80208D20u,
                   kSetSwitchThreadCallback = 0x80208D30u, kCalendarTimeToTicks = 0x80209600u, kNetGetCalendar = 0x80209604u;
// Thread queues, and the scheduler switch Wii Sports Resort's OS has replaced.
constexpr uint32_t kSleepThread = 0x80208D40u, kWakeupThread = 0x80208D50u, kDisableScheduler = 0x80208D60u,
                   kEnableScheduler = 0x80208D70u;
// The console's buttons' callbacks, and the try-lock Wii Sports Resort's OS has replaced.
constexpr uint32_t kSetPowerCallback = 0x80209610u, kSetResetCallback = 0x80209620u, kTryLockMutex = 0x80209630u;
// The C library's console output on a retail console: the debugger's write (os.cpp).
constexpr uint32_t kTrkWriteConsole = 0x80209640u, kInitThreadQueue = 0x80209650u;

uint32_t symbol(std::string_view name) {
    static const struct {
        const char* name;
        uint32_t address;
    } kTable[] = {
        {"OSCreateThread", kCreateThread}, {"OSResumeThread", kResumeThread}, {"OSSuspendThread", kSuspendThread},
        {"OSCancelThread", kCancelThread}, {"OSYieldThread", kYieldThread}, {"OSExitThread", kExitThread},
        {"OSJoinThread", kJoinThread}, {"OSGetCurrentThread", kGetCurrentThread}, {"OSInitMutex", kInitMutex},
        {"OSLockMutex", kLockMutex}, {"OSUnlockMutex", kUnlockMutex}, {"OSInitCond", kInitCond}, {"OSWaitCond", kWaitCond},
        {"OSSignalCond", kSignalCond}, {"OSInitMessageQueue", kInitMessageQueue}, {"OSSendMessage", kSendMessage},
        {"OSReceiveMessage", kReceiveMessage}, {"OSJamMessage", kJamMessage}, {"OSCreateAlarm", kCreateAlarm},
        {"OSSetAlarm", kSetAlarm}, {"OSSleepTicks", kSleepTicks}, {"OSGetTime", kGetTime},
        {"OSTicksToCalendarTime", kTicksToCalendarTime}, {"OSCalendarTimeToTicks", kCalendarTimeToTicks},
        {"NETGetUniversalCalendar", kNetGetCalendar},
        {"OSShutdownSystem", kShutdownSystem}, {"OSRestart", kRestart}, {"OSDisableInterrupts", kDisableInterrupts},
        {"OSRestoreInterrupts", kRestoreInterrupts}, {"OSDetachThread", kDetachThread},
        {"OSIsThreadTerminated", kIsThreadTerminated}, {"OSSetThreadPriority", kSetThreadPriority},
        {"OSSetSwitchThreadCallback", kSetSwitchThreadCallback}, {"DefaultThread", kDefaultThread},
        {"_stack_addr", kMainStackTop}, {"_stack_end", kMainStackEnd}, {"OSSetPeriodicAlarm", kSetPeriodicAlarm},
        {"OSCancelAlarm", kCancelAlarm}, {"__OSSetInterruptHandler", kSetInterruptHandler},
        {"__OSMaskInterrupts", kMaskInterrupts}, {"__OSUnmaskInterrupts", kUnmaskInterrupts},
        {"OSSleepThread", kSleepThread}, {"OSWakeupThread", kWakeupThread}, {"OSDisableScheduler", kDisableScheduler},
        {"OSEnableScheduler", kEnableScheduler}, {"OSSetPowerCallback", kSetPowerCallback},
        {"OSSetResetCallback", kSetResetCallback}, {"OSTryLockMutex", kTryLockMutex},
        {"__TRK_write_console", kTrkWriteConsole}, {"OSInitThreadQueue", kInitThreadQueue},
    };
    for (const auto& s : kTable)
        if (name == s.name) return s.address;
    return 0;  // the rest of the OS isn't in the test
}

// Guest memory the tests use (MEM1, clear of the addresses the OS fixes).
constexpr uint32_t kThreadC = 0x80100800u, kStackC = 0x80128000u;
constexpr uint32_t kThreadA = 0x80100000u, kThreadB = 0x80100400u, kStackA = 0x80110000u, kStackB = 0x80120000u,
                   kStackSize = 0x8000u, kMutex = 0x80130000u, kCond = 0x80130100u, kQueue = 0x80130200u,
                   kQueueArray = 0x80130300u, kAlarm = 0x80130400u, kOut = 0x80130500u, kCalendar = 0x80130600u,
                   kSleepQueue = 0x80130700u;

std::vector<std::string> g_log;
int g_failures = 0;

void note(const std::string& s) {
    g_log.push_back(s);
    if (std::getenv("THREADS_TEST_VERBOSE")) std::printf("  .. %s\n", s.c_str());
}

uint32_t os(Cpu& c, uint32_t fn, uint32_t a = 0, uint32_t b = 0, uint32_t d = 0, uint32_t e = 0, uint32_t f = 0,
            uint32_t g = 0, uint32_t h = 0) {
    c.r[3] = a, c.r[4] = b, c.r[5] = d, c.r[6] = e, c.r[7] = f, c.r[8] = g, c.r[9] = h;
    rt::call(c, fn);
    return c.r[3];
}
void create(Cpu& c, uint32_t thread, uint32_t entry, uint32_t param, uint32_t stack, int priority, bool detached = false) {
    if (!os(c, kCreateThread, thread, entry, param, stack, kStackSize, static_cast<uint32_t>(priority), detached))
        rt::fatal(&c, "OSCreateThread failed");
}

void expect(const char* test, const std::vector<std::string>& want) {
    if (g_log == want) {
        std::printf("ok   %s\n", test);
    } else {
        ++g_failures;
        std::printf("FAIL %s\n  want:", test);
        for (const auto& s : want) std::printf(" %s", s.c_str());
        std::printf("\n  got: ");
        for (const auto& s : g_log) std::printf(" %s", s.c_str());
        std::printf("\n");
    }
    g_log.clear();
}

// ---- the guest functions, at made-up addresses in the function table.
constexpr uint32_t kFnHigh = 0x80004000u, kFnLowSender = 0x80004010u, kFnMutexTaker = 0x80004020u,
                   kFnCounter = 0x80004030u, kFnExiter = 0x80004040u, kFnAlarm = 0x80004050u,
                   kFnSelf = 0x80004060u, kFnHolder = 0x80004070u, kFnWanter = 0x80004080u, kFnMiddle = 0x80004090u, kFnCancelled = 0x800040A0u, kFnOldSleep = 0x800040B0u, kFnNewSleep = 0x800040C0u, kFnChain = 0x800040D0u, kFnChainWaiter = 0x800040E0u;
constexpr uint32_t kFnResumeA = 0x800040F0u, kFnLoopingHandler = 0x80004100u, kFnSwitch = 0x80004110u;
constexpr uint32_t kFnJoiner = 0x80004120u, kFnSelfCancel = 0x80004130u, kFnSleeper = 0x80004140u;
constexpr uint32_t kFnCancelInterrupted = 0x80004150u, kFnCancelledByAlarm = 0x80004160u, kFnMutexKeeper = 0x80004170u;
constexpr uint32_t kFnCancelMain = 0x800041F0u;
constexpr uint32_t kFnPeriodic = 0x80004200u, kFnInterrupt = 0x80004210u, kFnWake = 0x80004220u,
                   kFnWhichAlarm = 0x80004230u, kFnPower = 0x80004240u, kFnReset = 0x80004250u, kFnTryLocker = 0x80004260u,
                   kFnTryExiter = 0x80004270u, kFnBurner = 0x80004280u, kFnQueueSleeper = 0x80004290u;

// A lifted loop as qilin lift emits it: each time round its back edge tests
// the poll flag and, when it's set, calls the poll hook (a safe point).
void lifted_loop(Cpu& c, int ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end)
        if (rt::poll_due()) c.hooks->poll(c);
}
// The same loop until the log holds `awaited` (a thread an alarm readied has run at a safe point).
// A fixed 100 ms window failed when this thread or the poll clock got no core for that long (a
// computer busy with builds); 30 s only bounds a hang. The order of the notes is still checked.
void lifted_loop_until(Cpu& c, const std::string& awaited) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    const auto seen = [&] { return std::find(g_log.begin(), g_log.end(), awaited) != g_log.end(); };
    while (!seen() && std::chrono::steady_clock::now() < end)
        if (rt::poll_due()) c.hooks->poll(c);
}

void fn_high(Cpu& c) {  // runs as soon as it's resumed, and returns a value
    note("high " + std::to_string(c.r[3]));
    c.r[3] = 42;
}
void fn_low_sender(Cpu& c) {  // runs only when main blocks; main preempts it on the send
    note("low");
    os(c, kSendMessage, kQueue, 7, 1);
    note("low-done");
    c.r[3] = 0;
}
void fn_mutex_taker(Cpu& c) {  // blocks on main's mutex, then signals main's condition
    note("taker");
    os(c, kLockMutex, kMutex);
    note("taker-has-mutex");
    os(c, kSignalCond, kCond);
    os(c, kUnlockMutex, kMutex);
    note("taker-done");
    c.r[3] = 0;
}
void fn_counter(Cpu& c) {  // counts each time it runs, yielding between
    for (int i = 0; i < 3; ++i) {
        note("count " + std::to_string(i));
        os(c, kYieldThread);
    }
    c.r[3] = 0;
}
void fn_exiter(Cpu& c) {  // OSExitThread from deep inside, with a mutex held
    os(c, kLockMutex, kMutex);
    note("exiter");
    os(c, kExitThread, 99);
    note("not reached");
}
int g_periodic = 0;
void fn_periodic(Cpu&) { ++g_periodic; }  // a periodic alarm's handler: counts
void fn_interrupt(Cpu& c) {  // an interrupt handler: (interrupt, context)
    note("interrupt " + std::to_string(c.r[3]) + (rp::interrupts_enabled() ? " on" : " off"));
}
void fn_wake(Cpu& c) {  // wakes the sleep queue's threads
    note("wakes");
    os(c, kWakeupThread, kSleepQueue);
}
void fn_which_alarm(Cpu& c) {  // an alarm handler that says which alarm fired
    note(c.r[3] == kAlarm ? "alarm A" : "alarm B");
}
// The power callback: says how it runs, and hands main a message (main waits for it, every thread
// waiting meanwhile). The reset callback: says it ran.
void fn_power(Cpu& c) {
    note(std::string("power, ") + (rp::in_interrupt() ? "as an interrupt" : "not as an interrupt") +
         (rp::interrupts_enabled() ? ", interrupts on" : ", interrupts off"));
    os(c, kSendMessage, kQueue, 5, 0);
}
void fn_reset(Cpu&) { note("reset"); }
// Keeps the guest CPU busy on its own host thread until the game's threads' CPU time has grown by
// 100 ms (5 s at most), then ends.
void fn_burner(Cpu&) {
    const uint64_t start = rp::guest_cpu_ns();
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    volatile uint32_t spin = 0;
    while (rp::guest_cpu_ns() - start < 100000000ull && std::chrono::steady_clock::now() < give_up)
        for (int i = 0; i < 100000; ++i) spin = spin + 1;
    note(rp::guest_cpu_ns() - start >= 100000000ull ? "burned" : "timed out");
}
void fn_queue_sleeper(Cpu& c) {
    note("asleep");
    os(c, kSleepThread, kSleepQueue);
    note("woken");
}
void fn_try_locker(Cpu& c) { note("A try " + std::to_string(os(c, kTryLockMutex, kMutex))); }  // main holds it
void fn_try_exiter(Cpu& c) {  // takes the free mutex by trying, and ends holding it
    note("B try " + std::to_string(os(c, kTryLockMutex, kMutex)));
}
void fn_alarm(Cpu& c) {  // an alarm handler: (alarm, context)
    note("alarm");
    (void)c;
}
void fn_self(Cpu& c) {  // suspends itself; main resumes it
    note("self-suspend");
    os(c, kSuspendThread, os(c, kGetCurrentThread));
    note("self-resumed");
    c.r[3] = 0;
}

// Priority inversion: a low thread holds a mutex a high one wants, and a middle one is ready.
void fn_holder(Cpu& c) {  // low
    os(c, kLockMutex, kMutex);
    note("low-locks");
    os(c, kResumeThread, kThreadB);  // the high one: runs at once, and blocks on the mutex
    note("low-goes-on");
    os(c, kResumeThread, kThreadC);  // the middle one: must not run before the mutex is free
    note("low-unlocks");
    os(c, kUnlockMutex, kMutex);
    note("low-done");
    c.r[3] = 0;
}
void fn_wanter(Cpu& c) {  // high
    note("high-wants");
    os(c, kLockMutex, kMutex);
    note("high-has-mutex");
    os(c, kUnlockMutex, kMutex);
    c.r[3] = 0;
}
void fn_middle(Cpu& c) {
    note("middle");
    c.r[3] = 0;
}

void fn_cancelled(Cpu& c) {
    os(c, kLockMutex, kMutex);
    note("cancel-owner");
    os(c, kSuspendThread, os(c, kGetCurrentThread));
    note("FAIL cancelled thread resumed");
}
void fn_old_sleep(Cpu& c) {
    const uint64_t ticks = rp::kTimerHz / 1000;
    os(c, kSleepTicks, uint32_t(ticks >> 32), uint32_t(ticks));
    note("FAIL old sleeper resumed");
}

void fn_new_sleep(Cpu& c) {
    const uint64_t ticks = rp::kTimerHz / 50; // 20 ms, later than the cancelled sleeper
    const auto start = std::chrono::steady_clock::now();
    os(c, kSleepTicks, uint32_t(ticks >> 32), uint32_t(ticks));
    const auto elapsed = std::chrono::steady_clock::now() - start;
    note(elapsed >= std::chrono::milliseconds(10) ? "new-sleep-complete" : "FAIL new sleep woke at old deadline");
}

void fn_chain(Cpu& c) {
    os(c, kLockMutex, kMutex + 0x40);
    os(c, kLockMutex, kMutex);
    note("chain-runs");
    os(c, kUnlockMutex, kMutex);
    os(c, kUnlockMutex, kMutex + 0x40);
}
void fn_chain_waiter(Cpu& c) { os(c, kLockMutex, kMutex + 0x40); os(c, kUnlockMutex, kMutex + 0x40); }
void fn_resume_a(Cpu& c) {  // an alarm handler that readies thread A
    os(c, kResumeThread, kThreadA);
}
// The switch callback: (from, to), named by who they are.
std::string who(uint32_t t) { return t == kDefaultThread ? "main" : t == kThreadA ? "A" : t == kThreadB ? "B" : "?"; }
void fn_switch(Cpu& c) { note("switch " + who(c.r[3]) + ">" + who(c.r[4])); }
void fn_joiner(Cpu& c) {  // joins A
    const uint32_t joined = os(c, kJoinThread, kThreadA, kOut);
    note("B join " + std::to_string(joined) + " " + std::to_string(rt::peek32(kOut)));
}
void fn_sleeper(Cpu& c) {  // sleeps a second
    note("sleep");
    os(c, kSleepTicks, 0, static_cast<uint32_t>(rp::kTimerHz));
    note("woke");
}
void fn_cancel_main(Cpu& c) {  // Wii Party's shut-down: the main thread cancelled, then the console off
    os(c, kCancelThread, kDefaultThread);
    os(c, kSleepTicks, 0, rp::kTimerHz / 10);  // (long enough for the main thread's host to wake to its end)
    rt::call(c, kShutdownSystem);
}
void fn_self_cancel(Cpu& c) {
    os(c, kCancelThread, os(c, kGetCurrentThread));
    note("FAIL a thread went on after cancelling itself");
}
void fn_cancel_interrupted(Cpu& c) {  // an alarm handler that cancels thread A, which it interrupted
    note("alarm-cancels");
    os(c, kCancelThread, kThreadA);
    note("handler-done");
}
void fn_cancelled_by_alarm(Cpu& c) {  // loops until an alarm's handler cancels it
    note("looping");
    os(c, kCreateAlarm, kAlarm);
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(rp::kTimerHz / 500), c.r[7] = kFnCancelInterrupted;
    rt::call(c, kSetAlarm);
    lifted_loop(c, 5000);
    note("FAIL a thread cancelled by an interrupt ran on");
}
void fn_mutex_keeper(Cpu& c) {  // ends holding the mutex, made again and taken by main meanwhile
    os(c, kLockMutex, kMutex);
    os(c, kSuspendThread, os(c, kGetCurrentThread));
    note("keeper-ends");
}
void fn_looping_handler(Cpu& c) {  // one that readies A, then loops: nothing may switch inside it
    os(c, kResumeThread, kThreadA);
    lifted_loop(c, 10);
    note("handler-done");
}

// What qilin lift generates for a replaced function: a stub in the function
// table that hands the call to the runtime's registry.
template <uint32_t A>
void replaced(Cpu& c) {
    c.hooks->replaced(c, A);
}
#define STUB(a) {a, replaced<a>}

const rt::FunctionEntry kFunctions[] = {  // sorted by address
    {kFnHigh, fn_high},
    {kFnLowSender, fn_low_sender},
    {kFnMutexTaker, fn_mutex_taker},
    {kFnCounter, fn_counter},
    {kFnExiter, fn_exiter},
    {kFnAlarm, fn_alarm},
    {kFnSelf, fn_self},
    {kFnHolder, fn_holder},
    {kFnWanter, fn_wanter},
    {kFnMiddle, fn_middle},
    {kFnCancelled, fn_cancelled}, {kFnOldSleep, fn_old_sleep}, {kFnNewSleep, fn_new_sleep},
    {kFnChain, fn_chain}, {kFnChainWaiter, fn_chain_waiter},
    {kFnResumeA, fn_resume_a}, {kFnLoopingHandler, fn_looping_handler}, {kFnSwitch, fn_switch},
    {kFnJoiner, fn_joiner}, {kFnSelfCancel, fn_self_cancel}, {kFnSleeper, fn_sleeper},
    {kFnCancelInterrupted, fn_cancel_interrupted}, {kFnCancelledByAlarm, fn_cancelled_by_alarm}, {kFnMutexKeeper, fn_mutex_keeper},
    {kFnCancelMain, fn_cancel_main},
    {kFnPeriodic, fn_periodic}, {kFnInterrupt, fn_interrupt}, {kFnWake, fn_wake},
    {kFnWhichAlarm, fn_which_alarm}, {kFnPower, fn_power}, {kFnReset, fn_reset}, {kFnTryLocker, fn_try_locker},
    {kFnTryExiter, fn_try_exiter}, {kFnBurner, fn_burner}, {kFnQueueSleeper, fn_queue_sleeper},
    STUB(kCreateAlarm),
    STUB(kSetAlarm),
    STUB(kSetPeriodicAlarm),
    STUB(kCancelAlarm),
    STUB(kDisableInterrupts),
    STUB(kRestoreInterrupts),
    STUB(kSetInterruptHandler),
    STUB(kMaskInterrupts),
    STUB(kUnmaskInterrupts),
    STUB(kInitMessageQueue),
    STUB(kSendMessage),
    STUB(kReceiveMessage),
    STUB(kJamMessage),
    STUB(kInitMutex),
    STUB(kLockMutex),
    STUB(kUnlockMutex),
    STUB(kInitCond),
    STUB(kWaitCond),
    STUB(kSignalCond),
    STUB(kShutdownSystem),
    STUB(kRestart),
    STUB(kGetCurrentThread),
    STUB(kYieldThread),
    STUB(kCreateThread),
    STUB(kExitThread),
    STUB(kCancelThread),
    STUB(kJoinThread),
    STUB(kResumeThread),
    STUB(kDetachThread),
    STUB(kIsThreadTerminated),
    STUB(kSetThreadPriority),
    STUB(kSetSwitchThreadCallback),
    STUB(kSleepThread),
    STUB(kWakeupThread),
    STUB(kDisableScheduler),
    STUB(kEnableScheduler),
    STUB(kSuspendThread),
    STUB(kSleepTicks),
    STUB(kGetTime),
    STUB(kTicksToCalendarTime),
    STUB(kCalendarTimeToTicks),
    STUB(kNetGetCalendar),
    STUB(kSetPowerCallback),
    STUB(kSetResetCallback),
    STUB(kTryLockMutex),
    STUB(kTrkWriteConsole),
    STUB(kInitThreadQueue),
};
#undef STUB

// ---- the tests, run in order by the main thread (priority 16).
void test_preemption(Cpu& c) {
    create(c, kThreadA, kFnHigh, 1, kStackA, 8);
    note("created");
    os(c, kResumeThread, kThreadA);  // outranks main: runs before this returns
    note("back");
    os(c, kJoinThread, kThreadA, kOut);
    note("joined " + std::to_string(rt::peek32(kOut)));
    expect("a higher priority thread runs as soon as it is resumed", {"created", "high 1", "back", "joined 42"});
}

void test_message_queue(Cpu& c) {
    os(c, kInitMessageQueue, kQueue, kQueueArray, 2);
    create(c, kThreadA, kFnLowSender, 0, kStackA, 20);
    os(c, kResumeThread, kThreadA);  // lower priority: main goes on
    note("main");
    os(c, kReceiveMessage, kQueue, kOut, 1);  // blocks: the sender runs; its send readies main, which preempts it
    note("got " + std::to_string(rt::peek32(kOut)));
    os(c, kJoinThread, kThreadA, 0);
    note("joined");
    expect("a blocking receive runs a lower thread, and the send preempts it", {"main", "low", "got 7", "low-done", "joined"});

    // FIFO order, a full queue refuses a non-blocking send, a jam goes first.
    os(c, kInitMessageQueue, kQueue, kQueueArray, 2);
    note(std::to_string(os(c, kSendMessage, kQueue, 1, 0)));
    note(std::to_string(os(c, kSendMessage, kQueue, 2, 0)));
    note(std::to_string(os(c, kSendMessage, kQueue, 3, 0)));  // full
    os(c, kReceiveMessage, kQueue, kOut, 0);
    note("r" + std::to_string(rt::peek32(kOut)));
    note(std::to_string(os(c, kJamMessage, kQueue, 9, 0)));
    for (int i = 0; i < 2; ++i) {
        os(c, kReceiveMessage, kQueue, kOut, 0);
        note("r" + std::to_string(rt::peek32(kOut)));
    }
    note(std::to_string(os(c, kReceiveMessage, kQueue, kOut, 0)));  // empty
    expect("message queues keep order, refuse when full, jam to the front",
           {"1", "1", "0", "r1", "1", "r9", "r2", "0"});
}

// A thread queue made again where an old one was (a stack object's place): the old one's sleeper
// isn't woken by the new one's wake, and can still be ended.
void test_queue_made_again(Cpu& c) {
    os(c, kInitThreadQueue, kSleepQueue);
    create(c, kThreadA, kFnQueueSleeper, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // outranks main: sleeps
    os(c, kInitThreadQueue, kSleepQueue);
    os(c, kWakeupThread, kSleepQueue);
    note("made again");
    os(c, kCancelThread, kThreadA);
    os(c, kInitThreadQueue, kSleepQueue);
    create(c, kThreadA, kFnQueueSleeper, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    os(c, kWakeupThread, kSleepQueue);
    os(c, kJoinThread, kThreadA, 0);
    expect("a thread queue made again forgets the old one's sleepers", {"asleep", "made again", "asleep", "woken"});
}

void test_mutex_and_condition(Cpu& c) {
    os(c, kInitMutex, kMutex);
    os(c, kInitCond, kCond);
    os(c, kLockMutex, kMutex);
    os(c, kLockMutex, kMutex);  // recursive
    create(c, kThreadA, kFnMutexTaker, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // runs, blocks on the mutex, main goes on
    os(c, kUnlockMutex, kMutex);     // still held once: nothing happens, and the wait restores this count
    note("main-waits");
    os(c, kWaitCond, kCond, kMutex);  // releases it entirely; the taker runs to the end
    note("main-woke owner=" + std::to_string(rt::peek32(kMutex + 8) == os(c, kGetCurrentThread)) +
         " count=" + std::to_string(rt::peek32(kMutex + 0xC)));
    os(c, kUnlockMutex, kMutex);
    os(c, kJoinThread, kThreadA, 0);
    expect("a mutex blocks its taker; waiting on a condition releases it, recursion included",
           {"taker", "main-waits", "taker-has-mutex", "taker-done", "main-woke owner=1 count=1"});
}

void test_priority_inheritance(Cpu& c) {
    os(c, kInitMutex, kMutex);
    create(c, kThreadA, kFnHolder, 0, kStackA, 20);
    create(c, kThreadB, kFnWanter, 0, kStackB, 8);
    create(c, kThreadC, kFnMiddle, 0, kStackC, 12);
    os(c, kResumeThread, kThreadA);  // below main: runs when main waits for it
    os(c, kJoinThread, kThreadA, 0);
    os(c, kJoinThread, kThreadB, 0);
    os(c, kJoinThread, kThreadC, 0);
    expect("a mutex's waiter lends its priority to the owner: no thread in between runs first",
           {"low-locks", "high-wants", "low-goes-on", "low-unlocks", "high-has-mutex", "middle", "low-done"});
}

void test_yield_and_suspend(Cpu& c) {
    // Yielding passes to threads of the same priority in turn, never to lower ones.
    create(c, kThreadA, kFnCounter, 0, kStackA, 16);
    create(c, kThreadB, kFnHigh, 2, kStackB, 30);
    os(c, kResumeThread, kThreadA);
    os(c, kResumeThread, kThreadB);
    for (int i = 0; i < 2; ++i) {
        note("main " + std::to_string(i));
        os(c, kYieldThread);
    }
    os(c, kJoinThread, kThreadA, 0);  // blocks: the counter finishes, then the low one runs
    os(c, kJoinThread, kThreadB, 0);
    expect("yield takes turns within a priority", {"main 0", "count 0", "main 1", "count 1", "count 2", "high 2"});

    // Suspend counts: a created thread starts at 1; two suspends need two more resumes.
    create(c, kThreadA, kFnHigh, 3, kStackA, 8);
    note(std::to_string(os(c, kSuspendThread, kThreadA)));
    note(std::to_string(os(c, kResumeThread, kThreadA)));
    note(std::to_string(os(c, kResumeThread, kThreadA)));  // 1 -> 0: runs before the call returns
    os(c, kJoinThread, kThreadA, 0);
    // A thread suspending itself runs again only once resumed.
    create(c, kThreadA, kFnSelf, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    note("main");
    os(c, kResumeThread, kThreadA);
    os(c, kJoinThread, kThreadA, 0);
    expect("suspend counts", {"1", "2", "high 3", "1", "self-suspend", "main", "self-resumed"});
}

// Resort's OS (OSTryLockMutex replaced): a free mutex is taken, the owner's is counted once more,
// another's is refused at once; one taken by trying is the thread's like any (released as it ends).
void test_try_lock(Cpu& c) {
    os(c, kInitMutex, kMutex);
    note(std::to_string(os(c, kTryLockMutex, kMutex)));
    const uint32_t again = os(c, kTryLockMutex, kMutex);  // (before the count is read: the operands of + aren't ordered)
    note(std::to_string(again) + " count " + std::to_string(rt::peek32(kMutex + 0xC)));
    create(c, kThreadA, kFnTryLocker, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // outranks main: runs, and doesn't wait
    os(c, kUnlockMutex, kMutex);
    os(c, kUnlockMutex, kMutex);
    os(c, kJoinThread, kThreadA, 0);
    create(c, kThreadB, kFnTryExiter, 0, kStackB, 8);
    os(c, kResumeThread, kThreadB);
    os(c, kJoinThread, kThreadB, 0);
    note("owner " + std::to_string(rt::peek32(kMutex + 8)));
    expect("OSTryLockMutex: free taken, own counted, another's refused; released when its thread ends",
           {"1", "1 count 2", "A try 0", "B try 1", "owner 0"});
}

// Resort's OS: with the scheduler off, the running thread keeps the CPU whatever it readies.
void test_scheduler_off(Cpu& c) {
    create(c, kThreadA, kFnHigh, 6, kStackA, 8);
    note(std::to_string(os(c, kDisableScheduler)));
    os(c, kResumeThread, kThreadA);  // outranks main, but can't run yet
    note("still-main");
    note(std::to_string(os(c, kEnableScheduler)));
    note("enabled");  // enabling doesn't switch by itself, as on the OS
    os(c, kYieldThread);
    note("after");
    os(c, kJoinThread, kThreadA, 0);
    expect("OSDisableScheduler holds back a higher thread until the scheduler is on again",
           {"0", "still-main", "1", "enabled", "high 6", "after"});
}

// Wii Sports Resort's OS (OSDisableScheduler replaced): with the scheduler off, SelectThread
// (8004E030) returns at once, so a thread that sleeps or suspends itself runs on in that state
// and leaves the CPU at the first switch after the scheduler is on again; woken or resumed
// before then, it never leaves.
void test_scheduler_off_self(Cpu& c) {
    const uint32_t me = os(c, kGetCurrentThread);
    const auto state = [me] { return std::to_string(rt::peek16(me + 0x2C8)) + "/" + std::to_string(rt::peek32(me + 0x2CC)); };
    create(c, kThreadA, kFnWake, 0, kStackA, 20);  // below main: waits
    os(c, kResumeThread, kThreadA);
    os(c, kDisableScheduler);
    os(c, kSleepThread, kSleepQueue);
    note("slept " + state());
    os(c, kEnableScheduler);
    note("enabled");
    os(c, kYieldThread);  // A runs, and its wake-up gives main the CPU back
    note("back " + state());
    os(c, kJoinThread, kThreadA, 0);
    expect("with the scheduler off, a sleeping thread runs on until the scheduler next switches",
           {"slept 4/0", "enabled", "wakes", "back 2/0"});

    create(c, kThreadA, kFnWake, 0, kStackA, 20);
    os(c, kResumeThread, kThreadA);
    os(c, kDisableScheduler);
    os(c, kSleepThread, kSleepQueue);
    os(c, kWakeupThread, kSleepQueue);  // woken before it left
    note("woken " + state());
    os(c, kEnableScheduler);
    os(c, kYieldThread);  // main is still the best: it stays
    note("stayed " + state());
    os(c, kDisableScheduler);
    const uint32_t suspended = os(c, kSuspendThread, me);  // no switch
    note(std::to_string(suspended) + " " + state());
    const uint32_t resumed = os(c, kResumeThread, me);
    note(std::to_string(resumed) + " " + state());
    os(c, kEnableScheduler);
    os(c, kYieldThread);
    note("resumed " + state());
    os(c, kJoinThread, kThreadA, 0);  // A runs only now, and wakes no one
    expect("woken or resumed while the scheduler is off, it keeps the CPU",
           {"woken 1/0", "stayed 2/0", "0 1/1", "1 1/0", "resumed 2/0", "wakes"});
}

void test_exit(Cpu& c) {
    os(c, kInitMutex, kMutex);
    create(c, kThreadA, kFnExiter, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    note("owner " + std::to_string(rt::peek32(kMutex + 8)));  // released by the exit
    const uint32_t joined = os(c, kJoinThread, kThreadA, kOut);  // before reading what it wrote
    note("join " + std::to_string(joined) + " " + std::to_string(rt::peek32(kOut)));
    create(c, kThreadA, kFnHigh, 4, kStackA, 8, true);  // detached: can't be joined
    os(c, kResumeThread, kThreadA);
    note("join " + std::to_string(os(c, kJoinThread, kThreadA, kOut)));
    expect("OSExitThread ends a thread with its value and releases its mutexes",
           {"exiter", "owner 0", "join 1 99", "high 4", "join 0"});
}

// OSJoinThread as the OS's (Wii Play 8004E800): one joiner waits, another finds the queue
// taken and gets FALSE at once; a joined thread reads as state 0 and can't be joined again; a
// detached one reads as 0 when it ends; one that cancels itself keeps the value it was created
// with (-1), as OSCancelThread stores none.
void test_join(Cpu& c) {
    create(c, kThreadA, kFnHigh, 7, kStackA, 20);
    os(c, kResumeThread, kThreadA);
    create(c, kThreadB, kFnJoiner, 0, kStackB, 8);
    os(c, kResumeThread, kThreadB);  // runs at once, and waits for A
    note("main join " + std::to_string(os(c, kJoinThread, kThreadA, kOut)));
    os(c, kJoinThread, kThreadB, 0);  // main waits: A runs, then B
    note("A state " + std::to_string(rt::peek16(kThreadA + 0x2C8)) + " terminated " +
         std::to_string(os(c, kIsThreadTerminated, kThreadA)));
    note("again " + std::to_string(os(c, kJoinThread, kThreadA, kOut)));
    create(c, kThreadA, kFnHigh, 9, kStackA, 8, true);
    os(c, kResumeThread, kThreadA);
    char detached[64];
    std::snprintf(detached, sizeof detached, "detached state %u val %08X", rt::peek16(kThreadA + 0x2C8), rt::peek32(kThreadA + 0x2D8));
    note(detached);
    create(c, kThreadA, kFnSelfCancel, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    rt::poke32(kOut, 0);
    const uint32_t joined = os(c, kJoinThread, kThreadA, kOut);
    note("self-cancel join " + std::to_string(joined) + " " + std::to_string(static_cast<int32_t>(rt::peek32(kOut))));
    expect("OSJoinThread: one joiner, state 0 once joined or detached and ended; a self-cancel stores no value",
           {"main join 0", "high 7", "B join 1 42", "A state 0 terminated 1", "again 0", "high 9", "detached state 0 val FFFFFFFF",
            "self-cancel join 1 -1"});
}

// guest_cpu_ns counts every guest thread's CPU time while it held the guest CPU, so main, blocked
// while a thread of higher priority ran on its own host thread, sees that thread's time (the audio
// skip line's; main's own host thread's clock saw none of it).
void test_guest_cpu(Cpu& c) {
    const uint64_t before = rp::guest_cpu_ns();
    create(c, kThreadA, kFnBurner, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // runs at once, to its end
    os(c, kJoinThread, kThreadA, kOut);
    const uint64_t ran = rp::guest_cpu_ns() - before;
    note(ran >= 100000000ull ? "at least 100 ms" : "only " + std::to_string(ran / 1000000) + " ms");
    expect("guest_cpu_ns counts the CPU time of the thread that ran while main waited", {"burned", "at least 100 ms"});
}

void test_priority_detach_switch(Cpu& c) {
    // A thread made to outrank main runs at once; one made lower waits for main to block.
    create(c, kThreadA, kFnHigh, 1, kStackA, 20);
    os(c, kResumeThread, kThreadA);
    note("A waits");
    note("set " + std::to_string(os(c, kSetThreadPriority, kThreadA, 4)));  // now above main: runs
    note("terminated " + std::to_string(os(c, kIsThreadTerminated, kThreadA)));
    note("bad " + std::to_string(os(c, kSetThreadPriority, kThreadA, 32)));
    // Detaching one that has ended: a join then says no.
    os(c, kDetachThread, kThreadA);
    note("join " + std::to_string(os(c, kJoinThread, kThreadA, kOut)));
    // The switch callback sees every switch, from and to.
    note("before " + std::to_string(os(c, kSetSwitchThreadCallback, kFnSwitch)));
    create(c, kThreadB, kFnHigh, 2, kStackB, 8);
    os(c, kResumeThread, kThreadB);
    os(c, kSetSwitchThreadCallback, 0);
    os(c, kJoinThread, kThreadB, kOut);
    expect("OSSetThreadPriority, OSIsThreadTerminated, OSDetachThread and the switch callback",
           {"A waits", "high 1", "set 1", "terminated 1", "bad 0", "join 0", "before 0", "switch main>B", "high 2",
            "switch B>main"});
}

// An alarm's handler cancels the thread it interrupted: the handler runs to its end, then the thread
// ends (its joiner reads the -1 it was created with), and interrupts go on being delivered after it.
void test_cancel_from_interrupt(Cpu& c) {
    create(c, kThreadA, kFnCancelledByAlarm, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // above main: it runs at once, until the alarm's handler cancels it
    const uint32_t joined = os(c, kJoinThread, kThreadA, kOut);
    note("joined " + std::to_string(joined) + " " + std::to_string(static_cast<int32_t>(rt::peek32(kOut))));
    create(c, kThreadA, kFnHigh, 7, kStackA, 8);
    os(c, kCreateAlarm, kAlarm);
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(rp::kTimerHz / 1000), c.r[7] = kFnResumeA;
    rt::call(c, kSetAlarm);
    lifted_loop_until(c, "high 7");
    os(c, kJoinThread, kThreadA, 0);
    expect("a thread cancelled by an interrupt's handler ends when the interrupt is over; interrupts go on",
           {"looping", "alarm-cancels", "handler-done", "joined 1 -1", "high 7"});
}

// A mutex made again while a thread held it: that thread's end leaves it to whoever holds it by then.
void test_mutex_made_again(Cpu& c) {
    os(c, kInitMutex, kMutex);
    create(c, kThreadA, kFnMutexKeeper, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    os(c, kInitMutex, kMutex);
    os(c, kLockMutex, kMutex);
    os(c, kResumeThread, kThreadA);
    os(c, kJoinThread, kThreadA, 0);
    note(rt::peek32(kMutex + 8) == kDefaultThread && rt::peek32(kMutex + 0xC) == 1 ? "still main's" : "FAIL the mutex was released");
    os(c, kUnlockMutex, kMutex);
    expect("a mutex made again is no longer its old holder's to release", {"keeper-ends", "still main's"});
}

// An interrupt nothing handles is dropped (it ended the game).
void test_no_handler(Cpu& c) {
    os(c, kSetInterruptHandler, 21, 0);
    os(c, kUnmaskInterrupts, 0x80000000u >> 21);
    rp::raise_interrupt(21);
    os(c, kRestoreInterrupts, 1);
    os(c, kMaskInterrupts, 0x80000000u >> 21);
    note("goes on");
    expect("an interrupt with no handler is dropped", {"goes on"});
}

void test_cancellation(Cpu& c) {
    // Cancellation must unlock held mutexes, and the native thread must keep
    // its object alive while it unwinds even if the guest address is reused.
    for (int i = 0; i < 64; ++i) {
        os(c, kInitMutex, kMutex);
        create(c, kThreadA, kFnCancelled, 0, kStackA, 8);
        os(c, kResumeThread, kThreadA);
        os(c, kCancelThread, kThreadA);
        if (rt::peek32(kMutex + 8) != 0 || rt::peek32(kMutex + 0xC) != 0)
            note("FAIL cancelled owner kept mutex");
        os(c, kLockMutex, kMutex);
        os(c, kUnlockMutex, kMutex);
        create(c, kThreadA, kFnHigh, 5, kStackA, 8);
        os(c, kResumeThread, kThreadA);
        os(c, kJoinThread, kThreadA, 0);
    }
    std::vector<std::string> expected;
    for (int i = 0; i < 64; ++i) { expected.push_back("cancel-owner"); expected.push_back("high 5"); }
    expect("cancelled owners release mutexes and thread addresses can be reused immediately", expected);

    // Cancel a timed sleeper, reuse its address for a self-suspended thread,
    // then let the old deadline pass. It must still need an explicit resume.
    create(c, kThreadA, kFnOldSleep, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    os(c, kCancelThread, kThreadA);
    create(c, kThreadA, kFnSelf, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    const uint64_t ticks = rp::kTimerHz / 200;
    os(c, kSleepTicks, uint32_t(ticks >> 32), uint32_t(ticks));
    note("main-resumes-new");
    os(c, kResumeThread, kThreadA);
    os(c, kJoinThread, kThreadA, 0);
    expect("cancelled sleep deadline cannot resume a replacement thread",
           {"self-suspend", "main-resumes-new", "self-resumed"});
    create(c, kThreadA, kFnOldSleep, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    os(c, kCancelThread, kThreadA);
    create(c, kThreadA, kFnNewSleep, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);
    os(c, kJoinThread, kThreadA, 0);
    expect("a replacement sleeper keeps its own deadline", {"new-sleep-complete"});
}

void test_donation_withdrawal(Cpu& c) {
    os(c, kInitMutex, kMutex);
    os(c, kInitMutex, kMutex + 0x40);
    os(c, kLockMutex, kMutex);
    const uint32_t me = os(c, kGetCurrentThread);
    create(c, kThreadA, kFnChain, 0, kStackA, 12);
    os(c, kResumeThread, kThreadA);
    note("base-donation " + std::to_string(rt::peek32(me + 0x2D0)));
    create(c, kThreadB, kFnChainWaiter, 0, kStackB, 8);
    os(c, kResumeThread, kThreadB);
    note("chain-donation " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kSuspendThread, kThreadB);
    note("suspended " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kResumeThread, kThreadB);
    note("resumed " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kCancelThread, kThreadB);
    note("cancelled " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kCancelThread, kThreadA);
    note("restored " + std::to_string(rt::peek32(me + 0x2D0)));
    os(c, kUnlockMutex, kMutex);
    expect("priority donations propagate and withdraw across a chain",
           {"base-donation 12", "chain-donation 8", "suspended 12", "resumed 8", "cancelled 12", "restored 16"});
}

// Alarms due together (no safe point came between their times) fire in the order of their times,
// as the OS's alarm queue has them, whatever their addresses.
void test_alarm_order(Cpu& c) {
    const uint64_t ms = rp::kTimerHz / 1000;
    constexpr uint32_t kAlarmB = kAlarm + 0x40;
    const auto set = [&](uint32_t alarm, uint64_t ticks) {
        os(c, kCreateAlarm, alarm);
        c.r[3] = alarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(ticks), c.r[7] = kFnWhichAlarm;
        rt::call(c, kSetAlarm);
    };
    const uint32_t was = os(c, kDisableInterrupts);
    set(kAlarm, 3 * ms);
    set(kAlarmB, 2 * ms);  // the later address, the earlier time
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    os(c, kRestoreInterrupts, was);  // both arrive here
    expect("alarms due together fire in their times' order", {"alarm B", "alarm A"});
}

// The console's POWER and RESET buttons pressed from another host thread (the window's, os.hpp): with
// no callback set, nothing to press; with one, it runs as an interrupt (interrupts off), here while
// every thread waits; RESET's likewise, inside a lifted loop.
void test_buttons(Cpu& c) {
    note(rp::press_power_button() ? "pressed" : "no callback");
    note("was " + std::to_string(os(c, kSetPowerCallback, kFnPower)));
    os(c, kInitMessageQueue, kQueue, kQueueArray, 2);
    os(c, kCreateAlarm, kAlarm);  // (a deadline, as the retrace always is: every thread waiting isn't a deadlock)
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(rp::kTimerHz), c.r[7] = kFnAlarm;
    rt::call(c, kSetAlarm);
    bool pressed = false;  // (noted here: the log is this thread's)
    std::thread presser([&pressed] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pressed = rp::press_power_button();
    });
    os(c, kReceiveMessage, kQueue, kOut, 1);  // every thread waits until the press
    presser.join();
    note(pressed ? "pressed" : "no callback");
    note("got " + std::to_string(rt::peek32(kOut)));
    os(c, kCancelAlarm, kAlarm);
    os(c, kSetResetCallback, kFnReset);
    std::thread([&pressed] { pressed = rp::press_reset_button(); }).join();
    note(pressed ? "reset pressed" : "no reset callback");
    lifted_loop_until(c, "reset");
    note("was " + std::to_string(os(c, kSetPowerCallback, 0) == kFnPower) + " " + std::to_string(os(c, kSetResetCallback, 0) == kFnReset));
    note(rp::press_power_button() || rp::press_reset_button() ? "pressed" : "no callback");
    expect("the POWER and RESET buttons run the game's callbacks as interrupts",
           {"no callback", "was 0", "power, as an interrupt, interrupts off", "pressed", "got 5", "reset pressed", "reset", "was 1 1",
            "no callback"});
}

void test_alarm_and_sleep(Cpu& c) {
    // An alarm in 1 ms; main sleeps 5 ms with nothing else to run: the alarm's
    // handler runs while every thread waits, then main wakes on time.
    const uint64_t ms = rp::kTimerHz / 1000;
    const auto t0 = std::chrono::steady_clock::now();
    os(c, kCreateAlarm, kAlarm);
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(ms), c.r[7] = kFnAlarm;
    rt::call(c, kSetAlarm);
    c.r[3] = 0, c.r[4] = static_cast<uint32_t>(5 * ms);
    rt::call(c, kSleepTicks);
    const auto took = std::chrono::steady_clock::now() - t0;
    note("slept");
    note(took >= std::chrono::milliseconds(5) ? "on time" : "early");
    note(rt::peek32(kAlarm) == 0 ? "disarmed" : "armed");  // a one-shot alarm clears its handler
    expect("an alarm fires while every thread waits, and OSSleepTicks wakes on time",
           {"alarm", "slept", "on time", "disarmed"});
}

// OSSleepTicks as the OS's: the sleeper is suspended (ready, suspend count 1) under an alarm
// that resumes it, so another thread's OSResumeThread wakes it early; the old alarm then does
// nothing to it.
void test_sleep_resumed(Cpu& c) {
    const auto t0 = std::chrono::steady_clock::now();
    create(c, kThreadA, kFnSleeper, 0, kStackA, 8);
    os(c, kResumeThread, kThreadA);  // outranks main: runs, and sleeps
    note("state " + std::to_string(rt::peek16(kThreadA + 0x2C8)) + " suspend " + std::to_string(rt::peek32(kThreadA + 0x2CC)));
    note("resume " + std::to_string(os(c, kResumeThread, kThreadA)));  // wakes it: it runs before this returns
    os(c, kJoinThread, kThreadA, 0);
    note(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500) ? "early" : "slept the second");
    expect("OSSleepTicks suspends its thread under an alarm: OSResumeThread wakes it early",
           {"sleep", "state 1 suspend 1", "woke", "resume 1", "early"});
}

// A periodic alarm (OSSetPeriodicAlarm) fires each period and stays armed, its next time a
// whole number of periods from its start; OSCancelAlarm stops it, a firing already posted too.
void test_periodic_alarm(Cpu& c) {
    const uint64_t period = rp::kTimerHz / 200;  // 5 ms
    const auto sleep_ticks = [&](uint64_t ticks) {
        c.r[3] = static_cast<uint32_t>(ticks >> 32), c.r[4] = static_cast<uint32_t>(ticks);
        rt::call(c, kSleepTicks);
    };
    os(c, kCreateAlarm, kAlarm);
    rt::call(c, kGetTime);
    const uint64_t start = (uint64_t{c.r[3]} << 32 | c.r[4]) + period;
    c.r[3] = kAlarm, c.r[5] = static_cast<uint32_t>(start >> 32), c.r[6] = static_cast<uint32_t>(start);
    c.r[7] = static_cast<uint32_t>(period >> 32), c.r[8] = static_cast<uint32_t>(period), c.r[9] = kFnPeriodic;
    rt::call(c, kSetPeriodicAlarm);
    for (int i = 0; i < 400 && g_periodic < 3; ++i) sleep_ticks(period);
    note(g_periodic >= 3 ? "fired again" : "fired " + std::to_string(g_periodic) + " times");
    note(rt::peek32(kAlarm) == kFnPeriodic ? "armed" : "disarmed");
    const uint64_t next = uint64_t{rt::peek32(kAlarm + 8)} << 32 | rt::peek32(kAlarm + 12);
    note(next > start && (next - start) % period == 0 ? "on the period" : "off the period");
    os(c, kCancelAlarm, kAlarm);
    const int fired = g_periodic;
    sleep_ticks(4 * period);
    note(g_periodic == fired ? "stopped" : "fired after OSCancelAlarm");
    expect("a periodic alarm fires each period until OSCancelAlarm", {"fired again", "armed", "on the period", "stopped"});
}


// A periodic alarm started at the current time fires then, not a period later: the OS's
// InsertAlarm (Resort 80044FA8-80044FC0) moves the first firing on only for a start before
// the time. The time base is held still (a parked thread freezes it) so the two are equal.
void test_periodic_now(Cpu& c) {
    const uint64_t period = rp::kTimerHz / 100;  // 10 ms
    rp::request_pause(true);
    std::thread parked(rp::park_if_requested);
    while (!rp::game_parked()) std::this_thread::yield();
    os(c, kCreateAlarm, kAlarm);
    rt::call(c, kGetTime);
    const uint64_t start = uint64_t{c.r[3]} << 32 | c.r[4];
    c.r[3] = kAlarm, c.r[5] = static_cast<uint32_t>(start >> 32), c.r[6] = static_cast<uint32_t>(start);
    c.r[7] = static_cast<uint32_t>(period >> 32), c.r[8] = static_cast<uint32_t>(period), c.r[9] = kFnPeriodic;
    rt::call(c, kSetPeriodicAlarm);
    const uint64_t fire = uint64_t{rt::peek32(kAlarm + 8)} << 32 | rt::peek32(kAlarm + 12);
    os(c, kCancelAlarm, kAlarm);
    rp::request_pause(false);
    parked.join();
    note(fire == start ? "at the start" : fire == start + period ? "a period late" : "elsewhere");
    expect("a periodic alarm started now first fires now", {"at the start"});
}

// A periodic alarm whose firing waits (interrupts off) while more periods pass fires once when
// they're back on, its next time after then: the OS's DecrementerExceptionCallback takes it off
// the queue and reinserts it (InsertAlarm) only when its interrupt is taken.
void test_periodic_backlog(Cpu& c) {
    const uint64_t period = rp::kTimerHz / 1000;  // 1 ms
    g_periodic = 0;
    os(c, kCreateAlarm, kAlarm);
    const uint32_t was = os(c, kDisableInterrupts);
    rt::call(c, kGetTime);
    const uint64_t start = (uint64_t{c.r[3]} << 32 | c.r[4]) + period;
    c.r[3] = kAlarm, c.r[5] = static_cast<uint32_t>(start >> 32), c.r[6] = static_cast<uint32_t>(start);
    c.r[7] = static_cast<uint32_t>(period >> 32), c.r[8] = static_cast<uint32_t>(period), c.r[9] = kFnPeriodic;
    rt::call(c, kSetPeriodicAlarm);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(6);
    while (std::chrono::steady_clock::now() < until) rp::poll_loop(c);  // periods pass; delivery waits
    note(g_periodic == 0 ? "held" : "ran with interrupts off");
    rt::call(c, kGetTime);  // just before the firing: it comes no earlier than this
    const uint64_t restored = uint64_t{c.r[3]} << 32 | c.r[4];
    os(c, kRestoreInterrupts, was);  // the firing arrives here
    const int fired = g_periodic;
    rt::call(c, kGetTime);
    const uint64_t now = uint64_t{c.r[3]} << 32 | c.r[4];
    const uint64_t next = uint64_t{rt::peek32(kAlarm + 8)} << 32 | rt::peek32(kAlarm + 12);
    note("fired " + std::to_string(fired));
    // Its next time is the first period after the firing: after `restored`, and no more than a period
    // after `now`. (next > now - period alone failed whenever this thread lost its core for a period
    // between the firing and reading the time, as on a computer busy with builds.)
    note(next > restored && next <= now + period && (next - start) % period == 0 ? "next after then" : "next behind");
    os(c, kCancelAlarm, kAlarm);
    expect("a periodic alarm held by interrupts off fires once, then goes on from then",
           {"held", "fired 1", "next after then"});
}

// With the game parked (the menu open) its time stands still, so the next timer never comes:
// the poll clock waited out the same few milliseconds to it again and again the whole pause
// (hundreds of wakes a second); it waits for the pause to end instead.
void test_parked_clock_idle(Cpu& c) {
    const uint64_t ms = rp::kTimerHz / 1000;
    os(c, kCreateAlarm, kAlarm);
    c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(2 * ms), c.r[7] = kFnPeriodic;
    rt::call(c, kSetAlarm);  // 2 ms ahead, in time that stops
    rp::request_pause(true);
    std::thread parked(rp::park_if_requested);
    while (!rp::game_parked()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const uint64_t before = rp::poll_clock_turns();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const uint64_t turns = rp::poll_clock_turns() - before;
    rp::request_pause(false);
    parked.join();
    os(c, kCancelAlarm, kAlarm);
    std::printf("     the poll clock woke %llu times in 400 ms parked\n", static_cast<unsigned long long>(turns));
    note(turns <= 10 ? "idle" : "busy");  // (every 4 ms would be 100)
    expect("the poll clock idles while the game is parked", {"idle"});
}

// A loop polling a register that changes by itself microseconds from now (the AI's sample counter,
// which the SDK's AIInit times to within microseconds) goes round again at once: it slept a
// millisecond, and AIInit retried for seconds. One a while away is slept up to, not past.
void test_register_change(Cpu& c) {
    const uint64_t us = rp::kTimerHz / 1000000;
    const uint64_t idle = rp::idle_time_ns();
    for (int i = 0; i < 20; ++i) {
        rp::note_register_change(rp::time_base() + 20 * us);
        rp::poll_loop(c);
    }
    note(rp::idle_time_ns() == idle ? "spun" : "slept");
    // (Without one the loop sleeps: the check above means something.)
    rp::poll_loop(c);
    note(rp::idle_time_ns() > idle ? "slept" : "spun");
    expect("a loop waiting for a register's change microseconds away doesn't sleep", {"spun", "slept"});
}

// Interrupts wait for the CPU's enable and the OS's mask (os.cpp): one raised with interrupts
// off arrives when they're restored; one raised while masked is held, and arrives once unmasked.
void test_interrupts(Cpu& c) {
    os(c, kSetInterruptHandler, 19, kFnInterrupt);
    os(c, kSetInterruptHandler, 7, kFnInterrupt);
    os(c, kUnmaskInterrupts, 0x80000000u >> 19);
    const uint32_t was = os(c, kDisableInterrupts);
    rp::raise_interrupt(19);
    note("raised");
    os(c, kRestoreInterrupts, was);  // arrives here
    rp::raise_interrupt(7);          // masked from the start
    os(c, kRestoreInterrupts, 1);
    note("masked");
    note(os(c, kUnmaskInterrupts, 0x80000000u >> 7) == ~(0x80000000u >> 19) ? "mask-was-right" : "mask-was-wrong");
    os(c, kRestoreInterrupts, 1);  // the held one arrives here
    note(os(c, kMaskInterrupts, (0x80000000u >> 7) | (0x80000000u >> 19)) & (0x80000000u >> 7) ? "still-masked" : "unmasked");
    expect("interrupts wait for the CPU's enable and the OS's mask",
           {"raised", "interrupt 19 off", "masked", "mask-was-right", "interrupt 7 off", "unmasked"});
}

// Safe points in lifted loops (poll_point, with the poll clock): an alarm
// that readies a higher thread switches to it inside a loop that calls
// nothing; not while interrupts are off, nor inside a handler that loops.
void test_safe_points(Cpu& c) {
    const uint64_t ms = rp::kTimerHz / 1000;
    const auto alarm_in = [&](uint64_t ticks, uint32_t handler) {
        os(c, kCreateAlarm, kAlarm);
        c.r[3] = kAlarm, c.r[4] = 0, c.r[5] = 0, c.r[6] = static_cast<uint32_t>(ticks), c.r[7] = handler;
        rt::call(c, kSetAlarm);
    };
    create(c, kThreadA, kFnHigh, 7, kStackA, 8);
    alarm_in(3 * ms, kFnResumeA);
    note("looping");
    lifted_loop_until(c, "high 7");
    note("loop-done");
    os(c, kJoinThread, kThreadA, kOut);
    expect("a loop's back edge is a safe point: an alarm's thread runs inside it", {"looping", "high 7", "loop-done"});

    create(c, kThreadA, kFnHigh, 8, kStackA, 8);
    const uint32_t was = os(c, kDisableInterrupts);
    alarm_in(3 * ms, kFnResumeA);
    lifted_loop(c, 30);
    note("loop-done");
    os(c, kRestoreInterrupts, was);  // the alarm arrives here
    note("restored");
    os(c, kJoinThread, kThreadA, kOut);
    expect("with interrupts off, a loop takes nothing", {"loop-done", "high 8", "restored"});

    create(c, kThreadA, kFnHigh, 9, kStackA, 8);
    alarm_in(3 * ms, kFnLoopingHandler);
    note("looping");
    lifted_loop_until(c, "high 9");
    note("loop-done");
    os(c, kJoinThread, kThreadA, kOut);
    expect("a handler's loop switches nothing: the thread it readied runs after it",
           {"looping", "handler-done", "high 9", "loop-done"});
}

// When the program started, near when the time base took the PC's clock.
const std::time_t g_test_start = std::time(nullptr);

// OSTicksToCalendarTime and OSGetTime: dates from the time base, which
// counts from 1 January 2000 local time as on the console.
std::string calendar(Cpu& c, int64_t ticks) {
    c.r[3] = static_cast<uint32_t>(uint64_t(ticks) >> 32), c.r[4] = static_cast<uint32_t>(ticks), c.r[5] = kCalendar;
    rt::call(c, kTicksToCalendarTime);
    char out[96];
    const auto f = [](unsigned i) { return static_cast<int>(rt::peek32(kCalendar + 4 * i)); };
    std::snprintf(out, sizeof out, "%04d-%02d-%02d %02d:%02d:%02d.%03d%03d wday %d yday %d", f(5), f(4) + 1, f(3), f(2),
                  f(1), f(0), f(8), f(9), f(6), f(7));
    return out;
}

void test_calendar(Cpu& c) {
    const int64_t s = int64_t(rp::kTimerHz), day = s * 86400;
    note(calendar(c, 0));
    note(calendar(c, -1 * s));  // a second before: 1999
    // 2024-02-29 (a leap day) 13:45:30.250128 (128 us is exactly 7776 ticks): 8825 days after 2000-01-01
    note(calendar(c, 8825 * day + (13 * 3600 + 45 * 60 + 30) * s + s / 4 + s * 128 / 1000000));
    note(calendar(c, 9819 * day));  // 2026-11-19
    // And back: each date to its ticks, then a month past December carrying into the year.
    for (const int64_t t : {int64_t(0), -1 * s, 8825 * day + (13 * 3600 + 45 * 60 + 30) * s + s / 4 + s * 128 / 1000000, 9819 * day}) {
        calendar(c, t);
        c.r[3] = kCalendar;
        rt::call(c, kCalendarTimeToTicks);
        const int64_t back = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
        if (back != t) note("round trip " + std::to_string(t) + " gave " + std::to_string(back));
    }
    calendar(c, 0);
    rt::poke32(kCalendar + 16, 13);  // February of the next year
    c.r[3] = kCalendar;
    rt::call(c, kCalendarTimeToTicks);
    note(calendar(c, static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4])).substr(0, 10));
    expect("OSTicksToCalendarTime and OSCalendarTimeToTicks: dates, weekdays, leap days, before 2000",
           {"2000-01-01 00:00:00.000000 wday 6 yday 0", "1999-12-31 23:59:59.000000 wday 5 yday 364",
            "2024-02-29 13:45:30.250128 wday 4 yday 59", "2026-11-19 00:00:00.000000 wday 4 yday 322", "2001-02-01"});

    // The time base is the PC's local date and time.
    // To the minute. The time base starts from the PC's clock when the program
    // starts and then runs on the guest's own clock, so on a slow runner (TSan,
    // a busy CI machine) it may lag the PC: any minute from the program's start
    // to now is right.
    const auto local_minute = [](std::time_t t) {
        char text[32];
        std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", std::localtime(&t));
        return std::string(text);
    };
    rt::call(c, kGetTime);
    const int64_t now = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
    const std::string got = calendar(c, now).substr(0, 16);
    const std::time_t until = std::time(nullptr);
    // "YYYY-MM-DD HH:MM" compares as the times do.
    const bool today = got >= local_minute(g_test_start) && got <= local_minute(until);
    note(today ? "today" : got + " but it's " + local_minute(until));
    expect("OSGetTime is the local date and time", {"today"});

    const bool offline = os(c, kNetGetCalendar, kCalendar) == 0;
    os(c, kCalendarTimeToTicks, kCalendar);
    const int64_t local = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
    os(c, kGetTime);
    const int64_t after = static_cast<int64_t>(uint64_t(c.r[3]) << 32 | c.r[4]);
    // The calendar carries whole microseconds, so its round trip may lose some ticks.
    note(offline && local >= now - (s / 1000000 + 1) && local <= after ? "local fallback" : "unexpected calendar");
    expect("NETGetUniversalCalendar returns false with the local date and time offline", {"local fallback"});
}

// The memory map as lifted code reaches it (cpu.hpp's loads and stores): the
// locked cache is plain memory of its own, the uncached mirrors are MEM1 and
// MEM2 again, and all three take any access size.
void test_memory_map(Cpu& c) {
    using namespace qilin::rt;
    char line[96];
    write32(c, 0xE0000010u, 0x11223344u);  // the locked cache
    write16(c, 0xE0003FFEu, 0xBEEFu);      // its last two bytes
    write8(c, 0xE0000014u, 0x5Au);
    std::snprintf(line, sizeof line, "%08X %04X %02X %02X", read32(c, 0xE0000010u), read16(c, 0xE0003FFEu), read8(c, 0xE0000014u),
                  read8(c, 0xE0000011u));
    note(line);
    write32(c, 0x80001000u, 0xCAFEF00Du);  // MEM1, read back through its uncached mirror
    write32(c, 0xC0001004u, 0x01020304u);  // and written through it
    std::snprintf(line, sizeof line, "%08X %08X %04X", read32(c, 0xC0001000u), read32(c, 0x80001004u), read16(c, 0xC0001006u));
    note(line);
    write32(c, 0x90002000u, 0xA1B2C3D4u);  // MEM2 and its mirror
    write8(c, 0xD0002003u, 0xEEu);
    std::snprintf(line, sizeof line, "%08X %08X", read32(c, 0xD0002000u), read32(c, 0x90002000u));
    note(line);
    expect("the locked cache and the uncached mirrors are plain memory",
           {"11223344 BEEF 5A 22", "CAFEF00D 01020304 0304", "A1B2C3EE A1B2C3EE"});
}

// OSPanic's message (os.cpp's format_guest): the guest's format with its variable arguments as the
// EABI passes them. Words from r6 on (OSPanic's file, line and format take r3-r5), doubles from f1,
// a 64-bit integer in the next odd-even register pair, and the rest in the caller's parameter area
// 8 bytes above r1, 64-bit values aligned to 8 there. Strings are read from guest memory; a null or
// wild one is said, not followed.
void test_guest_format(Cpu& c) {
    constexpr uint32_t kFormat = 0x80130800u, kText = 0x80130900u, kStack = 0x80131000u;
    const auto put = [](uint32_t at, const char* text) { std::memcpy(rt::guest_ptr(at), text, std::strlen(text) + 1); };
    Cpu a = c;
    put(kText, "court");
    put(kFormat, "%d %u %x %s %c %5.2f|%-4d|%lld %p %%");
    a.r[6] = static_cast<uint32_t>(-7), a.r[7] = 42, a.r[8] = 0xBEEF, a.r[9] = kText, a.r[10] = 'A';
    a.ps0[1] = 3.14159;
    a.r[1] = kStack;  // past r10: the parameter area
    rt::poke32(kStack + 8, 12);
    rt::poke32(kStack + 16, 1), rt::poke32(kStack + 20, 2);  // (aligned up from +12)
    rt::poke32(kStack + 24, 0x80001234u);
    note(rp::format_guest(a, kFormat, 6));
    put(kFormat, "%lld|%d|%hhd|%04hx");  // the pair starts at r7, odd, past an even r6
    a.r[7] = 0, a.r[8] = 5, a.r[9] = 9, a.r[10] = 0x1FF;
    rt::poke32(kStack + 8, 0x12345);
    note(rp::format_guest(a, kFormat, 6));
    put(kFormat, "[%s] [%s] [%.3s] [%*d]");
    a.r[6] = 0, a.r[7] = 0x00000010u, a.r[8] = kText, a.r[9] = 6, a.r[10] = 31;
    note(rp::format_guest(a, kFormat, 6));
    expect("OSPanic's message: the guest's printf arguments, from registers and the stack",
           {"-7 42 beef court A  3.14|12  |4294967298 0x80001234 %", "5|9|-1|2345",
            "[(null)] [(a string at 00000010, outside memory)] [cou] [    31]"});
}

// printf on a retail console: MSL's __write_console hands the text to __TRK_write_console (handle,
// buffer, size_t* count, idle). It comes out as the game's log lines, a line split across writes
// whole, without its CR, and the same line said again and again once and counted.
void test_console_output(Cpu& c) {
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() /
        ("rp-threads-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".log");
    std::FILE* file = rt::open_file(path, "w+b");
    if (!file) {
        ++g_failures;
        std::printf("FAIL can't open the console test's log %s\n", path.string().c_str());
        return;
    }
    rt::set_log_file(file);
    constexpr uint32_t kText = 0x80130800u, kCount = 0x80130A00u;
    const auto write = [&](const char* text) {
        std::memcpy(rt::guest_ptr(kText), text, std::strlen(text));
        rt::poke32(kCount, static_cast<uint32_t>(std::strlen(text)));
        if (os(c, kTrkWriteConsole, 0, kText, kCount, 0) != 0) note("FAIL the write failed");
        if (rt::peek32(kCount) != std::strlen(text)) note("FAIL the count changed");
    };
    write("hello\r\nwor");
    write("ld\n");
    for (int i = 0; i < 5; ++i) write("again\n");
    write("end\n");
    rt::set_log_file(nullptr);
    std::fflush(file);
    std::fseek(file, 0, SEEK_SET);
    std::string text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, file)) > 0;) text.append(buf, n);
    std::fclose(file);
    std::error_code ec;
    fs::remove(path, ec);
    for (size_t at = 0, nl; (nl = text.find('\n', at)) != std::string::npos; at = nl + 1)
        if (const size_t game = text.find("game: ", at); game < nl) note(text.substr(game + 6, nl - game - 6));
    expect("the C library's console output on a retail console reaches the log, repeats counted",
           {"hello", "world", "again", "(the line above 4 times more)", "end"});
}

}  // namespace

int main(int argc, char** argv) {
    rp::set_command_line(argc, argv);
    rp::set_symbol_lookup(symbol);
    // Every OS function the tests call is a replacement in the real build.
    static std::vector<rt::ReplacedEntry> replaced;
    for (auto list : {rp::thread_replacements(), rp::os_replacements()})
        for (const auto& p : list) replaced.push_back({p.address, "test", false});
    std::ranges::sort(replaced, {}, &rt::ReplacedEntry::address);
    rt::init({kFunctions, replaced});
    rt::provide(rp::thread_replacements());
    rt::provide(rp::os_replacements());
    rt::set_poll(rp::poll_point);  // as the game's hardware layer does (hw.cpp)
    rp::start_poll_clock();

    static Cpu main_cpu = rt::new_cpu();
    main_cpu.r[1] = 0x80180000u;
    rp::init_threads(main_cpu);
    rp::set_interrupts_enabled(true);

    Cpu& c = main_cpu;
    // The game's way out (OSShutdownSystem and the rest) closes the program;
    // its reset starts it again with the same command line. Each is a ctest of
    // its own (CMakeLists.txt): the first must exit cleanly, the second must
    // come back and pass. cancel-main: the way out from another thread, which cancels the main one first.
    if (const char* mode = std::getenv("THREADS_TEST_LEAVE")) {
        if (std::strcmp(mode, "shutdown") == 0) rt::call(c, kShutdownSystem);
        if (std::strcmp(mode, "cancel-main") == 0) {
            create(c, kThreadA, kFnCancelMain, 0, kStackA, 8);
            os(c, kResumeThread, kThreadA);
            os(c, kSleepTicks, 0, rp::kTimerHz * 10);
            std::printf("FAIL the main thread ran on after it was cancelled\n");
            std::fflush(nullptr);
            std::_Exit(1);
        }
        if (std::strcmp(mode, "restart") == 0) {
#if defined(_WIN32)
            _putenv("THREADS_TEST_LEAVE=restarted");
#else
            setenv("THREADS_TEST_LEAVE", "restarted", 1);
#endif
            rt::call(c, kRestart);
        }
        if (std::strcmp(mode, "restarted") == 0) std::printf("ok   OSRestart started the program again\n");
    }
    test_preemption(c);
    test_message_queue(c);
    test_queue_made_again(c);
    test_mutex_and_condition(c);
    test_priority_inheritance(c);
    test_yield_and_suspend(c);
    if (rp::game().sdk == rp::Sdk::rvl_2009) test_scheduler_off(c), test_scheduler_off_self(c), test_try_lock(c);
    test_exit(c);
    test_join(c);
    test_guest_cpu(c);
    test_priority_detach_switch(c);
    test_cancellation(c);
    test_cancel_from_interrupt(c);
    test_mutex_made_again(c);
    test_no_handler(c);
    test_donation_withdrawal(c);
    test_buttons(c);
    test_alarm_and_sleep(c);
    test_alarm_order(c);
    test_sleep_resumed(c);
    test_periodic_alarm(c);
    test_periodic_now(c);
    test_periodic_backlog(c);
    test_parked_clock_idle(c);
    test_register_change(c);
    test_interrupts(c);
    test_safe_points(c);
    test_calendar(c);
    test_memory_map(c);
    test_guest_format(c);
    test_console_output(c);
    // (In one line: ctest's expression for it, reaching over all the lines in between, hung when the test failed.)
    const char* const left = std::getenv("THREADS_TEST_LEAVE");
    const bool restarted = left && std::strcmp(left, "restarted") == 0;
    std::printf("%s%s\n", g_failures ? "FAILED" : "all passed", restarted ? " after OSRestart started the program again" : "");
    rt::flush_log();
    std::fflush(nullptr);
    std::_Exit(g_failures ? 1 : 0);  // other guest threads are parked on host threads
}
