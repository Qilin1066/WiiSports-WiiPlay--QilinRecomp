// The GPU's front end: the hardware registers GX drives (command processor,
// pixel engine, the processor interface's FIFO) and the command stream that
// GX, and the engine's own mesh drawers, write to the write-gather pipe at
// 0xCC008000.
//
// The pipe writes each 32-byte burst to the CPU's FIFO in guest memory, as the
// hardware does. While the command processor is linked to that FIFO (normal
// drawing), it decodes the burst at once, so the CP reads as idle, its read
// pointer is always its write pointer, and the CPU never waits on it. Unlinked
// (GXBeginDisplayList), the bursts only build the display list in memory. Draw-done and token
// commands raise the pixel engine's interrupts, as the hardware does when the
// GPU reaches them. What the commands mean for drawing is the renderer's job
// (renderer.cpp): the decoder keeps the registers and hands primitives, state
// changes and EFB copies to the recorder (recorder.cpp), which reads what
// they need from guest memory as it is at that command.
//
// The command formats and register layouts are the hardware's, as documented
// by YAGCD and Dolphin (VideoCommon: OpcodeDecoding.h, CPMemory.h,
// VertexLoader_*.h, PixelEngine.h; GPL-2.0-or-later; facts only, our code).
#include "command_scan.hpp"
#include "gpu.hpp"
#include "game.hpp"
#include "hw.hpp"
#include "priority.hpp"
#include "profile.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

#include "os.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/report.hpp"
#include "gx.hpp"
#include "interp.hpp"
#include "recorder.hpp"
#include "sc.hpp"
#include "texture.hpp"
#include "video.hpp"
#include "qilin/rt/needed_thread.hpp"

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;

void write_indexed_load(Cpu& c, uint32_t command, uint32_t tag, const float view[12], uint32_t id);

namespace {

// ---- registers
uint16_t g_cp[0x40] = {};  // command processor, 16-bit, at 0xCC000000
uint16_t g_pe[0x40] = {};  // pixel engine, at 0xCC001000
uint32_t g_pi[0x40] = {};  // processor interface, 32-bit, at 0xCC003000
uint16_t g_token = 0;
bool g_finish_pending = false, g_token_pending = false;
// An interrupt raised for each and not yet acknowledged (poll_pe).
bool g_finish_raised = false, g_token_raised = false;

constexpr unsigned kPeCtrl = 0x0A / 2, kPeToken = 0x0E / 2;
constexpr unsigned kPiFifoBase = 0x0C / 4, kPiFifoEnd = 0x10 / 4, kPiFifoWrite = 0x14 / 4;
// The PI's FIFO pointers are physical addresses (MEM2 from 0x10000000); bit 26
// of the write pointer is its wrap flag (GXGetFifoWrap), never an address bit.
constexpr uint32_t kFifoAddress = 0x1FFFFFE0u & ~0x04000000u;

// ---- the decoder's state
std::array<uint32_t, 256> g_cpmem{};  // CP registers set by LOAD_CP_REG (VCD at 0x50/0x60, VAT at 0x70/0x80/0x90 + n)
std::array<uint32_t, 256> g_bp{};     // BP registers (24-bit)
std::vector<uint32_t> g_xf(0x1058);   // XF memory and registers
Stats g_stats;

// (One for all: the arrays never move, g_xf is never resized. Built for each primitive, it was three stores
// and a load of g_xf's pointer a primitive.)
const gx::Registers g_regs{g_cpmem.data(), g_xf.data(), g_bp.data()};
const gx::Registers& regs() { return g_regs; }
bool g_xfb_copied = false;  // set by the XFB copy just decoded (RP_DFF)
bool g_dff_recording = false;  // RP_DFF is recording a frame
std::atomic<uint32_t> g_gp_fifo_base{0}, g_gp_fifo_end{0};  // the CPU's FIFO while linked to the GPU (for RP_DFF)
uint32_t g_primitive_serial = 0;  // every primitive decoded
uint32_t g_dl_address = 0;        // the display list being decoded (physical), or 0
uint32_t g_dl_size = 0;           // and its size
size_t g_dl_call_at = 0;          // RP_DFF: where in the commands the call to it is

// Display lists copied as the guest sent the calls to them (ListScan, below): those called from
// the FIFO in the batch being decoded, each with its call's stream offset.
struct ListCopy {
    uint64_t at;             // the call's offset in the stream
    uint32_t address, size;  // physical and 32-byte aligned, as the decoder takes them
    size_t offset;           // of its bytes in the copies' bytes
    uint64_t generation;     // its bytes' (gx::list_generation), 0 none
};
std::vector<ListCopy> g_list_copies;
std::vector<uint8_t> g_list_copy_bytes;
size_t g_list_copy_next = 0;
bool g_dl_copied = false;  // the display list being decoded is a copy
// The copy of the list called at stream offset `at`, or null (those of calls passed are dropped);
// `generation` its bytes'.
const uint8_t* copied_list(uint64_t at, uint32_t address, uint32_t size, uint64_t& generation) {
    while (g_list_copy_next < g_list_copies.size() && g_list_copies[g_list_copy_next].at < at) ++g_list_copy_next;
    if (g_list_copy_next == g_list_copies.size()) return nullptr;
    const ListCopy& l = g_list_copies[g_list_copy_next];
    if (l.at != at || l.address != address || l.size != size) return nullptr;
    ++g_list_copy_next;
    generation = l.generation;
    return g_list_copy_bytes.data() + l.offset;
}

std::vector<uint8_t> g_fifo;  // bytes written to the pipe, not yet a whole command
size_t g_fifo_at = 0;
// What consume is decoding from the pipe (the batch itself, or g_fifo), whose first byte is at
// g_stream_base in the stream; null otherwise (a display list, a FIFO log replayed).
const uint8_t* g_decoding = nullptr;

// Tags for position-matrix loads (gpu.hpp's load_position_matrix, tag_matrix_at; Mario Kart's):
// the guest's side says where in the stream of bytes sent to the decoder a load
// begins, who makes it and under which view matrix; the decoder, reaching an XF
// load at that place, hands them to the recorder with it. A ring between the two
// threads (one writer, one reader); when it is full a load goes untagged, which
// only means its draws aren't blended between frames.
struct MatrixTag {
    uint64_t at;  // the load command's offset in the stream
    uint32_t tag, id;
    uint8_t context;
    float view[12];
};
constexpr size_t kTagRing = 1u << 14;
MatrixTag g_tag_ring[kTagRing];
std::atomic<uint64_t> g_tags_written{0}, g_tags_read{0};
std::atomic<uint64_t> g_forwarded{0};  // bytes sent on to the decoder (the guest's side; whole bursts)
// Bytes handed to the GPU thread (the guest's side), and decoded by it: equal when it has caught up.
std::atomic<uint64_t> g_handed_over{0}, g_decoded{0};
uint64_t g_stream_base = 0;           // the stream offset of g_decoding's first byte, and g_fifo's (the decoder's side)

// What the guest is drawing under (gx.hpp's kContext...): set by a wrapper on the game's drawing
// thread, the only one that loads matrices.
uint8_t g_matrix_context = 0;
void push_tag(uint64_t at, uint32_t tag, const float* view, uint32_t id = 0, uint8_t context = 0) {
    const uint64_t w = g_tags_written.load(std::memory_order_relaxed);
    if (w - g_tags_read.load(std::memory_order_acquire) >= kTagRing) return;
    MatrixTag& t = g_tag_ring[w % kTagRing];
    t.at = at, t.tag = tag, t.id = id, t.context = context;
    std::memcpy(t.view, view, sizeof t.view);
    g_tags_written.store(w + 1, std::memory_order_release);
}
// The tag for the load at stream offset `at`, if there is one (tags for places already passed are dropped).
// Copied out before the entries are handed back: with the ring full, the writer's next push_tag
// reuses the found entry at once.
bool take_tag(uint64_t at, MatrixTag& out) {
    uint64_t r = g_tags_read.load(std::memory_order_relaxed);
    const uint64_t w = g_tags_written.load(std::memory_order_acquire);
    bool found = false;
    while (r != w && g_tag_ring[r % kTagRing].at <= at) {
        if (g_tag_ring[r % kTagRing].at == at) out = g_tag_ring[r % kTagRing], found = true;
        ++r;
    }
    g_tags_read.store(r, std::memory_order_release);
    return found;
}

unsigned component_size(unsigned fmt) { return fmt <= 1 ? 1 : fmt <= 3 ? 2 : 4; }  // u8/s8, u16/s16, float
unsigned index_size(unsigned how) { return how == 2 ? 1 : 2; }                  // 2 index8, 3 index16

// The size of one vertex in format `vat`, from the vertex descriptor and the
// attribute table (VertexLoaderBase::GetVertexSize's rules).
unsigned vertex_size_of(const std::array<uint32_t, 256>& cp, unsigned vat) {
    const uint32_t lo = cp[0x50], hi = cp[0x60];
    const uint32_t a = cp[0x70 + vat], b = cp[0x80 + vat], c = cp[0x90 + vat];
    unsigned size = std::popcount(lo & 0x1FFu);  // position and texture matrix indices
    auto part = [&](unsigned how, unsigned direct) { return how == 0 ? 0u : how == 1 ? direct : index_size(how); };
    size += part((lo >> 9) & 3, ((a & 1) ? 3 : 2) * component_size((a >> 1) & 7));  // position: xy or xyz
    {
        const unsigned how = (lo >> 11) & 3, nbt = (a >> 9) & 1, index3 = (a >> 31) & 1;
        if (how == 1) size += (nbt ? 9 : 3) * component_size((a >> 10) & 7);
        else if (how) size += index_size(how) * (nbt && index3 ? 3 : 1);
    }
    // 565, 888, 888x, 4444, 6666, 8888; 6 and 7, undefined, as the recorder reads them (color_size: as 8888).
    static constexpr unsigned kColor[8] = {2, 3, 4, 2, 3, 4, 4, 4};
    size += part((lo >> 13) & 3, kColor[(a >> 14) & 7]);
    size += part((lo >> 15) & 3, kColor[(a >> 18) & 7]);
    // Texture coordinates: count bit and format for each of the eight.
    const unsigned tc_count[8] = {(a >> 21) & 1, b & 1, (b >> 9) & 1, (b >> 18) & 1, (b >> 27) & 1, (c >> 5) & 1, (c >> 14) & 1, (c >> 23) & 1};
    const unsigned tc_fmt[8] = {(a >> 22) & 7, (b >> 1) & 7, (b >> 10) & 7, (b >> 19) & 7, (b >> 28) & 7, (c >> 6) & 7, (c >> 15) & 7, (c >> 24) & 7};
    for (unsigned i = 0; i < 8; ++i) size += part((hi >> (2 * i)) & 3, (tc_count[i] ? 2 : 1) * component_size(tc_fmt[i]));
    return size;
}
// Only a changed CP vertex descriptor or attribute table can invalidate a stride.
std::array<unsigned, 8> vertex_sizes;
uint32_t valid_vertex_sizes = 0;

// The command processor decodes a register by its group (the high four bits), and for the vertex
// attribute tables also by the format (the low three bits); the arrays' bases and strides by the low
// four. So 0x58 is the vertex descriptor's 0x50 and 0x7B is table 0x73. Kept as written, such a
// write was lost and the vertex size read after it was wrong (the decoder lost its place).
uint8_t cp_register(uint8_t reg) {
    switch (reg & 0xF0u) {
    case 0x30: case 0x40: case 0x50: case 0x60: return static_cast<uint8_t>(reg & 0xF0u);
    case 0x70: case 0x80: case 0x90: return static_cast<uint8_t>(reg & 0xF7u);
    default: return reg;
    }
}

// No CP register has changed since the last primitive was recorded (the recorder then keeps its vertex decoder).
bool g_cp_unchanged = false;
void write_cp_register(uint8_t written, uint32_t value) {
    const uint8_t reg = cp_register(written);
    if (g_cpmem[reg] == value) return;
    g_cpmem[reg] = value;
    g_cp_unchanged = false;
    if (reg == 0x50 || reg == 0x60) {
        valid_vertex_sizes = 0;
    } else if (reg >= 0x70 && reg <= 0x97 && (reg & 8u) == 0) {
        valid_vertex_sizes &= ~(1u << (reg & 7u));
    }
}

#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_GPU_INLINE __forceinline
#define QILIN_GPU_OUT_OF_LINE __declspec(noinline)
#else
#define QILIN_GPU_INLINE [[gnu::always_inline]] inline
#define QILIN_GPU_OUT_OF_LINE [[gnu::noinline]]
#endif
QILIN_GPU_OUT_OF_LINE unsigned vertex_size_again(unsigned vat) {
    vertex_sizes[vat] = vertex_size_of(g_cpmem, vat);
    valid_vertex_sizes |= 1u << vat;
    return vertex_sizes[vat];
}
// (Inline when known: as a call, 1.7% of recording a frame of 20,000 primitives.)
QILIN_GPU_INLINE unsigned vertex_size(unsigned vat) {
    if (valid_vertex_sizes & (1u << vat)) [[likely]] return vertex_sizes[vat];
    return vertex_size_again(vat);
}

const bool g_trace = [] {
    const char* t = std::getenv("RP_TRACE");
    return t && *t && *t != '0';
}();

// The GPU reaches a draw-done or token command only after the work queued
// before it, and games rely on that: GX writes draw-done, then installs the
// callback for it. So the pixel engine's interrupts come a short GPU latency
// after the command is decoded, as timed events (Dolphin likewise schedules
// them at least 500 CPU cycles out).
constexpr uint64_t kGpuLatency = kTimerHz / 20000;  // 50 us
struct PeEvent {
    uint64_t at;
    bool finish;  // or a token
    uint16_t token;
    bool interrupt;
};
std::vector<PeEvent> g_pe_events;  // the GPU thread adds, the guest's timer polls them
std::mutex g_pe_lock;
// How many g_pe_events holds (changed under g_pe_lock): the timer polls, at every poll point,
// look at this before they take the lock, which they took twice a poll with nothing queued (a
// frame has one draw-done and a few tokens; the polls come thousands of times a second).
std::atomic<uint32_t> g_pe_queued{0};

void hand_over();
void poll_pe() {
    hand_over();  // what the guest has written reaches the GPU before the guest can wait on it
    if (g_pe_queued.load(std::memory_order_acquire) == 0) return;
    const uint64_t now = time_base();
    std::lock_guard l(g_pe_lock);
    for (size_t i = 0; i < g_pe_events.size();) {
        const PeEvent e = g_pe_events[i];
        if (e.at > now) {
            ++i;
            continue;
        }
        g_pe_events.erase(g_pe_events.begin() + static_cast<long>(i));
        g_pe_queued.store(uint32_t(g_pe_events.size()), std::memory_order_release);
        // Each interrupt is a level (its status bit) until GX acknowledges it, as on the console:
        // draw-dones or tokens that arrive before then make one interrupt, whose handler reads the
        // last token, not one each that all read it and call the game's callback again.
        if (e.finish) {
            g_finish_pending = true;
            if ((g_pe[kPeCtrl] & 2) && !g_finish_raised) g_finish_raised = true, raise_interrupt(19);  // __OS_INTERRUPT_PI_PE_FINISH
        } else {
            g_token = e.token;
            if (e.interrupt) {
                g_token_pending = true;
                if ((g_pe[kPeCtrl] & 1) && !g_token_raised) g_token_raised = true, raise_interrupt(18);  // __OS_INTERRUPT_PI_PE_TOKEN
            }
        }
    }
}
uint64_t pe_deadline() {
    if (g_pe_queued.load(std::memory_order_acquire) == 0) return UINT64_MAX;
    std::lock_guard l(g_pe_lock);
    uint64_t t = UINT64_MAX;
    for (const auto& e : g_pe_events) t = std::min(t, e.at);
    return t;
}

void pe_finish() {
    if (g_trace) rt::log("GPU: draw done");
    {
        std::lock_guard l(g_pe_lock);
        g_pe_events.push_back({time_base() + kGpuLatency, true, 0, false});
        g_pe_queued.store(uint32_t(g_pe_events.size()), std::memory_order_release);
    }
    wake_idle();  // a guest thread may be asleep waiting for it
}
void pe_token(uint16_t token, bool interrupt) {
    if (g_trace) rt::log("GPU: token %04X%s", token, interrupt ? " with interrupt" : "");
    {
        std::lock_guard l(g_pe_lock);
        g_pe_events.push_back({time_base() + kGpuLatency, false, token, interrupt});
        g_pe_queued.store(uint32_t(g_pe_events.size()), std::memory_order_release);
    }
    wake_idle();
}

// The CPU a decoding error is reported with. On the GPU thread, none: the guest's thread runs on
// beside it, so its registers can't be read from here (and would say nothing of where the
// commands came from); the report names the GPU thread instead (rt::set_thread_role).
thread_local bool tl_gpu_thread = false;
Cpu* reported(Cpu& c) { return tl_gpu_thread ? nullptr : &c; }

// A BP write is masked by the mask register (0xFE), which then resets.
// (A mask written as 0 writes no bits: it was taken for no mask at all, and wrote every one.)
bool g_bp_masked = false;
// The BP registers whose writes the command processor acts on (on_bp's switch, and the mask).
constexpr std::array<bool, 256> kBpActs = [] {
    std::array<bool, 256> a{};
    for (const unsigned reg : {0x43u, 0x45u, 0x47u, 0x48u, 0x52u, 0x63u, 0x65u, 0xFEu}) a[reg] = true;
    return a;
}();
void on_bp(Cpu& c, uint32_t reg, uint32_t value) {
    const uint32_t before = g_bp[reg];
    bool& masked = g_bp_masked;
    if (reg != 0xFE) {
        const uint32_t mask = masked ? g_bp[0xFE] & 0xFFFFFFu : 0xFFFFFFu;
        g_bp[reg] = (g_bp[reg] & ~mask) | (value & mask);
        g_bp[0xFE] = 0;
        masked = false;
    } else {
        g_bp[0xFE] = value;
        masked = true;
        return;
    }
    gx::bp_written(reg, g_bp[reg], g_bp[reg] != before);
    switch (reg) {
    case 0x43:                                                      // the EFB's pixel format
        if ((before & 7) != (g_bp[reg] & 7)) gx::record_pixel_format(before & 7, g_bp[reg] & 7);
        break;
    case 0x45:  // draw done: GXSetDrawDone writes 2 there (libogc's 0x45000002); another value is no draw done
        if ((g_bp[reg] & 0xFF) == 0x02) {
            pe_finish();
        } else {
            static bool said = false;
            if (!said) rt::log("GX: BP 45 written with %06X, not a draw done (02): no interrupt", g_bp[reg]);
            said = true;
        }
        break;
    case 0x47: pe_token(static_cast<uint16_t>(value), false); break;  // token
    case 0x48: pe_token(static_cast<uint16_t>(value), true); break;   // token with interrupt
    case 0x52:                                                      // EFB copy
        if (value & (1u << 14)) {
            ++g_stats.xfb_copies, g_xfb_copied = true;
            if (g_dff_recording) gx::mark_captured_frame();  // this copy ends the captured frame
        }
        else ++g_stats.texture_copies;
        gx::record_copy(regs(), value);
        break;
    // TMEM preload (GXPreloadEntireTexture): not modelled, said once. A texture drawn from what was
    // preloaded is read from the memory its map's image registers name (the texture's own, where
    // the game set its address too): it may be drawn wrong, where the preload stopped the game.
    case 0x63:
        if (value & 0x7FFF) {
            static bool said = false;
            if (!said) rt::log("GX: a TMEM preload (BP 63 = %06X, from %08X): its textures are read from memory instead", value, (g_bp[0x60] & 0xFFFFFFu) << 5);
            said = true;
        }
        break;
    case 0x65: gx::record_tlut_load(regs(), value); break;          // palette load
    default: break;
    }
    (void)c;
}

void decode(Cpu& c, const uint8_t* data, size_t size, size_t& used, bool in_display_list);

void call_display_list(Cpu& c, uint32_t address, uint32_t size, const uint8_t* copy = nullptr, uint64_t generation = 0) {
    // Physical addresses: MEM1 from 0, MEM2 from 0x10000000; both cached at
    // +0x80000000. The GPU ignores the top three bits, so a virtual address
    // (GXCallDisplayList passes the caller's pointer) reaches the same memory.
    const uint32_t physical = address & 0x1FFFFFE0u;
    size &= ~31u;
    const uint32_t limit = physical < 0x10000000u ? 0x01800000u : 0x14000000u;
    // (One outside memory, a pointer left wild, is passed over and said once, as the console's GPU
    // reads nothing useful there either; it stopped the game.)
    if ((physical >= 0x01800000u && physical < 0x10000000u) || uint64_t{physical} + size > limit) {
        static bool said = false;
        if (!said) rt::log("GX display list at %08X (%u bytes) is outside MEM1 and MEM2: passed over", address, size);
        said = true;
        return;
    }
    ++g_stats.display_lists;
    size_t used = 0;
    g_dl_address = physical, g_dl_size = size, g_dl_copied = copy != nullptr;
    if (copy) ++g_stats.display_lists_copied;
    // (Read from memory here, its generation is the GPU thread's: the copy's came with it.)
    const uint8_t* bytes = copy ? copy : rt::guest_ptr(physical | 0x80000000u);
    gx::begin_list(bytes, physical, size, copy ? generation : gx::kListInMemory);
    decode(c, bytes, size, used, true);
    gx::end_list();
    g_dl_address = 0, g_dl_copied = false;
}

// The last primitive decoded, for bad_command: a wrong vertex size is the
// usual way the decoder loses its place.
struct LastPrimitive {
    uint8_t op = 0;
    uint32_t count = 0, size = 0, vcd_lo = 0, vcd_hi = 0, vat[3] = {};
} g_last_primitive;
// And the last CP register writes, oldest first, for the same report.
struct CpWrite {
    uint8_t reg;
    uint32_t value;
    bool in_display_list;
};
CpWrite g_cp_writes[8] = {};
unsigned g_cp_write_count = 0;

// For bad_command: where a display list's commands, as its memory holds them now, take a walk
// from its start that doesn't stop before `stop` (with the vertex formats the list sets itself).
// Past `stop` means the decoder read other bytes than these: the list was rewritten after the call.
size_t walk_display_list(const uint8_t* d, size_t size, size_t stop) {
    const auto cpmem = g_cpmem;
    size_t at = 0;
    while (at < size && at < stop) {
        const uint8_t op = d[at];
        if (op == 0x00 || op == 0x44 || op == 0x48) {
            at += 1;
        } else if (op == 0x08) {
            if (at + 6 <= size)
                write_cp_register(d[at + 1], uint32_t{d[at + 2]} << 24 | uint32_t{d[at + 3]} << 16 | uint32_t{d[at + 4]} << 8 | d[at + 5]);
            at += 6;
        } else if (op == 0x10) {
            at += at + 3 <= size ? 5 + 4 * ((d[at + 2] & 0xFu) + 1) : 5;
        } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38 || op == 0x61) {
            at += 5;
        } else if (op >= 0x80 && op <= 0xBF && at + 3 <= size) {
            at += 3 + size_t{static_cast<uint32_t>(d[at + 1] << 8 | d[at + 2])} * vertex_size(op & 7);
        } else {
            break;
        }
    }
    g_cpmem = cpmem;
    valid_vertex_sizes = 0;
    g_cp_unchanged = false;
    return at;
}

