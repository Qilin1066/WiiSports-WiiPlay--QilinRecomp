// Pictures between frames and the wider picture together, without a window,
// GPU or game data: Mario Kart's mkdd_interp_test, on Wii Play's frames (its
// states kept whole; a frame is widened only where it holds a scene, hud.cpp).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <utility>
#include <vector>

#include "between_clock.hpp"
#include "between_load.hpp"
#include "hud.hpp"
#include "interp.hpp"

// Only the Blender is exercised: no matrix-loader replacement is installed.
namespace rp::mtxtag {
bool installed() { return false; }
}  // namespace rp::mtxtag

namespace {
namespace gx = rp::gx;
namespace hud = rp::hud;
namespace interp = rp::interp;
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
// A minute on a display at `hz` with vsync: the loop comes round after each vblank, takes a frame finished by
// then, and its picture is seen at the next. The game finishes its frames up to `jitter_ms` early or late.
struct Watched {
    double worst = 0;       // the largest difference between a step of the game's time and the display's own, in ticks
    double off = 0;         // the steps' usual difference (root mean square)
    unsigned repeated = 0;  // pictures at the same moment as the one before
    unsigned own = 0;       // pictures that are a frame itself (nothing drawn)
    unsigned pictures = 0;
};
Watched watch(double hz, double jitter_ms, unsigned steps) {
    constexpr double tick = 1001.0 / 60000.0 * 1e9;
    const double refresh = steps ? tick / steps : 1e9 / hz;
    interp::BetweenClock clock;
    interp::SeenAt seen_at;
    Watched w;
    uint32_t random = 1;
    const auto finished = [&](int64_t n) {
        random = random * 1664525u + 1013904223u;
        return 1e9 + double(n) * tick + (double(random >> 16) / 65535.0 * 2 - 1) * jitter_ms * 1e6;
    };
    int64_t newest = -1;
    double next = finished(0), before = 0;
    for (unsigned k = 0; k < unsigned(60 * hz); ++k) {
        const double vblank = 1e9 + double(k) * refresh + 0.3e6;
        while (next <= vblank) clock.frame(uint64_t(next), tick), next = finished(++newest + 1);
        if (newest < 0) continue;
        const uint64_t seen = seen_at(uint64_t(vblank + refresh), uint64_t(refresh));
        const double phase = clock.phase(uint64_t(vblank), seen, tick, steps), shown = double(newest) + phase;
        if (k > unsigned(hz)) {  // (settled within a second)
            const double off = std::fabs(shown - before - refresh / tick);
            w.worst = std::max(w.worst, off), w.off += off * off, ++w.pictures;
            w.repeated += shown - before < 1e-6, w.own += phase == 1.0;
        }
        before = shown;
    }
    w.off = std::sqrt(w.off / w.pictures);
    return w;
}
void even_pictures() {
    char text[160];
    const auto say = [&](double hz, const Watched& w) {
        std::snprintf(text, sizeof text, "%.0f Hz: steps off by %.3f of a tick usually, %.3f at worst; %u of %u repeated", hz, w.off, w.worst, w.repeated, w.pictures);
        return text;
    };
    for (const double hz : {90.0, 100.0, 144.0, 165.0}) {
        const Watched still = watch(hz, 0, 0), lively = watch(hz, 1.5, 0);
        check(still.worst < 0.02 && still.repeated == 0, say(hz, still));
        check(lively.off < 0.05 && lively.repeated < lively.pictures / 200, say(hz, lively));
    }
    for (const unsigned n : {2u, 3u, 4u}) {
        const Watched w = watch(59.94 * n, 0.2, n), lively = watch(59.94 * n, 1.5, n);
        check(w.worst < 1e-6 && w.repeated == 0 && w.own >= w.pictures / n - 1, say(59.94 * n, w));
        check(lively.repeated < lively.pictures / 200, say(59.94 * n, lively));  // (found one look late in some ticks)
    }
    // The loop twice round between two vblanks, then not at all: each picture still has a refresh of its own.
    interp::SeenAt seen;
    const uint64_t p = 7'000'000;
    check(seen(100 * p, p) == 100 * p && seen(100 * p, p) == 101 * p && seen(102 * p, p) == 102 * p && seen(102 * p + 9, p) == 103 * p && seen(120 * p, p) == 120 * p,
          "pictures queued for the display are seen one a vblank");
    // A machine that manages every second frame: the pictures move evenly over both ticks.
    for (const unsigned n : {0u, 2u}) {
        interp::BetweenClock half;
        const double tick = 1e9 / 60, refresh = n ? tick / 2 : 1e9 / 144;
        double next = 1e9, before = 0, worst = 0;
        int newest = -1;
        for (int i = 0; i < 1000; ++i) {
            const double look = 1e9 + i * refresh + 3e5;
            while (next <= look) half.frame(uint64_t(next), tick), next += 2 * tick, ++newest;
            const double shown = newest + half.phase(uint64_t(look), uint64_t(look + refresh), tick, n);
            if (i > 300) worst = std::max(worst, std::fabs(shown - before - refresh / (2 * tick)));
            before = shown;
        }
        check(worst < 0.02, "a machine that manages every second frame moves evenly");
    }
    // A game slower than its rate, and a stop: the newest frame's tick never lies long before it.
    interp::BetweenClock slow;
    const double tick = 1e9 / 60;
    uint64_t at = 1'000'000'000;
    for (int i = 0; i < 100; ++i) slow.frame(at += 21'000'000, tick);
    check(slow.phase(at, at, tick, 0) < 0.35, "a game at 48 frames a second: a new frame starts near the one before it");
    slow.frame(at += 900'000'000, tick);
    check(slow.phase(at, at, tick, 0) < 0.02, "after a stop the beat starts afresh");
    check(interp::whole_refreshes(240, 120) == 2 && interp::whole_refreshes(144, 100) == 0 && interp::whole_refreshes(143.98, 72) == 2 && interp::whole_refreshes(0, 60) == 0,
          "which rates are every few refreshes");
    uint64_t present = 50 * p + 6'900'000;  // on a vblank, nearly
    for (int i = 0; i < 200; ++i) present = interp::off_the_vblank(present + 2 * p + 1'000, 0, p);
    const uint64_t in = present % p;
    check(in > p / 8 && in < p * 3 / 8, "presents every second refresh settle well inside one");
}
// The pictures between a small GPU can't draw: only as many given up as don't fit, and back with room.
void giving_up() {
    interp::BetweenLoad l;
    interp::BetweenLoad::Second s;
    s.between = true, s.frames = 60, s.tick_hz = 60, s.picture_hz = 240, s.pictures = 240, s.picture_ms = 3, s.gpu_ms = 5 + 3 * 3;
    for (int i = 0; i < 100; ++i) (void)l.second(s);
    check(l.share() == 1 && !l.off(), "a GPU that keeps up keeps all its pictures");
    s.picture_ms = 6, s.pictures = 150, s.gpu_ms = 6 + 1.5 * 6;
    unsigned changes = 0;
    for (int i = 0; i < 4; ++i) changes += l.second(s);
    check(changes == 1 && l.share() == 2 && !l.off(), "one that misses pictures shows every second, evenly");
    s.pictures = 120, s.gpu_ms = 12;
    for (int i = 0; i < 100; ++i) changes += l.second(s);
    check(changes == 1 && l.share() == 2, "and stays there while there is no room for more");
    s.gpu_ms = 4, s.picture_ms = 1;
    for (int i = 0; i < 30; ++i) changes += l.second(s);
    check(changes == 2 && l.share() == 1, "with room they all come back");
    l.reset();
    s.frames = 40, s.pictures = 60, s.picture_ms = 12, s.gpu_ms = 24;
    for (int i = 0; i < 10; ++i) (void)l.second(s);
    check(l.off(), "a GPU that can't do the game's own frames draws none between");
    s.frames = 30, s.pictures = 0, s.gpu_ms = 8, l.reset();
    for (int i = 0; i < 100; ++i) (void)l.second(s);
    check(!l.off() && l.share() == 1, "a scene at half the rate with the GPU at rest isn't its fault");
}
void identity(float* m) {
    std::fill(m, m + 12, 0.0f);
    m[0] = m[5] = m[10] = 1.0f;
}
gx::StateInfo info(uint16_t view, uint32_t load = gx::kNoLoad) {
    gx::StateInfo i{};
    std::fill(std::begin(i.load), std::end(i.load), gx::kNoLoad);
    i.view = view;
    i.load[0] = load;
    return i;
}
void add_view(gx::Frame& f) {
    gx::View v{};
    identity(v.m);
    v.has_projection = true;
    v.projection[0] = v.projection[2] = 2.0f;
    v.projection[4] = -1.0f / 399.0f;
    v.projection[5] = -400.0f / 399.0f;
    f.views.push_back(v);
}
// A model under view `view`, moved `x` across, and its draw: a camera's view across the frame.
void add_model(gx::Frame& f, uint16_t view, float x) {
    gx::Load l{};
    l.tag = 0x80001000u;
    l.view = view;
    identity(l.mv);
    l.mv[3] = x;
    gx::State s{};
    std::memcpy(s.posmtx, l.mv, sizeof l.mv);
    s.nrmmtx[0][0] = s.nrmmtx[1][1] = s.nrmmtx[2][2] = 1.0f;
    const auto& p = f.views[view].projection;
    s.projection[0][0] = p[0], s.projection[1][1] = p[2];
    s.projection[2][2] = p[4], s.projection[2][3] = p[5];
    s.projection[3][2] = -1.0f;
    gx::Draw d{};
    d.state = uint32_t(f.states.size());
    d.direct = 1;
    d.index_count = 3;
    d.first_index = uint32_t(f.vertices.size());
    d.viewport[2] = 640, d.viewport[3] = 480;
    d.scissor[2] = 640, d.scissor[3] = 480;
    f.vertices.resize(f.vertices.size() + 3);
    for (unsigned i = 0; i < 3; ++i) f.vertices[d.first_index + i] = {};
    f.state_info.push_back(info(view, uint32_t(f.loads.size())));
    f.loads.push_back(l);
    f.states.push_back(s);
    f.packets.push_back({gx::Packet::kDraw, uint32_t(f.draws.size())});
    f.draws.push_back(d);
}
void add_hud(gx::Frame& f, float x0 = 20, float y0 = 20, float x1 = 100, float y1 = 60) {
    gx::State s{};
    s.posmtx[0][0] = s.posmtx[1][1] = s.posmtx[2][2] = 1;
    s.projection[0][0] = 2.0f / 640;
    s.projection[0][3] = -1;
    s.projection[1][1] = 2.0f / 480;
    s.projection[1][3] = -1;
    s.projection[3][3] = 1;
    s.pixel_center[0] = s.pixel_center[1] = 1;
    gx::Draw d{};
    d.state = uint32_t(f.states.size());
    d.direct = 1;
    d.index_count = 3;
    d.first_index = uint32_t(f.vertices.size());
    d.viewport[2] = 640, d.viewport[3] = 480;
    d.scissor[2] = 640, d.scissor[3] = 480;
    f.states.push_back(s);
    f.state_info.push_back(info(gx::kNoView));
    f.vertices.resize(f.vertices.size() + 3);
    const float xy[3][2] = {{x0, y0}, {x1, y0}, {x0, y1}};
    for (unsigned i = 0; i < 3; ++i) {
        auto& v = f.vertices[d.first_index + i];
        v = {};
        v.pos[0] = xy[i][0], v.pos[1] = xy[i][1];
    }
    f.packets.push_back({gx::Packet::kDraw, uint32_t(f.draws.size())});
    f.draws.push_back(d);
}
// A camera's step is weighed against its step in the pair just before only: after frames that
// weren't paired, a step that would be a cut with none known before is one, whatever an older
// pair's step was (a camera stepping 1 a tick, then 5 four frames on: 5 is beyond the 1.56 of
// the far distance, and under six times the old step).
void skipped_frames() {
    gx::Frame f[4];
    const float eye[4] = {0.0f, 1.0f, 10.0f, 15.0f};
    for (unsigned i = 0; i < 4; ++i) {
        add_view(f[i]);
        f[i].views[0].m[3] = -eye[i];
        add_model(f[i], 0, 0);
        f[i].serial = i + 1;
    }
    interp::Blender b;
    const bool first = b.pair(f[0], f[1]);
    const uint32_t first_cuts = b.counts().cuts;
    b.pair(f[2], f[3]);
    check(first && first_cuts == 0 && b.counts().cuts == 1, "a camera's step after frames not paired is weighed as the first one");
}
float widening = 1;
void widened_interpolation() {
    hud::set_widening_source([] { return widening; });
    for (float w : {4.0f / 3, 16.0f / 9, 8.0f / 3})
        for (auto place : {hud::Place::edges, hud::Place::middle}) {
            widening = w;
            hud::set_place(place);
            gx::Frame prev, cur;
            add_view(prev), add_view(cur);
            add_model(prev, 0, 0), add_model(cur, 0, 0.5f);
            add_hud(prev), add_hud(cur);
            hud::place(prev), hud::place(cur);
            check(cur.widening == w && prev.widening == w, "a frame with a scene is widened");
            check(cur.draws[0].state >= 2 && cur.draws[1].state >= 2, "widening made separate scene and HUD states");
            check(cur.state_info.size() == cur.states.size(), "the placed states keep their interpolation metadata");
            interp::Blender b;
            const bool paired = b.pair(prev, cur);
            check(paired && b.counts().paired == 1, "widescreen and interpolation work together");
            if (!paired) continue;
            std::vector<gx::State> out(cur.states.size());
            b.states(cur, 0.5f, out.data());
            check(std::fabs(out[cur.draws[0].state].posmtx[0][3] - 0.25f) < 1e-5f, "the widened camera's model moves halfway");
            check(std::fabs(out[cur.draws[0].state].projection[0][0] - 2.0f / w) < 1e-6f, "and keeps its widened projection");
            const auto& hud_state = cur.states[cur.draws[1].state];
            check(std::memcmp(&hud_state, &out[cur.draws[1].state], sizeof hud_state) == 0, "interpolation leaves the placed HUD unchanged");
        }
    widening = 1;
    hud::set_widening_source(nullptr);
}
// A camera drawing a Mii's head for a texture beside the scene's: the frame is widened, but not
// that camera, nor its place in the frame's views, so its model still moves between frames.
void portrait_camera() {
    hud::set_widening_source([] { return widening; });
    hud::set_place(hud::Place::edges);
    widening = 4.0f / 3.0f;
    gx::Frame prev, cur;
    for (gx::Frame* f : {&prev, &cur}) {
        const float x = f == &cur ? 0.5f : 0.0f;
        add_view(*f), add_view(*f);
        add_model(*f, 0, x), add_model(*f, 1, x);
        gx::Draw& portrait = f->draws[1];
        portrait.viewport[2] = 300, portrait.viewport[3] = 240;
        portrait.scissor[2] = 300, portrait.scissor[3] = 240;
        gx::Copy c{};
        c.src[2] = 320, c.src[3] = 256;
        f->packets.push_back({gx::Packet::kCopy, uint32_t(f->copies.size())});
        f->copies.push_back(c);
        hud::place(*f);
    }
    check(cur.widening == widening, "a frame with a scene and a portrait is widened");
    check(std::fabs(cur.views[0].projection[0] - 2.0f / widening) < 1e-6f && cur.views[1].projection[0] == 2.0f,
          "only the scene's camera is widened in the frame's views");
    interp::Blender b;
    if (b.pair(prev, cur)) {
        std::vector<gx::State> out(cur.states.size());
        b.states(cur, 0.5f, out.data());
        check(std::fabs(out[cur.draws[1].state].posmtx[0][3] - 0.25f) < 1e-5f, "the portrait's model moves halfway between frames");
    } else {
        check(false, "a frame with a portrait pairs");
    }
    widening = 1;
    hud::set_widening_source(nullptr);
}
// Loads tagged by call site alone (no camera of their own: interp::kCombinedView): the camera's turn
// moves a distant thing far in a tick, and that is still blended; a step beyond that, or the matrix
// turning past 20 degrees, is a cut.
void combined_loads() {
    const auto pair_of = [](float x0, float x1, float turn) {
        gx::Frame prev, cur;
        for (gx::Frame* f : {&prev, &cur}) {
            add_view(*f);
            std::memcpy(f->views[0].m, interp::kCombinedView, sizeof interp::kCombinedView);
            add_model(*f, 0, f == &cur ? x1 : x0);
        }
        const float c = std::cos(turn), s = std::sin(turn);
        cur.loads[0].mv[0] = c, cur.loads[0].mv[2] = s, cur.loads[0].mv[8] = -s, cur.loads[0].mv[10] = c;
        interp::Blender b;
        b.pair(prev, cur);
        return b.counts();
    };
    const auto turning = pair_of(80, 100, 0);
    check(turning.paired == 1 && turning.jumped == 0, "combined: a thing 100 away moving 20 in a tick (the camera turning) is blended");
    const auto cut = pair_of(50, 100, 0);
    check(cut.paired == 0 && cut.jumped == 1, "combined: moving half its distance in a tick is a cut");
    const auto spun = pair_of(100, 100, 0.6f);
    check(spun.paired == 0 && spun.jumped == 1, "combined: turning 34 degrees in a tick is a cut");
    const auto slow = pair_of(100, 100, 0.1f);
    check(slow.paired == 1, "combined: turning 6 degrees is blended");
}
void independent_views() {
    // One of view 0's two identically tagged objects disappears. View 1's object must still
    // pair, whatever the other view's visibility.
    for (uint16_t views : {uint16_t(2), uint16_t(4)}) {
        gx::Frame prev, cur;
        for (uint16_t v = 0; v < views; ++v) add_view(prev), add_view(cur);
        for (uint16_t v = 0; v < views; ++v) {
            add_model(prev, v, float(v));
            if (v == 0) add_model(prev, v, 0.8f);
            add_model(cur, v, float(v) + 0.2f);
        }
        interp::Blender b;
        check(b.pair(prev, cur), "frames with several views can blend");
        check(b.counts().paired == views - 1u && b.counts().alone == 1, "a change of what is seen affects only its own view");
        std::vector<gx::State> out(cur.states.size());
        b.states(cur, 0.5f, out.data());
        for (uint16_t v = 1; v < views; ++v)
            check(std::fabs(out[v].posmtx[0][3] - (float(v) + 0.1f)) < 1e-5f, "the other views' objects keep moving smoothly");
        b.states(cur, 1.0f, out.data());
        const auto& own = cur.states[1];
        check(std::memcmp(&own, &out[1], sizeof own) == 0, "phase one remains the exact real frame");
    }
}

void materials(gx::Frame& f, float a, float b) {
    auto s = f.states[0];
    f.states.clear();
    s.posmtx[30][0] = s.posmtx[31][1] = s.posmtx[32][2] = 1.0f;
    s.posmtx[30][3] = a;
    s.bp[0x94 / 4][0x94 % 4] = 0x100;
    f.states.push_back(s);
    s.posmtx[30][3] = b;
    s.bp[0x94 / 4][0x94 % 4] = 0x200;
    f.states.push_back(s);
    f.state_info.push_back(f.state_info[0]);
}

void texture_materials() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    materials(prev, 0.1f, 0.2f);
    materials(cur, 0.12f, 0.22f);
    interp::Blender b;
    check(b.pair(prev, cur), "multi-material frames pair");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[30][3] - 0.11f) < 1e-5f, "first material scrolls from its own previous state");
    check(std::fabs(out[1].posmtx[30][3] - 0.21f) < 1e-5f, "second material never scrolls from the first material");
    const auto first = cur.states[0];
    // A changed material count cannot be matched by ordinal.
    const auto only = cur.states[1];
    cur.states.clear();
    cur.states.push_back(only);
    cur.state_info.resize(1);
    b.pair(prev, cur);
    b.states(cur, 0.5f, out.data());
    check(out[0].posmtx[30][3] == 0.22f, "ambiguous material counts keep the new texture transform");
    cur.states.push_back(first);
    cur.state_info.push_back(cur.state_info[0]);
    b.pair(prev, cur);
    b.states(cur, 0.5f, out.data());
    check(out[0].posmtx[30][3] == 0.22f && out[1].posmtx[30][3] == 0.12f, "reordered image bindings never blend different materials");
}

