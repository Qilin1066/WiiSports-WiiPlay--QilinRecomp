// The screens going dark (sleep_watch.hpp; from Grabbed by the Ghoulies').
#include "qilin/host/sleep_watch.hpp"

#if defined(_WIN32)
#include <atomic>
#include <cstring>
#include <utility>
#endif

namespace qilin::host {

#if defined(_WIN32)
namespace {
std::atomic<bool> g_went_dark{false};
// Told by the system, on a thread of its own, from Windows 8 on.
ULONG CALLBACK on_power(void*, ULONG type, void* setting) {
    const auto* const now = static_cast<const POWERBROADCAST_SETTING*>(setting);
    if (type == PBT_POWERSETTINGCHANGE && now && now->DataLength >= sizeof(DWORD)) {
        DWORD state = 1;  // 0: off, 1: on, 2: dimmed
        std::memcpy(&state, now->Data, sizeof state);
        // (How it is now comes at once: dark from the start, it isn't one gone dark.)
        static std::atomic<bool> lit{false};
        const bool was = lit.exchange(state != 0);
        if (state == 0 && was) g_went_dark.store(true);
    }
    return 0;
}
void watch_screen_dark() {
    // GUID_SESSION_DISPLAY_STATUS, and what powrprof.h has (not linked: it is there on every Windows).
    static constexpr GUID kDisplay{0x2B84C20E, 0xAD23, 0x4DDF, {0x93, 0xDB, 0x05, 0xFF, 0xBD, 0x7E, 0xFC, 0xA5}};
    struct Subscribe {
        ULONG(CALLBACK* callback)(void*, ULONG, void*);
        void* context;
    };
    static Subscribe subscribe{on_power, nullptr};
    static bool asked = false;
    if (std::exchange(asked, true)) return;
    const HMODULE lib = LoadLibraryExA("powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) return;
    using Register = DWORD(WINAPI*)(const GUID*, DWORD, HANDLE, void**);
    const auto ask = reinterpret_cast<Register>(reinterpret_cast<void*>(GetProcAddress(lib, "PowerSettingRegisterNotification")));
    void* registered = nullptr;  // (for as long as the program runs)
    constexpr DWORD kCallback = 2;  // DEVICE_NOTIFY_CALLBACK
    if (ask) (void)ask(&kDisplay, kCallback, &subscribe, &registered);
}
}  // namespace

bool screen_went_dark() {
    watch_screen_dark();
    return g_went_dark.exchange(false);
}
#else
bool screen_went_dark() { return false; }
#endif

}  // namespace qilin::host