[[noreturn]] void bad_command(Cpu& c, const uint8_t* base, size_t used, size_t left, bool in_display_list) {
    char where[256] = {};
    if (in_display_list) {
        const size_t walked = walk_display_list(base, g_dl_size, used);
        std::snprintf(where, sizeof where, "at offset %zu of the display list at %08X (%u bytes; as its memory is now, its commands %s) ",
                      used, g_dl_address, g_dl_size, walked > used ? "pass this place: it was rewritten after the call to it" : "stop here too");
    }
    const uint8_t* at = base + used;
    char before[3 * 48 + 1] = {}, bytes[3 * 16 + 1] = {};
    const size_t back = used < 48 ? used : 48;
    for (size_t i = 0; i < back; ++i) std::snprintf(before + 3 * i, 4, "%02X ", base[used - back + i]);
    for (size_t i = 0; i < left && i < 16; ++i) std::snprintf(bytes + 3 * i, 4, "%02X ", at[i]);
    const LastPrimitive& l = g_last_primitive;
    char cp[8 * 24 + 1] = {};
    for (unsigned i = 0, n = 0; i < 8 && i < g_cp_write_count; ++i) {
        const CpWrite& w = g_cp_writes[(g_cp_write_count - std::min(g_cp_write_count, 8u) + i) % 8];
        n += static_cast<unsigned>(std::snprintf(cp + n, sizeof cp - n, "%02X=%08X%s ", w.reg, w.value, w.in_display_list ? "(DL)" : ""));
    }
    rt::fatal(reported(c),
              "GX command stream: unknown command %02X %s(before: %s| from it: %s); the decoder has lost its place. "
              "The last primitive: %02X, %u vertices of %u bytes (VCD %08X %08X, VAT %08X %08X %08X); the last CP writes: %s",
              at[0], where, before, bytes, l.op, l.count, l.size, l.vcd_lo, l.vcd_hi,
              l.vat[0], l.vat[1], l.vat[2], cp);
}