void recorded_shape() {
    hud::set_widening_source([] { return widening; });
    hud::set_place(hud::Place::stretched);
    gx::Frame wide, menu;
    add_view(wide), add_view(menu);
    add_model(wide, 0, 0), add_model(menu, 0, 0.2f);
    widening = 2;
    hud::place(wide);  // stretched still needs the shape
    widening = 1;
    hud::place(menu);
    check(wide.widening == 2 && menu.widening == 1, "queued frames keep their own shapes");
    interp::Blender b;
    check(!b.pair(wide, menu), "a change of shape never blends incompatible projections");
    wide.clear();
    check(wide.widening == 1, "recycled frames reset their shape");
    hud::set_widening_source(nullptr);
}

void perspective_overlay() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    // A moving world camera alongside a screen-space perspective pass.
    cur.views[0].m[3] = 0.2f;
    add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
    add_model(cur, 0, 12);
    cur.loads[1].tag = 0x80002000u;  // a newly appearing element, with its own load
    const auto world = cur.states[0];
    auto overlay = cur.states[1];
    overlay.projection[0][0] *= 2;
    overlay.posmtx[0][3] = 12;
    overlay.lights[0].pos[0] = 7;
    cur.states.clear();
    cur.states.push_back(world);
    cur.states.push_back(overlay);
    interp::Blender b;
    check(b.pair(prev, cur), "world geometry still pairs beside a perspective overlay");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[0][3] - 0.1f) < 1e-5f, "the world camera still interpolates");
    check(std::memcmp(&overlay, &out[1], sizeof overlay) == 0, "a separate perspective overlay keeps its matrices, lights and projection");
}

