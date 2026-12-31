// The guest's side of drawing (recorder.hpp).
//
// As the command processor decodes a primitive, its vertices are read here
// (direct or through the CP's arrays, in the vertex attribute table's
// formats), the XF and BP state it draws with is snapshotted, and its
// textures are decoded from guest memory as they are at that command. EFB
// copies are recorded in order with the draws, and the copy to the external
// frame buffer ends a frame, which goes to the renderer.
//
// Formats, scales and the fixed-function rules are the hardware's, as
// Dolphin documents them (VideoCommon: VertexLoader*.cpp, CPMemory.h,
// XFMemory.h, BPMemory.h, RenderState.cpp). Facts only; the code is ours.
// The lights, viewport, scissor, depth range and fog are from YAGCD, libogc and
// Nintendo's patents instead (docs/prior-art.md).
#include "recorder.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "gx.hpp"
#include "hud.hpp"
#include "kept_geometry.hpp"
#include "qilin/rt/fine_condition.hpp"
#include "qilin/rt/system.hpp"
#include "same_bytes.hpp"
#include "texture.hpp"

namespace rp::gx {
namespace rt = qilin::rt;

namespace {

RecorderStats g_stats;
std::unique_ptr<Frame> g_frame = std::make_unique<Frame>();
// How the picture being recorded holds its bits across the EFB's format changes (record_pixel_format):
// 0 RGB8's, 1 RGBA6's; 0xFF until the frame's first change says (each frame starts from what it has).
uint32_t g_held_format = 0xFFu;

// Every shape seen, by its words, and by id for the renderer's threads.
struct ShapeHash {
    size_t operator()(const ShapeWords& w) const {
        uint64_t h = 0x9E3779B97F4A7C15ull;
        for (uint32_t x : w) h = (h ^ x) * 0x100000001B3ull;
        return size_t(h ^ (h >> 29));
    }
};
std::unordered_map<ShapeWords, uint32_t, ShapeHash> g_shape_ids;  // the guest thread's
std::mutex g_shapes_lock;
std::deque<ShapeWords> g_shapes;  // by id
bool g_dirty = true;
uint32_t g_state = 0;
int32_t g_tev_regs[4][4] = {}, g_konst[4][4] = {};
float g_last_normal[3] = {0, 0, 1}, g_last_tangent[3] = {}, g_last_binormal[3] = {};
bool g_has_carried_nbt = false;

void carry_nbt(const float* tangent, const float* binormal) {
    static constexpr float kZero[3]{};
    std::memcpy(g_last_tangent, tangent, sizeof g_last_tangent);
    std::memcpy(g_last_binormal, binormal, sizeof g_last_binormal);
    // Test the representation so signed zero and other float bit patterns remain significant.
    g_has_carried_nbt = std::memcmp(tangent, kZero, sizeof kZero) != 0 ||
                        std::memcmp(binormal, kZero, sizeof kZero) != 0;
}

// ---- vertices

float as_float(uint32_t v) { return std::bit_cast<float>(v); }
// (A load and a byte swap: MSVC doesn't see one in shifts and ors, and these read every vertex.)
uint16_t be16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}
uint32_t be32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}

// Forced inline: one per vertex attribute (MSVC spells it differently).
#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_RECORDER_INLINE __forceinline
#else
#define QILIN_RECORDER_INLINE [[gnu::always_inline]] inline
#endif

unsigned component_size(unsigned fmt) { return fmt <= 1 ? 1 : fmt <= 3 ? 2 : 4; }
QILIN_RECORDER_INLINE float component(const uint8_t* p, unsigned fmt, float scale, bool scale_bytes) {
    switch (fmt) {
        case 0: return scale_bytes ? p[0] * scale : p[0];
        case 1: return scale_bytes ? static_cast<int8_t>(p[0]) * scale : static_cast<int8_t>(p[0]);
        case 2: return be16(p) * scale;
        case 3: return static_cast<int16_t>(be16(p)) * scale;
        default: return as_float(be32(p));
    }
}
QILIN_RECORDER_INLINE float normal_component(const uint8_t* p, unsigned fmt) {
    // Fixed scales: the fraction is the type's. (Times the power of two's inverse: the same float as the
    // division, which MSVC keeps as a division.)
    switch (fmt) {
        case 0: return float(p[0]) * (1.0f / 128.0f);
        case 1: return float(static_cast<int8_t>(p[0])) * (1.0f / 64.0f);
        case 2: return float(be16(p)) * (1.0f / 32768.0f);
        case 3: return float(static_cast<int16_t>(be16(p))) * (1.0f / 16384.0f);
        default: return as_float(be32(p));
    }
}

// RP_DFF: the span of each vertex array the primitive being recorded reads.
uint32_t g_use_lo[16], g_use_hi[16];
void note_array(unsigned array, uint32_t offset, uint32_t bytes) {
    g_use_lo[array] = std::min(g_use_lo[array], offset);
    g_use_hi[array] = std::max(g_use_hi[array], offset + bytes);
}

const uint8_t* array_data(const Registers& r, unsigned array, uint32_t index, uint32_t bytes) {
    const uint32_t base = r.cp[0xA0 + array], stride = r.cp[0xB0 + array];
    if (g_dff_use) [[unlikely]] note_array(array, index * stride, bytes);
    const uint32_t a = (base + index * stride) & 0x1FFFFFFFu;
    if ((a < 0x01800000u && a + bytes <= 0x01800000u) || (a >= 0x10000000u && a + bytes <= 0x14000000u))
        return rt::guest_ptr(0x80000000u | a);
    // (An element outside memory, an index or array base left wild, reads as zeros, said once: the
    // vertex is drawn degenerate rather than the game stopped. An element is 36 bytes at most.)
    static constexpr uint8_t kZeros[64] = {};
    if (bytes > sizeof kZeros)
        rt::fatal(nullptr, "vertex array %u: element %u (%u bytes at %08X) is outside MEM1 and MEM2", array, index, bytes, base + index * stride);
    static std::atomic<bool> said{false};
    if (!said.exchange(true, std::memory_order_relaxed))
        rt::log("vertex array %u: element %u (%u bytes at %08X) is outside MEM1 and MEM2: read as zeros", array, index, bytes, base + index * stride);
    return kZeros;
}

void read_color(const uint8_t* p, unsigned fmt, uint8_t* out) {
    switch (fmt) {
        case 0: {  // RGB565
            const unsigned v = be16(p);
            out[0] = uint8_t((((v >> 11) & 31) << 3) | (((v >> 11) & 31) >> 2));
            out[1] = uint8_t((((v >> 5) & 63) << 2) | (((v >> 5) & 63) >> 4));
            out[2] = uint8_t(((v & 31) << 3) | ((v & 31) >> 2));
            out[3] = 255;
            break;
        }
        case 1: case 2: out[0] = p[0], out[1] = p[1], out[2] = p[2], out[3] = 255; break;  // RGB888, RGB888x
        case 3: {  // RGBA4444
            const unsigned v = be16(p);
            for (int i = 0; i < 4; ++i) out[i] = uint8_t(((v >> (12 - 4 * i)) & 15) * 17);
            break;
        }
        case 4: {  // RGBA6666
            const uint32_t v = (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
            for (int i = 0; i < 4; ++i) {
                const unsigned c = (v >> (18 - 6 * i)) & 63;
                out[i] = uint8_t((c << 2) | (c >> 4));
            }
            break;
        }
        default: out[0] = p[0], out[1] = p[1], out[2] = p[2], out[3] = p[3]; break;  // RGBA8888
    }
}
unsigned color_size(unsigned fmt) { return fmt == 0 || fmt == 3 ? 2 : fmt == 1 || fmt == 4 ? 3 : 4; }

// An indexed array, resolved once per primitive: a lookup is then a compare
// and a multiply-add (array_data checks and translates every element).
struct Array {
    const uint8_t* host = nullptr;
    uint32_t stride = 0, last = 0;  // the highest index whose element lies in memory
    bool any = false;               // false: no element does (array_data reports it)
};

struct Format {
    uint32_t vcd_lo, vcd_hi, a, b, c;
    unsigned pos_fmt, pos_n, nrm_fmt, col_fmt[2], tc_fmt[8], tc_n[8];
    float pos_scale, tc_scale[8];
    bool nbt, nbt3, dequant;
    Array arrays[12];  // 0 position, 1 normal, 2-3 colours, 4-11 texture coordinates
};

// The array's elements of `bytes` each, as far as they stay inside MEM1 or MEM2.
Array resolve_array(const Registers& r, unsigned array, uint32_t bytes) {
    Array a;
    const uint32_t base = r.cp[0xA0 + array] & 0x1FFFFFFFu, stride = r.cp[0xB0 + array];
    const uint32_t end = base < 0x01800000u ? 0x01800000u : (base >= 0x10000000u && base < 0x14000000u) ? 0x14000000u : 0;
    if (end == 0 || base + bytes > end) return a;
    a.host = rt::guest_ptr(0x80000000u | base);
    a.stride = stride;
    a.last = stride == 0 ? 0xFFFFFFFFu : (end - base - bytes) / stride;
    a.any = true;
    return a;
}
void resolve_arrays(const Registers& r, Format& f);
Format format_of(const Registers& r, unsigned vat) {
    Format f{};
    f.vcd_lo = r.cp[0x50];
    f.vcd_hi = r.cp[0x60];
    f.a = r.cp[0x70 + vat];
    f.b = r.cp[0x80 + vat];
    f.c = r.cp[0x90 + vat];
    f.pos_n = (f.a & 1) ? 3 : 2;
    f.pos_fmt = (f.a >> 1) & 7;
    f.pos_scale = 1.0f / float(1u << ((f.a >> 4) & 31));
    f.nbt = (f.a >> 9) & 1;
    f.nrm_fmt = (f.a >> 10) & 7;
    f.col_fmt[0] = (f.a >> 14) & 7;
    f.col_fmt[1] = (f.a >> 18) & 7;
    f.dequant = (f.a >> 30) & 1;
    f.nbt3 = (f.a >> 31) & 1;
    const unsigned n[8] = {(f.a >> 21) & 1, f.b & 1, (f.b >> 9) & 1, (f.b >> 18) & 1, (f.b >> 27) & 1, (f.c >> 5) & 1, (f.c >> 14) & 1, (f.c >> 23) & 1};
    const unsigned fm[8] = {(f.a >> 22) & 7, (f.b >> 1) & 7, (f.b >> 10) & 7, (f.b >> 19) & 7, (f.b >> 28) & 7, (f.c >> 6) & 7, (f.c >> 15) & 7, (f.c >> 24) & 7};
    const unsigned fr[8] = {(f.a >> 25) & 31, (f.b >> 4) & 31, (f.b >> 13) & 31, (f.b >> 22) & 31, f.c & 31, (f.c >> 9) & 31, (f.c >> 18) & 31, (f.c >> 27) & 31};
    for (int i = 0; i < 8; ++i) {
        f.tc_n[i] = n[i] ? 2 : 1;
        f.tc_fmt[i] = fm[i];
        f.tc_scale[i] = 1.0f / float(1u << fr[i]);
    }
    resolve_arrays(r, f);
    return f;
}
// The indexed arrays the format reads, with the bytes an element takes (the others none).
void resolve_arrays(const Registers& r, Format& f) {
    for (Array& a : f.arrays) a = Array{};
    const auto indexed = [](unsigned how) { return how >= 2; };
    if (indexed((f.vcd_lo >> 9) & 3)) f.arrays[0] = resolve_array(r, 0, component_size(f.pos_fmt) * f.pos_n);
    if (indexed((f.vcd_lo >> 11) & 3))
        f.arrays[1] = resolve_array(r, 1, component_size(f.nrm_fmt) * (f.nbt && f.nbt3 ? 9 : f.nbt ? 9 : 3));
    for (unsigned c = 0; c < 2; ++c)
        if (indexed((f.vcd_lo >> (13 + 2 * c)) & 3)) f.arrays[2 + c] = resolve_array(r, 2 + c, color_size(f.col_fmt[c]));
    for (unsigned t = 0; t < 8; ++t)
        if (indexed((f.vcd_hi >> (2 * t)) & 3)) f.arrays[4 + t] = resolve_array(r, 4 + t, component_size(f.tc_fmt[t]) * f.tc_n[t]);
}

// Read one vertex; returns the bytes it took.
size_t read_vertex(const Registers& r, const Format& f, const uint8_t* p, Vertex& v, uint32_t& has) {
    const uint8_t* const start = p;
    std::memset(&v, 0, sizeof v);
    has = 0;
    uint8_t mtx[9];
    const uint32_t ia = r.cp[0x30], ib = r.cp[0x40];
    mtx[0] = uint8_t(ia & 63);
    for (int i = 0; i < 4; ++i) mtx[1 + i] = uint8_t((ia >> (6 + 6 * i)) & 63);
    for (int i = 0; i < 4; ++i) mtx[5 + i] = uint8_t((ib >> (6 * i)) & 63);
    if (f.vcd_lo & 1) {
        mtx[0] = *p++ & 63;
        has |= kHasPosMatrix;
    }
    for (int i = 0; i < 8; ++i)
        if (f.vcd_lo & (2u << i)) {
            mtx[1 + i] = *p++ & 63;
            has |= kHasTexMatrix0 << i;
        }
    // Direct data is here; indexed data is in an array.
    const auto source = [&](unsigned how, unsigned array, uint32_t bytes) -> const uint8_t* {
        if (how == 1) {
            const uint8_t* d = p;
            p += bytes;
            return d;
        }
        uint32_t index;
        if (how == 2) index = *p++;
        else index = be16(p), p += 2;
        const Array& a = f.arrays[array];
        if (a.any && index <= a.last) [[likely]] {
            if (g_dff_use) [[unlikely]] note_array(array, index * a.stride, bytes);
            return a.host + size_t(index) * a.stride;
        }
        return array_data(r, array, index, bytes);  // reports it
    };
    // Position.
    {
        const unsigned how = (f.vcd_lo >> 9) & 3;
        if (how == 0) rt::fatal(nullptr, "a vertex format without a position");
        const unsigned cs = component_size(f.pos_fmt);
        const uint8_t* d = source(how, 0, cs * f.pos_n);
        for (unsigned k = 0; k < f.pos_n; ++k) v.pos[k] = component(d + k * cs, f.pos_fmt, f.pos_scale, f.dequant);
    }
    // Normal, and with NBT the tangent and binormal.
    {
        const unsigned how = (f.vcd_lo >> 11) & 3;
        if (how) {
            const unsigned cs = component_size(f.nrm_fmt);
            float* dst[3] = {v.normal, v.tangent, v.binormal};
            const unsigned vectors = f.nbt ? 3 : 1;
            if (how != 1 && f.nbt && f.nbt3) {  // an index for each vector
                for (unsigned k = 0; k < 3; ++k) {
                    const uint8_t* d = source(how, 1, cs * 9);
                    for (unsigned j = 0; j < 3; ++j) dst[k][j] = normal_component(d + (3 * k + j) * cs, f.nrm_fmt);
                }
            } else {
                const uint8_t* d = source(how, 1, cs * 3 * vectors);
                for (unsigned k = 0; k < vectors; ++k)
                    for (unsigned j = 0; j < 3; ++j) dst[k][j] = normal_component(d + (3 * k + j) * cs, f.nrm_fmt);
            }
            has |= kHasNormal | (f.nbt ? kHasTangent | kHasBinormal : 0);
            std::memcpy(g_last_normal, v.normal, 12);
            if (f.nbt) carry_nbt(v.tangent, v.binormal);
        }
        if (!(has & kHasNormal)) std::memcpy(v.normal, g_last_normal, 12);
        if (!(has & kHasTangent)) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
    }
    // Colours: with only one, both channels get it; with none, white.
    uint8_t col[2][4] = {{255, 255, 255, 255}, {255, 255, 255, 255}};
    for (unsigned c = 0; c < 2; ++c) {
        const unsigned how = (f.vcd_lo >> (13 + 2 * c)) & 3;
        if (!how) continue;
        read_color(source(how, 2 + c, color_size(f.col_fmt[c])), f.col_fmt[c], col[c]);
        has |= kHasColor0 << c;
    }
    if ((has & kHasColor0) && !(has & kHasColor1)) std::memcpy(col[1], col[0], 4);
    if (!(has & kHasColor0) && (has & kHasColor1)) std::memcpy(col[0], col[1], 4);
    std::memcpy(v.color0, col[0], 4);
    std::memcpy(v.color1, col[1], 4);
    // Texture coordinates.
    for (unsigned t = 0; t < 8; ++t) {
        const unsigned how = (f.vcd_hi >> (2 * t)) & 3;
        if (!how) continue;
        const unsigned cs = component_size(f.tc_fmt[t]);
        const uint8_t* d = source(how, 4 + t, cs * f.tc_n[t]);
        for (unsigned k = 0; k < f.tc_n[t]; ++k) v.uv[t][k] = component(d + k * cs, f.tc_fmt[t], f.tc_scale[t], f.dequant);
        has |= kHasUv0 << t;
    }
    v.matrices[0] = mtx[0] | (uint32_t(mtx[1]) << 8) | (uint32_t(mtx[2]) << 16) | (uint32_t(mtx[3]) << 24);
    v.matrices[1] = mtx[4] | (uint32_t(mtx[5]) << 8) | (uint32_t(mtx[6]) << 16) | (uint32_t(mtx[7]) << 24);
    v.matrices[2] = mtx[8];
    return size_t(p - start);
}

// A vertex format compiled to steps, once per primitive: a vertex then runs
// only the attributes its format has, with formats, sizes and the default
// matrix indices worked out (read_vertex's rules; it remains for the one
// layout this doesn't take, NBT with an index per vector).
struct Step {
    enum Kind : uint8_t { kPosMtx, kTexMtx, kPos, kNormal, kColor, kUv } kind;
    uint8_t how, fmt, n, slot, cs;  // n: components (or normal vectors); slot: matrix, colour or UV number
    float scale;
    unsigned offset = 0;
};
struct Fused;
struct Plan {
    Step steps[24];
    unsigned count = 0;
    uint8_t mtx[9];
    unsigned vertex_size = 0;
    uint32_t has = 0;  // what the attributes give
    bool usable = true;
    // A decoder specialised to this layout where it is one of the game's common ones (decode_fused); else null.
    size_t (*fused_small)(const Registers&, const Format&, const Plan&, const uint8_t*, uint32_t, SmallVertex*) = nullptr;
    size_t (*fused_full)(const Registers&, const Format&, const Plan&, const uint8_t*, uint32_t, Vertex*) = nullptr;
    const Fused* layout = nullptr;  // its entry in kFused (both its decoders: with and without index checks)
    // The layout as the GPU's decode pass (decode.comp) takes it, whether or not kFused has a decoder
    // for it: its steps (Op, below), how many (0: not one the pass can take), and its number among the
    // layouts seen so far (display lists' kept index ranges are told apart by it).
    uint16_t gpu_ops[8] = {};
    uint8_t gpu_n = 0;
    uint16_t gpu_layout = 0;
};
void choose_fused(Plan& pl, const Format& f);
void pick_fused(Plan& pl, const Format& f);
void set_plan_matrices(Plan& pl, uint32_t ia, uint32_t ib);
Plan plan_of(const Registers& r, const Format& f) {
    Plan pl{};
    set_plan_matrices(pl, r.cp[0x30], r.cp[0x40]);
    const auto add = [&](Step st) {
        st.offset = pl.vertex_size;
        if (st.how == 0 || st.how == 2) pl.vertex_size += 1;
        else if (st.how == 3) pl.vertex_size += 2;
        else if (st.kind == Step::kColor) pl.vertex_size += st.cs;
        else if (st.kind == Step::kNormal) pl.vertex_size += st.cs * 3u * st.n;
        else pl.vertex_size += st.cs * st.n;
        pl.steps[pl.count++] = st;
    };
    if (f.vcd_lo & 1) add({Step::kPosMtx, 0, 0, 0, 0, 0, 0}), pl.has |= kHasPosMatrix;
    for (uint8_t i = 0; i < 8; ++i)
        if (f.vcd_lo & (2u << i)) add({Step::kTexMtx, 0, 0, 0, i, 0, 0}), pl.has |= kHasTexMatrix0 << i;
    const unsigned pos_how = (f.vcd_lo >> 9) & 3;
    if (pos_how == 0) {  // (nothing to place: record_primitive passes such a primitive over)
        pl.usable = false;
        return pl;
    }
    add({Step::kPos, uint8_t(pos_how), uint8_t(f.pos_fmt), uint8_t(f.pos_n), 0, uint8_t(component_size(f.pos_fmt)), f.pos_scale});
    if (const unsigned how = (f.vcd_lo >> 11) & 3) {
        if (how != 1 && f.nbt && f.nbt3) pl.usable = false;
        add({Step::kNormal, uint8_t(how), uint8_t(f.nrm_fmt), uint8_t(f.nbt ? 3 : 1), 0, uint8_t(component_size(f.nrm_fmt)), 0});
        pl.has |= kHasNormal | (f.nbt ? kHasTangent | kHasBinormal : 0);
    }
    for (uint8_t c = 0; c < 2; ++c)
        if (const unsigned how = (f.vcd_lo >> (13 + 2 * c)) & 3) {
            add({Step::kColor, uint8_t(how), uint8_t(f.col_fmt[c]), 0, c, uint8_t(color_size(f.col_fmt[c])), 0});
            pl.has |= kHasColor0 << c;
        }
    for (uint8_t t = 0; t < 8; ++t)
        if (const unsigned how = (f.vcd_hi >> (2 * t)) & 3) {
            add({Step::kUv, uint8_t(how), uint8_t(f.tc_fmt[t]), uint8_t(f.tc_n[t]), t, uint8_t(component_size(f.tc_fmt[t])), f.tc_scale[t]});
            pl.has |= kHasUv0 << t;
        }
    choose_fused(pl, f);
    return pl;
}

struct VertexDecoder {
    Format format{};
    Plan plan{};
    uint32_t bases[12]{}, strides[12]{};
    uint32_t matrix_a = 0, matrix_b = 0;
    bool ready = false;
    uint32_t built = 0;  // counts its rebuilds (what a run on the GPU took from it: record_gpu_run)
};

VertexDecoder g_decoders[8];
// Plans built before, by their format's registers (the arrays and matrix indices aside, worked out
// again at each use): a frame takes a few formats in turn across the eight decoders, and a captured
// Wii Sports frame built plans whole 70-140 times. (The recorder's thread only, as the decoders are.)
struct PlanCache {
    Format format{};
    Plan plan{};
    bool used = false;
};
PlanCache& plan_cache_for(uint32_t vcd_lo, uint32_t vcd_hi, uint32_t a, uint32_t b, uint32_t c) {
    static PlanCache kept[64];
    uint32_t h = vcd_lo * 0x9E3779B1u;
    h = (h ^ vcd_hi) * 0x85EBCA77u;
    h = (h ^ a) * 0xC2B2AE3Du;
    h = (h ^ b) * 0x27D4EB2Fu;
    h = (h ^ c) * 0x165667B1u;
    return kept[(h >> 26) & 63u];
}
// The default matrix indices (CP 0x30 and 0x40) of a plan.
void set_plan_matrices(Plan& pl, uint32_t ia, uint32_t ib) {
    pl.mtx[0] = uint8_t(ia & 63);
    for (int i = 0; i < 4; ++i) pl.mtx[1 + i] = uint8_t((ia >> (6 + 6 * i)) & 63);
    for (int i = 0; i < 4; ++i) pl.mtx[5 + i] = uint8_t((ib >> (6 * i)) & 63);
}
// The decoder the command decoder's last primitive took (record_primitive with cp_unchanged), or null.
const VertexDecoder* g_last_decoder = nullptr;
const VertexDecoder& vertex_decoder(const Registers& r, unsigned vat) {
    // Repeated primitives can reuse the attribute plan and array bounds. The
    // vertex data itself is still read from guest memory at each draw.
    VertexDecoder (&decoders)[8] = g_decoders;
    VertexDecoder& decoder = decoders[vat];
    const Format& format = decoder.format;
    const uint32_t* cp = r.cp;
    if (decoder.ready && format.vcd_lo == cp[0x50] && format.vcd_hi == cp[0x60] &&
        format.a == cp[0x70 + vat] && format.b == cp[0x80 + vat] && format.c == cp[0x90 + vat] &&
        decoder.matrix_a == cp[0x30] && decoder.matrix_b == cp[0x40] &&
        std::memcmp(decoder.bases, cp + 0xA0, sizeof decoder.bases) == 0 &&
        std::memcmp(decoder.strides, cp + 0xB0, sizeof decoder.strides) == 0)
        return decoder;

    // Only the arrays' bases or strides changed (a model's own arrays in the same format, the common
    // case): the plan holds, the arrays and the choice of decoder are worked out again. (Building the
    // format and plan whole was 1-3% of recording a frame.)
    const bool same_format = decoder.ready && format.vcd_lo == cp[0x50] && format.vcd_hi == cp[0x60] &&
                             format.a == cp[0x70 + vat] && format.b == cp[0x80 + vat] && format.c == cp[0x90 + vat];
    if (same_format && decoder.matrix_a == cp[0x30] && decoder.matrix_b == cp[0x40]) {
        resolve_arrays(r, decoder.format);
        pick_fused(decoder.plan, decoder.format);
    } else if (same_format) {
        // Only the default matrix indices changed (a model drawn with another matrix, no index in its
        // vertices): they are all of the plan that does.
        set_plan_matrices(decoder.plan, cp[0x30], cp[0x40]);
        if (std::memcmp(decoder.bases, cp + 0xA0, sizeof decoder.bases) != 0 ||
            std::memcmp(decoder.strides, cp + 0xB0, sizeof decoder.strides) != 0)
            resolve_arrays(r, decoder.format), pick_fused(decoder.plan, decoder.format);
    } else {
        // Another format: its plan from the ones built before where it was one of them (formats
        // are taken in turn, and building one whole is a few hundred cycles), else built.
        PlanCache& kept = plan_cache_for(cp[0x50], cp[0x60], cp[0x70 + vat], cp[0x80 + vat], cp[0x90 + vat]);
        if (kept.used && kept.format.vcd_lo == cp[0x50] && kept.format.vcd_hi == cp[0x60] && kept.format.a == cp[0x70 + vat] &&
            kept.format.b == cp[0x80 + vat] && kept.format.c == cp[0x90 + vat]) {
            decoder.format = kept.format;
            resolve_arrays(r, decoder.format);
            decoder.plan = kept.plan;
            set_plan_matrices(decoder.plan, cp[0x30], cp[0x40]);
            pick_fused(decoder.plan, decoder.format);
        } else {
            decoder.format = format_of(r, vat);
            decoder.plan = plan_of(r, decoder.format);
            kept.format = decoder.format, kept.plan = decoder.plan, kept.used = true;
        }
    }
    std::memcpy(decoder.bases, cp + 0xA0, sizeof decoder.bases);
    std::memcpy(decoder.strides, cp + 0xB0, sizeof decoder.strides);
    decoder.matrix_a = cp[0x30];
    decoder.matrix_b = cp[0x40];
    decoder.ready = true;
    ++decoder.built;
    return decoder;
}

// One vertex by its plan, straight into the frame's layout (Vertex, or
// SmallVertex when the format has no tangents and at most four texture
// coordinates); returns the bytes it took.
template <class V>
size_t decode_vertex(const Registers& r, const Format& f, const Plan& pl, const uint8_t* p, V& v) {
    constexpr bool kFull = std::is_same_v<V, Vertex>;
    const uint8_t* const start = p;
    uint8_t mtx[9];
    std::memcpy(mtx, pl.mtx, 9);
    std::memset(v.uv, 0, sizeof v.uv);
    v.pos[2] = 0;
    uint8_t col[2][4] = {{255, 255, 255, 255}, {255, 255, 255, 255}};
    const auto fetch = [&](unsigned how, unsigned array, uint32_t bytes) -> const uint8_t* {
        if (how == 1) {
            const uint8_t* d = p;
            p += bytes;
            return d;
        }
        uint32_t index;
        if (how == 2) index = *p++;
        else index = be16(p), p += 2;
        const Array& a = f.arrays[array];
        if (a.any && index <= a.last) [[likely]] {
            if (g_dff_use) [[unlikely]] note_array(array, index * a.stride, bytes);
            return a.host + size_t(index) * a.stride;
        }
        return array_data(r, array, index, bytes);  // reports it
    };
    bool normal = false;
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        switch (st.kind) {
            case Step::kPosMtx: mtx[0] = *p++ & 63; break;
            case Step::kTexMtx: mtx[1 + st.slot] = *p++ & 63; break;
            case Step::kPos: {
                const uint8_t* d = fetch(st.how, 0, st.cs * st.n);
                if (st.fmt == 4) {  // float, the common case
                    for (unsigned k = 0; k < st.n; ++k) v.pos[k] = as_float(be32(d + 4 * k));
                } else {
                    for (unsigned k = 0; k < st.n; ++k) v.pos[k] = component(d + k * st.cs, st.fmt, st.scale, f.dequant);
                }
                break;
            }
            case Step::kNormal: {
                const uint8_t* d = fetch(st.how, 1, st.cs * 3 * st.n);
                float nbt[3][3];
                if (st.fmt == 4) {  // float
                    for (unsigned k = 0; k < st.n; ++k)
                        for (unsigned j = 0; j < 3; ++j) nbt[k][j] = as_float(be32(d + 4 * (3 * k + j)));
                } else {
                    for (unsigned k = 0; k < st.n; ++k)
                        for (unsigned j = 0; j < 3; ++j) nbt[k][j] = normal_component(d + (3 * k + j) * st.cs, st.fmt);
                }
                std::memcpy(v.normal, nbt[0], 12);
                normal = true;
                std::memcpy(g_last_normal, nbt[0], 12);
                if (st.n == 3) {
                    carry_nbt(nbt[1], nbt[2]);
                    if constexpr (kFull) std::memcpy(v.tangent, nbt[1], 12), std::memcpy(v.binormal, nbt[2], 12);
                }
                break;
            }
            case Step::kColor: read_color(fetch(st.how, 2 + st.slot, st.cs), st.fmt, col[st.slot]); break;
            case Step::kUv: {
                const uint8_t* d = fetch(st.how, 4 + st.slot, st.cs * st.n);
                if constexpr (!kFull) {
                    if (st.slot >= kSmallUvs) [[unlikely]]
                        rt::fatal(nullptr, "texture coordinate %u in the compact vertex layout", unsigned(st.slot));
                }
                if (st.fmt == 4) {  // float
                    for (unsigned k = 0; k < st.n; ++k) v.uv[st.slot][k] = as_float(be32(d + 4 * k));
                } else {
                    for (unsigned k = 0; k < st.n; ++k) v.uv[st.slot][k] = component(d + k * st.cs, st.fmt, st.scale, f.dequant);
                }
                break;
            }
        }
    }
    if (!normal) std::memcpy(v.normal, g_last_normal, 12);
    if constexpr (kFull)
        if (!(pl.has & kHasTangent)) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
    if ((pl.has & kHasColor0) && !(pl.has & kHasColor1)) std::memcpy(col[1], col[0], 4);
    if (!(pl.has & kHasColor0) && (pl.has & kHasColor1)) std::memcpy(col[0], col[1], 4);
    std::memcpy(v.color0, col[0], 4);
    std::memcpy(v.color1, col[1], 4);
    v.matrices[0] = mtx[0] | (uint32_t(mtx[1]) << 8) | (uint32_t(mtx[2]) << 16) | (uint32_t(mtx[3]) << 24);
    v.matrices[1] = mtx[4] | (uint32_t(mtx[5]) << 8) | (uint32_t(mtx[6]) << 16) | (uint32_t(mtx[7]) << 24);
    v.matrices[2] = mtx[8];
    return size_t(p - start);
}