#if defined(_M_X64) || defined(__x86_64__)
// Decode complete groups of four big-endian XF words without touching the tail.
bool write_wide_xf(uint32_t* dest, const uint8_t* data, uint32_t count) {
    __m128i delta = _mm_setzero_si128();
    for (uint32_t i = 0; i < count; i += 4) {
        const auto wire = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 4));
        const auto pairs = _mm_or_si128(_mm_slli_epi16(wire, 8), _mm_srli_epi16(wire, 8));
        const auto words = _mm_or_si128(_mm_slli_epi32(pairs, 16), _mm_srli_epi32(pairs, 16));
        auto* to = reinterpret_cast<__m128i*>(dest + i);
        delta = _mm_or_si128(delta, _mm_xor_si128(words, _mm_loadu_si128(to)));
        _mm_storeu_si128(to, words);
    }
    return _mm_movemask_epi8(_mm_cmpeq_epi8(delta, _mm_setzero_si128())) != 0xFFFF;
}
#endif

uint32_t be32(const uint8_t* p) {
    uint32_t value;
    std::memcpy(&value, p, sizeof value);
    if constexpr (std::endian::native == std::endian::little) return std::byteswap(value);
    if constexpr (std::endian::native == std::endian::big) return value;
    return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3];
}

// Decode whole commands from data[used..size); stop at one that isn't complete.
// ---- RP_DFF=<file>@<seconds>: the first whole frame after that much
// game time, as a Dolphin FIFO log (.dff, version 6), for Dolphin's FIFO
// player to render as the hardware would: a reference to compare our
// renderer's picture with. It holds the registers at the frame's start, the
// frame's commands from one XFB copy to the next, the console's RAM (MEM1 and
// MEM2) as the frame starts, and, as Dolphin's recorder does, each piece of
// memory the GPU reads (vertex arrays, textures, palettes, display lists,
// indexed loads) that changed since, at the place in the commands where it
// was read. With <file>.prims, tools/analysis/dff_cut.py cuts the frame short
// after any primitive, to see the EFB part way through.
// RP_DFF=<file>@<seconds>,<n>: the first such frame with at most n primitives
// (a loading screen's few, say, between a scene's hundreds).
void dff_note_memory(uint32_t physical, uint32_t size);
struct DffCapture {
    std::string path;
    double at = 0;
    unsigned max_primitives = ~0u, primitives = 0;  // (,<n>)
    int state = 0;  // 0 waiting, 1 recording the frame, 2 written
    std::vector<uint8_t> bytes;
    std::array<uint32_t, 256> bp{}, cp{};
    std::vector<uint32_t> xf;
    std::vector<uint8_t> mem1, mem2;  // MEM1 and MEM2 as the frame starts
    std::vector<uint8_t> tmem;  // TMEM then: palettes loaded in an earlier frame (they were written as zeros)
    std::vector<uint8_t> seen1, seen2;  // as the GPU last read them (the updates applied)
    struct Update {
        uint32_t at, address;  // where in the commands; physical
        std::vector<uint8_t> bytes;
    };
    std::vector<Update> updates;
    std::string prims;  // <file>.prims: each primitive's serial and where it is, for tools/analysis/dff_cut.py
};
DffCapture* g_dff = [] () -> DffCapture* {
    const std::string spec = qilin::utf8_path(rt::environment_path("RP_DFF"));
    if (spec.empty()) return nullptr;
    const auto invalid = []() -> DffCapture* {
        std::fprintf(stderr, "RP_DFF: invalid capture path or schedule\n");
        return nullptr;
    };
    const size_t atsign = spec.rfind('@');
    if (atsign == 0) return invalid();
    auto d = std::make_unique<DffCapture>();
    d->path = spec.substr(0, atsign);
    if (atsign == spec.npos) return d.release();
    const std::string_view schedule = std::string_view(spec).substr(atsign + 1);
    const auto comma = schedule.find(',');
    const auto seconds = rt::parse_finite_real(schedule.substr(0, comma));
    if (!seconds || *seconds < 0.0) return invalid();
    d->at = *seconds;
    if (comma != schedule.npos) {
        const auto limit = rt::parse_integer<unsigned>(schedule.substr(comma + 1));
        if (!limit) return invalid();
        d->max_primitives = *limit;
    }
    return d.release();
}();

}  // namespace

namespace {
// A FIFO log's frame, loaded: its memory and registers put in place, its commands returned
// with where the BP and CP registers are (they're set again before each replay).
struct LoadedDff {
    std::vector<uint8_t> file, commands;
    uint64_t bp_at = 0, cp_at = 0;
    uint32_t u32(uint64_t at) const { uint32_t v = 0; if (at <= file.size() && file.size() - at >= 4) std::memcpy(&v, file.data() + at, 4); return v; }
    void registers() const {
        for (int b = 0; b < 256; ++b) g_bp[size_t(b)] = u32(bp_at + 4ull * b), g_cpmem[size_t(b)] = u32(cp_at + 4ull * b);
        valid_vertex_sizes = 0;
        g_cp_unchanged = false;
    }
};
LoadedDff load_dff(const char* dff_path) {
    LoadedDff out;
    std::vector<uint8_t>& file = out.file;
    FILE* f = qilin::rt::open_file(qilin::native_path(dff_path), "rb");
    if (!f) rt::fatal(nullptr, "cannot open FIFO log %s", dff_path);
    uint8_t buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) file.insert(file.end(), buf, buf + n);
    const bool complete = std::feof(f) && !std::ferror(f);
    if (std::fclose(f) != 0 || !complete) rt::fatal(nullptr, "cannot finish reading FIFO log %s", dff_path);
    // (Offsets come from the file: compared without a sum that could wrap.)
    const auto fits = [&](uint64_t at, uint64_t size) { return at <= file.size() && size <= file.size() - at; };
    const auto u32 = [&](uint64_t at) { uint32_t v = 0; if (fits(at, 4)) std::memcpy(&v, file.data() + at, 4); return v; };
    const auto u64 = [&](uint64_t at) { uint64_t v = 0; if (fits(at, 8)) std::memcpy(&v, file.data() + at, 8); return v; };
    if (file.size() < 128 || u32(0) != 0x0d01f1f0u) rt::fatal(nullptr, "%s isn't a FIFO log", dff_path);
    const uint64_t bp_at = u64(12), cp_at = u64(24), xfm_at = u64(36), xfr_at = u64(48), frame_at = u64(60);
    out.bp_at = bp_at, out.cp_at = cp_at;
    const uint64_t fifo_at = u64(frame_at), upd_at = u64(frame_at + 20);
    const uint32_t fifo_size = u32(frame_at + 8), updates = u32(frame_at + 28);
    if (!fits(fifo_at, fifo_size) || !fits(upd_at, 24ull * updates)) rt::fatal(nullptr, "%s is cut short", dff_path);
    // The memory as the frame starts, then the later updates (their order in
    // the frame doesn't matter for timing).
    for (uint32_t i = 0; i < updates; ++i) {
        const uint64_t e = upd_at + 24ull * i;
        const uint32_t address = u32(e + 4), size = u32(e + 16);
        const uint64_t data = u64(e + 8);
        if (!fits(data, size)) rt::fatal(nullptr, "%s is cut short", dff_path);
        const uint64_t end = uint64_t{address} + size;
        const bool mem1 = address < 0x01800000u && end <= 0x01800000u;
        const bool mem2 = address >= 0x10000000u && end <= 0x14000000u;
        if (mem1 || mem2) std::memcpy(rt::guest_ptr(0x80000000u | address), file.data() + data, size);
    }
    out.registers();
    for (int i = 0; i < 4096; ++i) g_xf[size_t(i)] = u32(xfm_at + 4ull * i);
    for (int i = 0; i < 88; ++i) g_xf[0x1000 + size_t(i)] = u32(xfr_at + 4ull * i);
    out.commands.assign(file.begin() + std::ptrdiff_t(fifo_at), file.begin() + std::ptrdiff_t(fifo_at + fifo_size));  // (not long: 32 bits on Windows)
    return out;
}
}  // namespace

// --render-dff: the log's frame decoded and recorded `loops` times, each frame it makes given
// to `draw` (the last loop's is the picture). It starts as Dolphin's FIFO player starts, so
// that the two pictures compare loop for loop: an empty EFB (no colour, no alpha, the far
// depth), then one clearing copy of the whole EFB under the log's own registers. The first
// loop is then a frame drawn after nothing; from the second on, a loop begins with what the
// one before left (the depth too, where the frame's last copy doesn't clear it), as the
// game's frames do.
void replay_dff(const char* dff_path, unsigned loops, const std::function<void(gx::Frame&)>& draw) {
    const LoadedDff dff = load_dff(dff_path);
    Cpu c = rt::new_cpu();
    gx::set_rendering(true, true);
    {
        std::vector<uint8_t> start;
        const auto bp = [&](uint32_t reg, uint32_t value) {
            const uint32_t w = (reg << 24) | (value & 0xFFFFFF);
            start.insert(start.end(), {0x61, uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w)});
        };
        const auto whole_efb_clear = [&] {
            bp(0x49, 0), bp(0x4A, (527u << 10) | 639u), bp(0x4D, 0x140), bp(0x4B, 0);
            bp(0x52, (12u << 3) | (1u << 11));  // to a texture (RGBA8, at address 0), clearing
        };
        dff.registers();
        gx::state_changed();
        bp(0x41, 0x18), bp(0x40, 0x1F);                    // colour, alpha and depth all written
        bp(0x4F, 0), bp(0x50, 0), bp(0x51, 0xFFFFFF);      // with nothing, and the far depth
        whole_efb_clear();
        size_t used = 0;
        decode(c, start.data(), start.size(), used, false);
        start.clear();
        dff.registers();
        gx::state_changed();
        whole_efb_clear();
        used = 0;
        decode(c, start.data(), start.size(), used, false);
    }
    for (unsigned i = 0; i < loops; ++i) {
        dff.registers();
        gx::state_changed();
        size_t used = 0;
        decode(c, dff.commands.data(), dff.commands.size(), used, false);
        while (auto f = gx::next_frame(0)) {
            draw(*f);
            gx::recycle_frame(std::move(f));
        }
    }
}

void decode_bytes(const uint8_t* bytes, size_t size) {
    static Cpu c = rt::new_cpu();
    size_t used = 0;
    decode(c, bytes, size, used, false);
}

