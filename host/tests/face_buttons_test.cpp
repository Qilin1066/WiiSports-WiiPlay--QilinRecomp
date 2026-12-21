// A pad's face buttons by their printed letters (qilin/host/pad.hpp face_buttons):
// a Switch or GameCube pad's A is the game's A wherever it sits; shapes and
// unknown labels keep an Xbox pad's places.
#include "qilin/host/pad.hpp"
#include <array>
#include <cstdio>
int main() {
    using namespace qilin::host;
    using L = FaceLabel;
    using Bits = std::array<uint32_t, 4>;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const Bits positional = {kPadA, kPadB, kPadX, kPadY};
    check(face_buttons({L::a, L::b, L::x, L::y}) == positional, "Xbox (ABXY): unchanged");
    check(face_buttons({L::b, L::a, L::y, L::x}) == Bits{kPadB, kPadA, kPadY, kPadX},
          "Switch Pro, Joy-Con (BAYX): east is A, south B, north X, west Y");
    check(face_buttons({L::a, L::x, L::b, L::y}) == Bits{kPadA, kPadX, kPadB, kPadY},
          "GameCube (AXBY): east is X, west B");
    check(face_buttons({L::other, L::other, L::other, L::other}) == positional, "PlayStation shapes: places");
    check(face_buttons({L::unknown, L::unknown, L::unknown, L::unknown}) == positional, "unknown labels: places");
    check(face_buttons({L::b, L::a, L::y, L::unknown}) == positional, "one unknown label: places");
    check(face_buttons({L::a, L::a, L::x, L::y}) == positional, "a repeated letter: places");
    return failures ? 1 : 0;
}
