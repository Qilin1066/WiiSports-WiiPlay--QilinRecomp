// Windows signing out (session_end.hpp): the messages it sends, sent here to this program's own hidden
// window and to nothing else. Nothing is shown. (From Toy Commander's.)
#include "qilin/host/session_end.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace host = qilin::host;

namespace {
int failures = 0;
std::atomic<int> asked{0};
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    using std::chrono::milliseconds;
    host::watch_session_end([] { ++asked; }, milliseconds(300));
#if defined(_WIN32)
    HWND window = nullptr;
    for (int k = 0; k < 400 && !window; ++k) Sleep(5), window = static_cast<HWND>(host::session_window());
    DWORD process = 0;
    if (window) GetWindowThreadProcessId(window, &process);
    check(window && process == GetCurrentProcessId() && !IsWindowVisible(window), "the hidden window is there");
    if (!window || process != GetCurrentProcessId()) return 1;
    check(SendMessageW(window, WM_QUERYENDSESSION, 0, 0) == TRUE && asked == 0, "asked whether the session may end: yes, and the game goes on");
    SendMessageW(window, WM_ENDSESSION, FALSE, 0);
    SendMessageW(window, WM_CLOSE, 0, 0);
    check(asked == 0 && IsWindow(window), "a cancelled sign-out leaves the game running");
    const auto start = std::chrono::steady_clock::now();
    SendMessageW(window, WM_ENDSESSION, TRUE, 0);
    const auto waited = std::chrono::steady_clock::now() - start;
    check(asked == 1, "the session ends: the ordinary quit is asked for");
    check(waited >= milliseconds(290) && waited < milliseconds(2000), "a program that doesn't answer is waited for no longer than the limit");
    host::session_done();
    check(!IsWindow(window) && !host::session_window(), "the window goes at the end");
#else
    host::session_done();
    check(!host::session_window() && asked == 0, "nothing to watch on this system");
#endif
    return failures ? 1 : 0;
}