int bench_recording(const char* dff_path, unsigned times) {
    const LoadedDff dff = load_dff(dff_path);
    const std::vector<uint8_t>& commands = dff.commands;
    Cpu c = rt::new_cpu();
    gx::set_rendering(true, true);  // frames are queued (and taken back below), as when drawing
    std::vector<double> ms;
    std::vector<uint64_t> ticks;  // this thread's CPU time (rp::thread_cpu_ticks), which other programs' load moves less
    uint64_t draws = 0, vertices = 0, states = 0, state_bytes = 0, hashed_before = 0, frames = 0, gpu_vertices = 0, gpu_runs = 0, gpu_pages = 0;
    uint64_t kept_before = 0, made_before = 0;
    for (unsigned i = 0; i < times + 5; ++i) {
        if (i == 5)  // five to warm the caches up, not counted
            hashed_before = gx::recorder_stats().hashed_bytes.load(), kept_before = gx::recorder_stats().scans_kept.load(),
            made_before = gx::recorder_stats().scans_made.load();
        gx::count_unfused_layouts(i == 0);  // (the first, untimed: the layouts the general decoder takes)
        dff.registers();
        gx::state_changed();
        const uint64_t c0 = rp::thread_cpu_ticks(), t0 = gx::now_ns();
        size_t used = 0;
        decode(c, commands.data(), commands.size(), used, false);
        const uint64_t t1 = gx::now_ns(), c1 = rp::thread_cpu_ticks();
        while (auto f = gx::next_frame(0)) {
            if (i >= 5)
                ++frames, draws += f->draws.size(), vertices += f->vertices.size() + f->small.size(), states += f->states.size(),
                    state_bytes += f->states.blocks() * gx::States::kBlock;
            if (i >= 5) {
                for (const gx::GpuRun& run : f->gpu_runs) gpu_vertices += run.count;
                gpu_runs += f->gpu_runs.size(), gpu_pages += f->gpu_pages.size();
            }
            gx::recycle_frame(std::move(f));
        }
        if (i >= 5) ms.push_back(double(t1 - t0) / 1e6), ticks.push_back(c1 - c0);
    }
    // (A log of several frames: the times too are one frame's.)
    if (const uint64_t n = frames / times; n > 1) {
        std::printf("%llu frames in the log\n", static_cast<unsigned long long>(n));
        for (double& v : ms) v /= double(n);
        for (uint64_t& v : ticks) v /= n;
    }
    frames = std::max<uint64_t>(1, frames);
    std::sort(ms.begin(), ms.end());
    std::sort(ticks.begin(), ticks.end());
    double sum = 0;
    for (double v : ms) sum += v;
    std::printf("recording %s, %u times: median %.3f ms, fastest %.3f, slowest %.3f, mean %.3f; "
                "%llu draws, %llu vertices and %llu states (%llu KB) a frame, %llu KB of textures checked\n",
                dff_path, times, ms[ms.size() / 2], ms.front(), ms.back(), sum / double(ms.size()),
                static_cast<unsigned long long>(draws / frames), static_cast<unsigned long long>(vertices / frames),
                static_cast<unsigned long long>(states / frames), static_cast<unsigned long long>(state_bytes / frames / 1024),
                static_cast<unsigned long long>((gx::recorder_stats().hashed_bytes.load() - hashed_before) / frames / 1024));
    // (The quarter and median of the CPU time: on a busy machine the clock's times spread with others' load.)
    std::printf("recording thread's CPU time: median %.3f M%s, lower quarter %.3f M, fastest %.3f M\n", double(ticks[ticks.size() / 2]) / 1e6,
                rp::thread_cpu_unit(), double(ticks[ticks.size() / 4]) / 1e6, double(ticks.front()) / 1e6);
    if (gpu_runs)  // (RP_GPU_VERTICES=1)
        std::printf("left to the GPU: %llu vertices in %llu runs, reading %llu pages of guest memory, a frame; display lists' index ranges "
                    "kept %llu, worked out %llu a frame\n",
                    static_cast<unsigned long long>(gpu_vertices / frames), static_cast<unsigned long long>(gpu_runs / frames),
                    static_cast<unsigned long long>(gpu_pages / frames),
                    static_cast<unsigned long long>((gx::recorder_stats().scans_kept.load() - kept_before) / frames),
                    static_cast<unsigned long long>((gx::recorder_stats().scans_made.load() - made_before) / frames));
    gx::LayoutCount layouts[12];
    uint64_t all_vertices = 0;
    const size_t n = gx::unfused_layouts(layouts, std::size(layouts), all_vertices);
    uint64_t unfused = 0;
    for (size_t k = 0; k < n; ++k) unfused += layouts[k].vertices;
    std::printf("vertex layouts without a decoder of their own (decode_columns): %s%.1f%% of %llu vertices\n", n == std::size(layouts) ? "at least " : "",
                all_vertices ? 100.0 * double(unfused) / double(all_vertices) : 0.0, static_cast<unsigned long long>(all_vertices));
    for (size_t k = 0; k < n; ++k)
        std::printf("  %6.2f%%  %s\n", all_vertices ? 100.0 * double(layouts[k].vertices) / double(all_vertices) : 0.0, layouts[k].layout);
    // (Whichever decoder took them: what RP_GPU_VERTICES=1 leaves to the CPU beside the HUD's draws.)
    const size_t unfit_n = gx::gpu_unfit_layouts(layouts, std::size(layouts));
    uint64_t unfit = 0;
    for (size_t k = 0; k < unfit_n; ++k) unfit += layouts[k].vertices;
    std::printf("vertex layouts the GPU's decode pass can't take (RP_GPU_VERTICES=1): %s%.1f%% of the vertices\n",
                unfit_n == std::size(layouts) ? "at least " : "", all_vertices ? 100.0 * double(unfit) / double(all_vertices) : 0.0);
    for (size_t k = 0; k < unfit_n; ++k)
        std::printf("  %6.2f%%  %s\n", all_vertices ? 100.0 * double(layouts[k].vertices) / double(all_vertices) : 0.0, layouts[k].layout);
    gx::count_unfused_layouts(false);
    return 0;
}

