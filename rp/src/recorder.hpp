// The guest's side of drawing (recorder.cpp): gpu.cpp's decoder calls these
// as commands arrive, and frames go to the renderer.
#pragma once

#include <atomic>

#include <cstddef>
#include <cstdint>

namespace rp::gx {

struct Peek;  // gx.hpp

// The command processor's, XF's and BP's registers as gpu.cpp keeps them.
struct Registers {
    const uint32_t* cp;  // 256
    const uint32_t* xf;  // 0x1058
    const uint32_t* bp;  // 256
};

// A primitive: opcode 0x80-0xBF (type in bits 3-5, vertex format in 0-2),
// `count` vertices of raw data at `data`.
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count);
// The same, for the command decoder: numbered `serial` (set_primitive_serial), and `cp_unchanged`
// promises that no CP register in `r.cp` (the same array) has changed since the last primitive given
// to this function, so the vertex format and arrays it resolved still hold.
void record_primitive(const Registers& r, uint8_t opcode, const uint8_t* data, uint32_t count, uint32_t serial, bool cp_unchanged);
// The run of primitives at `p` (`left` bytes to the end of its display list, at physical `address`),
// if it is kept decoded and nothing it was made from has changed: drawn whole, and what it was in
// `drawn`. False, and nothing done, if not: its primitives are recorded one by one. To be asked where
// a run begins (after another command, or a primitive of another format). `serial` and `cp_unchanged`
// as record_primitive's; after true, no CP register has changed since "the last primitive".
struct RunDrawn {
    size_t bytes = 0;
    uint32_t primitives = 0, vertices = 0;
    uint32_t last_count = 0;  // the last primitive's vertices and opcode
    uint8_t last_op = 0;
};
bool record_kept_run(const Registers& r, const uint8_t* p, size_t left, uint32_t address, uint32_t serial, bool cp_unchanged, RunDrawn& drawn);
// State changed (all of it, as far as the recorder knows): the next draw
// snapshots it again.
void state_changed();
// XF memory or registers [address, address + count) changed: the next draw
// snapshots what that affects.
void xf_changed(uint32_t address, uint32_t count);
// A position matrix was loaded whole at XF `address` (after xf_changed for it):
// `words` its twelve values as XF now holds them, `tag` who loaded it (gx.hpp's
// Load::tag; 0: unknown), `view` the camera's view matrix then (twelve floats;
// null: the view last given still holds), `id` which of its loader's things it is.
// For pictures between frames (interp.hpp).
void matrix_loaded(uint32_t address, const uint32_t* words, uint32_t tag, const float* view, uint32_t id = 0, uint8_t context = 0);
// A BP register was written (the TEV colour registers latch by which half is written).
// `changed`: the value differs from before (else only commands it triggers matter).
void bp_written(uint32_t reg, uint32_t value, bool changed = true);
// BP 0x52: an EFB copy (to a texture, or to the external frame buffer, which
// ends the frame).
void record_copy(const Registers& r, uint32_t command);
// BP 0x43 changed the EFB's pixel format (its low three bits, `from` to `to`).
void record_pixel_format(uint32_t from, uint32_t to);
// BP 0x65: a palette load.
void record_tlut_load(const Registers& r, uint32_t command);

// GXPeekZ at console pixel (x, y), on the guest's side once the decoder has caught up: the
// renderer draws frames a frame or two behind, so the answer is what this same read gave in the
// latest frame drawn that made it (the same peek in order, at about the same pixel), else far
// (0xFFFFFF). The read is kept in the frame being recorded, for the renderer to make.
uint32_t peek_depth(uint32_t x, uint32_t y);
// The renderer's side: the depths (24-bit) at a drawn frame's peeks, by its serial.
void peeks_drawn(uint64_t serial, const Peek* peeks, const uint32_t* depths, size_t count);

