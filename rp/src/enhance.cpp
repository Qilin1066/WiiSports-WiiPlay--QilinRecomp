// A picture wider than the console's (enhance.hpp): the settings' side.
//
// The games support 16:9 themselves: with the console set to widescreen
// (SCGetAspectRatio, sc.cpp) they lay out their 2D and set their cameras for
// it, and the frame stays 640 wide in the EFB for the TV to stretch. Wider
// than that, the recorder does the rest at the GPU's level (hud.cpp): the
// cameras' projections are widened in each frame that holds a scene, the flat
// parts squeezed back, and the frame is shown that much wider. The guest is
// left alone: its cameras keep the console's aspect and it culls by them, so
// something just outside the console's picture may be missing at the sides
// until a game's description (game.hpp, Program::hooks) widens what it culls.
#include "enhance.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>

#include "hud.hpp"
#include "texture.hpp"

namespace rp::enhance {

namespace {
std::atomic<float> g_widening{1.0f};
std::atomic<unsigned> g_draw_distance{1};
bool g_perspective_installed = false;

void set_perspective(qilin::rt::Cpu& c) {
    using namespace qilin::rt;
    const Mem m{c.mem, c};
    const uint32_t camera = read32(m, c.r[3]);
    c.r[3] = camera;
    c.cr = (c.cr & 0x0FFFFFFFu) | (compare_signed(static_cast<int32_t>(camera), 0, c.xer_so) << 28);
    if (!camera) return;
    const unsigned scale = g_draw_distance.load(std::memory_order_relaxed);
    const double clip_far = c.ps0[4];
    const double extended = scale > 1 && clip_far > c.ps0[3] && c.ps0[3] > 0.0 ? clip_far * scale : clip_far;

    // Keep the camera's native perspective mode and dirty flags. Its
    // frustum and projection share the parameters in this camera record.
    write32(m, camera + 0xA8, 0);
    write32(m, camera + 0xAC, fp::store_single(c.ps0[1]));
    write32(m, camera + 0xB0, fp::store_single(c.ps0[2]));
    write32(m, camera + 0xB4, fp::store_single(c.ps0[3]));
    write32(m, camera + 0xB8, fp::store_single(std::isfinite(static_cast<float>(extended)) ? extended : clip_far));
    c.r[0] = (read32(m, camera + 0x70) & 0xFFFFFF0Fu) | 0x20u;
    write32(m, camera + 0x70, c.r[0]);
}

float wanted() { return g_widening.load(std::memory_order_relaxed); }
// Pictures between frames weigh movement against the far plane: tell them how far it is stretched
// (only where the camera setter is replaced: elsewhere the game's far planes are its own).
void tell_far_scale() {
    hud::set_far_scale(g_perspective_installed ? float(std::max(g_draw_distance.load(std::memory_order_relaxed), 1u)) : 1.0f);
}
}  // namespace

void set_aspect(float aspect, float console, Hud hud) {
    g_widening.store(console > 0 ? std::clamp(aspect / console, 1.0f, 3.0f) : 1.0f, std::memory_order_relaxed);
    hud::set_place(hud == Hud::edges ? hud::Place::edges : hud == Hud::middle ? hud::Place::middle : hud::Place::stretched);
    hud::set_widening_source(wanted);
    hud::set_picture_source(gx::texture_content);
}

float widening() { return wanted(); }

void install_draw_distance(uint32_t address, std::span<const qilin::rt::ReplacedEntry> plan) {
    if (!address || std::ranges::none_of(plan, [address](const auto& entry) { return entry.address == address && !entry.dropped; }))
        return;
    const qilin::rt::Provided replacement{address, "Camera::SetPerspective", set_perspective};
    qilin::rt::provide(std::span(&replacement, 1));
    g_perspective_installed = true;
    tell_far_scale();
}

bool draw_distance_supported() { return g_perspective_installed; }

void set_draw_distance(unsigned multiplier) {
    g_draw_distance.store(multiplier, std::memory_order_relaxed);
    tell_far_scale();
}

void set_hud_insets(const Settings& s) {
    const bool custom = s.hud_placement == HudPlacement::custom;
    hud::set_insets(custom ? float(s.hud_inset_x) / 100.0f : 0.0f, custom ? float(s.hud_inset_y) / 100.0f : 0.0f);
}

}  // namespace rp::enhance