// Each of `count` vertices' element of an attribute (`size` bytes a vertex,
// the attribute at `off`): inline (How 1) or by an 8- or 16-bit index (2, 3)
// into array `a`, given to body(i, element). The way of fetching is a template
// argument so each loop has none of the others' branches.
template <unsigned How, class Body>
void each_at(const Registers& r, const Array& a, unsigned array, uint32_t bytes, const uint8_t* data, unsigned size, unsigned off,
             uint32_t count, Body& body) {
    const bool dff = g_dff_use;
    const uint8_t* const host = a.host;
    const uint32_t stride = a.stride, last = a.any ? a.last : 0;
    if constexpr (How == 2 || How == 3) {
        constexpr uint32_t max_index = How == 2 ? 255 : 65535;
        // Every encoded index fits in this array. Keep the checked path for
        // narrow arrays and captures, which also record the memory ranges.
        if (!dff && a.any && last >= max_index) {
            for (uint32_t i = 0; i < count; ++i) {
                const uint8_t* p = data + size_t(i) * size + off;
                const uint32_t index = How == 2 ? p[0] : be16(p);
                body(i, host + size_t(index) * stride);
            }
            return;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = data + size_t(i) * size + off;
        if constexpr (How == 1) {
            body(i, p);
        } else {
            const uint32_t index = How == 2 ? p[0] : be16(p);
            if (a.any && index <= last) [[likely]] {
                if (dff) [[unlikely]] note_array(array, index * stride, bytes);
                body(i, host + size_t(index) * stride);
            } else {
                body(i, array_data(r, array, index, bytes));  // reports it
            }
        }
    }
}
template <class Body>
void each_element(unsigned how, const Registers& r, const Array& a, unsigned array, uint32_t bytes, const uint8_t* data, unsigned size,
                  unsigned off, uint32_t count, Body& body) {
    switch (how) {
        case 1: each_at<1>(r, a, array, bytes, data, size, off, count, body); break;
        case 2: each_at<2>(r, a, array, bytes, data, size, off, count, body); break;
        default: each_at<3>(r, a, array, bytes, data, size, off, count, body); break;
    }
}

// A primitive's vertices by its plan, an attribute at a time across all of
// them (decode_vertex's results, the same bytes): each inner loop has one
// format and one way of fetching, rather than a switch per attribute per
// vertex. Every vertex of a primitive has the same size, so each attribute
// sits at the same offset in each. Returns the bytes the vertices took.
template <class V>
size_t decode_columns(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    constexpr bool kFull = std::is_same_v<V, Vertex>;
    const unsigned size = pl.vertex_size;
    // The defaults for what the format doesn't give.
    uint32_t m0 = 0, m1 = 0;
    for (int k = 0; k < 4; ++k) m0 |= uint32_t(pl.mtx[k]) << (8 * k), m1 |= uint32_t(pl.mtx[4 + k]) << (8 * k);
    for (uint32_t i = 0; i < count; ++i) {
        V& v = out[i];
        std::memset(v.uv, 0, sizeof v.uv);
        v.pos[0] = v.pos[1] = v.pos[2] = 0;  // (every byte of a vertex is written: the frame's vectors don't zero them)
        std::memcpy(v.normal, g_last_normal, 12);
        if constexpr (kFull) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
        std::memset(v.color0, 255, 4), std::memset(v.color1, 255, 4);
        v.matrices[0] = m0, v.matrices[1] = m1, v.matrices[2] = pl.mtx[8];
    }
    for (unsigned s = 0; s < pl.count; ++s) {
        const Step& st = pl.steps[s];
        const unsigned off = st.offset;
        // Each vertex's element of the step's array, inline or by index, given to `body`.
        const auto each = [&](unsigned array, uint32_t bytes, auto&& body) {
            each_element(st.how, r, f.arrays[array], array, bytes, data, size, off, count, body);
        };
        switch (st.kind) {
            case Step::kPosMtx:
                for (uint32_t i = 0; i < count; ++i)
                    out[i].matrices[0] = (out[i].matrices[0] & ~0xFFu) | (data[size_t(i) * size + off] & 63u);
                break;
            case Step::kTexMtx: {
                const unsigned slot = 1u + st.slot, word = slot / 4, shift = 8 * (slot % 4);
                for (uint32_t i = 0; i < count; ++i)
                    out[i].matrices[word] = (out[i].matrices[word] & ~(0xFFu << shift)) | ((data[size_t(i) * size + off] & 63u) << shift);
                break;
            }
            case Step::kPos: {
                const uint32_t bytes = st.cs * st.n;
                if (st.fmt == 4 && st.n == 3) {
                    each(0, bytes, [&](uint32_t i, const uint8_t* d) {
                        out[i].pos[0] = as_float(be32(d)), out[i].pos[1] = as_float(be32(d + 4)), out[i].pos[2] = as_float(be32(d + 8));
                    });
                } else {
                    each(0, bytes, [&](uint32_t i, const uint8_t* d) {
                        for (unsigned k = 0; k < st.n; ++k) out[i].pos[k] = component(d + k * st.cs, st.fmt, st.scale, f.dequant);
                    });
                }
                break;
            }
            case Step::kNormal: {
                const uint32_t bytes = st.cs * 3u * st.n;
                if (st.n == 1) {
                    if (count >= 4 && st.fmt == 3) {
                        each(1, bytes, [&](uint32_t i, const uint8_t* d) {
                            for (unsigned j = 0; j < 3; ++j)
                                out[i].normal[j] = float(static_cast<int16_t>(be16(d + j * 2))) * (1.0f / 16384.0f);
                        });
                    } else if (st.fmt == 4) {
                        each(1, bytes, [&](uint32_t i, const uint8_t* d) {
                            for (unsigned j = 0; j < 3; ++j) out[i].normal[j] = as_float(be32(d + 4 * j));
                        });
                    } else {
                        each(1, bytes, [&](uint32_t i, const uint8_t* d) {
                            for (unsigned j = 0; j < 3; ++j) out[i].normal[j] = normal_component(d + j * st.cs, st.fmt);
                        });
                    }
                } else {  // normal, tangent, binormal
                    each(1, bytes, [&](uint32_t i, const uint8_t* d) {
                        float nbt[3][3];
                        for (unsigned k = 0; k < 3; ++k)
                            for (unsigned j = 0; j < 3; ++j) nbt[k][j] = normal_component(d + (3 * k + j) * st.cs, st.fmt);
                        std::memcpy(out[i].normal, nbt[0], 12);
                        if constexpr (kFull) std::memcpy(out[i].tangent, nbt[1], 12), std::memcpy(out[i].binormal, nbt[2], 12);
                        if (i + 1 == count) carry_nbt(nbt[1], nbt[2]);
                    });
                }
                std::memcpy(g_last_normal, out[count - 1].normal, 12);
                break;
            }
            case Step::kColor:
                each(2u + st.slot, st.cs, [&](uint32_t i, const uint8_t* d) { read_color(d, st.fmt, st.slot ? out[i].color1 : out[i].color0); });
                break;
            case Step::kUv: {
                if constexpr (!kFull) {
                    if (st.slot >= kSmallUvs) [[unlikely]]
                        rt::fatal(nullptr, "texture coordinate %u in the compact vertex layout", unsigned(st.slot));
                }
                const uint32_t bytes = st.cs * st.n;
                const unsigned a = 4u + st.slot, slot = st.slot;
                const float scale = st.scale;
                if (st.fmt == 4 && st.n == 2) {
                    each(a, bytes, [&](uint32_t i, const uint8_t* d) {
                        out[i].uv[slot][0] = as_float(be32(d)), out[i].uv[slot][1] = as_float(be32(d + 4));
                    });
                } else if (st.fmt == 3 && st.n == 2) {  // signed 16-bit pairs: the game's models
                    each(a, bytes, [&](uint32_t i, const uint8_t* d) {
                        out[i].uv[slot][0] = float(int16_t(be16(d))) * scale;
                        out[i].uv[slot][1] = float(int16_t(be16(d + 2))) * scale;
                    });
                } else {
                    each(a, bytes, [&](uint32_t i, const uint8_t* d) {
                        for (unsigned k = 0; k < st.n; ++k) out[i].uv[slot][k] = component(d + k * st.cs, st.fmt, scale, f.dequant);
                    });
                }
                break;
            }
        }
    }
    // One colour given: both are it (decode_vertex's rule).
    const bool c0 = pl.has & kHasColor0, c1 = pl.has & kHasColor1;
    if (c0 && !c1) {
        for (uint32_t i = 0; i < count; ++i) std::memcpy(out[i].color1, out[i].color0, 4);
    } else if (c1 && !c0) {
        for (uint32_t i = 0; i < count; ++i) std::memcpy(out[i].color0, out[i].color1, 4);
    }
    return size_t(size) * count;
}

// Most vertices come in a handful of layouts, every attribute by an index
// (Punch-Out!!'s fighters: position, normal and three texture coordinates by
// 16-bit indices, in primitives of hundreds of vertices; Wii Play's: by 8-bit
// indices; Wii Sports' Miis and courts: 16-bit positions and normals, often a
// 16-bit index for the position and 8-bit ones for the rest). For those, a
// decoder compiled for the layout: one pass a vertex, each attribute at a
// constant offset with a constant format and index size, and every byte of the
// vertex written once (decode_columns' results, the same bytes). As Mario
// Kart's (docs/graphics.md there).
enum Code : uint8_t {
    kCPosMtx, kCTexMtx,  // a matrix index in the vertex (a byte)
    kCPosF3, kCPosS16,   // three floats; three signed 16-bit, by the format's scale
    kCNrmF, kCNrmS8, kCNrmS16,
    kCColRGBA8,          // colour 0, the only one
    kCUvF, kCUvS16, kCUvU16, kCUvU8,  // a pair (component's rules: 8-bit ones scaled only when the format says)
};
// An attribute's element: its bytes, in its array or in the vertex.
constexpr unsigned element_bytes(Code c) {
    switch (c) {
        case kCPosF3: case kCNrmF: return 12;
        case kCPosS16: case kCNrmS16: return 6;
        case kCNrmS8: return 3;
        case kCColRGBA8: case kCUvS16: case kCUvU16: return 4;
        case kCUvF: return 8;
        case kCUvU8: return 2;
        default: return 0;
    }
}
// A step of a layout: its code, the bytes of its index (1 or 2; 0: the element itself is in the vertex,
// direct data, which only the GPU's pass takes; a matrix index is its own byte) and, for a texture
// coordinate or texture matrix, its number.
using Op = uint16_t;
constexpr Op op(Code c, unsigned index, unsigned slot = 0) { return Op(c | index << 8 | slot << 12); }
constexpr Code op_code(Op o) { return Code(o & 255); }
constexpr unsigned op_index(Op o) { return (o >> 8) & 15; }
constexpr unsigned op_slot(Op o) { return o >> 12; }
constexpr unsigned op_bytes(Op o) { return op_code(o) <= kCTexMtx ? 1 : op_index(o) ? op_index(o) : element_bytes(op_code(o)); }
template <Op... O>
constexpr std::array<unsigned, sizeof...(O)> op_offsets() {
    std::array<unsigned, sizeof...(O)> at{};
    unsigned o = 0, i = 0;
    ((at[i++] = o, o += op_bytes(O)), ...);
    return at;
}
// kWide: every array the layout reads holds as many elements as its index can number (each_at's
// rule), so no index needs checking.
template <bool kWide>
struct FusedIn {
    const Registers& r;
    const Format& f;
    // The element an index in the vertex points at (array_data reports one outside memory).
    template <unsigned Index>
    QILIN_RECORDER_INLINE const uint8_t* element(unsigned array, uint32_t bytes, const uint8_t* p) const {
        const Array& a = f.arrays[array];
        const uint32_t index = Index == 1 ? p[0] : be16(p);
        if constexpr (kWide) return a.host + size_t(index) * a.stride;
        if (a.any && index <= a.last) [[likely]] return a.host + size_t(index) * a.stride;
        return array_data(r, array, index, bytes);
    }
};
// (`in` is unused by a matrix index's step: maybe_unused, as GCC may count a use only in a discarded branch as none.)
template <Op O, unsigned At, class In, class V>
QILIN_RECORDER_INLINE void fused_step([[maybe_unused]] const In& in, const uint8_t* p, V& v) {
    constexpr Code C = op_code(O);
    constexpr unsigned Index = op_index(O), slot = op_slot(O);
    if constexpr (C == kCPosMtx) {
        v.matrices[0] = (v.matrices[0] & ~0xFFu) | (p[At] & 63u);
    } else if constexpr (C == kCTexMtx) {
        constexpr unsigned m = 1 + slot, word = m / 4, shift = 8 * (m % 4);
        v.matrices[word] = (v.matrices[word] & ~(0xFFu << shift)) | ((p[At] & 63u) << shift);
    } else if constexpr (C == kCPosF3) {
        const uint8_t* d = in.template element<Index>(0, 12, p + At);
        v.pos[0] = as_float(be32(d)), v.pos[1] = as_float(be32(d + 4)), v.pos[2] = as_float(be32(d + 8));
    } else if constexpr (C == kCPosS16) {
        const uint8_t* d = in.template element<Index>(0, 6, p + At);
        const float scale = in.f.pos_scale;
        for (unsigned j = 0; j < 3; ++j) v.pos[j] = float(static_cast<int16_t>(be16(d + 2 * j))) * scale;
    } else if constexpr (C == kCNrmF) {
        const uint8_t* d = in.template element<Index>(1, 12, p + At);
        for (unsigned j = 0; j < 3; ++j) v.normal[j] = as_float(be32(d + 4 * j));
    } else if constexpr (C == kCNrmS8) {
        const uint8_t* d = in.template element<Index>(1, 3, p + At);
        for (unsigned j = 0; j < 3; ++j) v.normal[j] = float(static_cast<int8_t>(d[j])) * (1.0f / 64.0f);
    } else if constexpr (C == kCNrmS16) {
        const uint8_t* d = in.template element<Index>(1, 6, p + At);
        for (unsigned j = 0; j < 3; ++j) v.normal[j] = float(static_cast<int16_t>(be16(d + 2 * j))) * (1.0f / 16384.0f);
    } else if constexpr (C == kCColRGBA8) {  // the only colour: both channels are it
        const uint8_t* d = in.template element<Index>(2, 4, p + At);
        std::memcpy(v.color0, d, 4), std::memcpy(v.color1, d, 4);
    } else if constexpr (C == kCUvF) {
        const uint8_t* d = in.template element<Index>(4 + slot, 8, p + At);
        v.uv[slot][0] = as_float(be32(d)), v.uv[slot][1] = as_float(be32(d + 4));
    } else if constexpr (C == kCUvS16) {
        const uint8_t* d = in.template element<Index>(4 + slot, 4, p + At);
        const float scale = in.f.tc_scale[slot];
        v.uv[slot][0] = float(int16_t(be16(d))) * scale;
        v.uv[slot][1] = float(int16_t(be16(d + 2))) * scale;
    } else if constexpr (C == kCUvU16) {
        const uint8_t* d = in.template element<Index>(4 + slot, 4, p + At);
        const float scale = in.f.tc_scale[slot];
        v.uv[slot][0] = float(be16(d)) * scale;
        v.uv[slot][1] = float(be16(d + 2)) * scale;
    } else {
        static_assert(C == kCUvU8);
        const uint8_t* d = in.template element<Index>(4 + slot, 2, p + At);
        const float scale = in.f.dequant ? in.f.tc_scale[slot] : 1.0f;  // (times 1: the same float)
        v.uv[slot][0] = float(d[0]) * scale;
        v.uv[slot][1] = float(d[1]) * scale;
    }
}
// A vertex's steps, forced inline (as a lambda over the index sequence, MSVC called it for every vertex).
template <class V, class In, Op... O, size_t... I>
QILIN_RECORDER_INLINE void fused_vertex(const In& in, const uint8_t* p, V& v, std::index_sequence<I...>) {
    static constexpr auto kAt = op_offsets<O...>();
    (fused_step<O, kAt[I]>(in, p, v), ...);
}
template <class V, bool kWide, Op... O>
size_t decode_fused(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    constexpr bool kFull = std::is_same_v<V, Vertex>;
    constexpr unsigned kSize = (op_bytes(O) + ...);
    constexpr bool kNormal = ((op_code(O) == kCNrmF || op_code(O) == kCNrmS8 || op_code(O) == kCNrmS16) || ...);
    constexpr bool kColor = ((op_code(O) == kCColRGBA8) || ...);
    uint32_t m0 = 0, m1 = 0;
    for (int k = 0; k < 4; ++k) m0 |= uint32_t(pl.mtx[k]) << (8 * k), m1 |= uint32_t(pl.mtx[4 + k]) << (8 * k);
    const uint32_t m2 = pl.mtx[8];
    const FusedIn<kWide> in{r, f};
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* const p = data + size_t(i) * kSize;
        V& v = out[i];
        if constexpr (!kNormal) std::memcpy(v.normal, g_last_normal, 12);
        if constexpr (kFull) std::memcpy(v.tangent, g_last_tangent, 12), std::memcpy(v.binormal, g_last_binormal, 12);
        if constexpr (!kColor) std::memset(v.color0, 255, 4), std::memset(v.color1, 255, 4);
        std::memset(v.uv, 0, sizeof v.uv);
        v.matrices[0] = m0, v.matrices[1] = m1, v.matrices[2] = m2;
        fused_vertex<V, FusedIn<kWide>, O...>(in, p, v, std::make_index_sequence<sizeof...(O)>{});
    }
    if constexpr (kNormal) std::memcpy(g_last_normal, out[count - 1].normal, 12);
    return size_t(kSize) * count;
}
struct Fused {
    Op ops[8];
    unsigned n;
    decltype(Plan::fused_small) small, small_wide;
    decltype(Plan::fused_full) full, full_wide;
};
template <Op... O>
constexpr Fused fused() {
    static_assert(sizeof...(O) <= 8);
    return {{O...}, sizeof...(O), &decode_fused<SmallVertex, false, O...>, &decode_fused<SmallVertex, true, O...>,
            &decode_fused<Vertex, false, O...>, &decode_fused<Vertex, true, O...>};
}
// The layouts, as counted in captured frames: Punch-Out!!'s fight (the first two are 98% of its vertices),
// Wii Play's Shooting Range (the 8-bit ones: 91%), and Wii Sports' Tennis, Golf and Bowling with
// their menus (the rest: 90% of their vertices; without them nearly all took decode_columns, and
// Bowling's recording, 9 ms a frame, was most of it).
constexpr Fused kFused[] = {
    fused<op(kCPosF3, 2), op(kCNrmF, 2), op(kCUvS16, 2, 0), op(kCUvS16, 2, 1), op(kCUvS16, 2, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmS8, 2), op(kCUvS16, 2, 0), op(kCUvS16, 2, 1), op(kCUvS16, 2, 2)>(),
    fused<op(kCPosMtx, 0), op(kCPosF3, 2), op(kCNrmF, 2), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 2), op(kCColRGBA8, 2), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 2), op(kCColRGBA8, 2), op(kCUvF, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 2), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 2)>(),
    fused<op(kCPosF3, 2), op(kCUvS16, 2)>(),
    fused<op(kCPosMtx, 0), op(kCPosF3, 1), op(kCNrmF, 1), op(kCUvF, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmF, 1), op(kCUvF, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvF, 1)>(),
    // Wii Sports, the most vertices first.
    fused<op(kCPosF3, 2), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvU16, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS16, 2), op(kCUvU8, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS16, 2), op(kCUvU16, 2)>(),
    fused<op(kCPosS16, 1), op(kCNrmS16, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosS16, 1), op(kCNrmS16, 1)>(),
    fused<op(kCPosMtx, 0), op(kCTexMtx, 0, 1), op(kCTexMtx, 0, 2), op(kCPosS16, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosS16, 1), op(kCNrmS16, 1), op(kCUvU8, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 2), op(kCColRGBA8, 1), op(kCUvF, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvF, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvU16, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosMtx, 0), op(kCTexMtx, 0, 1), op(kCTexMtx, 0, 2), op(kCPosS16, 1), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosS16, 1), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvU16, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvU8, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvF, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvF, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS8, 2), op(kCUvU16, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS16, 1)>(),
    fused<op(kCPosS16, 1), op(kCNrmS16, 1), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 2), op(kCColRGBA8, 1), op(kCUvF, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmS8, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvF, 2, 0), op(kCUvS16, 2, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvS16, 2, 0), op(kCUvS16, 2, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvS16, 1, 0), op(kCUvS16, 1, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 2), op(kCColRGBA8, 1), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 1), op(kCColRGBA8, 1), op(kCUvF, 1)>(),
    // Wii Sports' Baseball (38% of its vertices took decode_columns, 2.4 ms a frame) and the rest of
    // Bowling's, as --bench-record lists them from captured frames, the most vertices first.
    fused<op(kCPosF3, 2), op(kCNrmF, 2), op(kCColRGBA8, 2), op(kCUvF, 2)>(),
    fused<op(kCPosS16, 1), op(kCNrmF, 1), op(kCUvU16, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS16, 2), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvF, 2, 0), op(kCUvF, 2, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS16, 2), op(kCColRGBA8, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmF, 1), op(kCColRGBA8, 1), op(kCUvF, 1, 0), op(kCUvF, 1, 1)>(),
    fused<op(kCPosS16, 1), op(kCNrmF, 1), op(kCUvU16, 2)>(),
    fused<op(kCPosS16, 2), op(kCNrmS8, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosS16, 1), op(kCNrmS8, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmS8, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosS16, 2), op(kCNrmS16, 1), op(kCUvS16, 1)>(),
    // Wii Sports Resort's title, its island flyover (a captured frame: 79% of its 133,000 vertices
    // took decode_columns, in these), the most vertices first.
    fused<op(kCPosF3, 1), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 2), op(kCColRGBA8, 1), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 2)>(),
    fused<op(kCPosS16, 1), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmF, 1), op(kCUvU16, 1)>(),
    fused<op(kCPosF3, 1), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 1, 0), op(kCUvS16, 1, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 2), op(kCColRGBA8, 1), op(kCUvS16, 2, 0), op(kCUvS16, 2, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 2), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 1), op(kCColRGBA8, 1), op(kCUvS16, 2, 0), op(kCUvF, 2, 1)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 2), op(kCColRGBA8, 2), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 2), op(kCNrmS16, 2), op(kCUvS16, 2)>(),
    fused<op(kCPosF3, 1), op(kCNrmS16, 2), op(kCColRGBA8, 1), op(kCUvS16, 1)>(),
};
// A layout's number (Plan::gpu_layout) by its steps, the same for the same steps whichever decoder
// asks; 0 past 65,535 different ones (then the CPU decodes it). Asked each time a decoder's plan is
// built whole (70-140 times a captured Wii Sports frame), so looked up by a hash first. (The
// recorder's thread only, as the decoders are.)
uint16_t gpu_layout_id(const Op* ops, unsigned n) {
    static std::vector<std::array<Op, 9>> seen;  // the steps, then their count
    static uint16_t by_hash[256] = {};            // a layout's number by its hash (0: none yet)
    std::array<Op, 9> key{};
    std::copy(ops, ops + n, key.begin());
    key[8] = Op(n);
    uint32_t h = 2166136261u;
    for (const Op o : key) h = (h ^ o) * 16777619u;
    uint16_t& hashed = by_hash[(h ^ (h >> 8) ^ (h >> 16)) & 255u];
    if (hashed && seen[hashed - 1u] == key) return hashed;
    uint16_t id = 0;
    for (size_t i = 0; i < seen.size() && !id; ++i)
        if (seen[i] == key) id = uint16_t(i + 1);
    if (!id) {
        if (seen.size() >= 65535) return 0;
        seen.push_back(key);
        id = uint16_t(seen.size());
    }
    return hashed = id;
}
void choose_fused(Plan& pl, const Format& f) {
    if (!pl.usable || pl.count > 8) return;
    Op ops[8];
    bool direct = false;  // an attribute in the vertex (no kFused layout has one)
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        const unsigned index = st.how == 2 ? 1 : st.how == 3 ? 2 : 0;  // the index's bytes (0: inline)
        switch (st.kind) {
            case Step::kPosMtx: ops[i] = op(kCPosMtx, 0); continue;
            case Step::kTexMtx: ops[i] = op(kCTexMtx, 0, st.slot); continue;
            default: break;
        }
        direct = direct || !index;
        switch (st.kind) {
            case Step::kPos:
                if (st.n != 3 || (st.fmt != 3 && st.fmt != 4)) return;
                ops[i] = op(st.fmt == 4 ? kCPosF3 : kCPosS16, index);
                break;
            case Step::kNormal:
                if (st.n != 1 || (st.fmt != 1 && st.fmt != 3 && st.fmt != 4)) return;
                ops[i] = op(st.fmt == 1 ? kCNrmS8 : st.fmt == 3 ? kCNrmS16 : kCNrmF, index);
                break;
            case Step::kColor:
                if (st.fmt != 5 || st.slot != 0) return;
                ops[i] = op(kCColRGBA8, index);
                break;
            case Step::kUv:
                if (st.n != 2 || st.slot > 2 || st.fmt == 1) return;
                ops[i] = op(st.fmt == 4 ? kCUvF : st.fmt == 3 ? kCUvS16 : st.fmt == 2 ? kCUvU16 : kCUvU8, index, st.slot);
                break;
            default: return;
        }
    }
    // (The GPU's pass works a layout out from its steps alone, so it takes every one made of them,
    // kFused's or not: Wii Sports Resort's title was 86% layouts kFused didn't have.)
    if (const uint16_t id = gpu_layout_id(ops, pl.count)) {
        std::copy(ops, ops + pl.count, pl.gpu_ops);
        pl.gpu_n = uint8_t(pl.count), pl.gpu_layout = id;
    }
    if (direct) return;
    for (const Fused& k : kFused)
        if (k.n == pl.count && std::equal(ops, ops + pl.count, k.ops)) {
            pl.layout = &k;
            pick_fused(pl, f);
            return;
        }
}
// The layout's decoder without index checks where every array its indices read is that wide, else
// the checked one. (Worked out as the decoder is built, from the arrays the CP registers it is kept
// for give: checking each index was two compares and two branches an attribute of every vertex.)
void pick_fused(Plan& pl, const Format& f) {
    if (!pl.layout) return;
    bool wide = true;
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        if (st.kind == Step::kPosMtx || st.kind == Step::kTexMtx) continue;
        const unsigned array = st.kind == Step::kPos ? 0 : st.kind == Step::kNormal ? 1 : st.kind == Step::kColor ? 2u + st.slot : 4u + st.slot;
        const Array& a = f.arrays[array];
        wide = wide && a.any && a.last >= (st.how == 2 ? 255u : 65535u);
    }
    pl.fused_small = wide ? pl.layout->small_wide : pl.layout->small;
    pl.fused_full = wide ? pl.layout->full_wide : pl.layout->full;
}
// count_unfused_layouts: the layouts decode_columns took, by their words, and every vertex decoded.
bool g_count_layouts = false;
std::unordered_map<std::string, uint64_t> g_layout_counts;
std::unordered_map<std::string, uint64_t> g_gpu_unfit_counts;  // (gpu_unfit_layouts)
uint64_t g_layout_vertices = 0;
std::string describe_layout(const Plan& pl) {
    static constexpr const char* kComponent[5] = {"u8", "s8", "u16", "s16", "f"};
    static constexpr const char* kColorFormat[8] = {"rgb565", "rgb8", "rgbx8", "rgba4", "rgba6", "rgba8", "?6", "?7"};
    static constexpr const char* kHow[4] = {"", "", " i8", " i16"};
    std::string out;
    char part[48];
    for (unsigned i = 0; i < pl.count; ++i) {
        const Step& st = pl.steps[i];
        const char* how = st.how == 1 ? " inline" : kHow[st.how & 3];
        const char* fmt = st.fmt < 5 ? kComponent[st.fmt] : "?";
        switch (st.kind) {
            case Step::kPosMtx: std::snprintf(part, sizeof part, "posmtx"); break;
            case Step::kTexMtx: std::snprintf(part, sizeof part, "texmtx%u", unsigned(st.slot)); break;
            case Step::kPos: std::snprintf(part, sizeof part, "pos %sx%u%s", fmt, unsigned(st.n), how); break;
            case Step::kNormal: std::snprintf(part, sizeof part, "nrm %s%s%s", fmt, st.n == 3 ? " nbt" : "", how); break;
            case Step::kColor: std::snprintf(part, sizeof part, "col%u %s%s", unsigned(st.slot), kColorFormat[st.fmt & 7], how); break;
            case Step::kUv: std::snprintf(part, sizeof part, "uv%u %sx%u%s", unsigned(st.slot), fmt, unsigned(st.n), how); break;
        }
        if (!out.empty()) out += ", ";
        out += part;
    }
    return out;
}

