// A frame's shape and the HUD's place on a widened picture (docs/enhancements.md,
// "The wider picture"). After Billy Hatcher's hud.cpp, which came from Mario
// Kart's; what differs is where the cameras are widened.
//
// The game draws its 3D at the console's own shape, 16:9 (or 4:3 with the
// console's widescreen off), into the 640-wide EFB, and the display shows the
// frame stretched to that shape. Wider than that, the frame is stretched
// further, by the widening w; so that the 3D comes out right, each camera that
// draws the scene is widened here, at the GPU's level: a copy of its draws'
// state with the projection's first row times k = 1/w, so x' = k x in clip
// space and the same EFB holds w times as much across (Hor+: the vertical
// field of view stays). The game itself is not touched: it still culls to the
// console's shape, so something just outside that may be missing at the
// picture's sides (docs/enhancements.md says what to look for).
//
// Whatever is drawn flat (an orthographic projection: the HUD, menus, fades)
// is too wide by w. A flat draw is squeezed across by k about an anchor,
// through a copy of its state's projection that only it uses: row 0 becomes
// k row 0 + anchor (1 - k) row 3, so x' = k x + anchor (1 - k) w in clip
// space (w is 1 in an orthographic projection).
//
// Which frames are wide: those holding a scene, perspective drawing whose
// viewports reach across nine tenths of the frame, each viewport at least two
// fifths of the frame both ways (a render of a model into a corner of the EFB
// for a texture doesn't count, and isn't widened). Any other frame (menus,
// loading screens, movies) is shown at the console's shape, untouched.
//
// What's left alone: draws that fill their view's width (fades, wipes, the
// screen effects' quads, backgrounds: nine tenths or more), and draws a later
// texture copy of the frame reads back (an effect's work area, not the HUD).
//
// A view is the draw's viewport cut by its scissor box. A small scissor is a
// clip, not a view (a 2D layout scissoring a pane to its box): such a draw is
// measured against the view it lies in (a port: a scissor covering most of
// its viewport both ways, from any draw of the frame), only its part inside
// the clip counts, and the clip is squeezed with it.
//
// Draws on one line (most of their height shared, no more than 3% of the
// view's width apart) are one part and move together, so a line of text or
// an icon and its number aren't pulled apart.
//
// 3D drawn straight to the screen in a small viewport (under two fifths of the
// frame either way: a picture in a picture, a model shown on the HUD, a 3D
// icon), not for a later texture copy, is a part of the HUD too: its camera
// isn't widened, so shown wide it came out stretched w times across. It is
// placed as a flat part is, by its viewport (the projection is left alone, so
// it is still blended between frames), its scissor going with it where it
// clips it.
#include "hud.hpp"
#include "kept_geometry.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <numeric>
#include <utility>
#include <vector>