void changed_texgen() {
    for (unsigned mode = 0; mode < 4; ++mode) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        add_model(prev, 0, 0), add_model(cur, 0, 0.2f);
        materials(prev, 0.1f, 0.2f), materials(cur, 0.12f, 0.22f);
        auto s = cur.states[0];
        if (mode == 0) s.xf[2][0] = 1;
        if (mode == 1) s.xf[4][0] = 1;
        if (mode == 2) s.texdims[0][2] = 128;
        if (mode == 3) s.postmtx[0][3] = 0.5f;
        const auto other = cur.states[1];
        cur.states.clear();
        cur.states.push_back(s);
        cur.states.push_back(other);
        interp::Blender b;
        check(b.pair(prev, cur), "changed texgen does not disrupt model interpolation");
        std::vector<gx::State> out(cur.states.size());
        b.states(cur, 0.5f, out.data());
        check(out[0].posmtx[30][3] == 0.12f, "a changed texture coordinate system keeps its new transform");
        check(std::fabs(out[1].posmtx[30][3] - 0.21f) < 1e-5f, "an unaffected material still scrolls smoothly");
    }
}

// Wii Play's model items (801C0090's loads): no id tells them apart (their world matrices are
// at new addresses each frame), so the n-th load of the site pairs with the n-th. Three items
// moving apart pair in order and are half way at 0.5; a frame with one more item pairs none of
// them (drawn as the newer frame has them, never one item blended towards another).
void items_by_order() {
    const auto frame = [](gx::Frame& f, std::initializer_list<float> xs) {
        add_view(f);
        for (float x : xs) {
            add_model(f, 0, x);
            f.loads.back().tag = 0x801C021Au, f.loads.back().id = 0;
        }
    };
    gx::Frame prev, cur;
    frame(prev, {-1.0f, 0.0f, 1.0f});
    frame(cur, {-1.2f, 0.1f, 1.4f});
    interp::Blender b;
    check(b.pair(prev, cur) && b.counts().paired == 3 && b.counts().alone == 0, "items without an id pair by their order");
    std::vector<gx::State> out(cur.states.size());
    b.states(cur, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[0][3] + 1.1f) < 1e-5f && std::fabs(out[1].posmtx[0][3] - 0.05f) < 1e-5f &&
              std::fabs(out[2].posmtx[0][3] - 1.2f) < 1e-5f,
          "each item is half way to its own place");
    gx::Frame more;
    frame(more, {-1.2f, 0.1f, 1.4f, 3.0f});
    b.pair(prev, more);
    check(b.counts().paired == 0 && b.counts().alone == 4, "another count of items pairs none of them");
    out.resize(more.states.size());
    b.states(more, 0.5f, out.data());
    check(std::fabs(out[1].posmtx[0][3] - 0.1f) < 1e-5f, "and they stay where the newer frame has them");
}