template <class V>
size_t decode_best(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    if (g_count_layouts) [[unlikely]] {
        g_layout_vertices += count;
        bool specialised;
        if constexpr (std::is_same_v<V, SmallVertex>) specialised = pl.fused_small != nullptr;
        else specialised = pl.fused_full != nullptr;
        const bool gpu_fit = std::is_same_v<V, SmallVertex> && pl.gpu_n;
        if (!specialised || g_dff_use || !gpu_fit) {
            const std::string words = describe_layout(pl) + (std::is_same_v<V, SmallVertex> ? "" : " (full layout)");
            if (!specialised || g_dff_use) g_layout_counts[words] += count;
            if (!gpu_fit) g_gpu_unfit_counts[words] += count;
        }
    }
    if (!g_dff_use) [[likely]] {  // (the capture notes the elements read: decode_columns does)
        if constexpr (std::is_same_v<V, SmallVertex>) {
            if (pl.fused_small) return pl.fused_small(r, f, pl, data, count, out);
        } else {
            if (pl.fused_full) return pl.fused_full(r, f, pl, data, count, out);
        }
    }
    return decode_columns(r, f, pl, data, count, out);
}

// decode_best, and with RP_CHECK_DECODE=1 checked against
// decode_vertex vertex by vertex (byte for byte, the last normals too): a
// fatal error at the first difference. For tests and after changing either.
// (Read once, at start: as a function static each primitive paid for its guard.)
const bool g_check_decode = [] { const char* e = std::getenv("RP_CHECK_DECODE"); return e && *e && *e != '0'; }();
template <class V>
#if defined(_MSC_VER) && !defined(__clang__)
__declspec(noinline)
#else
[[gnu::noinline, gnu::cold]]
#endif
size_t decode_and_check(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out);
// (The check out of line: its vector made every primitive's decode set up for unwinding.)
template <class V>
size_t decode_checked(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    if (!g_check_decode) [[likely]] return decode_best(r, f, pl, data, count, out);
    return decode_and_check(r, f, pl, data, count, out);
}
template <class V>
size_t decode_and_check(const Registers& r, const Format& f, const Plan& pl, const uint8_t* data, uint32_t count, V* out) {
    float last[3][3];
    std::memcpy(last[0], g_last_normal, 12), std::memcpy(last[1], g_last_tangent, 12), std::memcpy(last[2], g_last_binormal, 12);
    const size_t used = decode_best(r, f, pl, data, count, out);
    float after[3][3];
    std::memcpy(after[0], g_last_normal, 12), std::memcpy(after[1], g_last_tangent, 12), std::memcpy(after[2], g_last_binormal, 12);
    std::memcpy(g_last_normal, last[0], 12), carry_nbt(last[1], last[2]);
    std::vector<V> ref(count);
    size_t ref_used = 0;
    for (uint32_t i = 0; i < count; ++i) ref_used += decode_vertex(r, f, pl, data + ref_used, ref[i]);
    if (ref_used != used) rt::fatal(nullptr, "RP_CHECK_DECODE: %llu bytes by columns, %llu by vertex",
                                    static_cast<unsigned long long>(used), static_cast<unsigned long long>(ref_used));
    for (uint32_t i = 0; i < count; ++i)
        if (std::memcmp(&ref[i], &out[i], sizeof(V)) != 0)
            rt::fatal(nullptr, "RP_CHECK_DECODE: vertex %u of %u differs", i, count);
    if (std::memcmp(after[0], g_last_normal, 12) || std::memcmp(after[1], g_last_tangent, 12) || std::memcmp(after[2], g_last_binormal, 12))
        rt::fatal(nullptr, "RP_CHECK_DECODE: the last normals differ");
    return used;
}

