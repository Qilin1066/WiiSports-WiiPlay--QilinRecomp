#include "android_touch.hpp"
#include "phone.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#if defined(QILIN_ANDROID)
#include <jni.h>
#include "qilin/host/display.hpp"
#endif

namespace rp::android_touch {
namespace {
// What the overlay holds, in one word so the main thread never reads the buttons of one touch with
// the stick of another: its buttons (the low 32 bits), and its stick as two signed bytes above
// them (x, then y). Kept apart, a press read between the two stores came with the stick's old place.
std::atomic<uint64_t> g_input{0};
std::atomic<bool> g_enabled{false}, g_tap_a{true}, g_resumed{false}, g_blocked{true}, g_settings{false}, g_request{false},
    g_nunchuk{false}, g_analog{false}, g_steer{false};

void release() { g_input.store(0, std::memory_order_release); }
}  // namespace

TouchHeld held(bool nunchuk, bool analog, bool steer) {
    g_nunchuk.store(nunchuk, std::memory_order_relaxed);
    g_analog.store(analog && !nunchuk, std::memory_order_relaxed);
    g_steer.store(analog && steer && !nunchuk, std::memory_order_relaxed);
    if (!g_enabled.load(std::memory_order_acquire) || !g_resumed.load() || g_blocked.load()) return {};
    const uint64_t input = g_input.load(std::memory_order_acquire);
    const uint32_t stick = uint32_t(input >> 32);
    const TouchState state{uint32_t(input), int(int8_t(stick & 0xff)), int(int8_t((stick >> 8) & 0xff))};
    return touch_held(state, nunchuk || analog);
}
bool tap_clicks() { return !g_enabled.load() || g_tap_a.load(); }
void update_ui(bool settings, bool blocked) {
    g_settings.store(settings);
    g_blocked.store(blocked || g_request.load());
    if (settings) release();
}
bool take_menu_request() { return g_request.exchange(false); }
void set_input(int buttons, int x, int y) {
    const uint32_t stick =
        uint32_t(uint8_t(int8_t(std::clamp(x, -100, 100)))) | uint32_t(uint8_t(int8_t(std::clamp(y, -100, 100)))) << 8;
    g_input.store(uint64_t(uint32_t(buttons)) | uint64_t(stick) << 32, std::memory_order_release);
}
void configure(bool touch, bool tap_a) {
    release();
    g_tap_a.store(tap_a);
    g_enabled.store(touch, std::memory_order_release);
}
void set_resumed(bool resumed) {
    release();
    g_resumed.store(resumed);
}
void request_menu() {
    release();
    g_blocked.store(true);
    g_request.store(true);
}
int ui_state() {
    return (g_settings.load() ? 1 : 0) | (g_nunchuk.load(std::memory_order_relaxed) ? 2 : 0) |
           (g_analog.load(std::memory_order_relaxed) ? 4 : 0) | (g_steer.load(std::memory_order_relaxed) ? 8 : 0);
}

}  // namespace rp::android_touch

#if defined(QILIN_ANDROID)
// GameActivity's natives (tools/player-kit/android, io.github.qilin1066.wiisportswiiplay).
extern "C" {
JNIEXPORT void JNICALL Java_io_github_qilin1066_wiisportswiiplay_GameActivity_nativeTouch(JNIEnv*, jclass, jint buttons, jint x, jint y) {
    rp::android_touch::set_input(buttons, x, y);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_wiisportswiiplay_GameActivity_nativeConfigure(JNIEnv*, jclass, jboolean touch, jboolean tap_a) {
    rp::android_touch::configure(touch, tap_a);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_wiisportswiiplay_GameActivity_nativeSurface(JNIEnv*, jclass) { qilin::host::Display::surface_renewed(); }
JNIEXPORT void JNICALL Java_io_github_qilin1066_wiisportswiiplay_GameActivity_nativeResumed(JNIEnv*, jclass, jboolean resumed) {
    rp::android_touch::set_resumed(resumed);
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_wiisportswiiplay_GameActivity_nativeSaving(JNIEnv*, jclass, jboolean saving) {
    rp::phone::set_saving(saving);
}
JNIEXPORT jint JNICALL Java_io_github_qilin1066_wiisportswiiplay_GameActivity_nativeUiState(JNIEnv*, jclass) {
    return rp::android_touch::ui_state();
}
JNIEXPORT void JNICALL Java_io_github_qilin1066_wiisportswiiplay_GameActivity_nativeSettings(JNIEnv*, jclass) {
    rp::android_touch::request_menu();
}
}
#endif
