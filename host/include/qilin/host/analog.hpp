// Analogue inputs without SDL: shared by the host and regression tests.
#pragma once
#include <algorithm>
#include <cmath>

namespace qilin::host {
// Separate press and release thresholds prevent a noisy axis repeatedly
// pressing a dodge or a trigger at the threshold. Percentages of full travel.
inline bool axis_pressed(int value, unsigned threshold, bool held) {
    const int press = static_cast<int>(std::clamp(threshold, 5u, 95u)) * 32767 / 100;
    const int release = std::max(0, press - 32767 * 5 / 100);
    return value > (held ? release : press);
}
inline float pointer_axis(int value, unsigned deadzone) {
    const float zone = float(std::min(deadzone, 95u)) / 100.0f;
    const float f = std::clamp(float(value) / 32767.0f, -1.0f, 1.0f);
    return std::fabs(f) <= zone ? 0.0f : (f - std::copysign(zone, f)) / (1.0f - zone);
}
// A stick's two axes with a round dead zone: the zone taken off the stick's
// distance from its middle, not off each axis on its own (which snaps a
// stick near an axis onto it and loses small diagonals), the rest rescaled
// to reach 1 at full travel. A square gate's corner is kept inside the circle.
inline void stick_axes(int x, int y, unsigned deadzone, float& out_x, float& out_y) {
    const float zone = float(std::min(deadzone, 95u)) / 100.0f;
    const float fx = std::clamp(float(x) / 32767.0f, -1.0f, 1.0f), fy = std::clamp(float(y) / 32767.0f, -1.0f, 1.0f);
    const float length = std::sqrt(fx * fx + fy * fy);
    if (length <= zone || length <= 0.0f) {
        out_x = out_y = 0.0f;
        return;
    }
    const float scaled = std::min(1.0f, (length - zone) / (1.0f - zone));
    out_x = fx / length * scaled;
    out_y = fy / length * scaled;
}
}  // namespace qilin::host