// ---- vertices decoded on the GPU (gx.hpp's GpuRun; on unless RP_GPU_VERTICES=0)
//
// A primitive of a layout made of decode.comp's steps (Plan::gpu_n: indexed or direct attributes in
// the formats Code names) leaves its SmallVertex slots to the renderer's compute pass
// (decode.comp), which works each one out as decode_fused does: from the primitive's raw vertices,
// copied as they are, and the guest pages its indices point into. A page is copied when it changed
// since its last copy (the texture cache's write watches tell), so a model's arrays are copied
// once, not decoded every frame. Not for a draw whose vertices the HUD's placement reads on the CPU
// (hud.cpp's extent), nor for an index outside memory, nor for bytes changed in a page since the frame
// copied it (take_page: a frame holds one copy of a page).
// On by default; RP_GPU_VERTICES=0 has the CPU decode every vertex (and so does RP_GPU_VERTICES_FROM
// until its frame).
bool g_gpu_vertices = [] {
    const char* e = std::getenv("RP_GPU_VERTICES");
    const char* from = std::getenv("RP_GPU_VERTICES_FROM");
    return !(e && *e == '0') && !(from && std::strtoull(from, nullptr, 10) > 0);
}();
// RP_GPU_VERTICES_FROM=<frames> (development): the switch off until that many frames are recorded,
// then on, for comparing the two on one route in one run (the five-second log's lines before and after).
uint64_t g_gpu_vertices_from = [] {
    const char* e = std::getenv("RP_GPU_VERTICES_FROM");
    return e ? std::strtoull(e, nullptr, 10) : 0ull;
}();
std::atomic<bool> g_gpu_device{true};  // the renderer's verdict on the device (set_gpu_vertices_device)
bool g_hud_reads = true, g_hud_known = false;  // hud_reads for the registers as they are (record_primitive_timed)
// The frame's counts (RecorderStats' of the same names), added to the stats as it ends: no atomic
// add for each primitive.
struct GpuCounts {
    uint64_t primitives, hud, range, page, layout, taken, copied, rewritten, volatile_pages, kept, made, compared;
} g_gpu_counts{};
// RP_GPU_PAGE_TRACE=<n> (development): the first n pages found volatile or written mid-frame, and the
// primitives whose bytes in such a page changed (to the CPU), logged with the array that read them.
uint64_t g_page_trace = [] {
    const char* e = std::getenv("RP_GPU_PAGE_TRACE");
    return e ? std::strtoull(e, nullptr, 10) : 0ull;
}();
int g_gpu_watch = -1;      // the watches started (1), can't be (0), not yet asked (-1)
uint64_t g_gpu_frame = 1;  // frames ended, plus one: when a page was last taken, copied, found written
struct PageState {
    std::shared_ptr<GuestPageBytes> copy;  // its bytes when last copied (the frames that read it share them)
    uint64_t mark = 0;     // the watch's mark then (written since: copy it again)
    uint64_t taken = 0;    // the frame that last took it (its bytes are in that frame's pages)
    uint64_t bad = 0;      // the frame in which it was written after being taken: the CPU decodes what reads it
    uint64_t copied = 0;   // the frame it was last copied in
    uint64_t quiet_until = 0;  // written in three frames in a row: left unwatched until then (copied as each frame first reads it)
    uint32_t streak = 0;   // frames in a row it was copied in
};
std::unique_ptr<PageState[]> g_pages;
const uint8_t* page_host(uint32_t page) {
    return rt::guest_ptr(page < kMem1Pages ? 0x80000000u + page * kGuestPageBytes : 0x90000000u + (page - kMem1Pages) * kGuestPageBytes);
}
constexpr const char* kGpuArrayName[6] = {"positions", "normals", "colours", "UV 0", "UV 1", "UV 2"};  // (GpuRun's arrays)
uint32_t page_physical(uint32_t page) { return page < kMem1Pages ? page * kGuestPageBytes : 0x10000000u + (page - kMem1Pages) * kGuestPageBytes; }
// The page's bytes as the primitive being recorded reads them, into the frame, where it reads
// [from, to) (guest physical; the part in this page): 0 where the GPU can't have them, 1 from a copy
// the watch says is as the page is (so the primitives after it reading the same pages need not ask
// again), 2 from a copy whose bytes there were compared with the page's (written since it was
// copied, or not watched: every primitive asks).
// A frame holds one copy of a page. A page written since the frame copied it keeps serving the
// primitives whose own bytes in it are unchanged (a write beside them: a neighbour in the page);
// one that changed is decoded on the CPU, from the page as it is. A page rewritten in every frame
// is no longer watched (a fault each frame) but copied as each frame first reads it, and compared.
// (`t` and `array`: the run's, for RP_GPU_PAGE_TRACE.) Out of line: the primitives' common case, a
// page the frame took with no write since, is take_page's.
#if defined(_MSC_VER) && !defined(__clang__)
__declspec(noinline)
#else
[[gnu::noinline]]
#endif
int take_page_now(Frame& f, uint32_t page, uint32_t from, uint32_t to, const GpuRun& t, unsigned array) {
    PageState& s = g_pages[page];
    const uint8_t* host = page_host(page);
    const uint32_t a = std::max(from, page_physical(page)) - page_physical(page), b = std::min(to - page_physical(page), kGuestPageBytes);
    if (s.taken == g_gpu_frame) {
        if (s.bad != g_gpu_frame) return 1;  // (checked for writes since: check_taken_pages)
        return std::memcmp(host + a, s.copy->data() + a, b - a) == 0 ? 2 : 0;
    }
    bool unwatched = s.quiet_until > g_gpu_frame;
    if (!unwatched && (!s.copy || guest_written_since(host, kGuestPageBytes, s.mark))) {
        if (s.copy) {
            ++g_gpu_counts.rewritten;
            s.streak = s.copied + 1 == g_gpu_frame ? s.streak + 1 : 1;
            if (s.streak >= 3) {  // rewritten every frame: copying and taking a fault each time costs more
                s.quiet_until = g_gpu_frame + 300, s.streak = 0, unwatched = true;
                ++g_gpu_counts.volatile_pages;
                if (g_page_trace) [[unlikely]] {
                    --g_page_trace;
                    rt::log("RP_GPU_PAGE_TRACE: frame %llu: page %08X (read as %s, base %08X stride %u) written in three frames in a row: unwatched for 300 frames",
                            static_cast<unsigned long long>(g_gpu_frame), page_physical(page), kGpuArrayName[array], t.base[array], t.stride[array]);
                }
            }
        }
        if (!unwatched) {
            ++g_gpu_counts.copied;
            s.copied = g_gpu_frame;
            s.mark = guest_protect(host, kGuestPageBytes);  // (then read: a write after this is seen)
            if (!s.copy || s.copy.use_count() != 1) s.copy = std::make_shared<GuestPageBytes>();  // (else no frame holds it)
            std::memcpy(s.copy->data(), host, kGuestPageBytes);
        }
    }
    if (unwatched) {  // (copied now, and every primitive's bytes compared with it: no write is seen)
        ++g_gpu_counts.copied;
        if (!s.copy || s.copy.use_count() != 1) s.copy = std::make_shared<GuestPageBytes>();
        std::memcpy(s.copy->data(), host, kGuestPageBytes);
        s.bad = g_gpu_frame;
    }
    s.taken = g_gpu_frame;
    ++g_gpu_counts.taken;
    f.gpu_page_ids.push_back(page);
    f.gpu_pages.push_back(s.copy);
    return unwatched ? 2 : 1;
}
inline int take_page(Frame& f, uint32_t page, uint32_t from, uint32_t to, const GpuRun& t, unsigned array) {
    const PageState& s = g_pages[page];
    if (s.taken == g_gpu_frame && s.bad != g_gpu_frame) [[likely]] return 1;
    return take_page_now(f, page, from, to, t, array);
}
// The watches' faults when the frame's pages were last checked: while none is taken, none of them
// has been written since it was taken (a page is taken protected). After one, each is checked again:
// one written since it was taken holds older bytes than a primitive recorded now reads, so what
// reads it from here on is decoded by the CPU.
uint64_t g_gpu_faults = 0;
void check_taken_pages(const Frame& f) {
    for (const uint32_t page : f.gpu_page_ids) {
        PageState& s = g_pages[page];
        if (s.bad != g_gpu_frame && guest_written_since(page_host(page), kGuestPageBytes, s.mark)) {
            s.bad = g_gpu_frame;
            if (g_page_trace) [[unlikely]] {
                --g_page_trace;
                rt::log("RP_GPU_PAGE_TRACE: frame %llu: page %08X written after the frame copied it: its primitives' bytes compared from here on",
                        static_cast<unsigned long long>(g_gpu_frame), page_physical(page));
            }
        }
    }
}
// GpuRun's arrays: position, normal, colour 0, UV 0-2 (kNoArray: a matrix index, in the vertex).
constexpr unsigned kNoArray = 6;
constexpr unsigned gpu_array(Code c, unsigned slot) {
    return c <= kCTexMtx ? kNoArray : c <= kCPosS16 ? 0 : c <= kCNrmS16 ? 1 : c == kCColRGBA8 ? 2 : 3 + slot;
}
constexpr unsigned kCpArray[6] = {0, 1, 2, 4, 5, 6};  // the CP's array for each of GpuRun's
// What every run of the decoder's layout and arrays shares (made again when the decoder is rebuilt).
struct GpuTemplate {
    const VertexDecoder* of = nullptr;
    uint32_t built = 0;
    uint32_t serial = 0;  // made the frame's last run, if g_gpu_last_serial is this
    GpuRun run{};
    // The attributes by an index: where it is in the vertex, its bytes, the array (GpuRun's) and an
    // element's bytes; whether every index of its size lies inside the array (then no scan for 8-bit ones).
    struct Indexed {
        uint8_t at, bytes, array, element;
        bool wide;
    } indexed[8];
    unsigned count = 0;
    int normal = -1;  // the normal's entry, if the layout has one by an index (the normal carried on)
    int normal_direct = -1;  // else where it is in the vertex, if it has one there
    Code normal_code = kCNrmF;
    bool has_normal() const { return normal >= 0 || normal_direct >= 0; }
    // Each array's bytes [from, to) whose pages were found taken in frame `frame`, with no fault since
    // (a model's primitives mostly read inside what the first ones did).
    uint32_t from[6] = {}, to[6] = {};
    uint64_t frame = 0, faults = 0;
};
GpuTemplate g_gpu_template;
uint32_t g_gpu_serials = 0, g_gpu_last_serial = 0;
void make_template(const Registers& r, const VertexDecoder& dec, GpuTemplate& tp) {
    const Plan& pl = dec.plan;
    const Format& fmt = dec.format;
    const Op* ops = pl.gpu_ops;
    GpuRun& t = tp.run;
    t = GpuRun{};
    t.size = pl.vertex_size;
    t.n = pl.gpu_n;
    tp.count = 0, tp.normal = -1, tp.normal_direct = -1;
    for (unsigned i = 0, at = 0; i < pl.gpu_n; at += op_bytes(ops[i]), ++i) {
        t.ops[i] = uint32_t(ops[i]) | at << 16;
        const Code c = op_code(ops[i]);
        const unsigned g = gpu_array(c, op_slot(ops[i]));
        if (g == kNoArray) continue;
        if (!op_index(ops[i])) {  // (direct: in the vertex, copied with it)
            if (g == 1) tp.normal_direct = int(at), tp.normal_code = c;
            continue;
        }
        const Array& a = fmt.arrays[kCpArray[g]];
        if (g == 1) tp.normal = int(tp.count), tp.normal_code = c;
        tp.indexed[tp.count++] = {uint8_t(at), uint8_t(op_index(ops[i])), uint8_t(g), uint8_t(element_bytes(c)),
                                  a.any && a.last >= (op_index(ops[i]) == 1 ? 255u : 65535u)};
    }
    for (unsigned w = 0; w < 3; ++w)
        for (unsigned b = 0; b < 4 && 4 * w + b < 9; ++b) t.matrices[w] |= uint32_t(pl.mtx[4 * w + b]) << (8 * b);
    for (unsigned a = 0; a < 6; ++a) t.base[a] = r.cp[0xA0 + kCpArray[a]] & 0x1FFFFFFFu, t.stride[a] = r.cp[0xB0 + kCpArray[a]];
    t.pos_scale = fmt.pos_scale;
    for (unsigned u = 0; u < 3; ++u) t.tc_scale[u] = fmt.tc_scale[u];
    t.dequant = fmt.dequant ? 1 : 0;
    tp.serial = ++g_gpu_serials;
    tp.frame = 0;
}
// ---- display lists' index ranges, kept for each generation of a list's bytes (list_generation)
//
// Scanning a primitive's indices for each array's lowest and highest took most of what leaving it to
// the GPU cost (a Baseball frame: 20,000 primitives of 6 vertices, 95% of them in display lists). A
// list's bytes are the same from frame to frame while its pages aren't written, so the ranges its
// primitives' indices span are too: worked out once for each generation of the list.
std::atomic<uint64_t> g_list_generations{0};
struct ListWatch {
    uint64_t generation = 0, mark = 0;  // its bytes' generation, and the watches' mark when it began
    uint32_t streak = 0;  // calls in a row that found it written since the call before
    uint32_t quiet = 0;   // calls left before it is watched again (rewritten every call: each a fault)
};
// The guest's thread's lists (copied as their calls are sent). The GPU thread's are in g_list_scans.
std::unordered_map<uint64_t, ListWatch> g_list_watches;
uint64_t list_key(uint32_t physical, uint32_t size) { return uint64_t(physical) << 32 | size; }
const uint8_t* list_host(uint32_t physical) { return rt::guest_ptr(0x80000000u | physical); }

// A primitive's index ranges: by where it begins in its list, its vertices, their bytes and layout
// (which say where the indices are and how wide).
struct KeptScan {
    uint32_t offset;
    uint16_t count, size;
    uint16_t layout;  // Plan::gpu_layout
    uint16_t lo[8], hi[8];  // GpuTemplate::indexed's order
};
struct ListScans {
    uint64_t generation = 0;
    std::vector<KeptScan> scans;  // by offset
    ListWatch watch;  // (the GPU thread's lists, read from memory: their generations)
};
std::unordered_map<uint64_t, ListScans> g_list_scans;  // by list_key (the GPU thread's)
// A list's generation as its watch says (list_generation): the same while unwritten, else a new one.
uint64_t generation_of(ListWatch& w, uint32_t physical, uint32_t size) {
    if (w.quiet) return --w.quiet, uint64_t{0};
    const uint8_t* host = list_host(physical);
    if (w.generation) {
        if (!guest_written_since(host, size, w.mark)) return w.streak = 0, w.generation;
        g_stats.lists_rewritten.fetch_add(1, std::memory_order_relaxed);
        if (++w.streak >= 3) {  // written before every call: watching it costs a fault each time
            w.generation = 0, w.streak = 0, w.quiet = 600;
            return 0;
        }
    }
    w.mark = guest_protect(host, size);  // (read after: a write from here on is seen)
    w.generation = g_list_generations.fetch_add(1, std::memory_order_relaxed) + 1;
    return w.generation;
}
ListScans* g_list = nullptr;  // the list being decoded's, while it has a generation
const uint8_t* g_list_begin = nullptr;
size_t g_list_size = 0, g_list_next = 0;  // its bytes; the scan its next primitive likely finds (in order)

// The normal a primitive left to the GPU carries on (its last vertex's), worked out only when a later
// one reads it (a layout without a normal, or any the CPU decodes): its bytes in the frame's copy of
// their page (as the GPU reads them, and as memory held them then), and their format. Reading them
// for every primitive was a cache miss in the normal array each, which the CPU's decoder no longer
// took for the rest of the vertex. Settled before the frame ends, so its page outlives the pointer.
struct PendingNormal {
    bool pending = false;
    Code code = kCNrmF;
    uint32_t at = 0;  // guest physical (its pages taken by the frame: their copies don't change in it)
} g_pending_normal;
void normal_from(const uint8_t* d, Code code) {
    for (unsigned j = 0; j < 3; ++j)
        g_last_normal[j] = code == kCNrmF ? as_float(be32(d + 4 * j))
                           : code == kCNrmS8 ? float(static_cast<int8_t>(d[j])) * (1.0f / 64.0f)
                                             : float(static_cast<int16_t>(be16(d + 2 * j))) * (1.0f / 16384.0f);
}
void settle_pending_normal() {
    uint8_t d[12] = {};
    for (uint32_t i = 0, n = element_bytes(g_pending_normal.code); i < n; ++i) {  // (an element may cross into the next page)
        const uint32_t a = g_pending_normal.at + i;
        d[i] = g_pages[guest_page(a)].copy->data()[a % kGuestPageBytes];
    }
    normal_from(d, g_pending_normal.code);
    g_pending_normal.pending = false;
}
inline void settle_normal() {
    if (g_pending_normal.pending) [[unlikely]] settle_pending_normal();
}

// The primitive's vertices [first, first + count) of the frame's small ones, left to the GPU: false
// (nothing to undo) where it can't take them.
bool record_gpu_run(const Registers& r, const VertexDecoder& dec, const uint8_t* data, uint32_t count, uint32_t first, Frame& f) {
    if (g_gpu_watch < 0) [[unlikely]] {
        g_gpu_watch = guest_watch_start() ? 1 : 0;
        if (g_gpu_watch) g_pages = std::make_unique<PageState[]>(kGuestPages);
        else rt::log("RP_GPU_VERTICES: guest memory can't be watched for writes here; the CPU decodes every vertex");
    }
    if (!g_gpu_watch) return false;
    GpuTemplate& tp = g_gpu_template;
    if (tp.of != &dec || tp.built != dec.built) make_template(r, dec, tp), tp.of = &dec, tp.built = dec.built;
    if (const uint64_t faults = texture_watch_faults(); faults != g_gpu_faults) [[unlikely]]
        check_taken_pages(f), g_gpu_faults = faults;
    if (tp.frame != g_gpu_frame || tp.faults != g_gpu_faults) [[unlikely]] {
        tp.frame = g_gpu_frame, tp.faults = g_gpu_faults;
        std::fill(std::begin(tp.from), std::end(tp.from), 0u), std::fill(std::begin(tp.to), std::end(tp.to), 0u);
    }
    const GpuRun& t = tp.run;
    const size_t size = t.size;
    // Each array's lowest and highest index (an 8-bit one into an array that holds every index it can
    // name: all of them), every element inside memory, and the pages they lie in. In a display list
    // with a generation, the ranges its scan found before.
    const auto scan = [&](unsigned i, uint32_t& lo, uint32_t& hi) {
        const GpuTemplate::Indexed& x = tp.indexed[i];
        const uint8_t* p = data + x.at;
        lo = 0xFFFFFFFFu, hi = 0;
        if (x.bytes == 1)
            for (uint32_t v = 0; v < count; ++v, p += size) lo = std::min<uint32_t>(lo, p[0]), hi = std::max<uint32_t>(hi, p[0]);
        else
            for (uint32_t v = 0; v < count; ++v, p += size) {
                const uint32_t e = be16(p);
                lo = std::min(lo, e), hi = std::max(hi, e);
            }
    };
    const KeptScan* kept = nullptr;
    if (g_list && data >= g_list_begin && size_t(data - g_list_begin) + size * count <= g_list_size) {
        const uint32_t offset = uint32_t(data - g_list_begin);
        const uint16_t layout = dec.plan.gpu_layout;
        std::vector<KeptScan>& v = g_list->scans;
        const auto same = [&](const KeptScan& k) { return k.offset == offset && k.count == count && k.size == size && k.layout == layout; };
        size_t at = g_list_next;
        if (!(at < v.size() && same(v[at]))) {  // (not the next in order: looked for)
            at = size_t(std::lower_bound(v.begin(), v.end(), offset, [](const KeptScan& k, uint32_t o) { return k.offset < o; }) - v.begin());
            if (!(at < v.size() && same(v[at]))) {
                KeptScan k{offset, uint16_t(count), uint16_t(size), layout, {}, {}};
                for (unsigned i = 0; i < tp.count; ++i) {
                    uint32_t lo, hi;
                    scan(i, lo, hi);
                    k.lo[i] = uint16_t(lo), k.hi[i] = uint16_t(hi);
                }
                if (at < v.size() && v[at].offset == offset) v[at] = k;
                else v.insert(v.begin() + std::ptrdiff_t(at), k);
                ++g_gpu_counts.made;
            } else ++g_gpu_counts.kept;
        } else ++g_gpu_counts.kept;
        kept = &v[at];
        g_list_next = at + 1;
        if (g_check_decode) [[unlikely]]  // (the ranges kept against a scan of the bytes now)
            for (unsigned i = 0; i < tp.count; ++i) {
                uint32_t lo, hi;
                scan(i, lo, hi);
                if (lo != kept->lo[i] || hi != kept->hi[i])
                    rt::fatal(nullptr, "RP_CHECK_DECODE: the index range kept for a display list's primitive (%u-%u) is not its indices' (%u-%u)",
                              unsigned(kept->lo[i]), unsigned(kept->hi[i]), lo, hi);
            }
    }
    bool compared_any = false;
    for (unsigned i = 0; i < tp.count; ++i) {
        const GpuTemplate::Indexed& x = tp.indexed[i];
        uint32_t lo = 0, hi = 255;
        bool scanned = x.bytes != 1 || !x.wide;  // (else every index taken as read, unscanned)
        if (scanned) {
            if (kept) lo = kept->lo[i], hi = kept->hi[i];
            else scan(i, lo, hi);
            if (!x.wide) {
                const Array& a = dec.format.arrays[kCpArray[x.array]];
                if (!a.any || hi > a.last) return ++g_gpu_counts.range, false;  // (the CPU reads zeros there, and says so)
            }
        }
        const unsigned g = x.array;
    again:
        const uint32_t from = t.base[g] + lo * t.stride[g], to = t.base[g] + hi * t.stride[g] + x.element;
        if (from >= tp.from[g] && to <= tp.to[g]) [[likely]] continue;
        const uint32_t p0 = guest_page(from), p1 = guest_page(to - 1);
        if (p0 >= kGuestPages || p1 >= kGuestPages) return ++g_gpu_counts.range, false;
        bool compared = false;
        for (uint32_t pg = p0; pg <= p1; ++pg) {
            const int took = take_page(f, pg, from, to, t, g);
            if (!took) {
                // Bytes changed in a page written since the frame copied it: compared again over the
                // elements the primitive's indices name, where all 256 were taken (a write beside them).
                if (!scanned) {
                    scanned = true;
                    scan(i, lo, hi);
                    goto again;
                }
                if (g_page_trace) [[unlikely]] {
                    --g_page_trace;
                    rt::log("RP_GPU_PAGE_TRACE: frame %llu: a primitive's bytes %08X-%08X (%s, base %08X stride %u) changed since the frame copied "
                            "their page: to the CPU",
                            static_cast<unsigned long long>(g_gpu_frame), from, to, kGpuArrayName[g], t.base[g], t.stride[g]);
                }
                return ++g_gpu_counts.page, false;
            }
            compared |= took == 2;
        }
        if (compared) {
            compared_any = true;
            continue;  // (not kept as taken: the next primitive's bytes are compared too)
        }
        // The whole pages taken (the next primitives' elements mostly lie in them); two ranges that meet: every page of both.
        const uint32_t page_from = from / kGuestPageBytes * kGuestPageBytes, page_to = (to + kGuestPageBytes - 1) / kGuestPageBytes * kGuestPageBytes;
        if (tp.to[g] > tp.from[g] && page_from <= tp.to[g] && page_to >= tp.from[g])
            tp.from[g] = std::min(tp.from[g], page_from), tp.to[g] = std::max(tp.to[g], page_to);
        else tp.from[g] = page_from, tp.to[g] = page_to;
    }
    g_gpu_counts.compared += compared_any;
    const uint32_t at = uint32_t(f.gpu_stream.size());
    f.gpu_stream.append(data, size * count);
    if (!tp.has_normal()) settle_normal();  // (read: the run carries it)
    // Joining the run before: of the same template, straight after it, and carrying the same normal.
    GpuRun* last = f.gpu_runs.empty() ? nullptr : &f.gpu_runs.back();
    if (last && g_gpu_last_serial == tp.serial && last->first + last->count == first &&
        (tp.has_normal() || std::memcmp(last->normal, g_last_normal, sizeof last->normal) == 0)) {
        last->count += count;
    } else {
        GpuRun& run = f.gpu_runs.emplace_back();
        run = t;
        run.first = first, run.count = count, run.stream = at;
        if (!tp.has_normal()) std::memcpy(run.normal, g_last_normal, sizeof run.normal);
        g_gpu_last_serial = tp.serial;
    }
    // The normal carried on (decode_fused's: the last vertex's), for the next layout without one.
    // (Left pending, in the frame's copy of its page: settle_normal.)
    if (tp.normal >= 0) {
        const GpuTemplate::Indexed& x = tp.indexed[tp.normal];
        const uint8_t* p = data + size * (count - 1) + x.at;
        // (Its pages taken: inside the range the primitive's indices span.)
        g_pending_normal = {true, tp.normal_code, t.base[1] + uint32_t(x.bytes == 1 ? p[0] : be16(p)) * t.stride[1]};
    } else if (tp.normal_direct >= 0) {  // (the last vertex's own bytes, at hand)
        normal_from(data + size * (count - 1) + unsigned(tp.normal_direct), tp.normal_code);
        g_pending_normal.pending = false;
    }
    ++g_gpu_counts.primitives;
    return true;
}
// One vertex of a run as decode.comp works it out (its 19 words, SmallVertex's), `byte` reading guest
// memory as the frame's pages hold it. RP_CHECK_DECODE checks it against the CPU's decoder, and
// where a device can't take a frame's decode pass (decode_gpu_runs) or the HUD reads a run
// (settle_gpu_vertices) it stands in for the pass.
template <class Byte>
void emulate_gpu_vertex(const GpuRun& run, const uint8_t* p, const Byte& guest, uint32_t w[19]) {
    std::memset(w, 0, 19 * 4);
    std::memcpy(w + 3, run.normal, 12);
    w[6] = w[7] = 0xFFFFFFFFu;
    std::memcpy(w + 16, run.matrices, 12);
    for (unsigned i = 0; i < run.n; ++i) {
        const uint32_t o = run.ops[i];
        const Code c = Code(o & 255);
        const unsigned slot = (o >> 12) & 15, at = o >> 16;
        if (c == kCPosMtx) {
            w[16] = (w[16] & ~0xFFu) | (p[at] & 63u);
            continue;
        }
        if (c == kCTexMtx) {
            const unsigned m = 1 + slot, word = 16 + m / 4, shift = 8 * (m % 4);
            w[word] = (w[word] & ~(0xFFu << shift)) | ((p[at] & 63u) << shift);
            continue;
        }
        const unsigned g = gpu_array(c, slot), index_bytes = (o >> 8) & 15;
        const uint32_t index = index_bytes == 1 ? p[at] : index_bytes == 2 ? uint32_t(p[at]) << 8 | p[at + 1] : 0u;
        // (Direct data: the element is the vertex's own bytes, from `at`; else in guest memory.)
        const uint32_t e = index_bytes ? run.base[g] + index * run.stride[g] : at;
        const auto byte = [&](uint32_t a) -> uint8_t { return index_bytes ? guest(a) : p[a]; };
        const auto u16 = [&](uint32_t a) { return uint32_t(byte(a)) << 8 | byte(a + 1); };
        const auto u32 = [&](uint32_t a) { return u16(a) << 16 | u16(a + 2); };
        const auto put = [&](unsigned word, float x) { std::memcpy(w + word, &x, 4); };
        switch (c) {
            case kCPosF3: for (unsigned j = 0; j < 3; ++j) w[j] = u32(e + 4 * j); break;
            case kCPosS16: for (unsigned j = 0; j < 3; ++j) put(j, float(int16_t(u16(e + 2 * j))) * run.pos_scale); break;
            case kCNrmF: for (unsigned j = 0; j < 3; ++j) w[3 + j] = u32(e + 4 * j); break;
            case kCNrmS8: for (unsigned j = 0; j < 3; ++j) put(3 + j, float(int8_t(byte(e + j))) * (1.0f / 64.0f)); break;
            case kCNrmS16: for (unsigned j = 0; j < 3; ++j) put(3 + j, float(int16_t(u16(e + 2 * j))) * (1.0f / 16384.0f)); break;
            case kCColRGBA8: {
                const uint8_t b[4] = {byte(e), byte(e + 1), byte(e + 2), byte(e + 3)};
                std::memcpy(w + 6, b, 4), std::memcpy(w + 7, b, 4);
                break;
            }
            case kCUvF: w[8 + 2 * slot] = u32(e), w[9 + 2 * slot] = u32(e + 4); break;
            case kCUvS16:
                put(8 + 2 * slot, float(int16_t(u16(e))) * run.tc_scale[slot]), put(9 + 2 * slot, float(int16_t(u16(e + 2))) * run.tc_scale[slot]);
                break;
            case kCUvU16: put(8 + 2 * slot, float(u16(e)) * run.tc_scale[slot]), put(9 + 2 * slot, float(u16(e + 2)) * run.tc_scale[slot]); break;
            default: {  // kCUvU8
                const float scale = run.dequant ? run.tc_scale[slot] : 1.0f;
                put(8 + 2 * slot, float(byte(e)) * scale), put(9 + 2 * slot, float(byte(e + 1)) * scale);
                break;
            }
        }
    }
}
static_assert(sizeof(SmallVertex) == 19 * 4);
// RP_CHECK_DECODE with RP_GPU_VERTICES=1: the run as decode.comp works it out, here from the frame's
// copies, against what the CPU decoded into the frame (decode_checked's); fatal at a difference, or
// at a page the frame didn't take (the GPU would read another page's bytes there).
void check_gpu_run(const Frame& f, uint32_t first, uint32_t count) {
    const GpuRun& run = f.gpu_runs.back();
    const auto byte = [](uint32_t physical) {
        const uint32_t page = guest_page(physical);
        if (page >= kGuestPages || g_pages[page].taken != g_gpu_frame)
            rt::fatal(nullptr, "RP_CHECK_DECODE: a vertex decoded for the GPU reads %08X, in a page the frame didn't take", physical);
        return g_pages[page].copy->data()[physical % kGuestPageBytes];
    };
    for (uint32_t vi = first; vi < first + count; ++vi) {
        uint32_t w[19];
        emulate_gpu_vertex(run, f.gpu_stream.data() + run.stream + size_t(vi - run.first) * run.size, byte, w);
        if (std::memcmp(w, &f.small[vi], sizeof w) != 0)
            rt::fatal(nullptr, "RP_CHECK_DECODE: vertex %u decoded for the GPU (run at %u, %u vertices) differs", vi, run.first, run.count);
    }
}
// The runs [from, to) of the frame decoded on the CPU into `small` (indexed as the frame's own).
void emulate_gpu_runs(const Frame& f, size_t from, size_t to, SmallVertex* small) {
    thread_local std::vector<uint32_t> table;  // guest page: its place in the frame's pages (~0u: none)
    if (table.size() != kGuestPages) table.assign(kGuestPages, ~0u);
    for (size_t i = 0; i < f.gpu_page_ids.size(); ++i) table[f.gpu_page_ids[i]] = uint32_t(i);
    const auto byte = [&](uint32_t physical) -> uint8_t {
        const uint32_t page = guest_page(physical);
        const uint32_t at = page < kGuestPages ? table[page] : ~0u;
        return at == ~0u ? 0 : (*f.gpu_pages[at])[physical % kGuestPageBytes];  // (never: a run's pages are the frame's)
    };
    for (size_t r = from; r < to; ++r) {
        const GpuRun& run = f.gpu_runs[r];
        for (uint32_t k = 0; k < run.count; ++k) {
            uint32_t w[19];
            emulate_gpu_vertex(run, f.gpu_stream.data() + run.stream + size_t(k) * run.size, byte, w);
            std::memcpy(&small[run.first + k], w, sizeof w);
        }
    }
    for (const uint32_t page : f.gpu_page_ids) table[page] = ~0u;
}
// Whether the HUD's placement may read the vertices of a draw made under these registers (hud.cpp:
// flat draws, 3D in a viewport under two fifths of the frame either way, and draws that write no
// depth, which it tests for screen effects). The frame's size isn't known yet: two fifths of the
// largest EFB (640x528) bounds it for every size.
bool hud_reads(const Registers& r) {
    if (r.xf[0x1026] != 0) return true;  // orthographic
    if (!((r.bp[0x40] >> 4) & 1) || (r.bp[0x43] & 7) >= 3) return true;
    const float w = std::fabs(2.0f * as_float(r.xf[0x101A])), h = std::fabs(2.0f * as_float(r.xf[0x101B]));
    return !(w >= 0.4f * 640.0f && h >= 0.4f * 528.0f);
}