// Counters for the five-second stats line, since boot. The main thread
// writes rendered, render_ns, gpu_wait_ns, gpu_textures, gpu_spares and
// images_made; the guest's thread the rest.
struct RecorderStats {
    std::atomic<uint64_t> frames{0};
    std::atomic<uint64_t> record_ns{0};    // the guest's thread recording (wait_ns not included)
    std::atomic<uint64_t> wait_ns{0};      // ... waiting for the main thread to take a frame
    std::atomic<uint64_t> texture_lookups{0}, hash_ns{0};  // textures bound, and checking them for changes
    std::atomic<uint64_t> hashed_bytes{0};                 // ... the bytes read to check them
    // The bytes hashed again (a texture's, or the memory under an EFB copy as it is made and checked)
    // and the time that took, protecting the pages again included; of them the copies' bytes.
    std::atomic<uint64_t> rehash_ns{0}, copy_hashed_bytes{0};
    std::atomic<uint64_t> hot_bytes{0};  // ... of them parts in pages written every frame, hashed once a frame unprotected
    std::atomic<uint64_t> textures_decoded{0}, texture_bytes{0}, decode_ns{0};  // decoding new ones (bytes of guest data)
    // ... why each was decoded: never seen (at its address, format, size and palette), its memory
    // written, or the EFB copies drawn over it changed (a texture with copies in it)
    std::atomic<uint64_t> decoded_new{0}, decoded_written{0}, decoded_copies{0};
    std::atomic<uint64_t> recomposed{0};  // textures whose new copies were drawn over their picture as it was, not decoded again
    std::atomic<uint64_t> rendered{0}, render_ns{0};  // the main thread drawing frames
    std::atomic<uint64_t> gpu_wait_ns{0};             // ... of which waiting for the GPU to finish an older frame
    std::atomic<uint64_t> gpu_ns{0}, gpu_timed{0};    // the GPU's own time on frames (timestamps), and how many were timed
    std::atomic<uint64_t> gpu_textures{0}, gpu_spares{0};  // images the renderer holds now: in use, and kept to reuse
    std::atomic<uint64_t> images_made{0};             // images created since boot (the rest are reused)
    std::atomic<uint64_t> images_ahead{0};            // ... of which by the recording thread (gx::set_texture_images)
    std::atomic<uint64_t> images_ns{0};               // ... the time creating them took
    std::atomic<uint64_t> textures_made{0}, textures_ns{0};  // ... of them textures (uploaded, never drawn into), and their time
    std::atomic<uint64_t> composites_made{0};         // ... of them textures with EFB copies drawn over them (compose)
    std::atomic<uint64_t> textures_missing{0};        // draws that named a texture the renderer didn't have (drawn without it)
    std::atomic<uint64_t> gpu_vertices{0};            // vertices left to the GPU to decode (unless RP_GPU_VERTICES=0), counted as frames end
    // ... with them decoded there (the guest's thread, but for the renderer's three at the end):
    std::atomic<uint64_t> small_vertices{0};          // compact vertices recorded (counted as frames end)
    std::atomic<uint64_t> gpu_primitives{0};          // primitives left to the GPU
    // ... and of the compact layouts' that could have been, those the CPU decoded: drawn where the HUD's
    // placement reads them, an index outside its array or memory, their bytes in a page changed since the
    // frame copied it
    std::atomic<uint64_t> cpu_for_hud{0}, cpu_for_range{0}, cpu_for_page{0};
    std::atomic<uint64_t> cpu_for_layout{0};  // ... and primitives of a layout the GPU doesn't decode (or the full one, or while checking)
    std::atomic<uint64_t> pages_taken{0}, pages_copied{0};  // guest pages a frame read, and of them copied (new or written)
    std::atomic<uint64_t> pages_rewritten{0}, pages_volatile{0};  // ... copied again after a write; left unwatched (written 3 frames in a row)
    // ... and the primitives left to the GPU from a page written since the frame copied it, or unwatched,
    // their own bytes in it compared and unchanged
    std::atomic<uint64_t> pages_compared{0};
    std::atomic<uint64_t> scans_kept{0}, scans_made{0};  // primitives of display lists whose index ranges were reused, or worked out
    std::atomic<uint64_t> lists_rewritten{0};         // display-list calls whose bytes were written since the last call (a new generation)
    std::atomic<uint64_t> hud_settled{0};             // GPU runs the HUD's placement read, decoded on the CPU for it (0 while the exclusion holds)
    std::atomic<uint64_t> upload_ns{0}, upload_bytes{0};  // the renderer: copying a frame's vertices, runs and pages into its buffers
    std::atomic<uint64_t> cpu_fallback_vertices{0};   // ... runs the device couldn't take (its limits), decoded on the CPU instead
    // ... of upload_ns the decode pass's part (its runs, raw vertices and pages copied, its set written and
    // dispatch recorded) and the frames with one; the pass's own time on the GPU (timestamps), and how many
    std::atomic<uint64_t> decode_cpu_ns{0}, decode_frames{0}, decode_gpu_ns{0}, decode_gpu_timed{0};
    std::atomic<uint64_t> images_other_size{0};       // ... made while a spare of the same use and levels was there at another size
};
RecorderStats& recorder_stats();
// Vertices decoded on the GPU (gx.hpp's GpuRun): on unless RP_GPU_VERTICES=0 at start, or as this says (tests).
void set_gpu_vertices(bool on);
// Whether the recorder leaves vertices to the GPU now (the switch, and the device able to).
bool gpu_vertices_on();
// The renderer's verdict on the device (its limits, at start): false, and the CPU decodes every vertex.
void set_gpu_vertices_device(bool able);