// The blend of two matrices: rotations as rotations (half a half turn stands a bar on end).
void blend_maths() {
    const float a[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    const float c = std::cos(3.0f), s = std::sin(3.0f);  // about 172 degrees about z, 2 across
    const float b[12] = {c, -s, 0, 2, s, c, 0, 0, 0, 0, 1, 0};
    float m[12];
    interp::blend_matrix(a, b, 0.5f, m);
    check(std::fabs(m[3] - 1.0f) < 1e-5f, "the translation is blended linearly");
    check(std::fabs(m[0] - std::cos(1.5f)) < 1e-4f && std::fabs(m[4] - std::sin(1.5f)) < 1e-4f, "the rotation by slerp: half the turn");
    check(std::fabs(m[0] * m[0] + m[4] * m[4] - 1.0f) < 1e-4f, "and stays a rotation (no shrinking speck)");
}

float twice_wide() { return 2; }
bool follows_world(const gx::Frame&, const gx::Draw&) { return true; }
void callback_handoff() {
    hud::set_place(hud::Place::edges);
    std::atomic<bool> start{false};
    std::thread setter([&] {
        while (!start.load(std::memory_order_acquire)) {
        }
        for (unsigned i = 0; i < 20000; ++i) {
            hud::set_widening_source(i & 1 ? twice_wide : nullptr);
            hud::set_follows_world(i & 1 ? follows_world : nullptr);
        }
    });
    start.store(true, std::memory_order_release);
    bool valid = true;
    for (unsigned i = 0; i < 20000; ++i) {
        gx::Frame f;
        add_view(f);
        add_model(f, 0, 0);
        add_hud(f);
        hud::place(f);
        valid = valid && (f.widening == 1 || f.widening == 2);
    }
    setter.join();
    check(valid, "callback changes use one valid snapshot for each frame");
    hud::set_widening_source(nullptr);
    hud::set_follows_world(nullptr);
}
// A game's described sites (a camera of their own) beside its other call sites (the combined view):
// the cameras pair by their order among the cameras, the combined view with the combined view, in
// whatever order each frame has them, and a frame without the combined view still blends its cameras.
void cameras_and_combined() {
    const auto frame = [](gx::Frame& f, bool combined_first, bool with_combined, float x) {
        const auto camera = [&] {
            add_view(f);
            add_model(f, uint16_t(f.views.size() - 1), x);
            f.loads.back().tag = 0x80066986u;
        };
        const auto combined = [&] {
            add_view(f);
            std::memcpy(f.views.back().m, interp::kCombinedView, sizeof interp::kCombinedView);
            add_model(f, uint16_t(f.views.size() - 1), 5);
            f.loads.back().tag = 0x8007A10Au;
        };
        if (combined_first && with_combined) combined();
        camera();
        if (!combined_first && with_combined) combined();
    };
    gx::Frame prev, swapped, without;
    frame(prev, true, true, 0);
    frame(swapped, false, true, 0.5f);
    frame(without, false, false, 0.5f);
    interp::Blender b;
    check(b.pair(prev, swapped) && b.counts().paired == 2 && b.counts().cuts == 0,
          "cameras and the combined view pair whatever their order in the frame");
    std::vector<gx::State> out(swapped.states.size());
    b.states(swapped, 0.5f, out.data());
    check(std::fabs(out[0].posmtx[0][3] - 0.25f) < 1e-5f, "the camera's model is half way");
    check(b.pair(prev, without) && b.counts().paired == 1 && b.counts().cuts == 0,
          "a frame without the combined view still blends its cameras");
    check(b.pair(without, swapped) && b.counts().paired == 1 && b.counts().alone == 0,
          "the combined view new in a frame is drawn as it is, the camera blended");
    out.resize(swapped.states.size());
    b.states(swapped, 0.5f, out.data());
    check(out[1].posmtx[0][3] == 5.0f, "and its loads are as the newer frame has them");
}
// The draw distance stretches the far plane the cut and jump rules are shares of: they are weighed
// against the game's own (a camera stepping 2 in a tick with a far plane of 400 is a cut, stretched
// sixteen times or not).
void far_plane_stretched() {
    const auto cuts_at = [](float stretch) {
        gx::Frame prev, cur;
        for (gx::Frame* f : {&prev, &cur}) {
            add_view(*f);
            auto& p = f->views[0].projection;
            const float far = 400.0f * stretch;
            p[4] = -1.0f / (far - 1.0f), p[5] = -far / (far - 1.0f);
            add_model(*f, 0, 0);
        }
        cur.views[0].m[3] = -2.0f;
        hud::set_far_scale(stretch);
        interp::Blender b;
        b.pair(prev, cur);
        hud::set_far_scale(1);
        return b.counts().cuts;
    };
    check(cuts_at(1) == 1, "a step of 1/200 of the far distance with none before is a cut");
    check(cuts_at(16) == 1, "and still with the far plane stretched sixteen times by the draw distance");
}
// A view matrix that scales any axis is no camera (its inverse isn't its transpose): a cut.
void scaled_view() {
    for (unsigned axis = 0; axis < 3; ++axis) {
        gx::Frame prev, cur;
        for (gx::Frame* f : {&prev, &cur}) {
            add_view(*f);
            f->views[0].m[5 * axis] = 2.0f;
            add_model(*f, 0, f == &cur ? 0.1f : 0.0f);
        }
        interp::Blender b;
        b.pair(prev, cur);
        check(b.counts().cuts == 1 && b.counts().paired == 0, "a view scaling one axis isn't blended as a camera");
    }
}
// 3D drawn straight to the screen in a small viewport (a model on the HUD, under a camera of its own):
// in a widened frame it is placed as a flat part is, by its viewport (squeezed to the left edge here),
// not left stretched, and it still moves between frames.
void small_viewport_3d() {
    hud::set_widening_source([] { return widening; });
    hud::set_place(hud::Place::edges);
    widening = 2;
    gx::Frame prev, cur;
    for (gx::Frame* f : {&prev, &cur}) {
        const float x = f == &cur ? 0.5f : 0.0f;
        add_view(*f), add_view(*f);
        add_model(*f, 0, x);
        add_model(*f, 1, x);
        gx::Draw& d = f->draws[1];
        d.viewport[0] = 20, d.viewport[1] = 20, d.viewport[2] = 100, d.viewport[3] = 80;
        d.scissor[0] = 20, d.scissor[1] = 20, d.scissor[2] = 100, d.scissor[3] = 80;
        const float xyz[3][3] = {{-1, -1, -5}, {1, -1, -5}, {0, 1, -5}};
        for (unsigned i = 0; i < 3; ++i) std::memcpy(f->vertices[d.first_index + i].pos, xyz[i], sizeof xyz[i]);
        hud::place(*f);
    }
    const gx::Draw& d = cur.draws[1];
    check(cur.widening == 2 && std::fabs(d.viewport[0] - 10) < 1e-4f && std::fabs(d.viewport[2] - 50) < 1e-4f && d.viewport[3] == 80,
          "a small 3D viewport is squeezed to its side, its height kept");
    check(d.scissor[0] == 10 && d.scissor[2] == 50, "its scissor goes with it");
    check(cur.views[1].projection[0] == 2.0f, "its camera isn't widened");
    interp::Blender b;
    if (b.pair(prev, cur)) {
        std::vector<gx::State> out(cur.states.size());
        b.states(cur, 0.5f, out.data());
        check(std::fabs(out[d.state].posmtx[0][3] - 0.25f) < 1e-5f, "the small viewport's model still moves between frames");
    } else {
        check(false, "a frame with a small 3D viewport pairs");
    }
    widening = 1;
    hud::set_widening_source(nullptr);
}
// A camera more or fewer in the newer frame (a picture in a picture opening, a camera drawn only while
// its effects are): the cameras that carry on still blend, each with the one it could have moved from
// in a tick, the order kept; the new one is drawn as it is. Another count stopped the whole frame.
void camera_count_changes() {
    const auto camera = [](gx::Frame& f, float eye, float turn, float x) {
        add_view(f);
        float* m = f.views.back().m;
        const float c = std::cos(turn), s = std::sin(turn);
        m[0] = c, m[2] = s, m[8] = -s, m[10] = c;
        m[3] = -eye;
        add_model(f, uint16_t(f.views.size() - 1), x);
    };
    gx::Frame one, two, back;
    camera(one, 0, 0, 0);
    camera(two, 0, 1.2f, 3);  // an inset's camera, turned 69 degrees from the scene's: new
    camera(two, 0.5f, 0, 0.2f);
    camera(back, 0.75f, 0, 0.3f);
    interp::Blender b;
    check(b.pair(one, two) && b.counts().paired == 1 && b.counts().cuts == 1,
          "a camera more: the one carrying on still blends, after the new one in the order");
    std::vector<gx::State> out(two.states.size());
    b.states(two, 0.5f, out.data());
    check(out[0].posmtx[0][3] == two.states[0].posmtx[0][3], "the new camera's drawing is as the newer frame has it");
    check(out[1].posmtx[0][3] != two.states[1].posmtx[0][3], "the carrying-on camera's drawing moves between frames");
    check(b.pair(two, back) && b.counts().paired == 1 && b.counts().cuts == 0, "a camera fewer: the one left pairs with its own");
    gx::Frame far_off;
    camera(far_off, 50, 0, 0);
    check(!b.pair(two, far_off), "a camera that could be neither of the older frame's (a cut) isn't blended");
}

// A sheared model that turns, a kart's wheel in Mario Kart: Double Dash: spin about the axle, a slight lean, a scale of the wheel's
// height and length but not its width, the kart's heading. The lean between the scale and the spin
// shears the matrix. Its size (the lengths of the rows, seen from the kart: spinning doesn't change
// them) must hold through the whole of any step, a large one too.
void spinning_wheel() {
    const auto after = [](const float* a, const float* b, float* out) {  // the 3x3s, a after b
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) out[4 * i + j] = a[4 * i] * b[j] + a[4 * i + 1] * b[4 + j] + a[4 * i + 2] * b[8 + j];
            out[4 * i + 3] = 0;
        }
    };
    const auto wheel = [&](float spin, float lean, float scale, float heading, float mirror, bool tumbling, float* out) {
        const float turn[12] = {1, 0, 0, 0, 0, std::cos(spin), -std::sin(spin), 0, 0, std::sin(spin), std::cos(spin), 0};
        const float leans[12] = {std::cos(lean), -std::sin(lean), 0, 0, std::sin(lean), std::cos(lean), 0, 0, 0, 0, 1, 0};
        const float scales[12] = {mirror, 0, 0, 0, 0, scale, 0, 0, 0, 0, scale, 0};
        const float faces[12] = {std::cos(heading), 0, std::sin(heading), 0, 0, 1, 0, 0, -std::sin(heading), 0, std::cos(heading), 0};
        float a[12], b[12];
        if (tumbling) {  // the other way about: the turn is outside the scale
            after(scales, leans, a), after(turn, a, b);
        } else {
            after(leans, turn, a), after(scales, a, b);
        }
        after(faces, b, out);
    };
    bool kept = true, sized = true, ends = true;
    float smallest = 1;  // (what entry by entry would give, so the test is known to be of the case)
    for (const float scale : {1.061f, 1.1f, 1.33f, 1.55f})
        for (const float mirror : {1.0f, -1.0f})
            for (const bool tumbling : {false, true})
                for (const float step : {0.1f, 0.436f, 1.7f, -2.18f, 3.1f}) {
                    float a[12], b[12], out[12];
                    wheel(0.3f, 0.05f, scale, 0.7f, mirror, tumbling, a), wheel(0.3f + step, 0.05f, scale, 0.7f, mirror, tumbling, b);
                    const auto close_to = [&](const float* m) {
                        for (int i = 0; i < 12; ++i)
                            if (!(std::fabs(out[i] - m[i]) < 1e-4f)) return false;
                        return true;
                    };
                    interp::blend_matrix(a, b, 0.0f, out), ends &= close_to(a);
                    interp::blend_matrix(a, b, 1.0f, out), ends &= close_to(b);
                    for (int k = 0; k <= 16; ++k) {
                        const float t = float(k) / 16;
                        interp::blend_matrix(a, b, t, out);
                        // Exactly the same wheel turned part of the way.
                        float between[12];
                        wheel(0.3f + step * t, 0.05f, scale, 0.7f, mirror, tumbling, between);
                        kept &= close_to(between);
                        const auto volume = [](const float* m) {
                            return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
                        };
                        sized &= std::fabs(volume(out) / volume(a) - 1) < 1e-3f;
                        float height = 0, whole = 0;
                        for (int j = 0; j < 3; ++j) {
                            const float mid = a[4 + j] + (b[4 + j] - a[4 + j]) * t;
                            height += mid * mid, whole += a[4 + j] * a[4 + j];
                        }
                        if (!tumbling && step == -2.18f) smallest = std::min(smallest, std::sqrt(height / whole));
                    }
                }
    check(ends, "a spinning wheel's picture at either end of the step is the frame's own");
    check(kept, "a spinning wheel between frames is the same wheel, turned part of the way");
    check(sized, "a spinning wheel keeps its size between frames");
    check(smallest < 0.5f, "blended entry by entry, the wheel would have shrunk to under half");
}
}  // namespace

