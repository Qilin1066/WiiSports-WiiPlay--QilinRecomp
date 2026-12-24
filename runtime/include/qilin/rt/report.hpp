// Where the runtime's messages go, and what a crash says (system.cpp).
//
// Everything rt::log and rt::fatal print goes to stderr and, once a log file
// is set, to it too: on Windows the game's console closes with it, so the
// file is what's left to read after a crash. A crash the runtime didn't
// catch itself (an access violation, an illegal instruction) is reported by
// install_crash_handler's handler: what happened, and the guest's registers
// and call stack on the thread it happened on.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace qilin::rt {

struct Cpu;

// Mirror the messages to `file` (open for writing; nullptr: stderr only). What was said before
// is written to the old file first.
void set_log_file(std::FILE* file);
// Lines are queued and written by threads of their own (system.cpp): this waits (two seconds at
// most) for what was said so far to be written and flushed. Before std::_Exit, which skips atexit.
void flush_log();
// The guest CPU this host thread runs (for a crash's call stack).
void set_thread_cpu(Cpu* c);
Cpu* thread_cpu();
// The log file's path, named after a fatal error or crash.
void set_log_path(const char* path);
// The game and its version ("<the game> QilinRecomp <version>"), once at the start: kept with
// the platform after it ("<the game> QilinRecomp <version> (Linux x86-64)"), the log's first line,
// and named in a fatal error's and a crash's report: a report sent on its own says which build it
// came from.
void set_build(const char* text);
// That line (nullptr before set_build).
const char* build();
// What this runtime was compiled for: "<OS> <arch>" ("Windows x86-64", "macOS ARM64").
const char* platform();
// Report a crash: `what`, then this thread's guest registers and call stack.
void report_crash(const char* what);
// A crash is also shown in a box of the system's (Windows), titled `title`, with
// `sentence` above what happened: a game started without the launcher just vanished. Never where
// stderr is a file or a pipe (the launcher, a test) or a console somebody else has open too.
void tell_stops(const char* title, const char* sentence);
// Show that box, where one is wanted (above), and wait for it.
void show_stop(const char* why);
// What this host thread is, for a crash or fatal error on it ("the GPU
// thread"): a string that lives as long as the program.
void set_thread_role(const char* role);
// Report crashes the program didn't catch, then end it (exit code 70, as
// fatal). Also an exception nothing caught (std::terminate). The first thread
// to crash reports; another crashing meanwhile waits for that report to end
// the program rather than mixing its lines into it.
void install_crash_handler();
// What the program adds to every fatal error's and crash's report, after the
// guest's registers and call stack: lines of its own, each ending in '\n'
// (the game's threads and what each waits for, threads.cpp). Called on the
// thread that failed; nullptr: nothing.
void set_report_note(std::string (*note)());
// The name of the guest function starting at an address, for the call stacks
// of reports ("in 800EEFA8 OSPanic"): the program knows the SDK's, the runtime
// none. nullptr (or a namer returning it): the address alone.
void set_function_namer(const char* (*namer)(uint32_t function));
// The guest address a host pointer stands for, when it lies in the guest's
// 4 GB address space (a host fault there is a guest pointer gone wrong).
bool guest_address_of(const void* host, uint32_t& guest);
// The guest function whose lifted code a host code address lies in, judged
// as the lifted entry nearest below it (0: none, or before rt::init). A guess
// when the address is in a helper the lifted code called, which the report says.
uint32_t lifted_function_near(const void* host_code);
// On POSIX, a stack of its own for the handler on this thread, so a stack
// overflow is reported too (the handler can't run on the stack that ran out).
// Each thread that may overflow calls it once; elsewhere it does nothing.
void prepare_crash_stack();

}  // namespace qilin::rt