// ---- state

// The parts of a State, by what they're made from: a new state copies the one
// before and redoes only the parts whose registers changed since (most draws
// change a matrix or two, not 5 KB of state).
enum : uint32_t {
    kPartPos = 1,       // XF 0x000-0x0FF
    kPartNormal = 2,    // XF 0x400-0x45F
    kPartPost = 4,      // XF 0x500-0x5FF
    kPartLights = 8,    // XF 0x600-0x67F
    kPartXfRegs = 16,   // XF 0x1000 on (and the fog, which reads the viewport)
    kPartBp = 32,       // BP, the TEV colour registers and konstants
    kPartAll = 63,
};
uint32_t g_parts = kPartAll;  // changed since the last state was built
// The load each matrix slot holds (the frame's loads), and the view last given (pictures between frames).
uint32_t g_slot_load[kMatrixSlots] = {kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad, kNoLoad};
uint16_t g_view = kNoView;
void build_lights(const uint32_t* xf, State& s);
void build_xf_regs(const uint32_t* xf, State& s);
void build_bp(const Registers& r, State& s);
void build_bp_derived(const Registers& r, State& s);

void build_state(const Registers& r, State& s, uint32_t parts) {
    if (parts == kPartAll) std::memset(&s, 0, sizeof s);
    const uint32_t* xf = r.xf;
    if (parts & kPartPos)
        for (int i = 0; i < 256; ++i) s.posmtx[i / 4][i % 4] = as_float(xf[i]);
    if (parts & kPartNormal)
        for (int i = 0; i < 32; ++i)
            for (int j = 0; j < 3; ++j) s.nrmmtx[i][j] = as_float(xf[0x400 + 3 * i + j]);
    if (parts & kPartPost)
        for (int i = 0; i < 256; ++i) s.postmtx[i / 4][i % 4] = as_float(xf[0x500 + i]);
    if (parts & kPartLights) build_lights(xf, s);
    if (parts & kPartXfRegs) build_xf_regs(xf, s);
    if (parts & (kPartBp | kPartXfRegs)) build_bp(r, s);
}

// The blocks of a State (States::kBlock bytes each) that rebuilding `parts` may change.
static_assert(offsetof(State, posmtx) == 0 && offsetof(State, nrmmtx) < offsetof(State, postmtx) &&
              offsetof(State, postmtx) < offsetof(State, lights) && offsetof(State, lights) < offsetof(State, projection) &&
              offsetof(State, projection) < offsetof(State, pixel_center) && offsetof(State, xf) < offsetof(State, bp) &&
              offsetof(State, bp) < offsetof(State, texdims) && offsetof(State, fog_range) < sizeof(State),
              "blocks_of takes the parts' members to lie in this order");
constexpr uint32_t blocks_in(size_t from, size_t to) {  // the blocks bytes [from, to) lie in
    uint32_t m = 0;
    for (size_t b = from / States::kBlock; b * States::kBlock < to; ++b) m |= 1u << b;
    return m;
}
constexpr uint32_t blocks_of(uint32_t parts) {
    uint32_t m = 0;
    if (parts & kPartPos) m |= blocks_in(offsetof(State, posmtx), offsetof(State, nrmmtx));
    if (parts & kPartNormal) m |= blocks_in(offsetof(State, nrmmtx), offsetof(State, postmtx));
    if (parts & kPartPost) m |= blocks_in(offsetof(State, postmtx), offsetof(State, lights));
    if (parts & kPartLights) m |= blocks_in(offsetof(State, lights), offsetof(State, projection));
    if (parts & kPartXfRegs) m |= blocks_in(offsetof(State, projection), offsetof(State, bp));
    if (parts & (kPartBp | kPartXfRegs)) m |= blocks_in(offsetof(State, bp), sizeof(State));
    return m;
}
static_assert(blocks_of(kPartAll) == (1u << States::kBlocks) - 1 && blocks_of(kPartPos) == 0xFu && blocks_in(0, 0) == 0);
// The state as last built: each new one is made from it, then kept in the frame's blocks.
State g_built{};
// Within the parts, what was written since the last state: XF words [g_pos_lo, g_pos_hi) of the position
// matrices, and BP registers by bit. A state then copies those alone (most draws load a matrix or two
// and change a few colours).
uint32_t g_pos_lo = 0, g_pos_hi = 256;
uint32_t g_normal_lo = 0, g_normal_hi = 32;  // (the normal matrices' rows)
uint64_t g_bp_dirty[4] = {~0ull, ~0ull, ~0ull, ~0ull};
void build_whole(const Registers& r, State& s) {
    build_state(r, s, kPartAll);
    g_pos_lo = 256, g_pos_hi = 0;
    g_normal_lo = 32, g_normal_hi = 0;
    std::fill(std::begin(g_bp_dirty), std::end(g_bp_dirty), 0ull);
}
// build_state(r, s, parts) on the state last built, copying only what was written; returns the blocks it may have changed.
uint32_t build_changed(const Registers& r, State& s, uint32_t parts) {
    uint32_t blocks = blocks_of(parts & (kPartPost | kPartLights | kPartXfRegs));
    if ((parts & kPartPos) && g_pos_lo < g_pos_hi) {
        std::memcpy(&s.posmtx[0][0] + g_pos_lo, r.xf + g_pos_lo, (g_pos_hi - g_pos_lo) * 4);  // (floats by their bits)
        blocks |= blocks_in(offsetof(State, posmtx) + 4 * g_pos_lo, offsetof(State, posmtx) + 4 * g_pos_hi);
    }
    if ((parts & kPartNormal) && g_normal_lo < g_normal_hi) {
        for (uint32_t i = g_normal_lo; i < g_normal_hi; ++i) std::memcpy(s.nrmmtx[i], r.xf + 0x400 + 3 * i, 12);
        blocks |= blocks_in(offsetof(State, nrmmtx) + 16 * g_normal_lo, offsetof(State, nrmmtx) + 16 * g_normal_hi);
    }
    build_state(r, s, parts & (kPartPost | kPartLights));
    if (parts & kPartXfRegs) build_xf_regs(r.xf, s);
    if (parts & kPartBp)
        for (unsigned w = 0; w < 4; ++w)
            for (uint64_t m = g_bp_dirty[w]; m; m &= m - 1) {
                const unsigned reg = 64 * w + unsigned(std::countr_zero(m));
                s.bp[reg / 4][reg % 4] = r.bp[reg];
                blocks |= blocks_in(offsetof(State, bp) + 4 * reg, offsetof(State, bp) + 4 * reg + 4);
            }
    if (parts & (kPartBp | kPartXfRegs)) {
        // (The write mask, 0xFE, changes without a BP write's notice: set by its own write, cleared by the next.)
        s.bp[0xFE / 4][0xFE % 4] = r.bp[0xFE];
        build_bp_derived(r, s);
        blocks |= blocks_in(offsetof(State, bp) + 4 * 0xFE, sizeof(State));
    }
    g_pos_lo = 256, g_pos_hi = 0;
    g_normal_lo = 32, g_normal_hi = 0;
    std::fill(std::begin(g_bp_dirty), std::end(g_bp_dirty), 0ull);
    return blocks;
}

void build_lights(const uint32_t* xf, State& s) {
    for (unsigned l = 0; l < 8; ++l) {
        const uint32_t* const words = xf + 0x600 + 16 * l;
        State::Light& to = s.lights[l];
        for (unsigned k = 0; k < 4; ++k) to.color[k] = float(uint8_t(words[3] >> (24 - 8 * k)));  // R highest
        for (unsigned k = 0; k < 3; ++k) {
            to.cosatt[k] = as_float(words[4 + k]);
            to.distatt[k] = as_float(words[7 + k]);
            to.pos[k] = as_float(words[10 + k]);
        }
        // The shader divides by k0 + k1 d + k2 d^2: with all three left at 0 that is 0 at every distance.
        // Such a light doesn't fade, so k0 becomes a number too small to dim anything (one 255th over it
        // is past gx.vert's BRIGHTEST), whose square, for where the three are brought to length one,
        // is still well inside a float's range.
        if (to.distatt[0] == 0 && to.distatt[1] == 0 && to.distatt[2] == 0) to.distatt[0] = 0x1p-40f;
        // The direction at length one; what can't be had so (a zero vector's) is 0 (observed).
        const double x = as_float(words[13]), y = as_float(words[14]), z = as_float(words[15]);
        const double length = std::sqrt(x * x + y * y + z * z);
        const double unit[3] = {x / length, y / length, z / length};
        for (unsigned k = 0; k < 3; ++k) to.dir[k] = std::isfinite(unit[k]) ? float(unit[k]) : 0.0f;
    }
}

void build_xf_regs(const uint32_t* xf, State& s) {
    // Projection.
    float p[6];
    std::memcpy(p, xf + 0x1020, sizeof p);  // (by their bits: words read through a float pointer, a compiler may take them for unset)
    float m[16] = {};
    if (xf[0x1026] == 0) {  // perspective
        m[0] = p[0], m[2] = p[1], m[5] = p[2], m[6] = p[3], m[10] = p[4], m[11] = p[5], m[14] = -1.0f;
    } else {
        m[0] = p[0], m[3] = p[1], m[5] = p[2], m[7] = p[3], m[10] = p[4], m[11] = p[5], m[15] = 1.0f;
    }
    std::memcpy(s.projection, m, sizeof m);
    // What the vertex shader does besides the host's viewport, from GXSetViewport's registers (libogc):
    // half the width and height, and the depth range and its far end in 24 bits.
    const float half_width = as_float(xf[0x101A]), half_height = as_float(xf[0x101B]);
    const float range = as_float(xf[0x101C]), far_depth = as_float(xf[0x101F]);
    // The console samples 7/12 into a pixel and the host 6/12, so the picture moves by 1/12, in clip
    // units. (Observed. libogc and US 7,184,059 have the sample in the pixel's middle.) The sign is the
    // half size's, and tells the shader to mirror; the move itself is the same way for either.
    constexpr float kLate = 1.0f / 12.0f;
    s.pixel_center[0] = kLate / half_width;
    s.pixel_center[1] = kLate / half_height;
    // The depth's scale and offset: none where the host's viewport can hold the range. Elsewhere (and
    // for what isn't a number) that viewport is the whole of the depth, turned round for a negative
    // range, and these place the range in it (observed).
    constexpr float kDeepest = 16777215.0f;
    if (range >= 0.0f && range <= far_depth && far_depth <= kDeepest) {
        s.pixel_center[2] = 1.0f;
        s.pixel_center[3] = 0.0f;
    } else {
        const float end = far_depth / kDeepest;
        s.pixel_center[2] = std::fabs(range) / kDeepest;
        s.pixel_center[3] = range < 0.0f ? end : 1.0f - end;
    }
    for (int c = 0; c < 2; ++c)
        for (int k = 0; k < 4; ++k) {
            s.materials[c][k] = int32_t((xf[0x100A + c] >> (24 - 8 * k)) & 255);
            s.materials[2 + c][k] = int32_t((xf[0x100C + c] >> (24 - 8 * k)) & 255);
        }
    s.xf[0][0] = xf[0x1009] & 3;
    s.xf[0][1] = xf[0x100E];
    s.xf[0][2] = xf[0x100F];
    s.xf[0][3] = xf[0x1010];
    s.xf[1][0] = xf[0x1011];
    s.xf[1][1] = xf[0x1012] & 1;
    s.xf[1][2] = std::min(xf[0x103F] & 15, 8u);  // (eight texgens at most: more read past the shader's arrays)
    for (int i = 0; i < 8; ++i) s.xf[2 + i / 4][i % 4] = xf[0x1040 + i];
    for (int i = 0; i < 8; ++i) s.xf[4 + i / 4][i % 4] = xf[0x1050 + i];
}

void build_bp(const Registers& r, State& s) {
    for (int i = 0; i < 256; ++i) s.bp[i / 4][i % 4] = r.bp[i];
    build_bp_derived(r, s);
}
// What the shaders take from BP registers worked out.
void build_bp_derived(const Registers& r, State& s) {
    for (unsigned m2 = 0; m2 < 8; ++m2) {
        const uint32_t image0 = r.bp[(m2 < 4 ? 0x88 : 0xA8) + m2 % 4];
        s.texdims[m2][0] = int32_t((image0 & 0x3FF) + 1);
        s.texdims[m2][1] = int32_t(((image0 >> 10) & 0x3FF) + 1);
        s.texdims[m2][2] = int32_t((r.bp[0x30 + 2 * m2] & 0xFFFF) + 1);
        s.texdims[m2][3] = int32_t((r.bp[0x31 + 2 * m2] & 0xFFFF) + 1);
    }
    std::memcpy(s.tev_regs, g_tev_regs, sizeof g_tev_regs);
    std::memcpy(s.konst, g_konst, sizeof g_konst);
    // Indirect matrices: 11-bit signed S0.10 entries; the scale is 2^(scale - 17), its 6 bits two in
    // each of A, B and C (bits 22-23).
    for (int i = 0; i < 3; ++i) {
        const uint32_t A = r.bp[0x06 + 3 * i], B = r.bp[0x07 + 3 * i], C = r.bp[0x08 + 3 * i];
        const auto s11 = [](uint32_t v) { return int32_t(v << 21) >> 21; };
        const int scale = int(((A >> 22) & 3) | (((B >> 22) & 3) << 2) | (((C >> 22) & 3) << 4));
        s.indmtx[2 * i][0] = s11(A), s.indmtx[2 * i][1] = s11(B), s.indmtx[2 * i][2] = s11(C);
        s.indmtx[2 * i + 1][0] = s11(A >> 11), s.indmtx[2 * i + 1][1] = s11(B >> 11), s.indmtx[2 * i + 1][2] = s11(C >> 11);
        s.indmtx[2 * i][3] = 17 - scale;
    }
    // Fog (libogc's GX_SetFog and GX_SetFogRangeAdj, US 6,580,430).
    {
        // A and C: a sign, 8 bits of exponent and 11 of mantissa, a single's highest 20 bits.
        const auto top20 = [&](uint32_t reg) { return as_float((r.bp[reg] & 0xFFFFF) << 12); };
        s.fog[0][0] = top20(0xEE);
        s.fog[0][1] = top20(0xF1);
        s.misc[0][0] = int32_t(r.bp[0xEF] & 0xFFFFFF);  // B's magnitude
        s.misc[0][1] = int32_t(r.bp[0xF0] & 31);        // and its shift
        const uint32_t color = r.bp[0xF2];
        for (unsigned i = 0; i < 3; ++i) s.misc[1][i] = int32_t((color >> (16 - 8 * i)) & 255);
        // The range adjustment's centre column, in EFB pixels: the register's less the scissor box's
        // offset, which holds half of what it means. (Each is 342 more, and those cancel.)
        s.fog[0][2] = float(int32_t(r.bp[0xE8] & 0x3FF) - 2 * int32_t(r.bp[0x59] & 0x3FF));
        s.fog[0][3] = 0.0f;
        // Its table: ten factors in 4.8 fixed point (GX_InitFogAdjTable), two to a register, the low half first.
        for (unsigned i = 0; i < 10; ++i)
            s.fog_range[i / 4][i % 4] = float((r.bp[0xE9 + i / 2] >> (12 * (i % 2))) & 0xFFF) / 256.0f;
    }
    // Z texture bias.
    s.misc[2][0] = int32_t(r.bp[0xF4] & 0xFFFFFF);
}

// ---- pipeline state

constexpr uint8_t kSrcFactor[8] = {0, 1, 4, 5, 6, 7, 8, 9};  // GX source factors as Vulkan's
constexpr uint8_t kDstFactor[8] = {0, 1, 2, 3, 6, 7, 8, 9};

PipelineKey pipeline_key(const uint32_t* bp, bool& alpha_target) {
    PipelineKey k;
    const uint32_t blend = bp[0x41], pe = bp[0x43], dst_alpha = bp[0x42];
    alpha_target = (pe & 7) == 1;  // RGBA6_Z24
    const bool color_update = (blend >> 3) & 1;
    const bool alpha_update = ((blend >> 4) & 1) && alpha_target;
    const bool constant_alpha = ((dst_alpha >> 8) & 1) && alpha_update;
    uint8_t src = 1, dst = 0, src_a = 1, dst_a = 0;
    // Subtract (bit 11) blends whether or not blending is on (bit 0): it comes first on the hardware.
    if ((blend & 1) || ((blend >> 11) & 1)) {
        k.blend = 1;
        if ((blend >> 11) & 1) {  // subtract: dst - src, factors one
            k.op = k.op_alpha = 2;  // VK_BLEND_OP_REVERSE_SUBTRACT
            src = dst = src_a = dst_a = 1;
            if (constant_alpha) k.op_alpha = 0, src_a = 1, dst_a = 0;
        } else {
            unsigned s = (blend >> 8) & 7, d = (blend >> 5) & 7;
            if (!alpha_target) {  // no destination alpha: it reads as 1
                if (s == 6) s = 1;
                else if (s == 7) s = 0;
                if (d == 6) d = 1;
                else if (d == 7) d = 0;
            }
            src = kSrcFactor[s];
            dst = kDstFactor[d];
            const unsigned sa = s == 2 ? 6 : s == 3 ? 7 : s;  // colour factors become alpha factors
            const unsigned da = d == 2 ? 4 : d == 3 ? 5 : d;
            src_a = kSrcFactor[sa];
            dst_a = kDstFactor[da];
            if (constant_alpha) {
                // The frame buffer's alpha is the constant (BP 0x42), while the colour still blends
                // by the TEV's alpha: that alpha from dual-source blending's second source (gx.frag's
                // factor; renderer.cpp's single_source where the device has none).
                src_a = 1, dst_a = 0;
                const auto second = [](uint8_t f) {
                    return f == 6 ? uint8_t(17) : f == 7 ? uint8_t(18) : f;  // SRC_ALPHA, ONE_MINUS_SRC_ALPHA: their SRC1 forms
                };
                src = second(src), dst = second(dst);
            }
        }
    } else if ((blend >> 1) & 1) {
        const unsigned op = (blend >> 12) & 15;
        if (op != 3) k.logic = uint8_t(op + 1);  // anything but copy (the renderer says if it has to approximate)
    }
    k.src = src, k.dst = dst, k.src_alpha = src_a, k.dst_alpha = dst_a;
    k.write_mask = uint8_t((color_update ? 7 : 0) | (alpha_update ? 8 : 0));
    return k;
}

