// GX's position-matrix loader, natively (Mario Kart's mtxtag.cpp): the same
// bytes to the write-gather pipe as the original, and for the recorder who is
// loading and under which camera, so a matrix can be found again in the next
// frame and pictures drawn between the two (interp.hpp).
//
//   GXLoadPosMtxImm(Mtx m, u32 id)   a leaf: stb 0x10; stw (id * 4) | 0x000B0000;
//     then six psq_l/psq_st pairs of m through GQR0 (floats as they are).
//
// What the original leaves in r0, r4, r5 and f0-f5 (and their paired halves)
// is not reproduced: they are volatile, and each call site in the game's
// description must be read to confirm no caller reads them after the call.
// The paired-single copy would quieten a signalling NaN where this copies the
// bits; a matrix holds none.
//
// Where the loader is and which call sites have a camera of their own is the
// game's (game.hpp: Program::gx_load_pos_mtx_imm, matrix_sites), found by
// reading its renderer: for each site, what tells one thing drawn from another
// (a register, or a word it points at; none: the n-th load of the site pairs
// with the n-th, and the jump rule catches any two that swap places) and where
// the camera's view is (for nw4r g3d's draws in the three games, G3DState's
// current camera: game.hpp's g3d_site). Their loads are split into camera and
// model and blended apart (interp.cpp).
//
// Every other load is tagged by its call site, the matrix's own address telling
// one thing from another (an engine keeps each model's matrices in its own
// buffer, at the same place frame after frame; a shared scratch matrix pairs by
// order), under a view of its own (interp::kCombinedView): the camera stays
// inside each matrix, and interp.cpp blends the two as one, with rules for a
// camera that cuts or turns fast made for that (combined loads). So a game's
// shadows, particles and its own drawing keep being blended beside the sites
// that know their camera; with no sites at all (a build not described), every
// load is. Pictures between frames are offered when the game's description has
// the loader (interp::supported()).
//
// The sites are checked against the program's code the first time the loader
// runs (main.dol is in memory by then): the word before each return address
// must call the loader, and a camera table must lie in guest memory. One that
// doesn't is left out, and said in the log: a wrong address in a description
// would otherwise tag nothing, or read a camera from somewhere else.
//
// A site's camera is taken only when it is one: a rotation and a translation
// (rows of unit length at right angles). Anything else (a camera table's entry
// not set yet, a register that holds something else on another path through
// the caller) would be a view of its own that interp.cpp can only cut, leaving
// the site's draws unblended and the frame with a camera too many: such a load
// is tagged by its call site instead.
//
// GXLoadPosMtxIndx (game.hpp's Program::gx_load_pos_mtx_indx, where the plan
// replaces it) is made native the same way: the same five bytes to the pipe
// (command 0x20, then the index, eleven more words than one and the XF
// address), and the site's camera for the decoder through set_indexed_load's
// writer, which puts the tag at the command's place in the stream. Without
// that writer (the decoder not taking tags at indexed loads), the bytes are
// written untagged and the decoder tags the load by where it reads from, as
// before.
#include <atomic>
#include <cmath>
#include <bit>
#include <cstdint>
#include <span>
#include <vector>

#include "game.hpp"
#include "gpu.hpp"
#include "interp.hpp"
#include "qilin/rt/system.hpp"