// Display lists, for the vertices decoded on the GPU: a list's index ranges are worked out once for
// each generation of its bytes. A generation (never 0) holds while no page under the list is written:
// the list's pages are write-protected (the texture cache's watches) when one begins. 0: none (not
// watched, or rewritten so often that it is left unwatched for a while).
// For the guest's thread, which copies lists as it sends their calls: asked before the copy, then
// list_unwritten after it (false: a write may have reached the copy, which then has no generation).
uint64_t list_generation(uint32_t physical, uint32_t size);
bool list_unwritten(uint32_t physical, uint32_t size, uint64_t generation);
// The display list the command decoder is in: its bytes [begin, begin + size) as decoded, called at
// `physical` with `generation` (0: its primitives' index ranges are worked out each time;
// kListInMemory: read from memory as it is decoded, its generation the GPU thread's to find); then none.
inline constexpr uint64_t kListInMemory = ~uint64_t{0};
void begin_list(const uint8_t* begin, uint32_t physical, uint32_t size, uint64_t generation);
void end_list();

// Counting the vertices of each layout that the general decoder (decode_columns) took, not one of
// the decoders specialised to a common layout (--bench-record's list: the layouts worth one).
// Only while on; each layout described in words ("pos s16x3 i16, nrm s16 i8, uv0 u16x2 i8").
void count_unfused_layouts(bool on);
struct LayoutCount {
    char layout[160];
    uint64_t vertices;
};
// The counts so far, the most vertices first, and the vertices every layout took (fused or not).
size_t unfused_layouts(LayoutCount* out, size_t max, uint64_t& all_vertices);
// The same for the layouts the GPU's decode pass (RP_GPU_VERTICES) can't take (not made of its steps, or the
// full vertex layout), whichever decoder took them: what is left to the CPU however few the draws
// the HUD reads.
size_t gpu_unfit_layouts(LayoutCount* out, size_t max);

// The TEV colour registers and konstants as BP writes (sixteen: register in the
// top byte, value below), for a frame capture's start: BP memory keeps only
// whichever of the two was written last at each address.
void tev_register_writes(const Registers& r, uint32_t out[16]);

// Nanoseconds on a steady clock, for the counters.
uint64_t now_ns();

}  // namespace rp::gx