namespace {

void dff_write(const DffCapture& d) {
    FILE* f = rt::open_file(qilin::native_path(d.path), "wb");
    if (!f) rt::fatal(nullptr, "RP_DFF: can't write %s", d.path.c_str());
    auto u32le = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u64le = [&](uint64_t v) { std::fwrite(&v, 8, 1, f); };
    auto u8s = [&](uint8_t v, int n) { for (int i = 0; i < n; ++i) std::fputc(v, f); };
    constexpr uint32_t kMem1 = 0x01800000u, kMem2 = 0x04000000u, kTex = 1u << 20;
    // Layout: header (128), the frame (64), BP, CP, XF memory, XF registers,
    // TMEM, the commands, the two updates (24 each), MEM1, MEM2.
    const uint64_t frame_at = 128, bp_at = frame_at + 64, cp_at = bp_at + 1024, xfm_at = cp_at + 1024,
                   xfr_at = xfm_at + 4096 * 4, tex_at = xfr_at + 88 * 4, fifo_at = tex_at + kTex,
                   upd_at = fifo_at + d.bytes.size(), mem1_at = upd_at + 24 * (2 + d.updates.size()), mem2_at = mem1_at + kMem1;
    u32le(0x0d01f1f0), u32le(6), u32le(1);                    // id, version, loader version
    u64le(bp_at), u32le(256), u64le(cp_at), u32le(256);
    u64le(xfm_at), u32le(4096), u64le(xfr_at), u32le(88);
    u64le(frame_at), u32le(1), u32le(1);                      // one frame; flags: Wii
    u64le(tex_at), u32le(kTex), u32le(kMem1), u32le(kMem2);
    char game_id[8] = {};  // the disc's game ID
    std::memcpy(game_id, game().id, 6);
    std::fwrite(game_id, 1, 8, f);
    u8s(0, 24);
    // The FIFO the player streams the commands through: the game's own, as it was when a burst
    // last went to the GPU. (Not the PI's registers as they are now: while the game builds a
    // display list they point the pipe at the list's buffer, base 0, and a player given that
    // has no FIFO to stream through; one capture in a few caught the game there.)
    const uint32_t fifo_base = g_gp_fifo_base.load(std::memory_order_relaxed), fifo_end = g_gp_fifo_end.load(std::memory_order_relaxed);
    u64le(fifo_at), u32le(uint32_t(d.bytes.size())), u32le(fifo_base), u32le(fifo_end), u64le(upd_at),
        u32le(uint32_t(2 + d.updates.size())), u8s(0, 32);
    for (uint32_t v : d.bp) u32le(v);
    for (uint32_t v : d.cp) u32le(v);
    for (int i = 0; i < 4096; ++i) u32le(d.xf[size_t(i)]);
    for (int i = 0; i < 88; ++i) u32le(d.xf[0x1000 + size_t(i)]);
    if (d.tmem.size() == kTex) std::fwrite(d.tmem.data(), 1, kTex, f);
    else u8s(0, int(kTex));
    std::fwrite(d.bytes.data(), 1, d.bytes.size(), f);
    u32le(0), u32le(0x00000000u), u64le(mem1_at), u32le(kMem1), std::fputc(4, f), u8s(0, 3);  // MEM1, at the first command
    u32le(0), u32le(0x10000000u), u64le(mem2_at), u32le(kMem2), std::fputc(4, f), u8s(0, 3);  // MEM2
    uint64_t data_at = mem2_at + kMem2;
    for (const auto& u : d.updates) {  // what the GPU read that had changed: type 4, "vertex array"
        u32le(u.at), u32le(u.address), u64le(data_at), u32le(uint32_t(u.bytes.size())), std::fputc(4, f), u8s(0, 3);
        data_at += u.bytes.size();
    }
    std::fwrite(d.mem1.data(), 1, kMem1, f);
    std::fwrite(d.mem2.data(), 1, kMem2, f);
    for (const auto& u : d.updates) std::fwrite(u.bytes.data(), 1, u.bytes.size(), f);
    const bool complete = !std::ferror(f);
    if (std::fclose(f) != 0 || !complete) rt::fatal(nullptr, "RP_DFF: can't finish writing %s", d.path.c_str());
    size_t updated = 0;
    for (const auto& u : d.updates) updated += u.bytes.size();
    rt::log("RP_DFF: wrote %s (%llu bytes of commands; %llu memory updates, %llu bytes)", d.path.c_str(),
            static_cast<unsigned long long>(d.bytes.size()), static_cast<unsigned long long>(d.updates.size()),
            static_cast<unsigned long long>(updated));
    // The primitives' places, and the frame's last XFB copy (the registers a cut log ends with).
    // (By its UTF-16 name on Windows, as the log itself: d.path is UTF-8, which a narrow fopen reads in
    // the ANSI code page, and dff_cut.py found no .prims beside a log in a folder named outside it.)
    if (FILE* pf = rt::open_file(qilin::native_path(d.path + ".prims"), "w")) {
        std::fprintf(pf, "# serial kind(fifo: offset in the commands; dl: physical address) location size\n%s", d.prims.c_str());
        std::fprintf(pf, "xfb %06X %06X %06X %06X %06X %06X\n", g_bp[0x49], g_bp[0x4A], g_bp[0x4B], g_bp[0x4D], g_bp[0x4E], g_bp[0x52]);
        std::fclose(pf);
    }
}

// After each top-level command: record it while the frame is being captured;
// at an XFB copy, start or finish.
void dff_after(const uint8_t* p, size_t n) {
    DffCapture& d = *g_dff;
    if (d.state == 1) d.bytes.insert(d.bytes.end(), p, p + n);
    if (!g_xfb_copied) return;
    g_xfb_copied = false;
    if (d.state == 1 && d.primitives > d.max_primitives) {  // too many: this copy starts the next one to try
        d.bytes.clear(), d.updates.clear(), d.prims.clear();
        d.primitives = 0;
        d.state = 0;
    }
    if (d.state == 0 && frame_count() / double(retrace_hz()) >= d.at) {  // (the game's frames a second: 50 on a 50 Hz console)
        d.bp = g_bp, d.cp = g_cpmem, d.xf = g_xf;
        const auto* m1 = static_cast<const uint8_t*>(rt::guest_ptr(0x80000000u));
        const auto* m2 = static_cast<const uint8_t*>(rt::guest_ptr(0x90000000u));
        d.mem1.assign(m1, m1 + 0x01800000u), d.mem2.assign(m2, m2 + 0x04000000u);
        d.seen1 = d.mem1, d.seen2 = d.mem2;
        const std::span<const uint8_t> t = gx::tmem();
        d.tmem.assign(t.begin(), t.end());
        // The commands begin with the TEV colour registers and konstants, both kinds (BP memory
        // holds one per address): a replay then has every one the frame's draws may read.
        uint32_t tev[16];
        gx::tev_register_writes(regs(), tev);
        for (uint32_t w : tev) {
            const uint8_t cmd[5] = {0x61, uint8_t(w >> 24), uint8_t(w >> 16), uint8_t(w >> 8), uint8_t(w)};
            d.bytes.insert(d.bytes.end(), cmd, cmd + 5);
        }
        d.state = 1;
        g_dff_recording = gx::g_dff_use = true;
        gx::g_dff_use_hook = dff_note_memory;
    } else if (d.state == 1) {
        dff_write(d);
        d.state = 2;
        g_dff_recording = gx::g_dff_use = false;
        gx::g_dff_use_hook = nullptr;
        d.mem1 = d.mem2 = d.seen1 = d.seen2 = {};
    }
}

// The command loop, one for the FIFO and one for display lists (kList), where 95% of Wii Sports'
// primitives are: a list's loop has none of the FIFO's per-command work (the capture's bookkeeping
// after each command, the matrix tags, the trace), and primitives, most of a list's commands, are
// tested for first.
template <bool kList>
void decode_commands(Cpu& c, const uint8_t* data, size_t size, size_t& used) {
    constexpr bool in_display_list = kList;
    unsigned run_of = 8;  // the format of the primitives being passed one by one, 8 after any other command
    // The last command other than padding, where it began and ended (said with an unknown command in a list).
    // (Only the list's loop reads or writes them: maybe_unused for the FIFO's, where every use is in a discarded branch.)
    [[maybe_unused]] size_t last_at = SIZE_MAX, last_end = 0;
    [[maybe_unused]] uint8_t last_op = 0;
    while (used < size) {
        const uint8_t* p = data + used;
        const size_t left = size - used;
        const uint8_t op = p[0];
        size_t n;
        if (op >= 0x80 && op <= 0xBF) {  // a primitive: count, then the vertices
            if (left < 3) return;
            const uint32_t count = uint32_t{p[1]} << 8 | p[2];
            const unsigned stride = vertex_size(op & 7);
            const size_t bytes = size_t{count} * stride;
            if constexpr (!kList)
                if (g_trace && used == 0)
                    rt::log("GPU: primitive %02X, %u vertices of %u bytes (VCD %08X %08X, VAT %08X %08X %08X)", op, count,
                            stride, g_cpmem[0x50], g_cpmem[0x60], g_cpmem[0x70 + (op & 7)], g_cpmem[0x80 + (op & 7)],
                            g_cpmem[0x90 + (op & 7)]);
            if (left < 3 + bytes) return;
            if constexpr (kList) {  // where a run of primitives begins: whole, if the recorder kept it (record_kept_run)
                gx::RunDrawn run;
                if (run_of != (op & 7u) && !g_dff_recording &&
                    gx::record_kept_run(regs(), p, left, uint32_t(g_dl_address + used), g_primitive_serial + 1, g_cp_unchanged, run)) {
                    g_last_primitive = {run.last_op, run.last_count, stride, g_cpmem[0x50], g_cpmem[0x60],
                                        {g_cpmem[0x70 + (op & 7)], g_cpmem[0x80 + (op & 7)], g_cpmem[0x90 + (op & 7)]}};
                    g_cp_unchanged = true;
                    g_primitive_serial += run.primitives;
                    g_stats.draws += run.primitives;
                    g_stats.vertices += run.vertices;
                    used += run.bytes;
                    run_of = 8;
                    continue;
                }
                run_of = op & 7u;
            }
            g_last_primitive = {op, count, stride, g_cpmem[0x50], g_cpmem[0x60],
                                {g_cpmem[0x70 + (op & 7)], g_cpmem[0x80 + (op & 7)], g_cpmem[0x90 + (op & 7)]}};
            ++g_primitive_serial;
            if (g_dff_recording) [[unlikely]] {
                char line[96];
                if constexpr (kList)
                    std::snprintf(line, sizeof line, "%u dl %08X %llu %llu\n", g_primitive_serial, unsigned(g_dl_address + used),
                                  static_cast<unsigned long long>(3 + bytes), static_cast<unsigned long long>(g_dl_call_at));
                else
                    std::snprintf(line, sizeof line, "%u fifo %llu %llu\n", g_primitive_serial,
                                  static_cast<unsigned long long>(g_dff->bytes.size()), static_cast<unsigned long long>(3 + bytes));
                g_dff->prims += line;
                ++g_dff->primitives;
            }
            gx::record_primitive(regs(), op, p + 3, count, g_primitive_serial, g_cp_unchanged);
            g_cp_unchanged = true;
            ++g_stats.draws;
            g_stats.vertices += count;
            n = 3 + bytes;
        } else if (op == 0x00) {
            // Display lists and FIFO flushes contain zero-filled padding.
            // Consume the run at once, including its bytes in a FIFO capture.
            n = 0;
            while (left - n >= sizeof(uint64_t)) {
                uint64_t word;
                std::memcpy(&word, p + n, sizeof word);
                if (word != 0) {
                    if constexpr (std::endian::native == std::endian::little) n += std::countr_zero(word) / 8;
                    if constexpr (std::endian::native == std::endian::big) n += std::countl_zero(word) / 8;
                    break;
                }
                n += sizeof word;
            }
            while (n < left && p[n] == 0) ++n;
        } else if (op == 0x08) {  // LOAD_CP_REG: register, value
            if (left < 6) return;
            const uint32_t v = be32(p + 2);
            write_cp_register(p[1], v);  // vertex formats and arrays are read by each primitive
            g_cp_writes[g_cp_write_count++ % 8] = {p[1], v, in_display_list};
            n = 6;
        } else if (op == 0x10) {  // LOAD_XF_REG: (count - 1) << 16 | address, then the values
            if (left < 5) return;
            const uint32_t h = be32(p + 1), count = ((h >> 16) & 0xF) + 1, addr = h & 0xFFFF;
            if (left < 5 + 4 * count) return;
            bool changed = false;
#if defined(_M_X64) || defined(__x86_64__)
            if (count >= 8 && (count & 3) == 0 && addr + count <= g_xf.size()) {
                changed = write_wide_xf(&g_xf[addr], p + 5, count);
            } else
#endif
            {
                for (uint32_t i = 0; i < count; ++i)
                    if (addr + i < g_xf.size()) {
                        const uint32_t v = be32(p + 5 + 4 * i);
                        changed |= g_xf[addr + i] != v;
                        g_xf[addr + i] = v;
                    }
            }
            // The matrix indices, XF's 0x1018 and 0x1019, are the CP's 0x30 and 0x40 as well: a vertex
            // without indices of its own takes the last written of either (as Dolphin's XF state has
            // it). Wii Sports' golf writes only XF's for the ground's shadow texgens, from the view matrix.
            if (addr <= 0x1018u && addr + count > 0x1018u) g_cpmem[0x30] = g_xf[0x1018], g_cp_unchanged = false;
            if (addr <= 0x1019u && addr + count > 0x1019u) g_cpmem[0x40] = g_xf[0x1019], g_cp_unchanged = false;
            // (The same values again change nothing, except a position matrix's: a load replaces
            // what drew with the old one, for pictures between frames.)
            if (changed || addr < 120) gx::xf_changed(addr, count);
            if (addr < 120 && count == 12) {  // a position matrix: with its tag, if the loader gave one
                MatrixTag tag;
                const MatrixTag* t = !in_display_list && data == g_decoding && take_tag(g_stream_base + used, tag) ? &tag : nullptr;
                gx::matrix_loaded(addr, &g_xf[addr], t ? t->tag : 0, t ? t->view : nullptr, t ? t->id : 0, t ? t->context : uint8_t(0));
            }
            n = 5 + 4 * count;
        } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {  // LOAD_INDX_A-D
            if (left < 5) return;
            ++g_stats.indexed_loads;
            // A tag at this place: GXLoadPosMtxIndx called from a described site (mtxtag.cpp), its camera
            // given. Its thing is told by where the matrix comes from (each model's array, each bone's
            // place in it), which pairs a skinned model's bones frame to frame; the call site's own id
            // (the index) is the same for every model drawn there. Untagged (a display list's, or no
            // site): tagged by where it comes from, under whatever view the last tagged load set.
            MatrixTag tag{};
            const bool tagged = op == 0x20 && !in_display_list && data == g_decoding && take_tag(g_stream_base + used, tag);
            // Matrices from CP arrays 12-15 into XF memory: index, then size - 1 and the address.
            const uint32_t v = be32(p + 1), index = v >> 16, words = ((v >> 12) & 15) + 1, addr = v & 0xFFF;
            const unsigned array = 12 + (op - 0x20) / 8;
            const uint32_t src = (g_cpmem[0xA0 + array] + index * g_cpmem[0xB0 + array]) & 0x1FFFFFFFu;
            // (One outside memory loads nothing, said once: the matrices keep what they held.)
            const bool inside = (src < 0x01800000u && src + 4 * words <= 0x01800000u) || (src >= 0x10000000u && src + 4 * words <= 0x14000000u);
            if (!inside) {
                static bool said = false;
                if (!said) rt::log("GX: an indexed load from %08X is outside MEM1 and MEM2: left out", src);
                said = true;
            } else {
            if (g_dff_recording) gx::dff_use_memory(src, 4 * words);
            const uint8_t* m = rt::guest_ptr(0x80000000u | src);
            bool changed = false;
#if defined(_M_X64) || defined(__x86_64__)
            if (words >= 8 && (words & 3) == 0 && addr + words <= g_xf.size()) {
                changed = write_wide_xf(&g_xf[addr], m, words);
            } else
#endif
            {
                for (uint32_t i = 0; i < words; ++i)
                    if (addr + i < g_xf.size()) {
                        const uint32_t word = be32(m + 4 * i);
                        changed |= g_xf[addr + i] != word;
                        g_xf[addr + i] = word;
                    }
            }
            if (changed || addr < 120) gx::xf_changed(addr, words);
            if (addr < 120 && words == 12) {
                if (tagged) gx::matrix_loaded(addr, &g_xf[addr], tag.tag, tag.view, src | 1u, tag.context);
                else gx::matrix_loaded(addr, &g_xf[addr], src | 1u, nullptr);  // tagged by where it comes from
            }
            }
            n = 5;
        } else if (op == 0x40) {  // CALL_DL: address, size
            if (left < 9) return;
            // A display list may not call another (the console's GPU doesn't nest them): the call
            // is passed over, said once, as Dolphin does; it stopped the game.
            if constexpr (kList) {
                static bool said = false;
                if (!said) rt::log("GX: a display list calls another display list (%08X): passed over", unsigned(be32(p + 1)));
                said = true;
                n = 9;
                used += n;
                continue;
            }
            if (g_dff_recording) {
                char line[96];
                g_dl_call_at = g_dff->bytes.size();
                std::snprintf(line, sizeof line, "call fifo %llu %08X %u\n", static_cast<unsigned long long>(g_dff->bytes.size()),
                              unsigned(be32(p + 1) & 0x1FFFFFE0u), unsigned(be32(p + 5) & ~31u));
                g_dff->prims += line;
                gx::dff_use_memory(be32(p + 1) & 0x1FFFFFE0u, be32(p + 5) & ~31u);
            }
            // (From the FIFO, the copy made as the guest sent the call, where there is one.)
            const uint32_t list = be32(p + 1), list_size = be32(p + 5);
            uint64_t generation = 0;
            const uint8_t* copy =
                data == g_decoding ? copied_list(g_stream_base + used, list & 0x1FFFFFE0u, list_size & ~31u, generation) : nullptr;
            call_display_list(c, list, list_size, copy, generation);
            n = 9;
        } else if (op == 0x44 || op == 0x48) {  // metrics; invalidate the vertex cache
            n = 1;
        } else if (op == 0x61) {  // LOAD_BP_REG: register in the top byte, 24-bit value
            if (left < 5) return;
            const uint32_t reg = p[1], value = be32(p + 1) & 0xFFFFFFu;
            if (!g_bp_masked && !kBpActs[reg]) [[likely]] {  // (on_bp's work for one it doesn't act on, without its call)
                // (What a game's material code writes is mostly there already: nothing to do, then, but for the textures' invalidation.)
                const uint32_t before = g_bp[reg], now = (before & 0xFF000000u) | value;
                g_bp[0xFE] = 0;
                if (now != before || reg == 0x66) g_bp[reg] = now, gx::bp_written(reg, now, now != before);
            } else {
                on_bp(c, reg, value);
            }
            n = 5;
            // (A material's registers come in runs: the rest of this one at once, up to a register that is acted on.)
            if (!g_bp_masked && (kList || !g_dff)) {
                while (left - n >= 5 && p[n] == 0x61 && !kBpActs[p[n + 1]]) {
                    const uint32_t next = p[n + 1], had = g_bp[next], put = (had & 0xFF000000u) | (be32(p + n + 1) & 0xFFFFFFu);
                    if (put != had || next == 0x66) g_bp[next] = put, gx::bp_written(next, put, put != had);
                    n += 5;
                }
                used += n - 5, n = 5;  // (at the run's last)
            }
        } else if constexpr (kList) {
            // A display list whose bytes are not commands here (Resort's Swordplay: one in the heap rewritten
            // while the GPU thread was a few draws behind the call, zeros by the time it was looked at): the
            // rest of the list is passed over, said once, and the FIFO's commands go on after the call. The
            // console's GPU goes on to the list's end and back as well; this stopped the game.
            static bool said = false;
            if (!said) {
                said = true;
                char bytes[3 * 8 + 1] = {};
                for (size_t i = 0; i < left && i < 8; ++i) std::snprintf(bytes + 3 * i, 4, "%02X ", p[i]);
                // With the command before it: one ending where padding to a 32-byte boundary began, and this
                // after the padding, is a list called with more bytes than its commands take (what follows
                // them is whatever the buffer held); one ending right here is more likely a command this
                // decoder sized wrongly.
                char before[96] = "none";
                if (last_at != SIZE_MAX)
                    std::snprintf(before, sizeof before, "%02X at offset %zu, ending at %zu%s", last_op, last_at, last_end,
                                  last_end < used ? ", padding after it" : "");
                // (Decoded from the copy made as the call was sent: whether the game has changed the list's memory since.)
                const char* copied = !g_dl_copied ? "read from memory as the call was decoded"
                                     : std::memcmp(data, rt::guest_ptr(0x80000000u | g_dl_address), g_dl_size) == 0
                                         ? "copied as the call was sent; its memory is still the same"
                                         : "copied as the call was sent; its memory has changed since";
                rt::log("GX: unknown command %02X at offset %zu of the display list at %08X (%u bytes, %s; from it: %s; the command "
                        "before it: %s): the rest of the list passed over",
                        op, used, g_dl_address, g_dl_size, copied, bytes, before);
            }
            used = size;
            return;
        } else {
            bad_command(c, data, used, left, in_display_list);
        }
        if constexpr (kList) {
            if (op != 0x00) {
                last_at = used;
                last_op = op;
                last_end = used + n;
            }
        }
        used += n;
        if constexpr (kList)
            if (op < 0x80) run_of = 8;
        if constexpr (!kList)
            if (g_dff && g_dff->state < 2) dff_after(p, n);
    }
}
void decode(Cpu& c, const uint8_t* data, size_t size, size_t& used, bool in_display_list) {
    if (in_display_list) decode_commands<true>(c, data, size, used);
    else decode_commands<false>(c, data, size, used);
}

// The write-gather pipe collects 32 bytes before it sends them on, so the GPU
// sees a command only once a burst is full. Timing depends on that: GX writes
// a draw-done command, installs the callback for it and only then flushes
// (GXFlush pads the pipe with 32 bytes of NOPs).
// (The bytes gathered so far are rt::g_pipe_bytes, cpu.hpp: lifted code writes there itself.)
// Whole bursts on their way to the GPU thread (the guest's side: only one guest thread runs at a time).
uint8_t g_outgoing[256];
size_t g_outgoing_size = 0;

unsigned send_run(Cpu& c, const uint8_t* bursts, unsigned n);
void hand_over();
void catch_up_gpu_now();
// memory_given_to_gpu: catch_up_gpu_now once the next burst has gone.
bool g_catch_up_after_burst = false;

// ---- display lists copied as they're called (the guest's side)
// The GPU thread reads a display list when it reaches the call to it, which can be a frame's
// commands after the game sent it (while it waits for the renderer to take a frame). By then the
// game may have freed the list and its heap cleared or reused the memory, and the decoder read
// what was there instead (Wii Fit QilinRecomp's Step Class stopped on a list being cleared). The
// console's GPU reads a list a few commands after the call. So the guest's side follows the
// commands it sends, only as far as their lengths (the vertex formats, as the FIFO and the lists
// set them), and copies each list called as the call goes; the decoder reads the copy.
// RP_GPU_COPY_LISTS=0 reads them from memory as before. (Ported from Wii Fit QilinRecomp.)
// (The lengths as command_scan.hpp has them. The scan takes a command from the burst where it
// lies, and gathers only one cut off at a burst's end.)
struct ListScan : CommandScan<ListScan> {
    std::array<uint32_t, 256> cp{};  // the CP registers as the commands sent so far set them
    void set_cp(uint8_t written, uint32_t value) { cp[cp_register(written)] = value; }  // (as the decoder's LOAD_CP_REG)
    struct Known {
        uint32_t lo, hi, a, b, c;
        unsigned size;
        bool valid;
    } known[8] = {};
    unsigned vertex(unsigned vat) {  // (as vertex_size, from this one's registers)
        Known& k = known[vat];
        const uint32_t lo = cp[0x50], hi = cp[0x60], a = cp[0x70 + vat], b = cp[0x80 + vat], c = cp[0x90 + vat];
        if (!(k.valid && k.lo == lo && k.hi == hi && k.a == a && k.b == b && k.c == c)) k = {lo, hi, a, b, c, vertex_size_of(cp, vat), true};
        return k.size;
    }
    void walk_list(const uint8_t* d, size_t size);
    void called(uint64_t call_at, uint32_t address, uint32_t size);
};
ListScan g_scan;
const bool g_copy_lists = [] {
    const char* e = std::getenv("RP_GPU_COPY_LISTS");
    return !(e && *e == '0');
}();
constexpr uint32_t kMaxListCopy = 4u << 20;  // a larger list is read from memory when decoded
std::vector<ListCopy> g_lists_out;  // copies made since the last hand_over
std::vector<uint8_t> g_list_bytes_out;
std::vector<ListCopy> g_lists_in;   // handed over with the bursts, not yet taken (under g_gpu_lock)
std::vector<uint8_t> g_list_bytes_in;

// A list's commands, as the decoder takes them: a command cut off at its end ends it, a call in it
// is passed over, and an unknown command ends the list (the decoder passes over the rest of it).
// (Nearly all are primitives, short strips in one format: these first, and a format's vertex size asked
// for once until a CP register is written.)
void ListScan::walk_list(const uint8_t* d, size_t size) {
    unsigned sizes[8] = {};  // (0: not asked for)
    for (size_t used = 0; used < size;) {
        const uint8_t op = d[used];
        const size_t left = size - used, h = head_size(op);
        if (h == 0 || left < h) return;
        size_t n = h;
        if (op >= 0x80) {
            unsigned& each = sizes[op & 7];
            if (each == 0) each = vertex(op & 7);
            n += size_t{static_cast<uint32_t>(d[used + 1] << 8 | d[used + 2])} * each;
        } else if (op == 0x00) {  // (padding: eight at a time)
            for (uint64_t w; n + 8 <= left && (std::memcpy(&w, d + used + n, 8), w == 0);) n += 8;
        } else if (op == 0x10) {
            n += 4u * ((d[used + 2] & 0xFu) + 1);
        }
        if (left < n) return;
        if (op == 0x08) set_cp(d[used + 1], be32(d + used + 2)), std::memset(sizes, 0, sizeof sizes);
        used += n;
    }
}

void ListScan::called(uint64_t call_at, uint32_t address, uint32_t size) {
    const uint32_t physical = address & 0x1FFFFFE0u;
    size &= ~31u;
    const uint64_t end = uint64_t{physical} + size;
    // (One outside memory is passed over by the decoder, as here.)
    if (!((end <= 0x01800000u) || (physical >= 0x10000000u && end <= 0x14000000u))) return;
    const uint8_t* list = rt::guest_ptr(0x80000000u | physical);
    if (size <= kMaxListCopy) {
        // (Its generation asked before the copy and checked after it: a copy a write may have reached
        // has none, so the decoder works its primitives' index ranges out.)
        uint64_t generation = gx::list_generation(physical, size);
        const size_t offset = g_list_bytes_out.size();
        g_list_bytes_out.resize(offset + size);
        if (size) std::memcpy(g_list_bytes_out.data() + offset, list, size);
        if (generation && !gx::list_unwritten(physical, size, generation)) generation = 0;
        g_lists_out.push_back({call_at, physical, size, offset, generation});
    }
    walk_list(list, size);
}
void consume(Cpu& c, const uint8_t* bytes, size_t n);

// The GPU thread (v0.17.0): the guest's thread only queues the pipe's bursts;
// this one decodes and records them, as the console's GPU works beside its
// CPU. It reaches draw-done and token commands when it gets to them, and the
// guest learns of them then, as on the hardware. Memory it reads (display
// lists, vertex arrays, textures) is read when it gets there too, which games
// allow for: they sync with the GPU before reusing it. RP_GPU_THREAD=0
// decodes on the guest's thread, as RP_REPLAY does (os.hpp).
const bool g_gpu_threaded = [] {
    const char* e = std::getenv("RP_GPU_THREAD");
    return !(e && *e == '0') && !replay();
}();
// Bytes queued before the guest waits. Small, as the hardware's lag is: with
// 1 MB the decoder fell whole draws behind and read vertex arrays and
// matrices the game had already rewritten (corrupt fights); at 16 KB it trails
// by a few draws, which the game allows for. Measured since (2026-11-21, 7,800
// frames, fights among them): when the decoder reaches a frame's draw-done the
// game has written at most 359 bytes past it, state and no draws, so it waits
// there every frame before sending the next one's; and no captured frame reads
// any memory twice with different contents. Within a frame the lag is then
// harmless, and the bound stays as the margin it was chosen for.
constexpr size_t kMaxIncoming = 16u << 10;
// Never destroyed: the GPU thread is detached and may still be waiting on them
// when static destructors run at exit, and glibc's pthread_cond_destroy blocks
// while a thread waits (Mario Kart's CI runs on Linux hung there; Windows doesn't block).
std::mutex& g_gpu_lock = *new std::mutex;
std::condition_variable& g_gpu_work = *new std::condition_variable;
std::condition_variable& g_gpu_room = *new std::condition_variable;
std::condition_variable& g_gpu_caught_up = *new std::condition_variable;
bool g_guest_waiting_for_gpu = false;  // under g_gpu_lock
std::atomic<uint64_t> g_fifo_wait_ns{0};
// A handoff can cross the threshold by up to one outgoing batch.
constexpr size_t kIncomingCapacity = kMaxIncoming + sizeof g_outgoing;
uint8_t g_incoming_storage[2][kIncomingCapacity];
struct IncomingBatch {
    uint8_t* bytes;
    size_t size = 0;
};
IncomingBatch g_incoming{g_incoming_storage[0]};  // bursts not yet decoded
std::atomic<uint64_t> g_catch_up_ns{0};  // the guest's time waiting in catch_up_gpu, in all
// The guest's CPU the bursts come from, which the GPU thread passes on without reading it (reported).
std::atomic<Cpu*> g_guest_cpu{nullptr};
std::mutex g_stats_lock;
Stats g_stats_seen;  // g_stats as of the last batch, for other threads

void pipe_write(Cpu& c, uint32_t value, unsigned size) {
    uint8_t* pipe = rt::pipe_at();
    if (size == 4) [[likely]] rt::pipe_put32(pipe, value);
    else if (size == 2) rt::pipe_put16(pipe, value);
    else rt::pipe_put8(pipe, value);
    rt::pipe_end(c, pipe);
}
// The whole bursts gathered go, those that lie in a row in memory together; the rest stays (cpu.hpp,
// g_pipe_bytes: a write, or a run of them, can end past a burst's end). Nothing under send_run
// writes to the pipe: it queues the bytes, or decodes them, and neither runs the game's code.
void send_bursts(Cpu& c) {
    const unsigned n = rt::g_pipe_fill & ~31u, rest = rt::g_pipe_fill & 31u;
    if (n == 0) return;
    rt::g_pipe_fill = 0;  // (what a report made under send_run finds)
    for (unsigned at = 0; at < n;) at += send_run(c, rt::g_pipe_bytes + at, n - at);
    // (32 bytes whatever the rest is, a few bytes as a rule: a size known here takes no call. They
    // are in the buffer, and past the first 32, which they go to.)
    static_assert((sizeof rt::g_pipe_bytes - 1) / 32 * 32 + 32 <= sizeof rt::g_pipe_bytes);
    std::memcpy(rt::g_pipe_bytes, rt::g_pipe_bytes + n, 32);
    rt::g_pipe_fill = rest;
}

// The PI's FIFO pointers are physical addresses (MEM2 from 0x10000000); bit 26
// of the write pointer is its wrap flag (GXGetFifoWrap), never an address bit.
constexpr uint32_t kFifoWrapped = 0x04000000u;  // (kFifoAddress is with the PI's registers)
constexpr unsigned kCpControl = 0x02 / 2, kCpWriteLo = 0x34 / 2, kCpWriteHi = 0x36 / 2;

// The CPU FIFO's write pointer after a burst at `pointer`: it wraps after the
// block at the end pointer, and only there (as Dolphin's GPFifo).
// GXRedirectWriteGatherPipe sets base 0, end 0x04000000 and the pointer to its
// buffer, often in MEM2, past that end: the pipe streams on into the buffer.
constexpr uint32_t next_write_pointer(uint32_t pointer, uint32_t base, uint32_t end) {
    const uint32_t w = pointer & kFifoAddress;
    return w == end ? base | kFifoWrapped : (w + 32) | (pointer & kFifoWrapped);
}
static_assert(next_write_pointer(0x00100000u, 0x00100000u, 0x00100FE0u) == 0x00100020u);
static_assert(next_write_pointer(0x00100FC0u | kFifoWrapped, 0x00100000u, 0x00100FE0u) == (0x00100FE0u | kFifoWrapped));
static_assert(next_write_pointer(0x00100FE0u, 0x00100000u, 0x00100FE0u) == (0x00100000u | kFifoWrapped));  // the end block, then wrap
static_assert(next_write_pointer(0x10184020u, 0u, 0x04000000u) == 0x10184040u);  // redirected into MEM2
static_assert(next_write_pointer(0x003FFFE0u, 0u, 0x04000000u) == 0x00400000u);   // redirected into MEM1

// Of `n` bytes of whole bursts at `pointer`, those that go to memory in a row: up to the block at the
// end pointer, that one included, after which the pointer wraps.
constexpr uint32_t burst_run(uint32_t pointer, uint32_t end, uint32_t n) {
    const uint32_t w = pointer & kFifoAddress;
    return w <= end ? std::min(n, end - w + 32) : n;
}
// (a run's pointer, from its last burst's, is what its bursts one by one come to)
static_assert([] {
    constexpr uint32_t kBase = 0x00100000u, kEnd = kBase + 5 * 32;
    for (const uint32_t wrapped : {0u, kFifoWrapped})
        for (uint32_t first = 0; first < 8; ++first)  // (from past the end too, where it never wraps)
            for (uint32_t n = 32; n <= 128; n += 32) {
                uint32_t each = (kBase + first * 32) | wrapped, run = each;
                for (uint32_t i = 0; i < n; i += 32) each = next_write_pointer(each, kBase, kEnd);
                for (uint32_t at = 0; at < n;) {
                    const uint32_t m = burst_run(run, kEnd, n - at);
                    run = next_write_pointer(run + m - 32, kBase, kEnd), at += m;
                }
                if (each != run) return false;
            }
    return true;
}());

// CP control bit 4 links the command processor to the CPU's FIFO: then the
// GPU reads what the pipe writes. GXBeginDisplayList points the CPU's FIFO at
// the list's buffer and unlinks, so the commands it gathers go to memory only.
bool linked() { return (g_cp[kCpControl] & 0x10) != 0; }

// (One burst, as nearly every time, without a call: a plain loop over them became one to memcpy again.)
inline void copy_bursts(uint8_t* to, const uint8_t* bursts, unsigned n) {
    std::memcpy(to, bursts, 32);
    if (n > 32) std::memcpy(to + 32, bursts + 32, n - 32);
}

// Sends the first of `n` bytes of whole bursts, and says how many.
unsigned send_run(Cpu& c, const uint8_t* bursts, unsigned n) {
    if (!g_gpu_threaded) n = 32;  // (the decoder beside each burst, as it takes one)
    // The bursts go to memory at the PI's write pointer, which wraps at the end.
    // Bit 26 is the write pointer's wrap flag, but an ordinary bit of the end
    // pointer: GXRedirectWriteGatherPipe's end is 0x04000000.
    const uint32_t base = g_pi[kPiFifoBase] & kFifoAddress, end = g_pi[kPiFifoEnd] & 0x1FFFFFE0u;
    if (end > base) {
        const uint32_t pointer = g_pi[kPiFifoWrite], w = pointer & kFifoAddress;
        n = burst_run(pointer, end, n);
        const auto inside = [w](uint32_t k) { return (w < 0x01800000u && w + k <= 0x01800000u) || (w >= 0x10000000u && w + k <= 0x14000000u); };
        if (!inside(n)) [[unlikely]] {
            n = 32;  // (up to memory's end, a burst at a time)
            if (!inside(32)) rt::fatal(&c, "the CPU's FIFO writes to %08X, outside MEM1 and MEM2", w);
        }
        copy_bursts(rt::guest_ptr(0x80000000u | w), bursts, n);
        g_pi[kPiFifoWrite] = next_write_pointer(pointer + n - 32, base, end);
    }
    if (!linked()) return n;  // building a display list: the GPU doesn't see it
    // Linked, the GP FIFO's write pointer follows the CPU's.
    const uint32_t cp_write = g_pi[kPiFifoWrite] & kFifoAddress;
    g_cp[kCpWriteLo] = static_cast<uint16_t>(cp_write);
    g_cp[kCpWriteHi] = static_cast<uint16_t>(cp_write >> 16);
    g_gp_fifo_base.store(base, std::memory_order_relaxed), g_gp_fifo_end.store(end & kFifoAddress, std::memory_order_relaxed);
    g_forwarded.store(g_forwarded.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
    if (!g_gpu_threaded) {
        consume(c, bursts, 32);
        return n;
    }
    // To the GPU thread, a few bursts at a time: a fight's frame is 13,000 of
    // them, and each trip takes the queue's lock and may wake the thread.
    g_guest_cpu.store(&c, std::memory_order_relaxed);
    for (unsigned at = 0; at < n;) {
        const unsigned m = std::min(n - at, static_cast<unsigned>(sizeof g_outgoing - g_outgoing_size));  // (both whole bursts)
        if (g_copy_lists) g_scan.feed(bursts + at, m);
        copy_bursts(g_outgoing + g_outgoing_size, bursts + at, m);
        at += m;
        if ((g_outgoing_size += m) == sizeof g_outgoing) hand_over();
    }
    if (g_catch_up_after_burst) [[unlikely]] g_catch_up_after_burst = false, catch_up_gpu_now();
    return n;
}

// The guest's bursts not yet in the GPU thread's queue go there now: when
// the batch is full, and before the guest could wait for the GPU or read its
// registers (every timer poll: poll_pe).
void hand_over() {
    if (g_outgoing_size == 0) return;
    std::unique_lock l(g_gpu_lock);
    // A bounded queue, as the hardware's FIFO is: the CPU waits when it's full.
    if (g_incoming.size >= kMaxIncoming) {  // (timed for the report: the guest held up by the GPU thread)
        const auto t0 = std::chrono::steady_clock::now();
        g_gpu_room.wait(l, [] { return g_incoming.size < kMaxIncoming; });
        g_fifo_wait_ns.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                                 std::memory_order_relaxed);
    }
    const bool was_empty = g_incoming.size == 0;
    for (ListCopy copy : g_lists_out) {  // (their bytes' offsets, past those already waiting)
        copy.offset += g_list_bytes_in.size();
        g_lists_in.push_back(copy);
    }
    g_list_bytes_in.insert(g_list_bytes_in.end(), g_list_bytes_out.begin(), g_list_bytes_out.end());
    g_lists_out.clear(), g_list_bytes_out.clear();
    std::memcpy(g_incoming.bytes + g_incoming.size, g_outgoing, g_outgoing_size);
    g_incoming.size += g_outgoing_size;
    g_handed_over.store(g_handed_over.load(std::memory_order_relaxed) + g_outgoing_size, std::memory_order_relaxed);
    g_outgoing_size = 0;
    l.unlock();
    if (was_empty) g_gpu_work.notify_one();
}

// Bytes kept in g_fifo for the next batch, sized first and copied with their count. (GCC 14's
// -Wstringop-overflow misread vector::insert of a pointer range here as a write past the end.)
void keep_in_fifo(const uint8_t* from, size_t count) {
    if (count == 0) return;
    const size_t at = g_fifo.size();
    g_fifo.resize(at + count);
    std::memcpy(g_fifo.data() + at, from, count);
}

// The GPU's side of the FIFO: decode what has arrived (the GPU thread, or the
// guest's own with RP_GPU_THREAD=0).
void consume(Cpu& c, const uint8_t* bytes, size_t n) {
    g_stats.fifo_bytes += n;
    auto& st = gx::recorder_stats();
    const uint64_t t0 = gx::now_ns(), w0 = st.wait_ns.load(std::memory_order_relaxed);
    // (Timed here, a batch at a time, less any wait for the main thread inside.)
    if (g_fifo.empty()) {
        // Nothing left over from before: the batch decoded where it lies, and only a command it
        // ends part way through kept for the next. (Every batch, up to 16 KB, was copied into
        // g_fifo first: all of a frame's commands copied once more for nothing.)
        size_t used = 0;
        g_decoding = bytes;
        decode(c, bytes, n, used, false);
        g_stream_base += used;
        if (used < n) g_fifo.clear(), keep_in_fifo(bytes + used, n - used), g_fifo_at = 0;
    } else {
        keep_in_fifo(bytes, n);
        g_decoding = g_fifo.data();
        decode(c, g_fifo.data(), g_fifo.size(), g_fifo_at, false);
        if (g_fifo_at == g_fifo.size()) {
            g_stream_base += g_fifo.size();
            g_fifo.clear();
            g_fifo_at = 0;
        } else if (g_fifo_at > 65536) {
            g_stream_base += g_fifo_at;
            g_fifo.erase(g_fifo.begin(), g_fifo.begin() + static_cast<long>(g_fifo_at));
            g_fifo_at = 0;
        }
    }
    g_decoding = nullptr;
    st.record_ns.fetch_add(gx::now_ns() - t0 - (st.wait_ns.load(std::memory_order_relaxed) - w0), std::memory_order_relaxed);
    // The other threads' copy of the counters: only with the GPU thread (gpu_stats reads g_stats
    // itself without one, where this ran under a lock for every 32-byte burst).
    if (!g_gpu_threaded) return;
    std::lock_guard l(g_stats_lock);
    g_stats_seen = g_stats;
}

void gpu_thread() {
    set_this_thread_priority(Priority::high);  // a frame's draws wait on it
    rt::set_thread_role("the GPU thread (decoding the game's commands)");
    tl_gpu_thread = true;
    IncomingBatch batch{g_incoming_storage[1]};
    for (;;) {
        Cpu* c;
        {
            std::unique_lock l(g_gpu_lock);
            g_gpu_work.wait(l, [] { return g_incoming.size != 0; });
            std::swap(batch, g_incoming);
            g_list_copies.clear(), g_list_copy_bytes.clear();  // (the last batch's: its calls are all decoded)
            g_list_copies.swap(g_lists_in), g_list_copy_bytes.swap(g_list_bytes_in);
            g_list_copy_next = 0;
            c = g_guest_cpu.load(std::memory_order_relaxed);
        }
        if (batch.size >= kMaxIncoming) g_gpu_room.notify_one();
        consume(*c, batch.bytes, batch.size);
        bool wake_guest;
        {
            std::lock_guard l(g_gpu_lock);
            const uint64_t decoded = g_decoded.load(std::memory_order_relaxed) + batch.size;
            g_decoded.store(decoded, std::memory_order_release);
            wake_guest = g_guest_waiting_for_gpu && decoded == g_handed_over.load(std::memory_order_relaxed);
        }
        if (wake_guest) g_gpu_caught_up.notify_one();
        batch.size = 0;
    }
}

// See gpu.hpp. The GPU thread trails the guest by up to kMaxIncoming bytes of commands, and
// reads a display list when it reaches the call to it. A game may build a display list in
// memory a list it has just called still occupies, without waiting for the GPU: on the console
// the GPU has long read the old one by the time the CPU writes the new one, but the GPU thread
// can be a whole frame's commands behind (waiting for the renderer to take a frame). Wii Sports
// Resort does it as its Miis are made again between scenes (RFL builds each one's shapes as
// display lists, into the memory the last one's were in): the decoder read the new list half
// written and lost its place. So when the guest starts a list (GXBeginDisplayList unlinks the
// command processor from the CPU's FIFO), the GPU thread first decodes everything it has.
void catch_up_gpu_now() {
    if (!g_gpu_threaded) return;  // decoded as it was sent
    hand_over();
    if (g_decoded.load(std::memory_order_acquire) == g_handed_over.load(std::memory_order_relaxed)) return;
    const auto t0 = std::chrono::steady_clock::now();
    auto& st = gx::recorder_stats();
    const uint64_t record0 = st.record_ns.load(std::memory_order_relaxed), wait0 = st.wait_ns.load(std::memory_order_relaxed);
    {
        std::unique_lock l(g_gpu_lock);
        g_guest_waiting_for_gpu = true;
        g_gpu_caught_up.wait(l, [] {
            return g_decoded.load(std::memory_order_relaxed) == g_handed_over.load(std::memory_order_relaxed);
        });
        g_guest_waiting_for_gpu = false;
    }
    const uint64_t waited = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    g_catch_up_ns.fetch_add(waited, std::memory_order_relaxed);
    // A long one holds the game (and its sound) up: said, with where the GPU thread's time went meanwhile.
    if (waited >= 100'000'000u)
        rt::log("gpu: the game waited %llu ms for the GPU thread to catch up (it recorded for %llu ms and waited %llu ms for the "
                "renderer meanwhile)",
                static_cast<unsigned long long>(waited / 1000000),
                static_cast<unsigned long long>((st.record_ns.load(std::memory_order_relaxed) - record0) / 1000000),
                static_cast<unsigned long long>((st.wait_ns.load(std::memory_order_relaxed) - wait0) / 1000000));
}

uint32_t read_reg(Cpu& c, uint32_t a, unsigned size) {
    hand_over();
    const uint32_t off = a & 0xFFFF;
    if (a >= 0xCC000000u && a < 0xCC000080u && size == 2) {  // command processor
        const unsigned i = (off & 0x7F) / 2;
        if (i == 0) return 0x000C;  // status: read and command idle, no overflow
        if (off >= 0x30 && off <= 0x3A) {  // RW distance 0; the read pointer is the write pointer
            if (off == 0x30 || off == 0x32) return 0;
            return g_cp[(off & 2) ? kCpWriteHi : kCpWriteLo];
        }
        return g_cp[i];
    }
    if (a >= 0xCC001000u && a < 0xCC001080u && size == 2) {  // pixel engine
        const unsigned i = (off & 0x7F) / 2;
        if (i == kPeToken) return g_token;
        if (i == kPeCtrl) return (g_pe[i] & 3u) | (g_token_pending ? 4u : 0u) | (g_finish_pending ? 8u : 0u);
        return g_pe[i];
    }
    if (a >= 0xCC003000u && a < 0xCC003100u && size == 4) return g_pi[(off & 0xFF) / 4];
    rt::fatal(&c, "load of %u bytes from hardware register %08X: not handled", size, a);
}

void write_reg(Cpu& c, uint32_t a, uint32_t v, unsigned size) {
    if ((a & ~31u) == 0xCC008000u) return pipe_write(c, v, size);  // the gather block: any address in it
    const uint32_t off = a & 0xFFFF;
    if (a >= 0xCC000000u && a < 0xCC000080u && size == 2) {
        const bool was_linked = linked();
        g_cp[(off & 0x7F) / 2] = static_cast<uint16_t>(v);
        if (was_linked && !linked()) catch_up_gpu_now();  // a display list is begun
        return;
    }
    if (a >= 0xCC001000u && a < 0xCC001080u && size == 2) {
        const unsigned i = (off & 0x7F) / 2;
        if (i == kPeCtrl) {  // bits 2 and 3 acknowledge the token and finish interrupts
            if (v & 4) g_token_pending = g_token_raised = false;
            if (v & 8) g_finish_pending = g_finish_raised = false;
            g_pe[i] = static_cast<uint16_t>(v & 3);
            // The interrupt line is status and enable: one already pending is raised when its enable is
            // turned on (it waited for the next event, a frame late or never).
            if ((v & 2) && g_finish_pending && !g_finish_raised) g_finish_raised = true, raise_interrupt(19);
            if ((v & 1) && g_token_pending && !g_token_raised) g_token_raised = true, raise_interrupt(18);
            return;
        }
        g_pe[i] = static_cast<uint16_t>(v);
        return;
    }
    if (a >= 0xCC003000u && a < 0xCC003100u && size == 4) {
        g_pi[(off & 0xFF) / 4] = v;
        return;
    }
    rt::fatal(&c, "store of %u bytes (%08X) to hardware register %08X: not handled", size, v, a);
}

}  // namespace