namespace rp::mtxtag {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

std::atomic<bool> g_installed{false};

// Guest memory a word (or `size` bytes) can be read from: MEM1 or MEM2.
bool in_memory(uint32_t at, uint32_t size = 4) {
    return (at >= 0x80000000u && at <= 0x81800000u - size) || (at >= 0x90000000u && at <= 0x94000000u - size);
}

// A 4x4 with rows as vectors at `at` as GX's three rows of four: transposed.
void view_of_4x4(uint32_t at, float out[12]) {
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 4; ++c) out[4 * r + c] = std::bit_cast<float>(rt::peek32(at + 4 * (4 * c + r)));
}
// GX's 3x4 at `at`, as it is.
void view_of_3x4(uint32_t at, float out[12]) {
    for (unsigned i = 0; i < 12; ++i) out[i] = std::bit_cast<float>(rt::peek32(at + 4 * i));
}
// A camera's view matrix: finite, its three rows of unit length and at right angles.
bool camera_view(const float m[12]) {
    for (unsigned i = 0; i < 12; ++i)
        if (!std::isfinite(m[i])) return false;
    for (unsigned a = 0; a < 3; ++a)
        for (unsigned b = a; b < 3; ++b) {
            const float dot = m[4 * a] * m[4 * b] + m[4 * a + 1] * m[4 * b + 1] + m[4 * a + 2] * m[4 * b + 2];
            if (std::fabs(dot - (a == b ? 1.0f : 0.0f)) > 1e-2f) return false;
        }
    return true;
}

void load_by_site(Cpu& c) {
    load_position_matrix(c, c.r[3], c.r[4] << 2, (c.lr & ~3u) | 2u, interp::kCombinedView, c.r[3]);
}

// The described sites the program's code bears out (sites_checked: once, on the drawing thread,
// the only one that loads matrices).
std::vector<MatrixSite> g_sites;
bool g_sites_checked = false;

// Whether `s` is a call of one of the loaders (`loader`, and `indexed` if not 0) in the program in
// memory, and its camera can be read.
bool site_holds(const MatrixSite& s, uint32_t loader, uint32_t indexed) {
    const uint32_t call = s.lr - 4;
    if (!in_memory(call)) return false;
    const uint32_t word = rt::peek32(call);
    if ((word & 0xFC000003u) != 0x48000001u) return false;  // bl (relative, with the link)
    const uint32_t offset = word & 0x03FFFFFCu;
    const uint32_t target = call + (offset & 0x02000000u ? offset | 0xFC000000u : offset);
    if (target != loader && (!indexed || target != indexed)) return false;
    switch (s.view) {
    case MatrixSite::View::k4x4At: return in_memory(s.view_at, 64);
    case MatrixSite::View::k3x4At: return in_memory(s.view_at, 48);
    case MatrixSite::View::kCallerStack: return true;
    case MatrixSite::View::k3x4Indexed:
        return s.view_count > 0 && s.view_stride >= 48 && in_memory(s.view_index, 2) &&
               in_memory(s.view_at, uint32_t(s.view_stride) * (s.view_count - 1u) + 48u);
    case MatrixSite::View::kRegister: return s.view_reg >= 1 && s.view_reg < 32;
    }
    return false;
}
void check_sites() {
    g_sites_checked = true;
    const Program& p = game().main_program();
    unsigned dropped = 0;
    for (const MatrixSite& s : p.matrix_sites) {
        if (site_holds(s, p.gx_load_pos_mtx_imm, p.gx_load_pos_mtx_indx)) {
            g_sites.push_back(s);
            continue;
        }
        ++dropped;
        rt::log("pictures between frames: the matrix site at %08X (the game's description) isn't a call of GXLoadPosMtxImm at "
                "%08X with a camera in memory: tagged by its call site instead",
                s.lr, p.gx_load_pos_mtx_imm);
    }
    rt::log("pictures between frames: %u of the description's %zu matrix sites with their own camera%s", unsigned(g_sites.size()),
            p.matrix_sites.size(), dropped ? " (the rest by their call sites)" : "");
}