// Whether GX's alpha test (BP 0xF3: two compares, bits 16-18 and 19-21, combined by bits 22-23)
// can fail for some alpha: not when it always passes whatever the alpha is.
bool alpha_test_can_fail(uint32_t at) {
    const uint32_t a = (at >> 16) & 7, b = (at >> 19) & 7;  // 7 always, 0 never
    switch ((at >> 22) & 3) {
        case 0: return !(a == 7 && b == 7);
        case 1: return !(a == 7 || b == 7);
        case 2: return !((a == 7 && b == 0) || (a == 0 && b == 7));
        default: return !((a == 7 && b == 7) || (a == 0 && b == 0));
    }
}

// One axis of the scissor and viewport, in EFB pixels: the registers' coordinates less the box offset
// (each holds 342 more than it means, and those cancel).
struct Axis {
    int first = 0, last = 0;         // the scissor's part inside the picture, `last` just outside it
    double corner = 0, length = 0;   // the viewport's lower edge, and how far it reaches from there
};
// `from`, `to`: the scissor's first and last pixels; `centre`, `half`: the viewport's registers.
Axis place_axis(int from, int to, int offset, float centre, float half, int picture) {
    Axis a;
    a.length = 2.0 * std::fabs(double(half));
    const double low = double(centre) - std::fabs(double(half));
    int chosen = offset;
    if (from <= to) {
        // Positions repeat every 1024 pixels (observed), so the box can show in the picture at more
        // than one place, a different offset each. The one drawn is that with most of the viewport in
        // it, then the longest, then the lowest offset: the highest place, so they are tried from there.
        const int size = to - from + 1;
        double most = -1;
        for (int at = (from - offset) & 1023; at + size > 0; at -= 1024) {
            const int first = std::max(at, 0), last = std::min(at + size, picture);
            if (first >= last) continue;
            const double view = low - (from - at);
            const double start = view > first ? view : first, stop = view + a.length < last ? view + a.length : last;
            const double shared = stop > start ? stop - start : 0;
            if (shared < most || (shared == most && last - first <= a.last - a.first)) continue;
            most = shared, a.first = first, a.last = last, chosen = from - at;
        }
    }
    a.corner = low - chosen;
    return a;
}
// Most draws have the same view as the draw before, so the last answer is kept, with all that it was
// worked out from: a register read below has to be in `from`.
struct KeptView {
    uint32_t from[9] = {};
    bool known = false;
    float viewport[6] = {};
    int32_t scissor[4] = {};
};
thread_local KeptView g_last_view;
void viewport_and_scissor(const Registers& r, Draw& d) {
    KeptView& kept = g_last_view;
    const uint32_t from[9] = {r.xf[0x101A], r.xf[0x101B], r.xf[0x101C], r.xf[0x101D], r.xf[0x101E], r.xf[0x101F], r.bp[0x20], r.bp[0x21], r.bp[0x59]};
    if (kept.known && std::equal(std::begin(from), std::end(from), std::begin(kept.from))) {
        std::copy_n(kept.viewport, 6, d.viewport), std::copy_n(kept.scissor, 4, d.scissor);
        return;
    }
    const uint32_t first = r.bp[0x20], last = r.bp[0x21], box = r.bp[0x59];
    const auto low11 = [](uint32_t v) { return int(v & 0x7FF); };
    const auto xf = [&r](unsigned reg) { return as_float(r.xf[reg]); };
    Axis x = place_axis(low11(first >> 12), low11(last >> 12), 2 * int(box & 0x3FF), xf(0x101D), xf(0x101A), 640);
    Axis y = place_axis(low11(first), low11(last), 2 * int((box >> 10) & 0x3FF), xf(0x101E), xf(0x101B), 528);
    if (x.first == x.last || y.first == y.last) {  // nothing to draw in: the viewport by the offset as it is
        x = place_axis(1, 0, 2 * int(box & 0x3FF), xf(0x101D), xf(0x101A), 640);
        y = place_axis(1, 0, 2 * int((box >> 10) & 0x3FF), xf(0x101E), xf(0x101B), 528);
    }
    const int32_t scissor[4] = {x.first, y.first, x.last - x.first, y.last - y.first};
    std::copy_n(scissor, 4, d.scissor);

    // Depth: the registers in 1/2^24ths. A range Vulkan can't have is the vertex shader's to map
    // (pixel_center), over all of the host's; for a negative one the ends change places (observed).
    const float range = xf(0x101C), far_plane = xf(0x101F);
    constexpr float kFull = 16777215.0f, kUnit = 1.0f / 16777216.0f;
    float at_near = far_plane * kUnit, at_far = (far_plane - range) * kUnit;
    if (!(range >= 0 && range <= far_plane && far_plane <= kFull)) {  // (NaN too)
        at_near = kFull * kUnit, at_far = 0;
        if (range < 0) std::swap(at_near, at_far);
    }
    const float viewport[6] = {float(x.corner), float(y.corner), float(x.length), float(y.length), at_near, at_far};
    std::copy_n(viewport, 6, d.viewport);
    std::copy_n(from, 9, kept.from), std::copy_n(viewport, 6, kept.viewport), std::copy_n(scissor, 4, kept.scissor);
    kept.known = true;
}

// ---- textures for a draw

void bind_textures(const Registers& r, Draw& d) {
    for (auto& t : d.textures) t = -1;
    const uint32_t gen = r.bp[0x00];
    // (Four indirect stages at most: a bad count read no stage's bits, or shifted past 31.)
    const unsigned stages = ((gen >> 10) & 15) + 1, ind_stages = std::min((gen >> 16) & 7, 4u);
    bool used[8] = {};
    for (unsigned s = 0; s < stages; ++s) {
        const uint32_t order = r.bp[0x28 + s / 2] >> ((s & 1) ? 12 : 0);
        if ((order >> 6) & 1) used[order & 7] = true;
    }
    for (unsigned i = 0; i < ind_stages; ++i) used[(r.bp[0x27] >> (6 * i)) & 7] = true;
    for (unsigned m = 0; m < 8; ++m) {
        if (!used[m]) continue;
        uint32_t w, h;
        d.textures[m] = texture_for(r.bp, m, *g_frame, w, h);
        const uint32_t mode0 = r.bp[(m < 4 ? 0x80 : 0xA0) + m % 4], mode1 = r.bp[(m < 4 ? 0x84 : 0xA4) + m % 4];
        Sampler& s = d.samplers[m];
        s.wrap_s = uint8_t(mode0 & 3);
        s.wrap_t = uint8_t((mode0 >> 2) & 3);
        s.mag_linear = uint8_t((mode0 >> 4) & 1);
        s.mip = uint8_t((mode0 >> 5) & 3);
        s.min_linear = uint8_t((mode0 >> 7) & 1);
        s.lod_bias = int8_t((mode0 >> 9) & 0xFF);
        s.min_lod = uint8_t(mode1 & 0xFF);
        s.max_lod = uint8_t((mode1 >> 8) & 0xFF);
        s.max_aniso = uint8_t(std::min<uint32_t>((mode0 >> 19) & 3, 2));
        if (s.wrap_s == 3) s.wrap_s = 0;
        if (s.wrap_t == 3) s.wrap_t = 0;
    }
}

// ---- the frame queue

// Never destroyed: the GPU thread (detached) may be waiting in submit() at exit,
// where glibc's pthread_cond_destroy would block (see gpu.cpp).
std::mutex& g_queue_lock = *new std::mutex;
qilin::rt::FineCondition& g_queue_cv = *new qilin::rt::FineCondition;
std::deque<std::unique_ptr<Frame>> g_queue;
// Published only on empty/nonempty transitions, under g_queue_lock.
std::atomic<bool> g_queue_ready{false};
bool g_rendering = false, g_alone = false;

}  // namespace

void set_rendering(bool on, bool alone) {
    std::lock_guard l(g_queue_lock);
    g_rendering = on, g_alone = alone;
}

// (Never destroyed, as g_queue_lock.)
static std::mutex& g_images_lock = *new std::mutex;
static TextureImages g_images{};

void set_texture_images(const TextureImages* hooks, void* owner) {
    std::lock_guard l(g_images_lock);
    if (hooks) g_images = *hooks;
    else if (g_images.owner == owner) g_images = TextureImages{};
}
static void drop_texture_images(Frame& frame) {
    bool any = false;
    for (const Texture& t : frame.textures) any |= t.made != 0;
    if (!any) return;
    std::lock_guard l(g_images_lock);
    for (Texture& t : frame.textures)
        if (t.made && g_images.drop) g_images.drop(g_images.owner, t);
}

void submit(std::unique_ptr<Frame> frame) {
    if (!frame->textures.empty()) {
        std::lock_guard l(g_images_lock);
        if (g_images.make)
            for (Texture& t : frame->textures) g_images.make(g_images.owner, t);
    }
    std::unique_lock l(g_queue_lock);
    if (!g_rendering) {
        l.unlock();
        drop_texture_images(*frame);
        kept_geometry().done(frame->kept_number);
        return;
    }
    // Two frames ahead at most: the CPU waits, as it does on a full FIFO.
    const uint64_t t0 = now_ns();
    g_queue_cv.wait(l, [] { return g_queue.size() < 2 || !g_rendering || g_alone; });
    g_stats.wait_ns.fetch_add(now_ns() - t0, std::memory_order_relaxed);
    g_queue.push_back(std::move(frame));
    if (g_queue.size() == 1) g_queue_ready.store(true, std::memory_order_release);
    g_queue_cv.notify_all();
}

static std::vector<std::unique_ptr<Frame>> g_spare_frames;  // drawn, to reuse (under g_queue_lock)

void recycle_frame(std::unique_ptr<Frame> frame) {
    if (!frame) return;
    drop_texture_images(*frame);
    kept_geometry().done(frame->kept_number);
    frame->clear();
    std::lock_guard l(g_queue_lock);
    if (g_spare_frames.size() < 3) g_spare_frames.push_back(std::move(frame));
}

static std::unique_ptr<Frame> spare_frame() {
    std::lock_guard l(g_queue_lock);
    if (g_spare_frames.empty()) return std::make_unique<Frame>();
    auto f = std::move(g_spare_frames.back());
    g_spare_frames.pop_back();
    return f;
}

std::unique_ptr<Frame> next_frame(unsigned timeout_ms, bool (*stop)()) {
    if (timeout_ms == 0 && !g_queue_ready.load(std::memory_order_acquire)) return nullptr;
    std::unique_lock l(g_queue_lock);
    if (g_queue.empty() && timeout_ms)
        g_queue_cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [stop] { return !g_queue.empty() || (stop && stop()); });
    if (g_queue.empty()) return nullptr;
    auto f = std::move(g_queue.front());
    g_queue.pop_front();
    if (g_queue.empty()) g_queue_ready.store(false, std::memory_order_release);
    g_queue_cv.notify_all();
    return f;
}

void wake_frame_waiter() {
    { std::lock_guard l(g_queue_lock); }  // (a waiter is either before its look at `stop` or waiting: not between)
    g_queue_cv.notify_all();
}

void state_changed() { g_dirty = true, g_parts = kPartAll; }
void matrix_loaded(uint32_t address, const uint32_t* words, uint32_t tag, const float* view, uint32_t id, uint8_t context) {
    Frame& f = *g_frame;
    if (view) {
        // The frame's views, each once: a handful (the scene's camera, and whatever else is drawn under).
        uint16_t found = kNoView;
        if (g_view != kNoView && std::memcmp(f.views[g_view].m, view, 48) == 0) found = g_view;
        for (size_t i = 0; found == kNoView && i < f.views.size(); ++i)
            if (std::memcmp(f.views[i].m, view, 48) == 0) found = uint16_t(i);
        if (found == kNoView && f.views.size() < 64) {
            found = uint16_t(f.views.size());
            View& v = f.views.emplace_back();
            std::memcpy(v.m, view, 48);
            v.has_projection = false;
        }
        g_view = found;
    }
    if (address % 12 != 0 || address / 12 >= kMatrixSlots) return;  // a texture matrix, or not a whole slot
    Load& l = f.loads.emplace_back();
    l.tag = tag, l.id = id, l.context = context, l.slot = uint16_t(address / 12), l.view = g_view;
    std::memcpy(l.mv, words, 48);
    g_slot_load[l.slot] = uint32_t(f.loads.size() - 1);
    g_dirty = true, g_parts |= kPartPos;  // (the same matrix again is still another load: the state's info changes)
}
void xf_changed(uint32_t address, uint32_t count) {
    const uint32_t end = address + count;
    const auto overlaps = [&](uint32_t lo, uint32_t hi) { return address < hi && end > lo; };
    // A partial or untagged write supersedes the old object's load too.
    // Full tagged loads follow this call and install their new provenance.
    const uint32_t slot_end = std::min(end, 12 * kMatrixSlots);
    if (address < slot_end)
        for (unsigned slot = address / 12; slot <= (slot_end - 1) / 12; ++slot)
            g_slot_load[slot] = kNoLoad;
    uint32_t parts = 0;
    if (overlaps(0x000, 0x100)) parts |= kPartPos, g_pos_lo = std::min(g_pos_lo, address), g_pos_hi = std::max(g_pos_hi, std::min(end, 0x100u));
    if (overlaps(0x400, 0x460)) {
        parts |= kPartNormal;
        g_normal_lo = std::min(g_normal_lo, (std::max(address, 0x400u) - 0x400u) / 3);
        g_normal_hi = std::max(g_normal_hi, (std::min(end, 0x460u) - 0x400u + 2) / 3);
    }
    if (overlaps(0x500, 0x600)) parts |= kPartPost;
    if (overlaps(0x600, 0x680)) parts |= kPartLights;
    if (overlaps(0x1000, 0x1060)) parts |= kPartXfRegs;
    if (parts) g_dirty = true, g_parts |= parts;  // the rest of XF memory isn't in the state
}

// The frame's last packet is a draw of triangles that the next primitive may join
// (record_primitive_timed; Mario Kart: Double Dash QilinRecomp's): its place in the frame's draws,
// what the vertices of a primitive joining it must be like, and the matrix row its tag came from.
static struct {
    bool valid = false;
    uint32_t draw = 0, has = 0;
    bool small = false;
    uint32_t row = 0;
} g_join;
static const bool g_join_on = [] { const char* e = std::getenv("RP_JOIN"); return !(e && *e == '0'); }();  // RP_JOIN=0: a draw a primitive
static bool g_capture_next = false;
void mark_captured_frame() { g_capture_next = true; }
static uint32_t g_primitive_serial = 0;
void set_primitive_serial(uint32_t n) { g_primitive_serial = n; }
bool g_dff_use = false;
void (*g_dff_use_hook)(uint32_t, uint32_t) = nullptr;
static void record_copy_timed(const Registers& r, uint32_t command);

void record_copy(const Registers& r, uint32_t command) { record_copy_timed(r, command); }

#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_RECORDER_OUT_OF_LINE __declspec(noinline)
#else
#define QILIN_RECORDER_OUT_OF_LINE [[gnu::noinline]]
#endif
// (Flags read once, at start: as function statics each primitive paid for their guard.)
static const bool g_force_full = [] {  // RP_FULL_VERTICES=1: always the full layout (tests both)
    const char* e = std::getenv("RP_FULL_VERTICES");
    return e && *e && *e != '0';
}();
// RP_CHECK_DECODE: the state built from the one before is the same as one built whole. (Out of
// line: its two 5 KB states on record_primitive_timed's stack had every primitive probe the stack.)
QILIN_RECORDER_OUT_OF_LINE static void check_state_built(const Registers& r, const Frame& f, uint32_t parts) {
    State whole, kept;
    build_state(r, whole, kPartAll);
    f.states.resolve(f.states.size() - 1, kept);
    if (std::memcmp(&whole, &kept, sizeof whole) != 0)
        rt::fatal(nullptr, "RP_CHECK_DECODE: a state built from the one before differs (parts %X)", parts);
}

// The compact layout when nothing needs the rest: no tangents or binormals
// in the format, and none sent before (emboss texgen reads the last ones),
// and no texture coordinates past the fourth. Decoding can't change the
// answer: the last tangents only change in a format that has them.
constexpr uint32_t kBig = kHasTangent | kHasBinormal | (((1u << (8 - kSmallUvs)) - 1) * (kHasUv0 << kSmallUvs));
// A primitive of a format the plans can't decode, by the general reader into the frame's vertices:
// where they begin. (Out of line, with its thread_local: the usual path pays for neither.)
QILIN_RECORDER_OUT_OF_LINE static uint32_t read_general(const Registers& r, const Format& fmt, const uint8_t* data, uint32_t count,
                                                        Frame& f, uint32_t& has, bool& small) {
    thread_local std::vector<Vertex> decoded;
    decoded.resize(count);
    for (uint32_t i = 0; i < count; ++i) data += read_vertex(r, fmt, data, decoded[i], has);
    small = !g_force_full && !(has & kBig) && !g_has_carried_nbt;
    uint32_t first;
    if (small) {
        first = uint32_t(f.small.size());
        f.small.resize(first + count);
        for (uint32_t i = 0; i < count; ++i) {
            const Vertex& v = decoded[i];
            SmallVertex& o = f.small[first + i];
            std::memcpy(o.pos, v.pos, 12);
            std::memcpy(o.normal, v.normal, 12);
            std::memcpy(o.color0, v.color0, 4);
            std::memcpy(o.color1, v.color1, 4);
            std::memcpy(o.uv, v.uv, sizeof o.uv);
            std::memcpy(o.matrices, v.matrices, 12);
        }
    } else {
        first = uint32_t(f.vertices.size());
        f.vertices.append(decoded.data(), count);
    }
    return first;
}

// The indices that draw vertices [base, base + n) of triangle type `kind` as a list (0, 1 quads,
// 2 triangles, 3 a strip, 4 a fan): how many, and written at o.
QILIN_RECORDER_INLINE size_t triangle_indices(unsigned kind, uint32_t n) {
    switch (kind) {
        case 0: case 1: return size_t(n / 4) * 6;
        case 2: return size_t(n / 3) * 3;
        default: return n < 3 ? 0 : size_t(n - 2) * 3;
    }
}
QILIN_RECORDER_INLINE void write_triangles(uint32_t* o, unsigned kind, uint32_t base, uint32_t n) {
    switch (kind) {
        case 0: case 1: {  // quads (and the second quad type)
            for (uint32_t i = 0; i + 3 < n; i += 4, o += 6) {
                const uint32_t v = base + i;
                o[0] = v, o[1] = v + 1, o[2] = v + 2, o[3] = v, o[4] = v + 2, o[5] = v + 3;
            }
            break;
        }
        case 2: {  // triangles
            for (uint32_t i = 0; i < n / 3 * 3; ++i) o[i] = base + i;
            break;
        }
        case 3: {  // strip: every other triangle's first two vertices swapped, so all wind alike
            if (n < 3) break;
            const uint32_t triangle_count = n - 2;
            uint32_t i = 0;
            for (; i + 1 < triangle_count; i += 2, o += 6) {
                const uint32_t v = base + i;
                o[0] = v, o[1] = v + 1, o[2] = v + 2;
                o[3] = v + 2, o[4] = v + 1, o[5] = v + 3;
            }
            if (i < triangle_count) {
                const uint32_t v = base + i;
                o[0] = v, o[1] = v + 1, o[2] = v + 2;
            }
            break;
        }
        default: {  // fan
            for (uint32_t i = 1; i + 1 < n; ++i, o += 3) o[0] = base, o[1] = base + i, o[2] = base + i + 1;
            break;
        }
    }
}
// The same, added to the frame's.
static void add_triangles(PodBuffer<uint32_t>& ix, unsigned kind, uint32_t base, uint32_t n) {
    write_triangles(ix.grow(triangle_indices(kind, n)), kind, base, n);
}

QILIN_RECORDER_OUT_OF_LINE static void new_draw(const Registers& r, Frame& f, unsigned type, uint32_t first, uint32_t count,
                                                uint32_t has, bool small, uint32_t row);
constexpr unsigned kRunDraw = 8;  // new_draw's `type` for a kept run: `first` and `count` are its indices in the kept geometry