namespace {
// Save the bytes of [physical, +size) that changed since the GPU last read them,
// to be written to memory before the command being decoded (a display list's
// primitive: before the call to the list).
void dff_note_memory(uint32_t physical, uint32_t size) {
    if (!g_dff || g_dff->state != 1 || size == 0) return;
    DffCapture& d = *g_dff;
    uint32_t a = physical & 0x1FFFFFFFu;
    std::vector<uint8_t>* seen;
    uint32_t base;
    if (a < 0x01800000u) seen = &d.seen1, base = 0, size = std::min(size, 0x01800000u - a);
    else if (a >= 0x10000000u && a < 0x14000000u) seen = &d.seen2, base = 0x10000000u, size = std::min(size, 0x14000000u - a);
    else return;
    const uint8_t* now = rt::guest_ptr(0x80000000u | a);
    uint8_t* old = seen->data() + (a - base);
    if (std::memcmp(now, old, size) == 0) return;
    uint32_t lo = 0, hi = size;
    while (now[lo] == old[lo]) ++lo;
    while (now[hi - 1] == old[hi - 1]) --hi;
    std::memcpy(old + lo, now + lo, hi - lo);
    const uint32_t at = uint32_t(g_dl_address != 0 ? g_dl_call_at : d.bytes.size());
    d.updates.push_back({at, a + lo, std::vector<uint8_t>(now + lo, now + hi)});
}
}  // namespace