// The described site for this call (its return address, and its caller where the site names
// one), its camera in `view` and its thing in `id`; null where there is none, or its camera can't
// be read or isn't one (the load is then tagged by its call site alone).
const MatrixSite* site_for(const Cpu& c, float view[12], uint32_t& id) {
    if (!g_sites_checked) check_sites();
    for (const MatrixSite& s : g_sites) {
        if (s.lr != c.lr) continue;
        if (s.caller) {
            const uint32_t at = c.r[1] + uint32_t(int32_t(s.caller_at));
            if (!in_memory(at) || rt::peek32(at) != s.caller) continue;
        }
        switch (s.view) {
        case MatrixSite::View::k4x4At: view_of_4x4(s.view_at, view); break;
        case MatrixSite::View::k3x4At: view_of_3x4(s.view_at, view); break;
        case MatrixSite::View::kCallerStack:
            if (!in_memory(c.r[1] + s.view_at, 48)) return nullptr;
            view_of_3x4(c.r[1] + s.view_at, view);
            break;
        case MatrixSite::View::k3x4Indexed: {
            const unsigned camera = rt::peek16(s.view_index);
            if (camera >= s.view_count) return nullptr;  // (no camera of the table current)
            view_of_3x4(s.view_at + uint32_t(s.view_stride) * camera, view);
            break;
        }
        case MatrixSite::View::kRegister: {
            const uint32_t at = c.r[s.view_reg & 31u] + s.view_at;
            if (!in_memory(at, 48)) return nullptr;
            view_of_3x4(at, view);
            break;
        }
        }
        if (!camera_view(view)) return nullptr;
        // The thing's id: a register, or a word it points at (only where it is a pointer: a stale or
        // null one is read as no id, the load pairing by its order, rather than read outside memory).
        id = 0;
        if (s.reg != 0 && s.reg < 32) {
            if (s.field < 0) id = c.r[s.reg];
            else if (const uint32_t at = c.r[s.reg] + uint32_t(int32_t(s.field)); in_memory(at)) id = rt::peek32(at);
        }
        return &s;
    }
    return nullptr;
}

void load_tagged(Cpu& c) {
    float view[12];
    uint32_t id = 0;
    // Who called, bit 1 set: one call site is one kind of thing drawn.
    if (site_for(c, view, id)) return load_position_matrix(c, c.r[3], c.r[4] << 2, (c.lr & ~3u) | 2u, view, id);
    load_by_site(c);  // a site without a camera of its own: the camera stays inside the matrix
}

// GXLoadPosMtxIndx(index, id), natively: its bytes, and what the original leaves in r0, r4-r6.
std::atomic<IndexedLoad> g_indexed_load{nullptr};
void load_indexed(Cpu& c) {
    const uint32_t command = (c.r[3] & 0xFFFFu) << 16 | 11u << 12 | ((c.r[4] << 2) & 0xFFFu);
    float view[12];
    uint32_t id = 0;
    const IndexedLoad tagged = g_indexed_load.load(std::memory_order_acquire);
    if (tagged && site_for(c, view, id)) {
        tagged(c, command, (c.lr & ~3u) | 2u, view, id);
    } else {
        rt::g_pipe_write(c, 0x20, 1);
        rt::g_pipe_write(c, command, 4);
    }
    c.r[0] = 0x20, c.r[4] = 0xCC010000u, c.r[5] = 11, c.r[6] = command;
}

}  // namespace

void set_indexed_load(IndexedLoad writer) { g_indexed_load.store(writer, std::memory_order_release); }

std::span<const rt::Provided> replacements() {
    static rt::Provided loader[2];
    const Program& p = game().main_program();
    if (!p.gx_load_pos_mtx_imm) return {};
    // The plan replaces the loader in every game: without described sites it tags
    // each load by its call site (load_by_site).
    const bool tagged = !p.matrix_sites.empty();
    loader[0] = {p.gx_load_pos_mtx_imm, "GXLoadPosMtxImm", tagged ? load_tagged : load_by_site};
    if (!tagged) rt::log("pictures between frames: matrix loads paired by their call sites (the game's description has none of its own)");
    g_installed.store(true, std::memory_order_relaxed);
    if (!p.gx_load_pos_mtx_indx || !tagged) return std::span(loader, 1);
    loader[1] = {p.gx_load_pos_mtx_indx, "GXLoadPosMtxIndx", load_indexed};
    return loader;
}
bool installed() { return g_installed.load(std::memory_order_relaxed); }

}  // namespace rp::mtxtag
