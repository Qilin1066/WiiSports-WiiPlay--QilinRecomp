// The thread model (threads.cpp).
#pragma once

#include <cstdint>
#include <span>
#include <string>

#include "qilin/rt/system.hpp"

namespace rp {

// The main thread: the OS's default thread, running on `main_cpu`.
void init_threads(qilin::rt::Cpu& main_cpu);
std::span<const qilin::rt::Provided> thread_replacements();

// Sleep the running thread on a queue (a guest OSThreadQueue's address, or a
// key of the runtime's own below 0x80000000), and wake every thread on one.
void wait_on(qilin::rt::Cpu& c, uint32_t queue);
// Whether the running thread may sleep now: not from an interrupt's work, with interrupts or the
// scheduler off, nor before the threads are set up (io_wait's rule).
bool can_wait();
// Why it may not (for a log line), or null if it may.
const char* why_no_wait();
void wake_all(qilin::rt::Cpu& c, uint32_t queue);
// The CPU time the game's threads have run for, all of them, while each held the guest CPU (only
// one does at a time), as of now: on the thread holding it (a safe point's caller).
uint64_t guest_cpu_ns();

// A synchronous call into IOS (a NAND write) that the runtime has already done: the running
// thread sleeps `ticks` of the time base, as the console's thread waits that long for IOS's
// reply, so the game's other threads run meanwhile. A write finished at once could leave a thread
// that waits a retrace at a time to see another's "busy" flag set and then cleared waiting for
// good (Wii Party's first save, from this runtime, hung that way every time under its replays).
void io_wait(qilin::rt::Cpu& c, uint64_t ticks);

// Run fn(arg) on a new host thread with a stack big enough for lifted code
// (16 MB), detached.
void run_on_host_thread(void (*fn)(void*), void* arg);

// A guest thread's function returned or it called OSExitThread: hand the guest
// CPU on. Returns once another thread runs; its host thread then ends.
void finish_thread(qilin::rt::Cpu& c, uint32_t value);

// For the watchdog's log (main.cpp), from another host thread while the game seems stuck: the
// running guest thread, its LR and stack pointer as last written back, and the return addresses
// on its stack's back chain. Read without a lock: a rough picture, not a consistent one.
std::string describe_running_thread();
// For a fatal error's or crash's report (rt::set_report_note, set by init_threads): each guest
// thread, its priority and state, what it waits on, and whether its stack has overflowed.
std::string describe_guest_threads();

}  // namespace rp