namespace {
// CPU reads of the EFB's depth (GXPeekZ: 0xC8400000 | y << 12 | x << 2, console pixels). Wii
// Sports Resort reads it after a draw done (802A830C, as the skydive begins: the depth at a
// light's projected point, for its flare). The EFB is
// the renderer's, a frame or two behind: the decoder catches up, the read is kept in the frame
// being recorded for the renderer to make, and the answer is the depth this read found in the
// latest frame drawn (far until there is one: recorder.hpp's peek_depth).
uint32_t peek_z_read(Cpu& c, uint32_t a, unsigned size) {
    if (size != 4) rt::fatal(&c, "a %u-byte read of the EFB's depth at %08X", size, a);
    const uint32_t x = (a >> 2) & 0x3FFu, y = (a >> 12) & 0x3FFu;
    static bool said = false;
    if (!said) said = true, rt::log("gpu: the game reads the EFB's depth (first at %u,%u), from the frames drawn", x, y);
    catch_up_gpu_now();
    return gx::peek_depth(x, y);
}
// A poke (GXPokeZ, GXPokeARGB) changes the renderer's EFB, which isn't the CPU's to reach: left
// undone and said once, where it stopped the game.
void peek_z_write(Cpu&, uint32_t a, uint32_t v, unsigned size) {
    static bool said = false;
    if (!said) said = true, rt::log("gpu: the game writes the EFB's depth (%u bytes, %08X at %08X): not modelled, left as drawn", size, v, a);
}
// CPU reads of the EFB's colour (GXPeekARGB: 0xC8000000 | y << 12 | x << 2): the
// renderer's EFB is a frame or two behind, so the answer is opaque black (logged once). It stopped
// the game ("nothing is there").
uint32_t peek_color_read(Cpu& c, uint32_t a, unsigned size) {
    if (size != 4) rt::fatal(&c, "a %u-byte read of the EFB's colour at %08X", size, a);
    static bool said = false;
    if (!said) said = true, rt::log("gpu: the game reads the EFB's colour (first at %u,%u): black", (a >> 2) & 0x3FFu, (a >> 12) & 0x3FFu);
    return 0xFF000000u;
}
void peek_color_write(Cpu&, uint32_t a, uint32_t v, unsigned size) {
    static bool said = false;
    if (!said) said = true, rt::log("gpu: the game writes the EFB's colour (%u bytes, %08X at %08X): not modelled, left as drawn", size, v, a);
}
}  // namespace