namespace rp::hud {
namespace {

std::atomic<Place> g_place{Place::edges};
std::atomic<float> g_inset_x{0.0f}, g_inset_y{0.0f};  // set_insets: fractions of the view
// Set on the main thread (enhance.cpp's set_aspect, whenever the settings change), read on the
// recording thread at each frame's end: atomic.
std::atomic<float (*)()> g_widening{nullptr};
std::atomic<bool (*)(const gx::Frame&, const gx::Draw&)> g_follows{nullptr};
// set_aim: each remote's aim in the game's picture (-1 to 1), written on the main thread and read
// on the recording thread at a frame's end. Packed in one word each (two 16-bit fixed-point halves,
// and a flag), so a reader never sees one remote's x with another moment's y.
constexpr unsigned kAims = 4;
std::atomic<uint32_t> g_aims[kAims] = {};
// Where each aim has been lately: a time (ms) above the packed aim, one about every kTrailStep. The
// cursor in a frame is drawn where the remote pointed when the game read it, a few frames before
// the aim now.
constexpr unsigned kTrail = 10, kTrailStep = 12, kTrailMs = 120;
std::atomic<uint64_t> g_trail[kAims][kTrail] = {};
uint32_t now_ms() {
    return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::atomic<float> g_shown{1.0f};  // set_shown: the widening of the frame on screen
std::atomic<float> g_far_scale{1.0f};  // set_far_scale
uint32_t pack_aim(float x, float y) {
    const auto half = [](float v) { return uint32_t(std::lround(std::clamp(v, -3.9f, 3.9f) * 8000.0f) + 32768) & 0xFFFFu; };
    return half(x) << 16 | half(y);
}
float unpack_half(uint32_t h) { return (float(int32_t(h & 0xFFFFu) - 32768)) / 8000.0f; }
// Drawn flat: an orthographic projection.
bool flat(const gx::Frame& f, uint32_t state) {  // (the one float: the frame keeps its states as blocks)
    float w;
    f.states.read(state, offsetof(gx::State, projection) + sizeof(float) * 15, &w, sizeof w);
    return w == 1.0f;
}

constexpr float kFills = 0.9f;     // of the view's width: not a part of the HUD
constexpr float kLineGap = 0.03f;  // of the view's width: pieces of one line
constexpr float kReaches = 0.05f;  // of the view's width: a part this near the middle reaches it
constexpr float kPort = 0.45f;     // of the viewport, both ways: a scissor this large bounds a view
constexpr float kScenePort = 0.4f; // of the frame, both ways: a viewport this large is a camera's view of the scene
constexpr float kCursor = 0.2f;     // of the view, both ways: a flat draw no larger than this at an aim can be its cursor

struct Box {
    float x0, y0, x1, y1;  // EFB pixels
};

// The draw's viewport, and that cut by its scissor box.
Box viewport_of(const gx::Draw& d) {
    const float x = d.viewport[0], y = d.viewport[1], w = d.viewport[2], h = d.viewport[3];
    return {std::min(x, x + w), std::min(y, y + h), std::max(x, x + w), std::max(y, y + h)};
}
Box cut(const Box& v, const gx::Draw& d) {
    return {std::max(v.x0, float(d.scissor[0])), std::max(v.y0, float(d.scissor[1])), std::min(v.x1, float(d.scissor[0] + d.scissor[2])),
            std::min(v.y1, float(d.scissor[1] + d.scissor[3]))};
}
// Whether the draw's scissor bounds a view (the screen, a half) rather than clipping a pane.
bool is_port(const gx::Draw& d) {
    const Box v = viewport_of(d);
    return float(d.scissor[2]) >= kPort * (v.x1 - v.x0) && float(d.scissor[3]) >= kPort * (v.y1 - v.y0);
}

// A state made from another for some of its draws, added to the frame: its info (the matrices it
// holds and its view, for pictures between frames) is that one's. Returns its index.
uint32_t push_like(gx::Frame& f, const gx::State& s, uint32_t from) {
    const uint32_t to = uint32_t(f.states.size());
    f.states.push_back(s);
    if (f.state_info.size() == to && from < to) {
        const gx::StateInfo info = f.state_info[from];
        f.state_info.push_back(info);
    }
    return to;
}

struct Flat {
    uint32_t draw;
    float left, right;     // the view, EFB pixels
    float top, bottom;     // ... and down
    float x0, x1, y0, y1;  // the draw's extent (inside its clip), EFB pixels
    float sign;            // the vertex shader's flip of x (the viewport's width negative)
    bool follows;
    bool flipped_y;
    bool clip;             // its scissor clips a pane: squeezed with it
    bool small_3d;         // perspective in a small viewport: placed by its viewport, not its projection
};

// The extent of a draw's vertices as the vertex shader places them.
template <class V>
void extent(const gx::Draw& d, const gx::State& s, const V* v, const uint32_t* indices, float lo[2], float hi[2], float* depth = nullptr) {
    const auto one = [&](const V& p) {
        const uint32_t row = p.matrices[0] & 63u;
        float view[4] = {0, 0, 0, 1};
        for (unsigned k = 0; k < 3; ++k) {
            const float* m = s.posmtx[std::min(row + k, 63u)];
            view[k] = m[0] * p.pos[0] + m[1] * p.pos[1] + m[2] * p.pos[2] + m[3];
        }
        const float* q = s.projection[3];  // w: 1 in an orthographic projection
        const float w = q[0] * view[0] + q[1] * view[1] + q[2] * view[2] + q[3];
        if (!(w > 0)) return;
        if (depth) depth[0] = std::min(depth[0], view[2]), depth[1] = std::max(depth[1], view[2]);
        for (unsigned a = 0; a < 2; ++a) {
            const float* r = s.projection[a];
            const float c = (r[0] * view[0] + r[1] * view[1] + r[2] * view[2] + r[3]) / w;
            lo[a] = std::min(lo[a], c), hi[a] = std::max(hi[a], c);
        }
    };
    if (d.direct)
        for (uint32_t i = 0; i < d.index_count; ++i) one(v[d.first_index + i]);
    else {
        indices += d.first_index;
        uint32_t i = 0;
        // Quads are emitted as a pair of indexed triangles sharing their diagonal.
        while (d.index_count - i >= 6 && indices[i] == indices[i + 3] && indices[i + 2] == indices[i + 4]) {
            one(v[indices[i]]);
            one(v[indices[i + 1]]);
            one(v[indices[i + 2]]);
            one(v[indices[i + 5]]);
            i += 6;
        }
        for (; i < d.index_count; ++i) one(v[indices[i]]);
    }
}

}  // namespace

void set_place(Place p) { g_place.store(p, std::memory_order_relaxed); }
void set_insets(float x, float y) {
    g_inset_x.store(std::clamp(x, 0.0f, 0.25f), std::memory_order_relaxed);
    g_inset_y.store(std::clamp(y, 0.0f, 0.25f), std::memory_order_relaxed);
}

bool inset_of(float left, float right, float top, float bottom, float x0, float x1, float y0, float y1, float ix, float iy,
              float& dx, float& dy) {
    dx = dy = 0;
    const float width = right - left, height = bottom - top;
    if (!(width > 0) || !(height > 0) || !(ix > 0 || iy > 0)) return false;
    if (std::min(x1, right) - std::max(x0, left) >= kFills * width) return false;
    const float centre = 0.5f * (x0 + x1), middle = 0.5f * (left + right), reach = kReaches * width;
    // At a side and not reaching the middle (anchor_of's rule): towards the middle across.
    if (centre < left + width / 3 && x1 < middle - reach) dx = ix * width;
    else if (centre > right - width / 3 && x0 > middle + reach) dx = -ix * width;
    else return false;  // the middle third, or reaching the middle: stays
    const float level = 0.5f * (y0 + y1);
    if (level < top + height / 3) dy = iy * height;
    else if (level > bottom - height / 3) dy = -iy * height;
    return dx != 0 || dy != 0;
}
void set_widening_source(float (*source)()) { g_widening.store(source, std::memory_order_relaxed); }
void set_follows_world(bool (*source)(const gx::Frame&, const gx::Draw&)) { g_follows.store(source, std::memory_order_relaxed); }

void set_aim(unsigned remote, float x, float y, bool on) {
    if (remote >= kAims) return;
    const bool usable = on && std::isfinite(x) && std::isfinite(y);
    const uint32_t aim = usable ? pack_aim(x, y) : 0u;
    // (0 is "off": a packed aim is never 0, as each half of one at -3.9 is still above 0.)
    const uint32_t before = g_aims[remote].exchange(aim, std::memory_order_relaxed);
    static unsigned next[kAims] = {};
    static uint32_t last[kAims] = {};
    if (const uint32_t now = now_ms(); before && before != aim && now - last[remote] >= kTrailStep) {
        g_trail[remote][next[remote]++ % kTrail].store(uint64_t{now} << 32 | before, std::memory_order_relaxed);
        last[remote] = now;
    }
}

void set_shown(float widening) {
    g_shown.store(std::isfinite(widening) && widening >= 1.0f ? widening : 1.0f, std::memory_order_relaxed);
}
float shown_widening() { return g_shown.load(std::memory_order_relaxed); }
void set_far_scale(float scale) {
    g_far_scale.store(std::isfinite(scale) && scale >= 1.0f ? scale : 1.0f, std::memory_order_relaxed);
}
float far_scale() { return g_far_scale.load(std::memory_order_relaxed); }

void picture_to_guest(float x, float y, float& gx, float& gy) {
    gx = x * shown_widening();
    gy = y;
}
void picture_to_screen(float x, float y, float& sx, float& sy) {
    float gx, gy;
    picture_to_guest(x, y, gx, gy);
    sx = (gx + 1.0f) * 320.0f;
    sy = (1.0f - gy) * 240.0f;
}
bool window_to_screen(float wx, float wy, float px, float py, float pw, float ph, float& sx, float& sy) {
    if (!(pw > 0) || !(ph > 0)) return false;
    picture_to_screen((wx - px) / pw * 2.0f - 1.0f, 1.0f - (wy - py) / ph * 2.0f, sx, sy);
    return true;
}

bool anchor_of(Place p, float left, float right, float x0, float x1, bool follows_world, float& anchor) {
    const float width = right - left;
    // (The stretched HUD is left as drawn, but not what follows the scene: it goes with the 3D.)
    if (!(width > 0) || (p == Place::stretched && !follows_world)) return false;
    if (std::min(x1, right) - std::max(x0, left) >= kFills * width) return false;
    const float centre = 0.5f * (x0 + x1), middle = 0.5f * (left + right), reach = kReaches * width;
    // Following something in the scene (a mark over a player, the pointer's cursor): placed as the
    // widened 3D is, about the view's middle, so its centre lands over what it follows. About its own
    // centre it kept its stretched place while the 3D under it moved w times nearer the middle.
    if (follows_world || p == Place::middle) anchor = middle;
    // Mostly at a side but reaching the view's middle (Mario Kart's countdown: speed lines trail its number
    // from the left to the middle): about the middle, so the inner end stays where it was drawn and
    // what it leads to keeps it. Pulled to the edge, the lines were left as stray bands across the view.
    else if (centre < left + width / 3) anchor = x1 >= middle - reach ? middle : left;
    else if (centre > right - width / 3) anchor = x0 <= middle + reach ? middle : right;
    // In the middle third: about the view's middle, so what is laid out around it stays
    // together. About each part's own centre, parts kept their stretched places and drifted
    // apart (Mario Kart's end-of-race menu: its stars, each with its trail, stood far out from the text).
    else anchor = middle;
    return true;
}

namespace {

// The frame's size: its copy to the frame buffer's source (else the console's 640x480).
void frame_size(const gx::Frame& f, float& width, float& height) {
    width = 640.0f, height = 480.0f;
    for (const gx::Copy& c : f.copies)
        if (c.to_xfb && c.src[2] > 0 && c.src[3] > 0) width = float(c.src[2]), height = float(c.src[3]);
}

// The frame's compact vertices for a draw whose extent is read here: any of them left to the GPU to
// decode (unless RP_GPU_VERTICES=0; the recorder keeps the draws read here on the CPU, hud_reads, so none
// should be) decoded on the CPU first, as the GPU would.
const gx::SmallVertex* small_of(gx::Frame& f, const gx::Draw& d) {
    if (f.gpu_runs.empty() || d.index_count == 0) return f.small.data();
    uint32_t lo = d.first_index, hi = d.first_index + d.index_count - 1;
    if (!d.direct) {
        lo = ~0u, hi = 0;
        for (uint32_t i = 0; i < d.index_count; ++i) {
            const uint32_t v = f.indices[d.first_index + i];
            lo = std::min(lo, v), hi = std::max(hi, v);
        }
    }
    if (gx::settle_gpu_vertices) gx::settle_gpu_vertices(f, lo, hi);
    return f.small.data();
}
void extent(gx::Frame& f, const gx::Draw& d, const gx::State& s, float lo[2], float hi[2], float* depth = nullptr) {
    if (d.kept) extent(d, s, gx::kept_geometry().small(), gx::kept_geometry().indices(), lo, hi, depth);
    else if (d.pipeline.small_vertices) extent(d, s, small_of(f, d), f.indices.data(), lo, hi, depth);
    else extent(d, s, f.vertices.data(), f.indices.data(), lo, hi, depth);
}

// A perspective draw through a camera's view of the scene: its viewport two fifths of the frame
// both ways or more.
bool scene_view(const gx::Draw& d, float width, float height) {
    return std::fabs(d.viewport[2]) >= kScenePort * width && std::fabs(d.viewport[3]) >= kScenePort * height;
}

// Some screen effects use a perspective projection for a flat, screen-sized quad.
// Widening that projection shrinks the effect to the old screen's edges.
// They may test depth to mask nearer geometry, as Skydiving does.
bool screen_effect(gx::Frame& f, const gx::Draw& d) {
    if (d.depth_write || d.index_count < 3 || d.index_count > 6) return false;
    const gx::State s = f.states[d.state];  // (a copy: the frame keeps its states as blocks)
    float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f}, depth[2] = {1e30f, -1e30f};
    extent(f, d, s, lo, hi, depth);
    return lo[0] <= -0.99f && hi[0] >= 0.99f && lo[1] <= -0.99f && hi[1] >= 0.99f &&
           depth[1] - depth[0] <= 1e-5f * std::max(1.0f, std::fabs(depth[0]));
}

// The texture copies of a frame that take less than nine tenths of it either way (a Mii's head
// drawn in 3D and copied to a texture for a portrait or a face, a menu's model), by packet.
using Copies = std::vector<std::pair<uint32_t, const gx::Copy*>>;
void texture_copies(const gx::Frame& f, float width, float height, Copies& out) {
    out.clear();
    for (uint32_t pi = 0; pi < f.packets.size(); ++pi)
        if (f.packets[pi].kind == gx::Packet::kCopy) {
            const gx::Copy& c = f.copies[f.packets[pi].index];
            if (!c.to_xfb && (float(c.src[2]) < 0.9f * width || float(c.src[3]) < 0.9f * height)) out.push_back({pi, &c});
        }
}
// Whether draw `d` at packet `pi` lies inside such a copy made after it: drawn for that texture, at
// its own shape, not for the screen.
bool for_a_texture(const Copies& copies, uint32_t pi, const gx::Draw& d) {
    const float x0 = std::min(d.viewport[0], d.viewport[0] + d.viewport[2]), x1 = std::max(d.viewport[0], d.viewport[0] + d.viewport[2]);
    const float y0 = std::min(d.viewport[1], d.viewport[1] + d.viewport[3]), y1 = std::max(d.viewport[1], d.viewport[1] + d.viewport[3]);
    for (const auto& [at, c] : copies)
        if (at > pi && float(c->src[0]) <= x0 + 1 && float(c->src[0] + c->src[2]) >= x1 - 1 && float(c->src[1]) <= y0 + 1 &&
            float(c->src[1] + c->src[3]) >= y1 - 1)
            return true;
    return false;
}

// Whether the frame holds a scene: perspective drawing whose viewports, each two fifths of the
// frame both ways or more, reach across nine tenths of its width. Drawing for a later texture
// copy doesn't count (two Mii portraits side by side, each drawn at 45% of the screen and copied:
// the frame, a flat menu, was shown wide with its background stretched, though nothing in it was
// widened).
bool has_scene(gx::Frame& f) {
    float width, height;
    frame_size(f, width, height);
    thread_local Copies copies;
    copies.clear();
    bool copies_found = false;
    float lo = 1e30f, hi = -1e30f;
    for (uint32_t pi = 0; pi < f.packets.size(); ++pi) {
        if (f.packets[pi].kind != gx::Packet::kDraw) continue;
        const gx::Draw& d = f.draws[f.packets[pi].index];
        if (!scene_view(d, width, height)) continue;
        const float vw = std::fabs(d.viewport[2]);
        const float x0 = std::min(d.viewport[0], d.viewport[0] + d.viewport[2]);
        if (x0 >= lo && x0 + vw <= hi) continue;  // (inside what's found: no need to look at its state)
        if (flat(f, d.state) || screen_effect(f, d)) continue;
        if (!copies_found) texture_copies(f, width, height, copies), copies_found = true;
        if (!copies.empty() && for_a_texture(copies, pi, d)) continue;
        lo = std::min(lo, x0), hi = std::max(hi, x0 + vw);
        if (hi - lo >= 0.9f * width) return true;
    }
    return false;
}

// A frame shown wide: each camera's view of the scene widened (a copy of its state with the
// projection's first row times 1 / w).
void widen(gx::Frame& f, float w) {
    float width, height;
    frame_size(f, width, height);
    struct Made {
        uint32_t from, to;
    };
    thread_local std::vector<Made> made;
    made.clear();
    const float k = 1.0f / w;
    // A part of the frame a later texture copy takes (a Mii's head drawn in 3D and copied to a
    // texture for a portrait or a face, a menu's model): drawn for that texture, at its own shape,
    // not for the screen. A camera whose view lies inside such a copy's rectangle, smaller than the
    // frame, isn't widened (it came out squeezed: a narrowed head). As squeeze() spares the flat parts.
    thread_local Copies later_copies;
    texture_copies(f, width, height, later_copies);
    // The views (cameras) whose drawing is widened here: only theirs are in the views' list below.
    thread_local std::vector<uint8_t> widened_views;
    widened_views.assign(f.views.size(), 0);
    const auto widened_view = [&](uint32_t state) {
        if (state < f.state_info.size() && f.state_info[state].view < widened_views.size()) widened_views[f.state_info[state].view] = 1;
    };
    for (uint32_t pi = 0; pi < f.packets.size(); ++pi) {
        if (f.packets[pi].kind != gx::Packet::kDraw) continue;
        gx::Draw& d = f.draws[f.packets[pi].index];
        if (!scene_view(d, width, height) || flat(f, d.state) || screen_effect(f, d)) continue;
        if (!later_copies.empty() && for_a_texture(later_copies, pi, d)) continue;
        widened_view(d.state);
        const auto same = std::find_if(made.begin(), made.end(), [&](const Made& m) { return m.from == d.state; });
        if (same != made.end()) {
            d.state = same->to;
            continue;
        }
        gx::State widened = f.states[d.state];
        for (unsigned c = 0; c < 4; ++c) widened.projection[0][c] *= k;
        const uint32_t to = push_like(f, widened, d.state);
        made.push_back({d.state, to});
        d.state = to;
    }
    // The cameras' own projections, as pictures between frames know them (gx::View: XF's values,
    // p0 the x scale and p1 the x offset term): widened alike, so a widened draw is still seen
    // as drawn through its camera's projection. Not a camera none of whose drawing was widened (a Mii's
    // head drawn for a texture): its draws, at their own projection, no longer matched their camera's
    // and weren't blended between frames (the portraits stepped at the game's rate).
    for (size_t i = 0; i < f.views.size(); ++i)
        if (gx::View& v = f.views[i]; v.has_projection && widened_views[i]) v.projection[0] *= k, v.projection[1] *= k;
}

void squeeze(gx::Frame& f, float w, Place p, float ix, float iy) {
    // The frame's views: what any draw's scissor bounds when it covers most of its viewport.
    thread_local std::vector<Box> ports;
    ports.clear();
    // Only color copies to textures can exclude a later-tested HUD draw.
    thread_local std::vector<uint32_t> copy_packets;
    copy_packets.clear();
    size_t next_copy = 0;
    for (uint32_t pi = 0; pi < f.packets.size(); ++pi) {
        const gx::Packet& pk = f.packets[pi];
        if (pk.kind == gx::Packet::kCopy) {
            const gx::Copy& c = f.copies[pk.index];
            if (!c.to_xfb && !c.from_depth) copy_packets.push_back(pi);
            continue;
        }
        if (pk.kind != gx::Packet::kDraw) continue;
        const gx::Draw& d = f.draws[pk.index];
        if (!is_port(d)) continue;
        const Box b = cut(viewport_of(d), d);
        if (!(b.x1 > b.x0) || !(b.y1 > b.y0)) continue;
        if (std::none_of(ports.begin(), ports.end(), [&](const Box& q) { return q.x0 == b.x0 && q.y0 == b.y0 && q.x1 == b.x1 && q.y1 == b.y1; }))
            ports.push_back(b);
    }

    thread_local std::vector<Flat> flats;
    flats.clear();
    const auto follows = g_follows.load(std::memory_order_relaxed);
    thread_local gx::State s;  // the draw's state (the frame keeps them as blocks), resolved once for a run of draws
    uint32_t s_at = ~0u;
    float frame_w, frame_h;
    frame_size(f, frame_w, frame_h);
    thread_local Copies later_copies;  // (small 3D drawn for a texture: the portraits, left to their copy)
    texture_copies(f, frame_w, frame_h, later_copies);
    for (uint32_t pi = 0; pi < f.packets.size(); ++pi) {
        if (f.packets[pi].kind != gx::Packet::kDraw) continue;
        const gx::Draw& d = f.draws[f.packets[pi].index];
        if (d.index_count == 0) continue;
        // Perspective is the cameras' business, but for 3D in a small viewport on the screen.
        const bool small_3d = !flat(f, d.state) && !scene_view(d, frame_w, frame_h);
        if (!small_3d && !flat(f, d.state)) continue;
        if (small_3d && !later_copies.empty() && for_a_texture(later_copies, pi, d)) continue;
        if (d.state != s_at) f.states.resolve(d.state, s), s_at = d.state;
        float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
        extent(f, d, s, lo, hi);
        if (!std::isfinite(lo[0]) || !std::isfinite(hi[0])) continue;
        Flat fl{};
        fl.small_3d = small_3d;
        fl.draw = f.packets[pi].index;
        fl.sign = s.pixel_center[0] < 0 ? -1.0f : 1.0f;
        const float vx = d.viewport[0], vw = d.viewport[2];
        const float a = vx + (fl.sign * lo[0] + 1) * 0.5f * vw, b = vx + (fl.sign * hi[0] + 1) * 0.5f * vw;
        fl.x0 = std::min(a, b), fl.x1 = std::max(a, b);
        fl.flipped_y = s.pixel_center[1] < 0;
        const float flip = fl.flipped_y ? 1.0f : -1.0f;  // (the shader's, then Vulkan's y down)
        const float ya = d.viewport[1] + (1 - flip * lo[1]) * 0.5f * d.viewport[3], yb = d.viewport[1] + (1 - flip * hi[1]) * 0.5f * d.viewport[3];
        fl.y0 = std::min(ya, yb), fl.y1 = std::max(ya, yb);
        fl.clip = !is_port(d);
        Box view = cut(viewport_of(d), d);
        if (small_3d) {
            // What shows is inside its viewport and scissor; its view is the smallest port larger than
            // its own viewport holding it (else the frame), and its scissor goes with it if it is smaller.
            fl.x0 = std::max(fl.x0, view.x0), fl.x1 = std::min(fl.x1, view.x1);
            fl.y0 = std::max(fl.y0, view.y0), fl.y1 = std::min(fl.y1, view.y1);
            if (!(fl.x1 > fl.x0) || !(fl.y1 > fl.y0)) continue;
            const Box own = viewport_of(d);
            const float own_area = (own.x1 - own.x0) * (own.y1 - own.y0);
            Box in{0, 0, frame_w, frame_h};
            float area = frame_w * frame_h;
            for (const Box& q : ports) {
                const float q_area = (q.x1 - q.x0) * (q.y1 - q.y0);
                if (q.x0 <= own.x0 + 1 && q.x1 >= own.x1 - 1 && q.y0 <= own.y0 + 1 && q.y1 >= own.y1 - 1 && q_area > 1.5f * own_area &&
                    q_area < area)
                    in = q, area = q_area;
            }
            fl.clip = float(d.scissor[2]) < 0.9f * (in.x1 - in.x0);
            view = in;
        } else if (fl.clip) {
            // A pane's clip: what shows of the draw is inside it, and its view is the smallest port
            // holding the clip's centre (else its viewport).
            fl.x0 = std::max(fl.x0, view.x0), fl.x1 = std::min(fl.x1, view.x1);
            fl.y0 = std::max(fl.y0, view.y0), fl.y1 = std::min(fl.y1, view.y1);
            if (!(fl.x1 > fl.x0) || !(fl.y1 > fl.y0)) continue;  // nothing of it shows
            const float cx = 0.5f * (view.x0 + view.x1), cy = 0.5f * (view.y0 + view.y1);
            Box in = viewport_of(d);
            float area = 1e30f;
            for (const Box& q : ports)
                if (q.x0 <= cx && cx <= q.x1 && q.y0 <= cy && cy <= q.y1 && (q.x1 - q.x0) * (q.y1 - q.y0) < area)
                    in = q, area = (q.x1 - q.x0) * (q.y1 - q.y0);
            view = in;
        }
        fl.left = view.x0, fl.right = view.x1, fl.top = view.y0, fl.bottom = view.y1;
        if (!(fl.right > fl.left)) continue;
        if (std::min(fl.x1, fl.right) - std::max(fl.x0, fl.left) >= kFills * (fl.right - fl.left)) continue;
        // Read back by a texture copy later in the frame: something's work area.
        bool copied = false;
        while (next_copy < copy_packets.size() && copy_packets[next_copy] <= pi) ++next_copy;
        for (size_t i = next_copy; i < copy_packets.size() && !copied; ++i) {
            const gx::Copy& c = f.copies[f.packets[copy_packets[i]].index];
            copied = float(c.src[0]) < fl.x1 && float(c.src[0] + c.src[2]) > fl.x0 &&
                     float(c.src[1]) < fl.y1 && float(c.src[1] + c.src[3]) > fl.y0;
        }
        if (copied) continue;
        fl.follows = follows && follows(f, d);
        flats.push_back(fl);
    }
    if (flats.empty()) return;

    // The pointer's cursor: the last flat draws of the frame (a hand, its shadow, one for each
    // player), each small and holding a remote's aim, follow the aim as a mark follows the world.
    // Squeezed towards an edge with the HUD, a cursor in the outer thirds was drawn up to a sixth of
    // the screen away from where the remote pointed; moved in by the insets, the same.
    {
        float fw, fh;
        frame_size(f, fw, fh);
        // The aims now, and after them those of the last moments: a hand moved quickly is drawn where the
        // remote pointed a few frames ago, away from the aim now, and was placed with the HUD for those
        // pictures and under the aim for the rest: it flickered between two places. By an earlier aim only
        // what has the picture of a cursor found at an aim is taken (a draw with none can't be told), not a
        // part the pointer has just left.
        float aim_x[kAims * (1 + kTrail)], aim_y[kAims * (1 + kTrail)];
        unsigned aims = 0;
        const auto add_aim = [&](uint32_t v) {
            aim_x[aims] = (unpack_half(v >> 16) + 1.0f) * 0.5f * fw;
            aim_y[aims] = (1.0f - unpack_half(v)) * 0.5f * fh;
            ++aims;
        };
        for (const auto& a : g_aims)
            if (const uint32_t v = a.load(std::memory_order_relaxed)) add_aim(v);
        const unsigned aims_now = aims;
        const uint32_t now = now_ms();
        for (const auto& trail : g_trail)
            for (const auto& a : trail)
                if (const uint64_t v = a.load(std::memory_order_relaxed); v && now - uint32_t(v >> 32) <= kTrailMs) add_aim(uint32_t(v));
        static thread_local std::array<int32_t, 2 * kAims> cursors = [] { std::array<int32_t, 2 * kAims> none; none.fill(-1); return none; }();
        static thread_local unsigned next_cursor = 0;
        for (size_t i = flats.size(); aims && i-- > 0;) {
            Flat& fl = flats[i];
            const float width = fl.right - fl.left, height = fl.bottom - fl.top;
            const float margin = 0.03f * width;
            const int32_t shows = f.draws[fl.draw].textures[0];
            const bool known = shows >= 0 && std::find(cursors.begin(), cursors.end(), shows) != cursors.end();
            bool at_aim = false, at_now = false;
            if (fl.x1 - fl.x0 <= kCursor * width && fl.y1 - fl.y0 <= kCursor * height)
                for (unsigned k = 0; k < (known ? aims : aims_now) && !at_aim; ++k)
                    at_aim = aim_x[k] >= fl.x0 - margin && aim_x[k] <= fl.x1 + margin && aim_y[k] >= fl.y0 - margin &&
                             aim_y[k] <= fl.y1 + margin,
                    at_now = at_aim && k < aims_now;
            if (!at_aim) break;  // (under the cursor: the HUD, which keeps its rule)
            fl.follows = true;
            if (at_now && !known && shows >= 0) cursors[next_cursor++ % cursors.size()] = shows;
        }
    }

    // Lines: a part is the draws that sit side by side in one view.
    thread_local std::vector<uint32_t> part;
    part.resize(flats.size());
    std::iota(part.begin(), part.end(), 0u);
    const auto root = [&](uint32_t i) {
        while (part[i] != i) i = part[i] = part[part[i]];
        return i;
    };
    for (uint32_t i = 0; i < flats.size(); ++i)
        for (uint32_t j = i + 1; j < flats.size(); ++j) {
            const Flat& a = flats[i];
            const Flat& b = flats[j];
            if (a.left != b.left || a.right != b.right || a.follows || b.follows) continue;
            const float shared = std::min(a.y1, b.y1) - std::max(a.y0, b.y0);
            if (shared < 0.5f * std::min(a.y1 - a.y0, b.y1 - b.y0) || !(shared > 0)) continue;
            if (std::max(a.x0, b.x0) - std::min(a.x1, b.x1) > kLineGap * (a.right - a.left)) continue;
            part[root(i)] = root(j);
        }
    thread_local std::vector<float> x0, x1, y0, y1;
    x0.assign(flats.size(), 1e30f), x1.assign(flats.size(), -1e30f);
    y0.assign(flats.size(), 1e30f), y1.assign(flats.size(), -1e30f);
    for (uint32_t i = 0; i < flats.size(); ++i) {
        const uint32_t r = root(i);
        x0[r] = std::min(x0[r], flats[i].x0), x1[r] = std::max(x1[r], flats[i].x1);
        y0[r] = std::min(y0[r], flats[i].y0), y1[r] = std::max(y1[r], flats[i].y1);
    }

    struct Made {
        uint32_t from, to;
        float anchor, tx, ty;
    };
    thread_local std::vector<Made> made;  // states already copied for an anchor and a move, this frame
    made.clear();
    for (uint32_t i = 0; i < flats.size(); ++i) {
        const Flat& fl = flats[i];
        const uint32_t r = root(i);
        float at = 0, dx = 0, dy = 0;
        const bool squeezed = w > 1.001f && anchor_of(p, fl.left, fl.right, x0[r], x1[r], fl.follows, at);
        const bool moved = !fl.follows && inset_of(fl.left, fl.right, fl.top, fl.bottom, x0[r], x1[r], y0[r], y1[r], ix, iy, dx, dy);
        if (!squeezed && !moved) continue;
        const float k = squeezed ? 1.0f / w : 1.0f;
        gx::Draw& d = f.draws[fl.draw];
        if (fl.small_3d) {
            // By its viewport, as the flat parts are by their projection: every pixel x to at + (x - at) k + dx.
            d.viewport[0] = at + (d.viewport[0] - at) * k + dx;
            d.viewport[2] *= k;
            d.viewport[1] += dy;
        }
        if (fl.clip) {  // the pane's clip goes with it (to whole EFB pixels, the scissor's unit)
            const int sl = int(std::lround(at + (float(d.scissor[0]) - at) * k + dx));
            const int sr = int(std::lround(at + (float(d.scissor[0] + d.scissor[2]) - at) * k + dx));
            d.scissor[0] = sl, d.scissor[2] = std::max(1, sr - sl);
            d.scissor[1] = int(std::lround(float(d.scissor[1]) + dy));
        }
        if (fl.small_3d) continue;  // (its state, the projection, is its own as drawn)
        // In clip space, before the flips: the anchor, and the move (x as the shader places it:
        // vx + (sign c + 1) vw / 2; y: vy + (1 - flip c) vh / 2).
        const float anchor = squeezed ? fl.sign * ((at - d.viewport[0]) / d.viewport[2] * 2 - 1) : 0.0f;
        const float flip = fl.flipped_y ? 1.0f : -1.0f;
        const float tx = fl.sign * 2 * dx / d.viewport[2], ty = -flip * 2 * dy / d.viewport[3];
        const auto same = std::find_if(made.begin(), made.end(),
                                       [&](const Made& m) { return m.from == d.state && m.anchor == anchor && m.tx == tx && m.ty == ty; });
        if (same != made.end()) {
            d.state = same->to;
            continue;
        }
        gx::State placed = f.states[d.state];
        // x' = k x + (anchor (1 - k) + tx) w: row 0 times k plus row 3 (w) times that; y' = y + ty w.
        float* row = placed.projection[0];
        float* row1 = placed.projection[1];
        const float* wrow = placed.projection[3];
        for (unsigned c = 0; c < 4; ++c) row[c] = row[c] * k + wrow[c] * (anchor * (1 - k) + tx), row1[c] += wrow[c] * ty;
        const uint32_t to = push_like(f, placed, d.state);
        made.push_back({d.state, to, anchor, tx, ty});
        d.state = to;
    }
}

}  // namespace

float place(gx::Frame& f) {
    const auto widening = g_widening.load(std::memory_order_relaxed);
    const float w = widening ? widening() : 1.0f;  // one snapshot for the whole frame
    float shown = 1.0f;
    const float ix = g_inset_x.load(std::memory_order_relaxed), iy = g_inset_y.load(std::memory_order_relaxed);
    const bool inset = ix > 0 || iy > 0;
    if ((w > 1.001f || inset) && has_scene(f)) {
        const Place p = g_place.load(std::memory_order_relaxed);
        if (w > 1.001f) {
            shown = w;
            widen(f, w);
        }
        // (Stretched, only what follows the scene or an aim is placed.)
        bool aimed = false;
        for (const auto& a : g_aims) aimed |= a.load(std::memory_order_relaxed) != 0;
        for (const auto& trail : g_trail)
            for (const auto& a : trail) aimed |= a.load(std::memory_order_relaxed) != 0;
        const bool followers = aimed || g_follows.load(std::memory_order_relaxed) != nullptr;
        if (inset || (shown > 1.001f && (p != Place::stretched || followers))) squeeze(f, shown, p, ix, iy);
    }
    f.widening = shown;  // presentation uses this frame's own shape
    return shown;
}

}  // namespace rp::hud
