#include "qilin/host/analog.hpp"
#include <cstdio>
#include <cmath>
int main() {
    using namespace qilin::host;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    check(!axis_pressed(16000, 50, false), "resting below threshold");
    check(axis_pressed(17000, 50, false), "crossing press threshold");
    check(axis_pressed(15500, 50, true), "jitter does not release a held input");
    check(!axis_pressed(14000, 50, true), "releasing below hysteresis");
    check(!axis_pressed(15500, 50, false), "jitter cannot press it again");
    check(axis_pressed(32768, 95, false), "negative stick endpoint (negated INT16_MIN)");
    check(!axis_pressed(0, 5, true), "centre always releases");
    check(pointer_axis(8000, 25) == 0, "pointer drift removed");
    check(pointer_axis(-32768, 25) == -1 && pointer_axis(32767, 25) == 1, "both endpoints normalised");
    check(std::fabs(pointer_axis(20000, 25) + pointer_axis(-20000, 25)) < 1e-6f, "pointer symmetry");
    check(std::isfinite(pointer_axis(32767, 100)), "invalid dead zone cannot divide by zero");
    {
        // A stick's round dead zone: a small push near an axis keeps its slant (it snapped onto the axis).
        float x = 0, y = 0;
        stick_axes(4000, 6000, 25, x, y);
        check(x == 0 && y == 0, "a push inside the round zone is nothing");
        stick_axes(6000, 16000, 25, x, y);
        check(x > 0.05f && y > 0.1f, "a diagonal just past the zone keeps both axes (a square zone dropped x)");
        stick_axes(32767, 0, 25, x, y);
        check(std::fabs(x - 1) < 1e-5f && y == 0, "full travel along an axis reaches 1");
        stick_axes(32767, 32767, 25, x, y);
        check(std::fabs(std::sqrt(x * x + y * y) - 1) < 1e-4f && std::fabs(x - y) < 1e-6f, "a square gate's corner stays on the circle, at 45 degrees");
        stick_axes(-32768, 0, 100, x, y);
        check(std::isfinite(x) && std::isfinite(y), "invalid round dead zone cannot divide by zero");
    }
    return failures ? 1 : 0;
}