void init_gpu() {
    // Writing WPAR resets the pipe: bytes not yet sent as a burst are dropped.
    // GX does it after switching the CPU's FIFO (GXBeginDisplayList), so
    // GXFlush's padding stays out of the new FIFO.
    on_wpar_write([] { rt::g_pipe_fill = 0; });
    map_mmio({0xCC000000u, 0xCC000080u, "the command processor", read_reg, write_reg});
    map_mmio({0xCC001000u, 0xCC001080u, "the pixel engine", read_reg, write_reg});
    map_mmio({0xCC003000u, 0xCC003100u, "the processor interface", read_reg, write_reg});
    map_mmio({0xCC008000u, 0xCC008020u, "the write-gather pipe", read_reg, write_reg});
    map_mmio({0xC8000000u, 0xC8400000u, "the EFB's colour (GXPeekARGB)", peek_color_read, peek_color_write});
    map_mmio({0xC8400000u, 0xC8800000u, "the EFB's depth (GXPeekZ)", peek_z_read, peek_z_write});
    rt::g_pipe_write = pipe_write, rt::g_pipe_send = send_bursts;  // the stores' direct route (cpu.hpp)
    mtxtag::set_indexed_load(write_indexed_load);  // (the decoder takes tags at LOAD_INDX_A: decode's 0x20)
    add_timer_source(poll_pe, pe_deadline);
    set_between_polls(hand_over);  // (as poll_pe does first)
    if (g_gpu_threaded) rt::needed_thread(gpu_thread).detach();  // runs until the process exits
}
uint64_t fifo_wait_ns() { return g_fifo_wait_ns.load(std::memory_order_relaxed) + g_catch_up_ns.load(std::memory_order_relaxed); }
uint64_t catch_up_wait_ns() { return g_catch_up_ns.load(std::memory_order_relaxed); }
void catch_up_gpu() { catch_up_gpu_now(); }
namespace {
bool code(uint32_t a) { return (a & 3) == 0 && a >= 0x80000000u && a < 0x81800000u - 32; }
// Where the instruction at `at` calls (bl); 0 for any other.
uint32_t called_at(uint32_t at) {
    const uint32_t op = rt::peek32(at);
    return (op & 0xFC000003u) == 0x48000001u ? at + ((op & 0x03FFFFFCu) ^ 0x02000000u) - 0x02000000u : 0;
}
// Whether the game's code at `at` calls GXCopyTex next: the first call within a few instructions (its two
// arguments are set there), to a function that begins as GXCopyTex does in every game's SDK (r4, "clear",
// asked for first, then the pipe's address and the first BP command; GXCopyDisp begins so too).
bool copy_to_texture_next(uint32_t at) {
    for (unsigned i = 0; i < 4; ++i, at += 4) {
        if (!code(at)) return false;
        const uint32_t to = called_at(at);
        if (to == 0) continue;
        return code(to) && rt::peek32(to) == 0x2C040000u && rt::peek32(to + 4) == 0x41820030u &&
               rt::peek32(to + 12) == 0x3CA0CC01u && rt::peek32(to + 16) == 0x38000061u;
    }
    return false;
}
}  // namespace
bool face_copies_found(uint32_t return_address) {
    const uint32_t gives_up = called_at(return_address - 4);
    for (uint32_t at = 0x80003100u; at < 0x80800000u; at += 4)  // (the program's own code, modules apart)
        if (called_at(at) == gives_up && copy_to_texture_next(at + 4)) return true;
    return false;
}
// A Mii's face is drawn from its parts (eyes, mouth, eyebrows, unpacked into the heap) and copied to its
// texture; RFL then frees the parts and unpacks the next Mii's into the same memory, with no wait for the
// GPU: the console's is done with them long before. The GPU thread can be a frame's commands behind (it
// waits for the renderer, the more so on a slow graphics card), and read the parts when other data was in
// their place: scribbles for eyes, on another Mii each time. As display lists are (catch_up_gpu_now's
// comment), the memory is read before it can change. RFL gives the copy's memory up in the cache just
// before each copy: every draw is sent by then, but for up to 31 bytes in the pipe, and the copy's own
// commands (45 bytes) push those out.
// Only such a call has the game wait, whatever its size: one GXCopyTex follows at once where it returns to.
// (RFLiCapture's and RFLiSetupCopyTex's alone in Wii Sports, Wii Play and Resort.) The sound library gives
// its voices' memory up every 3 ms, 30 KB of it, and the 3D library its models' matrices every frame: with
// a wait at those, the game and its sound kept step with the graphics card.
void memory_given_to_gpu(uint32_t return_address) {
    if (!g_gpu_threaded) return;  // (decoded as it is sent: nothing can be behind)
    // (Once, a few milliseconds, at the first call the program's own code makes.)
    static bool looked = false;
    if (!looked && code(return_address - 4) && called_at(return_address - 4) != 0 && (looked = true) && !face_copies_found(return_address))
        rt::log("no copy of a Mii's face was found in this program's code: the Miis' eyes and mouths may be wrong now and then");
    if (copy_to_texture_next(return_address)) g_catch_up_after_burst = true;
}

void load_position_matrix(Cpu& c, uint32_t matrix, uint32_t xf_address, uint32_t tag, const float view[12], uint32_t id) {
    // Where the command will start in the decoder's stream: the bursts sent on so far and the
    // bytes gathered since. (Unlinked, nothing reaches the decoder and there is nothing to tag;
    // tag 0 is no tag at all.)
    if (linked() && tag != 0 && view) push_tag(g_forwarded.load(std::memory_order_relaxed) + rt::g_pipe_fill, tag, view, id, g_matrix_context);
    uint8_t* pipe = rt::pipe_at();
    rt::pipe_put8(pipe, 0x10);
    rt::pipe_put32(pipe, (11u << 16) | (xf_address & 0xFFFFu));
    for (unsigned i = 0; i < 12; ++i) {
        rt::pipe_before(c, pipe);
        rt::pipe_put32(pipe, rt::peek32(matrix + 4 * i));
    }
    rt::pipe_end(c, pipe);
}

// GXLoadPosMtxIndx's bytes with a tag (interp.hpp's IndexedLoad, mtxtag.cpp): the decoder finds the tag
// at the command's place, as for load_position_matrix's immediate loads.
void write_indexed_load(Cpu& c, uint32_t command, uint32_t tag, const float view[12], uint32_t id) {
    if (linked() && tag != 0 && view) push_tag(g_forwarded.load(std::memory_order_relaxed) + rt::g_pipe_fill, tag, view, id, g_matrix_context);
    pipe_write(c, 0x20, 1);
    pipe_write(c, command, 4);
}

void tag_matrix_at(uint64_t stream_offset, uint32_t tag, const float view[12], uint32_t id, uint8_t context) {
    push_tag(stream_offset, tag, view, id, context);
}
uint8_t set_matrix_context(uint8_t context) {
    const uint8_t before = g_matrix_context;
    g_matrix_context = context;
    return before;
}

Stats gpu_stats() {
    std::lock_guard l(g_stats_lock);
    return g_gpu_threaded ? g_stats_seen : g_stats;
}

}  // namespace rp