// Nothing moved since the frame before (a paused scene): no pictures between, the frame is shown
// again; one thing moving, or the camera, and they are drawn.
void still_frames() {
    const auto pair_of = [](float x0, float x1, float eye0, float eye1) {
        gx::Frame prev, cur;
        add_view(prev), add_view(cur);
        prev.views[0].m[3] = -eye0, cur.views[0].m[3] = -eye1;
        add_model(prev, 0, 0), add_model(cur, 0, 0);
        add_model(prev, 0, x0), add_model(cur, 0, x1);
        interp::Blender b;
        const bool paired = b.pair(prev, cur);
        return std::pair<bool, bool>(paired, b.counts().still);
    };
    const auto still = pair_of(1, 1, 0, 0);
    check(!still.first && still.second, "still: a frame where nothing moved has no pictures between");
    const auto one = pair_of(1, 1.2f, 0, 0);
    check(one.first && !one.second, "still: one thing moving is blended");
    const auto camera = pair_of(1, 1, 0, 0.5f);
    check(camera.first && !camera.second, "still: the camera moving is blended");
}

// A cut the camera's place doesn't show: the field of view or the depth range jumping in a tick.
void projection_cuts() {
    gx::Frame prev, cur;
    add_view(prev), add_view(cur);
    add_model(prev, 0, 0), add_model(cur, 0, 0.01f);
    interp::Blender b;
    check(b.pair(prev, cur) && b.counts().cuts == 0, "a camera standing still, its projection the same: blended");
    const gx::View still = cur.views[0];
    gx::View zoom = still, boost = still, deeper = still, wider = still;
    zoom.projection[0] *= 1.5f, zoom.projection[2] *= 1.5f;      // a third narrower
    wider.projection[0] /= 1.4f, wider.projection[2] /= 1.4f;    // two fifths wider
    boost.projection[0] *= 1.05f, boost.projection[2] *= 1.05f;  // a boost's few percent
    deeper.projection[5] *= 3.0f;                                // the far plane three times as far
    check(interp::projection_jump(still, zoom) && interp::projection_jump(still, wider), "a zoom cut either way is a cut");
    check(!interp::projection_jump(still, boost), "a camera's own few percent a tick is not");
    check(interp::projection_jump(still, deeper), "another area's far plane is a cut");
    gx::View none = zoom;
    none.has_projection = false;
    check(!interp::projection_jump(still, none), "without a projection nothing is said");
    cur.views[0] = zoom;
    check(!b.pair(prev, cur) && b.counts().cuts == 1, "paired across a zoom cut: the view isn't blended");
    cur.views[0] = boost;
    check(b.pair(prev, cur) && b.counts().cuts == 0, "and across a boost's widening, it is");
}

int main() {
    even_pictures();
    giving_up();
    projection_cuts();
    widened_interpolation();
    portrait_camera();
    combined_loads();
    independent_views();
    texture_materials();
    recorded_shape();
    perspective_overlay();
    changed_texgen();
    skipped_frames();
    blend_maths();
    items_by_order();
    callback_handoff();
    cameras_and_combined();
    far_plane_stretched();
    scaled_view();
    small_viewport_3d();
    camera_count_changes();
    still_frames();
    spinning_wheel();
    std::printf("interp_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