// (Forced inline into record_primitive: the two calls a primitive, and their frames, were 3% of recording a
// frame of 20,000 primitives.)
QILIN_RECORDER_INLINE static void record_primitive_timed(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count,
                                                         const VertexDecoder* known) {
    if (count == 0) return;
    Frame& f = *g_frame;
    const VertexDecoder& decoder = known ? *known : vertex_decoder(r, opcode & 7);
    const Format& fmt = decoder.format;
    const Plan& plan = decoder.plan;
    uint32_t has = 0;
    if (g_dff_use) [[unlikely]]
        std::fill(std::begin(g_use_lo), std::end(g_use_lo), ~0u), std::fill(std::begin(g_use_hi), std::end(g_use_hi), 0u);
    bool small;
    uint32_t first;
    if (plan.usable) {  // straight into the frame's vertices
        has = plan.has;
        small = !g_force_full && !(has & kBig) && !g_has_carried_nbt;
        // (The layout's own decoder called straight when nothing checks, counts or captures the vertices:
        // through decode_checked and decode_best, whose frame held the general decoder's, was 4% of
        // recording a frame of 20,000 primitives.)
        bool plain = !g_check_decode && !g_count_layouts && !g_dff_use, gpu = false;
        if (small) {
            first = uint32_t(f.small.size());
            f.small.resize(first + count);
            // RP_GPU_VERTICES=1: left to the GPU where it can take them (the HUD's question asked again
            // only when a register a draw's state reads changed). With RP_CHECK_DECODE, decoded here too
            // and the run checked against it.
            if (g_gpu_vertices && plan.gpu_n && !g_count_layouts && !g_dff_use && g_gpu_device.load(std::memory_order_relaxed)) {
                if (g_dirty || !g_hud_known) g_hud_reads = hud_reads(r), g_hud_known = true;
                if (g_hud_reads) ++g_gpu_counts.hud;
                else if (record_gpu_run(r, decoder, data, count, first, f)) {
                    if (g_check_decode) [[unlikely]] {
                        decode_checked(r, fmt, plan, data, count, f.small.data() + first);
                        check_gpu_run(f, first, count);
                    }
                    gpu = true;
                }
            } else if (g_gpu_vertices) ++g_gpu_counts.layout;
            if (!gpu) {
                settle_normal();
                if (plain && plan.fused_small) [[likely]] data += plan.fused_small(r, fmt, plan, data, count, f.small.data() + first);
                else data += decode_checked(r, fmt, plan, data, count, f.small.data() + first);
            }
        } else {
            settle_normal();
            if (g_gpu_vertices) ++g_gpu_counts.layout;
            first = uint32_t(f.vertices.size());
            f.vertices.resize(first + count);
            if (plain && plan.fused_full) data += plan.fused_full(r, fmt, plan, data, count, f.vertices.data() + first);
            else data += decode_checked(r, fmt, plan, data, count, f.vertices.data() + first);
        }
    } else {  // the general reader (rare formats), then the layout
        if (((fmt.vcd_lo >> 9) & 3) == 0) {
            // A vertex format without a position (a vertex descriptor left wild): nothing to draw,
            // said once, where it stopped the game. The command decoder steps over its bytes itself.
            static std::atomic<bool> said{false};
            if (!said.exchange(true, std::memory_order_relaxed)) rt::log("gx: a primitive in a vertex format without a position: left out");
            return;
        }
        settle_normal();
        if (g_gpu_vertices) ++g_gpu_counts.layout;
        first = read_general(r, fmt, data, count, f, has, small);
    }
    if (g_dff_use) [[unlikely]]
        for (unsigned a = 0; a < 16; ++a)
            if (g_use_lo[a] < g_use_hi[a]) dff_use_memory(r.cp[0xA0 + a] + g_use_lo[a], g_use_hi[a] - g_use_lo[a]);
    auto& ix = f.indices;
    const unsigned type = (opcode >> 3) & 7;
    // A primitive drawn with exactly the state of the draw before it joins that draw (Mario Kart:
    // Double Dash QilinRecomp's): no register the state reads was written in between (g_dirty),
    // no copy came between, its vertices are of the same kind, and its position matrix row is the
    // same (the draw's tag). The joined draw is an indexed triangle list, in the primitives' order.
    // (Not while RP_DFF captures, which numbers draws by primitive; RP_JOIN=0 gives every
    // primitive its own draw.)
    const uint32_t row = r.cp[0x30] & 63;
    if (g_join_on && type <= 4 && !g_dirty && g_join.valid && g_join.has == has && g_join.small == small && g_join.row == row &&
        !g_dff_use && !f.packets.empty() && f.packets.back().kind == Packet::kDraw && f.packets.back().index == g_join.draw) {
        // (The indices written inline, the room made once: as calls, 4.6% of recording Baseball.)
        Draw& d = f.draws[g_join.draw];
        const size_t added = triangle_indices(type, count);
        if (d.direct) [[unlikely]] {  // the first to join it: its own vertices as indices
            const uint32_t v0 = d.first_index, n = d.index_count;
            const unsigned kind = d.direct == 2 ? 3 : 2;
            const size_t own = triangle_indices(kind, n);
            d.first_index = uint32_t(ix.size());
            uint32_t* o = ix.grow(own + added);
            write_triangles(o, kind, v0, n);
            write_triangles(o + own, type, first, count);
            d.direct = 0;
        } else {
            write_triangles(ix.grow(added), type, first, count);
        }
        d.index_count = uint32_t(ix.size()) - d.first_index;
        return;
    }
    new_draw(r, f, type, first, count, has, small, row);
}

// (Timed by the command loop a batch of commands at a time, gpu.cpp's consume: two clock readings for
// each primitive cost about as much as recording one of a few vertices.)
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count) {
    g_last_decoder = nullptr;  // (any registers: the command decoder's next primitive looks its decoder up again)
    record_primitive_timed(r, opcode, data, count, nullptr);
}
// (With the CP registers unchanged since the primitive before, its decoder holds when the vertex format
// is the same: comparing its 31 registers was 3% of recording a frame of 20,000 primitives.)
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count, uint32_t serial, bool cp_unchanged) {
    g_primitive_serial = serial;
    const VertexDecoder* known = cp_unchanged && g_last_decoder == &g_decoders[opcode & 7] ? g_last_decoder : nullptr;
    record_primitive_timed(r, opcode, data, count, known);
    g_last_decoder = count ? &g_decoders[opcode & 7] : nullptr;  // (none is looked up for no vertices)
}

// ---- runs of primitives kept decoded
//
// Nearly every vertex the family's games draw is in a display list made when a model was loaded: a Step
// Class frame of Wii Fit reads 100,000 vertices from them, the same ones each frame, and a crowd's figure
// twenty times in one. A run (the primitives of one vertex format that follow each other in a
// list; a skinned model's lists load matrices between theirs) is decoded once, with the
// triangles its primitives make, and kept with the bytes it was made from: the commands, and what
// they name of the vertex arrays. Drawn again, those bytes are checked against memory (a few
// percent of the decoding they save), and the draw names the vertices where they lie, in the
// geometry kept for all frames (kept_geometry.hpp): nothing is decoded, copied into the frame or
// uploaded again. A run is kept from its second
// time on; one whose bytes changed is decoded as before and waits longer each time to be kept
// again. The draws and their pictures are the same either way. RP_KEEP_LISTS=0 keeps none.
namespace {
const bool g_keep_runs = [] { const char* e = std::getenv("RP_KEEP_LISTS"); return !(e && *e == '0') && !g_force_full; }();
constexpr uint32_t kFewestKept = 12;             // vertices; fewer are decoded sooner than looked up
constexpr size_t kMostRunBytes = 32u << 20;      // the bytes runs were made from, in all; past it no more are kept until some go
constexpr size_t kMostRuns = 16384;
constexpr uint64_t kRunFrames = 600;             // kept this long unused
constexpr uint64_t kFullFrames = 120;            // with no room left, asked for again after as many
struct KeptRun {
    // What it was decoded under: its place in memory, the format, the matrix indices the vertices take
    // where they have none, and base and stride of each array it reads.
    std::array<uint32_t, 32> key{};
    uint32_t keys = 0;
    bool kept = false, never = false;
    uint8_t failed = 0;        // times its bytes had changed
    uint64_t retry = 0;        // the frame from which it may be kept (again)
    uint64_t used = 0;         // the last frame it was asked for in
    std::vector<uint8_t> commands, elements;  // the bytes it was made from
    struct Span {
        const uint8_t* at;
        uint32_t bytes;
        uint64_t mark;         // the write watch's (texture.hpp), while `watched`
    } spans[12] = {};          // the arrays' elements, in memory, in `elements`' order
    bool watched = false;
    uint8_t false_alarms = 0;  // times a page of them was written and they weren't: watched again later each time
    uint64_t watch_from = 0;   // (the frame)
    uint64_t writes_seen = 0;  // guest_writes_seen when they were last known unwritten
    unsigned span_count = 0;
    uint32_t first_vertex = 0, vertices = 0;  // where they lie in the kept geometry
    uint32_t first_index = 0, indices = 0;
    float last_normal[3] = {};
    uint32_t primitives = 0, last_count = 0;
    uint8_t last_op = 0;
};
std::unordered_map<uint64_t, KeptRun>& g_runs = *new std::unordered_map<uint64_t, KeptRun>;  // by the key's hash
uint64_t g_run_frame = 1;
size_t g_run_bytes = 0;

void drop_run(KeptRun& k) {
    g_run_bytes -= k.commands.size() + k.elements.size();
    kept_geometry().release(KeptGeometry::kSmall, k.first_vertex, k.vertices, g_run_frame);
    kept_geometry().release(KeptGeometry::kIndices, k.first_index, k.indices, g_run_frame);
    k.kept = k.watched = false, k.span_count = 0;
    k.commands = {}, k.elements = {};
}
// The frame before was handed over, and the next one begins.
void runs_next_frame() {
    ++g_run_frame;
    kept_geometry().begin_frame(*g_frame, g_run_frame);
    if (g_run_frame % 128) return;
    for (auto it = g_runs.begin(); it != g_runs.end();) {
        if (it->second.used + kRunFrames >= g_run_frame) {
            ++it;
            continue;
        }
        if (it->second.kept) drop_run(it->second);
        it = g_runs.erase(it);
    }
}
// Whether the run's bytes are still those it was made from. The commands are compared (they are read
// from the copy made as the list was called). The arrays' elements needn't be read while the watch over
// guest memory has seen no write to their pages: Wii Fit's trainer is a thousand runs that each name
// elements all over the same arrays, and comparing them took as long as decoding.
bool run_unchanged(KeptRun& k, const uint8_t* p, size_t left) {
    if (k.commands.size() > left || !same_bytes(p, k.commands.data(), k.commands.size())) return false;
    const uint64_t seen = guest_writes_seen();  // (before the pages are asked for)
    if (k.watched) {
        if (seen == k.writes_seen) return true;
        bool written = false;
        for (unsigned i = 0; i < k.span_count && !written; ++i) written = guest_written_since(k.spans[i].at, k.spans[i].bytes, k.spans[i].mark);
        if (!written) {
            k.writes_seen = seen;
            return true;
        }
        k.watched = false;
        k.false_alarms = uint8_t(std::min(k.false_alarms + 1, 10));
        k.watch_from = g_run_frame + (uint64_t{1} << k.false_alarms);
    }
    const bool watch = g_run_frame >= k.watch_from && texture_watch_on();
    if (watch)  // (before they are compared: a write from now on is seen)
        for (unsigned i = 0; i < k.span_count; ++i) k.spans[i].mark = guest_protect(k.spans[i].at, k.spans[i].bytes);
    const uint8_t* e = k.elements.data();
    for (unsigned i = 0; i < k.span_count; e += k.spans[i++].bytes)
        if (!same_bytes(k.spans[i].at, e, k.spans[i].bytes)) return false;
    k.watched = watch, k.writes_seen = seen;
    return true;
}
// Decode the run at p and keep it. False: it stays as it was (never: it isn't worth it).
bool keep_run(const Registers& r, KeptRun& k, const VertexDecoder& decoder, const uint8_t* p, size_t left) {
    const Format& fmt = decoder.format;
    const Plan& plan = decoder.plan;
    // Its primitives.
    struct Primitive {
        uint32_t at, first, count;
        uint8_t type;
    };
    std::vector<Primitive> primitives;
    unsigned stride = 0;
    for (unsigned s = 0; s < plan.count; ++s) {
        const Step& st = plan.steps[s];
        const bool matrix = st.kind == Step::kPosMtx || st.kind == Step::kTexMtx;
        const unsigned direct = st.kind == Step::kNormal ? 3u * st.n * st.cs : st.kind == Step::kColor ? st.cs : unsigned{st.n} * st.cs;
        stride += matrix ? 1u : st.how == 1 ? direct : st.how - 1u;
    }
    size_t used = 0, triangles = 0;
    uint32_t vertices = 0;
    const unsigned vat = p[0] & 7;
    while (left - used >= 3) {
        const uint8_t op = p[used];
        if (op < 0x80 || op > 0xA7 || (op & 7u) != vat) break;
        const uint32_t count = be16(p + used + 1);
        if (left - used < 3 + size_t{count} * stride || vertices + count > (1u << 20)) break;
        const uint8_t type = (op >> 3) & 7;
        if (count) primitives.push_back({uint32_t(used + 3), vertices, count, type});
        vertices += count, triangles += triangle_indices(type, count);
        used += 3 + size_t{count} * stride;
        k.last_op = op, k.last_count = count;
    }
    if (vertices < kFewestKept || triangles == 0) {
        k.never = true;
        return false;
    }
    // No room: not asked for again (the run counted through, for nothing) before there may be some. Where the
    // geometry only grows between two frames, that is the next one.
    if (g_run_bytes > kMostRunBytes) {
        k.retry = g_run_frame + kFullFrames;
        return false;
    }
    KeptGeometry& kept = kept_geometry();
    const auto no_room = [&] { k.retry = g_run_frame + (kept.take_full() ? kFullFrames : 1); };
    const uint32_t first_vertex = kept.place(KeptGeometry::kSmall, vertices);
    if (first_vertex == KeptGeometry::kNone) {
        no_room();
        return false;
    }
    const uint32_t first_index = kept.place(KeptGeometry::kIndices, uint32_t(triangles));
    if (first_index == KeptGeometry::kNone) {
        kept.release(KeptGeometry::kSmall, first_vertex, vertices, 0);
        no_room();
        return false;
    }
    static PodBuffer<SmallVertex>& decoded = *new PodBuffer<SmallVertex>;
    static PodBuffer<uint32_t>& indices = *new PodBuffer<uint32_t>;
    decoded.resize(vertices), indices.resize(triangles);
    // Once to see which elements it reads (as a capture does), then those copied, then again: what is
    // kept is made from what the copy holds if memory still holds it at the end.
    std::fill(std::begin(g_use_lo), std::end(g_use_lo), ~0u), std::fill(std::begin(g_use_hi), std::end(g_use_hi), 0u);
    settle_normal();
    float before[3];
    std::memcpy(before, g_last_normal, 12);
    g_dff_use = true;
    for (const Primitive& x : primitives) decode_best(r, fmt, plan, p + x.at, x.count, decoded.data() + x.first);
    g_dff_use = false;
    k.commands.assign(p, p + used);
    k.elements.clear(), k.span_count = 0;
    for (unsigned a = 0; a < 12; ++a) {
        if (g_use_lo[a] >= g_use_hi[a]) continue;
        const uint8_t* at = fmt.arrays[a].host + g_use_lo[a];
        const uint32_t bytes = g_use_hi[a] - g_use_lo[a];
        k.spans[k.span_count++] = {at, bytes, 0};
        k.elements.insert(k.elements.end(), at, at + bytes);
    }
    for (const Primitive& x : primitives) decode_best(r, fmt, plan, p + x.at, x.count, decoded.data() + x.first);
    std::memcpy(k.last_normal, g_last_normal, 12);
    std::memcpy(g_last_normal, before, 12);
    uint32_t* o = indices.data();
    for (const Primitive& x : primitives) write_triangles(o, x.type, first_vertex + x.first, x.count), o += triangle_indices(x.type, x.count);
    k.primitives = uint32_t(primitives.size());
    kept.write(KeptGeometry::kSmall, first_vertex, decoded.data(), vertices);
    kept.write(KeptGeometry::kIndices, first_index, indices.data(), uint32_t(triangles));
    k.first_vertex = first_vertex, k.vertices = vertices, k.first_index = first_index, k.indices = uint32_t(triangles);
    g_run_bytes += k.commands.size() + k.elements.size();
    k.kept = true;
    const bool same = run_unchanged(k, p, left);
    if (!same) drop_run(k);  // (written meanwhile)
    return same;
}
// RP_CHECK_DECODE: a kept run's vertices are what decoding it now gives.
QILIN_RECORDER_OUT_OF_LINE void check_run(const Registers& r, const KeptRun& k, const VertexDecoder& decoder, const uint8_t* p) {
    settle_normal();
    float before[3];
    std::memcpy(before, g_last_normal, 12);
    std::vector<SmallVertex> now;
    size_t used = 0, first = 0;
    while (used < k.commands.size()) {
        const uint32_t count = be16(p + used + 1);
        now.resize(count);
        used += 3;
        if (count) used += decode_checked(r, decoder.format, decoder.plan, p + used, count, now.data());
        if (first + count > k.vertices || (count && std::memcmp(now.data(), kept_geometry().small() + k.first_vertex + first, count * sizeof(SmallVertex)) != 0))
            rt::fatal(nullptr, "RP_CHECK_DECODE: a kept run of %u primitives differs from its display list", k.primitives);
        first += count;
    }
    if (std::memcmp(k.last_normal, g_last_normal, 12) != 0) rt::fatal(nullptr, "RP_CHECK_DECODE: a kept run's last normal differs");
    std::memcpy(g_last_normal, before, 12);
}
}  // namespace

bool record_kept_run(const Registers& r, const uint8_t* p, size_t left, uint32_t address, uint32_t serial, bool cp_unchanged, RunDrawn& drawn) {
    if (!g_keep_runs || g_dff_use || ((p[0] >> 3) & 7) > 4) return false;
    const unsigned vat = p[0] & 7;
    const VertexDecoder& decoder = cp_unchanged && g_last_decoder == &g_decoders[vat] ? *g_last_decoder : vertex_decoder(r, vat);
    const Plan& plan = decoder.plan;
    // The compact layout's vertices with normals of their own: what a run gives then hangs on nothing before it.
    if (!plan.usable || !(plan.has & kHasNormal) || (plan.has & kBig) || g_has_carried_nbt) return false;
    std::array<uint32_t, 32> key;
    uint32_t keys = 0;
    const Format& fmt = decoder.format;
    for (const uint32_t w : {address, vat, fmt.vcd_lo, fmt.vcd_hi, fmt.a, fmt.b, fmt.c, decoder.matrix_a, decoder.matrix_b}) key[keys++] = w;
    for (unsigned a = 0; a < 12; ++a)
        if (fmt.arrays[a].any) key[keys++] = decoder.bases[a], key[keys++] = decoder.strides[a];
    if (keys > key.size() - 2) return false;
    uint64_t hash = keys;
    for (uint32_t i = 0; i < keys; ++i) hash = (hash ^ key[i]) * 0x9E3779B97F4A7C15ull, hash ^= hash >> 29;
    const auto found = g_runs.find(hash);
    if (found == g_runs.end()) {  // its first time: only remembered
        if (g_runs.size() >= kMostRuns) return false;
        KeptRun& k = g_runs[hash];
        k.key = key, k.keys = keys, k.used = g_run_frame;
        return false;
    }
    KeptRun& k = found->second;
    if (k.keys != keys || std::memcmp(k.key.data(), key.data(), keys * sizeof key[0]) != 0) return false;  // (another's hash)
    k.used = g_run_frame;
    if (k.never) return false;
    if (!k.kept) {
        if (g_run_frame < k.retry || !keep_run(r, k, decoder, p, left)) return false;
    } else if (!run_unchanged(k, p, left)) {
        drop_run(k);
        k.failed = uint8_t(std::min(k.failed + 1, 9));
        k.retry = g_run_frame + (uint64_t{1} << k.failed);
        return false;
    }
    if (g_check_decode) [[unlikely]] check_run(r, k, decoder, p);

    g_primitive_serial = serial;
    new_draw(r, *g_frame, kRunDraw, k.first_index, k.indices, plan.has, true, r.cp[0x30] & 63);
    std::memcpy(g_last_normal, k.last_normal, 12);
    g_pending_normal.pending = false;
    g_last_decoder = &g_decoders[vat];
    drawn = {k.commands.size(), k.primitives, k.vertices, k.last_count, k.last_op};
    return true;
}

// A primitive that begins a draw of its own (the state built again first where it changed).
static void new_draw(const Registers& r, Frame& f, unsigned type, uint32_t first, uint32_t count, uint32_t has, bool small, uint32_t row) {
    auto& ix = f.indices;
    if (g_dirty) {
        // From the frame's last state where there is one, redoing what changed.
        // (Into the state last built, then into the frame: only the blocks that differ are copied.)
        const uint32_t parts = f.states.empty() ? uint32_t(kPartAll) : g_parts;
        if (parts == kPartAll) build_whole(r, g_built), f.states.push(g_built);
        else f.states.push(g_built, build_changed(r, g_built, parts));
        if (g_check_decode && parts != kPartAll) [[unlikely]] check_state_built(r, f, parts);
        g_state = uint32_t(f.states.size() - 1);
        g_dirty = false, g_parts = 0;
        // Its info: the slots' loads and the view; the view's projection, if this is the first perspective one under it.
        StateInfo& info = f.state_info.emplace_back();
        std::memcpy(info.load, g_slot_load, sizeof info.load);
        info.view = g_view;
        // (The one that reaches farthest, if several are used under it: the scene's own, not a
        // close-up's; far = p5 / p4.)
        if (g_view != kNoView && r.xf[0x1026] == 0) {
            View& v = f.views[g_view];
            const float p4 = as_float(r.xf[0x1024]), p5 = as_float(r.xf[0x1025]);
            const float far_z = p4 != 0 ? std::fabs(p5 / p4) : 0.0f;
            const float had = v.has_projection && v.projection[4] != 0 ? std::fabs(v.projection[5] / v.projection[4]) : -1.0f;
            if (far_z > had) {
                std::memcpy(v.projection, r.xf + 0x1020, 24);
                v.has_projection = true;
            }
        }
    }
    Draw d{};
    d.state = g_state;
    d.has = has;
    d.first_index = uint32_t(f.indices.size());
    switch (type) {
        case 0: case 1: add_triangles(ix, type, first, count); break;  // quads
        // Lists and strips draw the vertices as they are, in order: no indices.
        // Vulkan's strips wind alternate triangles as GX's do (each odd
        // triangle's vertices are a rotation of GX's), and the shaders have no
        // flat inputs, so the provoking vertex doesn't matter.
        case 2: d.direct = 1, d.first_index = first, d.index_count = count / 3 * 3; break;    // triangles
        case 3: d.direct = 2, d.first_index = first, d.index_count = count >= 3 ? count : 0; break;  // strip
        case 4: add_triangles(ix, type, first, count); break;  // fan
        case 5: d.direct = 1, d.first_index = first, d.index_count = count / 2 * 2; break;            // lines
        case 6: d.direct = 2, d.first_index = first, d.index_count = count >= 2 ? count : 0; break;  // line strip
        case kRunDraw: d.kept = 1, d.first_index = first, d.index_count = count; break;
        default: d.direct = 1, d.first_index = first, d.index_count = count; break;                  // points
    }
    if (!d.direct && !d.kept) d.index_count = uint32_t(ix.size()) - d.first_index;
    if (d.index_count == 0) {  // nothing to draw; but the state may be new (g_dirty, above), so nothing joins the draw before it
        g_join.valid = false;
        return;
    }
    bool alpha_target;
    d.pipeline = pipeline_key(r.bp, alpha_target);
    d.pipeline.small_vertices = small;
    d.shape = shape_id(r.bp);
    f.alpha_target = alpha_target;
    d.pipeline.topology = type <= 4 || d.kept ? 0 : type <= 6 ? 1 : 2;
    d.line_width = uint8_t(r.bp[0x22] & 255);         // in sixths of a pixel
    d.point_size = uint8_t((r.bp[0x22] >> 8) & 255);
    static constexpr uint8_t kCull[4] = {0, 2, 1, 3};  // none, back, front, all as Vulkan's
    d.cull = d.pipeline.topology == 0 ? kCull[(r.bp[0x00] >> 14) & 3] : 0;
    const uint32_t z = r.bp[0x40];
    d.depth_test = z & 1;
    d.depth_func = uint8_t((z >> 1) & 7);  // GX's and Vulkan's compare ops number alike
    d.depth_write = (z >> 4) & 1;
    if ((r.bp[0x43] & 7) >= 3) d.depth_test = 0, d.depth_write = 0;  // no Z in this pixel format
    // Z textures change the depth written only when Z is compared after texturing
    // (BP 0x43 bit 6 clear); then the shader writes depth.
    if (((r.bp[0xF5] >> 2) & 3) != 0 && d.depth_test && !((r.bp[0x43] >> 6) & 1)) d.pipeline.depth_out = 1;
    // The Z test before texturing (BP 0x43 bit 6) with an alpha test that can fail: on the console
    // a pixel the alpha test then kills has already passed the Z test and written its depth (a
    // cut-out's leaves, a fence: what is drawn behind them later is hidden where they are clear,
    // which some effects rely on). In Vulkan a discarded pixel writes nothing, unless the tests
    // come before the shader.
    else if (d.depth_test && d.depth_write && ((r.bp[0x43] >> 6) & 1) && alpha_test_can_fail(r.bp[0xF3])) d.pipeline.depth_out = 2;
    viewport_and_scissor(r, d);
    bind_textures(r, d);
    d.primitive = g_primitive_serial;
    if (row % 3 == 0 && row / 3 < kMatrixSlots && g_slot_load[row / 3] != kNoLoad)
        d.tag = f.loads[g_slot_load[row / 3]].tag, d.context = f.loads[g_slot_load[row / 3]].context;
    f.packets.push_back({Packet::kDraw, uint32_t(f.draws.size())});
    g_join = {type <= 4, uint32_t(f.draws.size()), has, small, row};  // (nothing joins a kept run's: its indices end elsewhere)
    f.draws.push_back(d);
}

void bp_written(uint32_t reg, uint32_t value, bool changed) {
    if (reg == 0x66) textures_invalidated(), g_join.valid = false;  // (a texture may be new under the same registers)
    if (!changed) return;  // the state is what it was (commands are acted on by gpu.cpp either way)
    g_parts |= kPartBp;
    g_bp_dirty[(reg & 0xFF) / 64] |= 1ull << (reg % 64);
    if (reg >= 0xE0 && reg <= 0xE7) {  // TEV colour registers and konstants: 11-bit signed, the type bit says which
        const unsigned i = (reg - 0xE0) / 2;
        const bool konst = (value >> 23) & 1;
        int32_t(&dst)[4] = konst ? g_konst[i] : g_tev_regs[i];
        const auto s11 = [](uint32_t v) { return int32_t(v << 21) >> 21; };
        if (((reg - 0xE0) & 1) == 0) dst[0] = s11(value), dst[3] = s11(value >> 12);  // red, alpha
        else dst[2] = s11(value), dst[1] = s11(value >> 12);                       // blue, green
    }
    g_dirty = true;
}

// The TEV colour registers and konstants as the BP writes that would set them
// (register, then value with its type bit): one BP address holds either, so a
// snapshot of BP memory keeps only the one written last. A frame capture
// starts with these (gpu.cpp), the snapshot's own kind last.
void tev_register_writes(const Registers& r, uint32_t out[16]) {
    unsigned n = 0;
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned half = 0; half < 2; ++half) {
            const uint32_t reg = 0xE0 + 2 * i + half;
            const bool snapshot_konst = (r.bp[reg] >> 23) & 1;
            for (int pass = 0; pass < 2; ++pass) {
                const bool konst = pass == 0 ? !snapshot_konst : snapshot_konst;
                const int32_t* v = konst ? g_konst[i] : g_tev_regs[i];
                const uint32_t lo = uint32_t(half == 0 ? v[0] : v[2]) & 0x7FFu, hi = uint32_t(half == 0 ? v[3] : v[1]) & 0x7FFu;
                out[n++] = (reg << 24) | (konst ? 0x800000u : 0u) | (hi << 12) | lo;
            }
        }
}

// RGB8 (0) and RGBA6 (1) are two readings of one pixel's 24 bits, and the renderer turns
// its picture from one into the other. RGB565 (2, with 16-bit depth, the antialiased
// modes' format) lays a pixel out differently again, in a way with no source to check
// against: the picture is left as it is there, and said once. Z24 (3, set for a copy of the
// depth) and the YUV formats (4-7) leave the picture held as it was: it is turned when the EFB
// next takes RGB8 or RGBA6, if that reads it the other way (a game in RGB8 that copies depth and
// then draws in RGBA6; one in RGBA6 that copies depth and goes back is left alone, as before).
void record_pixel_format(uint32_t from, uint32_t to) {
    uint32_t& held = g_held_format;
    if (held == 0xFFu) held = from == 1 ? 1u : 0u;
    if ((from == 2 || to == 2) && from <= 2 && to <= 2) {
        static bool said = false;
        if (!said) rt::log("gx: the EFB's pixel format changes to or from RGB565 (%u to %u): what was drawn before is kept as it was (the console would reinterpret its bits)", from, to);
        said = true;
    }
    if (to > 1) return;
    if (from != 2 && held != to) {
        std::vector<Packet>& packets = g_frame->packets;
        // RGB8 read as RGBA6 and back with nothing in between is what it was: neither is made. (Punch-Out's
        // frames start so, for one. Not the other way round: true colour keeps more than RGBA6's bits.)
        // Nor with a depth the CPU reads in between, which is told by its place among the packets.
        const bool unread = g_frame->peeks.empty() || g_frame->peeks.back().at < packets.size();
        if (to == 0 && unread && !packets.empty() && packets.back().kind == Packet::kConvert && packets.back().index == 0) packets.pop_back();
        else packets.push_back({Packet::kConvert, held == 0 ? 0u : 1u});
    }
    held = to;
}

void record_tlut_load(const Registers& r, uint32_t command) {
    const uint32_t source = (r.bp[0x64] & 0xFFFFFF) << 5;
    const uint32_t tmem = (command & 0x3FF) << 9, bytes = ((command >> 10) & 0x7FF) * 32;
    load_tlut(source, tmem, bytes);
    g_join.valid = false;  // the same registers, another palette
}



static void record_copy_timed(const Registers& r, uint32_t command) {
    Frame& f = *g_frame;
    Copy c{};
    const uint32_t src = r.bp[0x49], size = r.bp[0x4A];
    c.src[0] = int32_t(src & 0x3FF);
    c.src[1] = int32_t((src >> 10) & 0x3FF);
    c.src[2] = int32_t((size & 0x3FF) + 1);
    c.src[3] = int32_t(((size >> 10) & 0x3FF) + 1);
    c.dest = (r.bp[0x4B] & 0xFFFFFF) << 5;
    c.stride = (r.bp[0x4D] & 0x3FF) << 5;
    c.to_xfb = (command >> 14) & 1;
    c.half_scale = (command >> 9) & 1;
    c.clear = (command >> 11) & 1;
    c.from_depth = (r.bp[0x43] & 7) == 3;  // Z24: the EFB copy reads depth
    c.efb_alpha = (r.bp[0x43] & 7) == 1;   // RGBA6_Z24: the only format that keeps alpha
    static constexpr float kGamma[4] = {1.0f, 1.7f, 2.2f, 2.2f};
    c.gamma = c.to_xfb ? kGamma[(command >> 7) & 3] : 1.0f;  // (GXSetDispCopyGamma: the frame buffer's copies alone)
    // The copy filter, which every EFB copy (to a texture or the frame buffer)
    // applies: GX's vertical filter, used for deflicker and to blend
    // alternate-line patterns. Weights w0-w3 in BP 0x53, w4-w6 in BP 0x54.
    {
        const uint64_t w = uint64_t(r.bp[0x53] & 0xFFFFFF) | (uint64_t(r.bp[0x54] & 0xFFFFFF) << 24);
        const auto tap = [&](unsigned i) { return unsigned((w >> (6 * i)) & 63); };
        c.filter[0] = uint8_t(tap(0) + tap(1));
        c.filter[1] = uint8_t(tap(2) + tap(3) + tap(4));
        c.filter[2] = uint8_t(tap(5) + tap(6));
    }
    // Not a copy of depth: its bytes are one number, not three channels to
    // blend with the lines around (Dolphin leaves the filter out of them too).
    if (c.from_depth && !c.to_xfb) c.filter[0] = 0, c.filter[1] = 64, c.filter[2] = 0;
    c.clamp_top = command & 1;
    c.clamp_bottom = (command >> 1) & 1;
    const uint32_t blend = r.bp[0x41];
    const bool alpha_target = (r.bp[0x43] & 7) == 1;
    c.clear_color = (blend >> 3) & 1;
    // An RGB8 EFB has no alpha: nothing reads the image's own until it is turned into RGBA6, which makes
    // it anew. So a clear of the colour takes it along, and is a whole one, which a pass can begin with.
    const uint32_t pixels = r.bp[0x43] & 7;
    const bool rgb8 = pixels == 0 || (pixels == 3 && g_held_format == 0);  // (Z24: set for the copy of a depth)
    c.clear_alpha = alpha_target ? (blend >> 4) & 1 : rgb8 && c.clear_color;
    c.clear_depth = (r.bp[0x40] >> 4) & 1;
    const uint32_t ar = r.bp[0x4F], gb = r.bp[0x50];
    c.clear_rgba[0] = uint8_t(ar & 255), c.clear_rgba[3] = uint8_t((ar >> 8) & 255);
    c.clear_rgba[1] = uint8_t((gb >> 8) & 255), c.clear_rgba[2] = uint8_t(gb & 255);
    // (Alpha in RGB8: what those bits are as RGBA6's, for an EFB read as that by way of RGB565, which isn't converted.)
    if (!alpha_target) c.clear_rgba[3] = rgb8 ? uint8_t((gb & 63) << 2 | (gb >> 4 & 3)) : 255;
    c.clear_z = r.bp[0x51] & 0xFFFFFF;
    if (c.to_xfb) {
        // The frame buffer's height after vertical scaling (BP 0x4E, the step: 256 / scale), as the games' own
        // library counts it (GXGetNumXfbLines): the first line, then one each step / 256 of the rest, whole, and
        // one more where a step between 128 and 256, halved until it is odd, divides the height. At most 1024.
        // (Rounded, 448 lines at a step of 217 became 529 for 528.)
        const uint32_t step = r.bp[0x4E] & 0x1FF, height = uint32_t(c.src[3]);
        c.dest_width = uint32_t(c.src[2]);
        c.dest_height = height;
        if (((command >> 10) & 1) && step) {
            uint32_t lines = (height - 1) * 256u / step + 1;
            if (step > 128 && step < 256 && height % (step >> std::countr_zero(step)) == 0) ++lines;
            c.dest_height = std::min(lines, 1024u);
        }
        c.texture = -1;
    } else {
        c.format = ((command >> 3) & 15) / 2 + (((command >> 3) & 1) * 8) + (((command >> 15) & 1) ? 0x100 : 0);  // + intensity flag
        c.dest_width = uint32_t(c.half_scale ? c.src[2] / 2 : c.src[2]);
        c.dest_height = uint32_t(c.half_scale ? c.src[3] / 2 : c.src[3]);
        c.texture = texture_from_copy(c.dest, c.dest_width, c.dest_height, c.format, f, c.stride);
    }
    f.packets.push_back({Packet::kCopy, uint32_t(f.copies.size())});
    f.copies.push_back(c);
    if (c.to_xfb) {
        f.captured = g_capture_next;
        g_capture_next = false;
        textures_end_frame(f);
        f.serial = g_stats.frames.load(std::memory_order_relaxed) + 1;
        f.ended_ns = now_ns();
        f.retrace = g_retraces_seen.load(std::memory_order_relaxed);
        settle_normal();  // (its bytes are in the frame's pages)
        hud::place(f);  // a wider picture: the frame's shape, its cameras and its flat parts (hud.hpp)
        g_stats.frames.fetch_add(1, std::memory_order_relaxed);
        if (!f.gpu_runs.empty()) {
            uint64_t n = 0;
            for (const GpuRun& run : f.gpu_runs) n += run.count;
            g_stats.gpu_vertices.fetch_add(n, std::memory_order_relaxed);
        }
        if (g_gpu_vertices) {  // (the frame's counts: GpuCounts)
            const auto add = [](std::atomic<uint64_t>& to, uint64_t& n) { if (n) to.fetch_add(n, std::memory_order_relaxed), n = 0; };
            uint64_t small_n = f.small.size();
            add(g_stats.small_vertices, small_n), add(g_stats.gpu_primitives, g_gpu_counts.primitives);
            add(g_stats.cpu_for_hud, g_gpu_counts.hud), add(g_stats.cpu_for_range, g_gpu_counts.range), add(g_stats.cpu_for_page, g_gpu_counts.page);
            add(g_stats.cpu_for_layout, g_gpu_counts.layout);
            add(g_stats.pages_taken, g_gpu_counts.taken), add(g_stats.pages_copied, g_gpu_counts.copied);
            add(g_stats.pages_rewritten, g_gpu_counts.rewritten), add(g_stats.pages_volatile, g_gpu_counts.volatile_pages);
            add(g_stats.scans_kept, g_gpu_counts.kept), add(g_stats.scans_made, g_gpu_counts.made);
            add(g_stats.pages_compared, g_gpu_counts.compared);
        }
        const uint64_t serial = f.serial;
        submit(std::move(g_frame));
        g_frame = spare_frame();
        textures_begin_frame(*g_frame);
        g_held_format = 0xFFu;
        ++g_gpu_frame;
        if (g_gpu_vertices_from && serial >= g_gpu_vertices_from) [[unlikely]] {  // (between frames: the next one on)
            rt::log("RP_GPU_VERTICES_FROM: vertices decoded on the GPU from frame %llu", static_cast<unsigned long long>(serial + 1));
            g_gpu_vertices = true, g_gpu_vertices_from = 0;
        }
        g_dirty = true;
        g_join.valid = false;
        std::fill(std::begin(g_slot_load), std::end(g_slot_load), kNoLoad);  // loads don't outlive their frame
        runs_next_frame();
        g_view = kNoView;
    }
}

void count_unfused_layouts(bool on) {
    g_count_layouts = on;
    if (on) g_layout_counts.clear(), g_gpu_unfit_counts.clear(), g_layout_vertices = 0;
}
static size_t most_vertices(const std::unordered_map<std::string, uint64_t>& counts, LayoutCount* out, size_t max) {
    std::vector<std::pair<std::string, uint64_t>> sorted(counts.begin(), counts.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    const size_t n = std::min(max, sorted.size());
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(out[i].layout, sizeof out[i].layout, "%s", sorted[i].first.c_str());
        out[i].vertices = sorted[i].second;
    }
    return n;
}
size_t unfused_layouts(LayoutCount* out, size_t max, uint64_t& all_vertices) {
    all_vertices = g_layout_vertices;
    return most_vertices(g_layout_counts, out, max);
}
size_t gpu_unfit_layouts(LayoutCount* out, size_t max) { return most_vertices(g_gpu_unfit_counts, out, max); }

// (The EFB's depth read by the game, from Wii Fit QilinRecomp.)
namespace {
// The depths the renderer read at the latest drawn frame's peeks (peeks_drawn), for peek_depth.
std::mutex g_peek_lock;
std::vector<Peek> g_peeked;
std::vector<uint32_t> g_peeked_z;
uint64_t g_peeked_serial = 0;
constexpr size_t kPeeksAFrame = 1024;    // kept for the renderer (a game reading more gets the rest unseen)
constexpr int kPeekNear = 12;            // console pixels: the same read in a later frame, moved a little
constexpr uint64_t kPeekFreshFrames = 8;  // answers older than this many frames are stale (another scene)
}  // namespace

uint32_t peek_depth(uint32_t x, uint32_t y) {
    Frame& f = *g_frame;
    const size_t k = f.peeks.size();
    if (k < kPeeksAFrame) {
        f.peeks.push_back({uint32_t(f.packets.size()), uint16_t(x), uint16_t(y)});
        g_join.valid = false;  // a primitive after the read draws after it, never joined to the draw before
    }
    std::lock_guard l(g_peek_lock);
    if (g_peeked.empty() || g_stats.frames.load(std::memory_order_relaxed) > g_peeked_serial + kPeekFreshFrames) return 0xFFFFFFu;
    const auto distance = [&](const Peek& p) { return std::max(std::abs(int(p.x) - int(x)), std::abs(int(p.y) - int(y))); };
    if (k < g_peeked.size() && distance(g_peeked[k]) <= kPeekNear) return g_peeked_z[k];
    size_t best = SIZE_MAX;
    int best_d = kPeekNear + 1;
    for (size_t i = 0; i < g_peeked.size(); ++i)
        if (const int d = distance(g_peeked[i]); d < best_d) best = i, best_d = d;
    return best != SIZE_MAX ? g_peeked_z[best] : 0xFFFFFFu;
}

void peeks_drawn(uint64_t serial, const Peek* peeks, const uint32_t* depths, size_t count) {
    std::lock_guard l(g_peek_lock);
    if (serial < g_peeked_serial) return;  // (an older frame's, read late)
    g_peeked.assign(peeks, peeks + count);
    g_peeked_z.assign(depths, depths + count);
    g_peeked_serial = serial;
}

RecorderStats& recorder_stats() { return g_stats; }
[[maybe_unused]] const bool g_settle_set = (settle_gpu_vertices = &settle_gpu_vertices_in, true);  // (gx.hpp's hook for hud.cpp)
void set_gpu_vertices(bool on) { g_gpu_vertices = on; }
bool gpu_vertices_on() { return g_gpu_vertices && g_gpu_device.load(std::memory_order_relaxed); }
void set_gpu_vertices_device(bool able) { g_gpu_device.store(able, std::memory_order_relaxed); }

uint64_t list_generation(uint32_t physical, uint32_t size) {
    if (size == 0 || !gpu_vertices_on() || !guest_watch_start()) return 0;
    if (g_list_watches.size() >= 8192) g_list_watches.clear();  // (lists made and dropped as the game goes)
    return generation_of(g_list_watches[list_key(physical, size)], physical, size);
}
bool list_unwritten(uint32_t physical, uint32_t size, uint64_t generation) {
    if (!generation) return false;
    // (The copy's reads before the check: a write they saw was marked before it was made.)
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const auto it = g_list_watches.find(list_key(physical, size));
    return it != g_list_watches.end() && it->second.generation == generation &&
           !guest_written_since(list_host(physical), size, it->second.mark);
}
void begin_list(const uint8_t* begin, uint32_t physical, uint32_t size, uint64_t generation) {
    g_list = nullptr;
    if (!generation || size == 0 || !gpu_vertices_on()) return;
    if (generation == kListInMemory && !guest_watch_start()) return;
    if (g_list_scans.size() >= 8192) g_list_scans.clear();
    ListScans& l = g_list_scans[list_key(physical, size)];
    if (generation == kListInMemory && !(generation = generation_of(l.watch, physical, size))) return;
    if (l.generation != generation) l.generation = generation, l.scans.clear();
    g_list = &l, g_list_begin = begin, g_list_size = size, g_list_next = 0;
}
void end_list() { g_list = nullptr; }

void decode_gpu_runs(const Frame& f, SmallVertex* small) { emulate_gpu_runs(f, 0, f.gpu_runs.size(), small); }
uint32_t settle_gpu_vertices_in(Frame& f, uint32_t lo, uint32_t hi) {
    // (The runs are in vertex order: those from the last beginning at or before lo, while they begin by hi.)
    auto& runs = f.gpu_runs;
    size_t from = size_t(std::upper_bound(runs.begin(), runs.end(), lo, [](uint32_t v, const GpuRun& r) { return v < r.first; }) - runs.begin());
    if (from > 0 && runs[from - 1].first + runs[from - 1].count > lo) --from;
    size_t to = from;
    while (to < runs.size() && runs[to].first <= hi) ++to;
    if (to == from) return 0;
    emulate_gpu_runs(f, from, to, f.small.data());
    runs.erase(from, to);
    g_stats.hud_settled.fetch_add(to - from, std::memory_order_relaxed);
    return uint32_t(to - from);
}
uint64_t now_ns() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

namespace {
// Compare the same masked registers as shape_of without building its key on a cache hit.
bool matches_shape(const uint32_t* bp, const ShapeWords& shape) {
    constexpr unsigned kCommands = 1;
    constexpr unsigned kOrders = kCommands + 0x10;
    constexpr unsigned kCombiners = kOrders + 0xB;
    constexpr unsigned kDepth = kCombiners + 0x20;
    constexpr unsigned kKonst = kDepth + 1;
    constexpr unsigned kAlpha = kKonst + 8;
    static_assert(kAlpha + 1 == kShapeWords);
    return shape[0] == (bp[0x00] & 0x73C00u) && shape[kDepth] == (bp[0xF5] & 0xFu) &&
           shape[kAlpha] == ((bp[0xF3] >> 16) & 0xFFu) &&
           std::memcmp(shape.data() + kCombiners, bp + 0xC0, 0x20 * sizeof(uint32_t)) == 0 &&
           std::memcmp(shape.data() + kCommands, bp + 0x10, 0x10 * sizeof(uint32_t)) == 0 &&
           std::memcmp(shape.data() + kOrders, bp + 0x25, 0xB * sizeof(uint32_t)) == 0 &&
           std::memcmp(shape.data() + kKonst, bp + 0xF6, 8 * sizeof(uint32_t)) == 0;
}
}  // namespace

uint32_t shape_id(const uint32_t* bp) {
    // The draw before's, mostly (a material's draws share one): compared before the table is searched.
    static ShapeWords last{};
    static uint32_t last_id = kNoLoad;
    if (last_id != kNoLoad && matches_shape(bp, last)) return last_id;
    const ShapeWords w = shape_of(bp);
    const auto [it, added] = g_shape_ids.try_emplace(w, uint32_t(g_shape_ids.size()));
    if (added) {
        std::lock_guard lock(g_shapes_lock);
        g_shapes.push_back(w);
    }
    last = w, last_id = it->second;
    return it->second;
}
uint32_t intern_shape(const ShapeWords& w) {
    const auto [it, added] = g_shape_ids.try_emplace(w, uint32_t(g_shape_ids.size()));
    if (added) {
        std::lock_guard lock(g_shapes_lock);
        g_shapes.push_back(w);
    }
    return it->second;
}
ShapeWords shape_words(uint32_t id) {
    std::lock_guard lock(g_shapes_lock);
    if (id >= g_shapes.size()) rt::fatal(nullptr, "the renderer asked for shape %u, which the recorder never made", id);
    return g_shapes[id];
}

}  // namespace rp::gx
