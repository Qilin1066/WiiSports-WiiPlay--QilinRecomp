// The guest's side of drawing (recorder.cpp): gpu.cpp's decoder calls these
// as commands arrive, and frames go to the renderer.
#pragma once

#include <atomic>

#include <cstdint>

namespace rp::gx {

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
    std::atomic<uint64_t> images_ns{0};               // ... the time creating them took
    std::atomic<uint64_t> textures_made{0}, textures_ns{0};  // ... of them textures (uploaded, never drawn into), and their time
    std::atomic<uint64_t> composites_made{0};         // ... of them textures with EFB copies drawn over them (compose)
    std::atomic<uint64_t> gpu_vertices{0};            // vertices left to the GPU to decode (RP_GPU_VERTICES=1), counted as frames end
    std::atomic<uint64_t> images_other_size{0};       // ... made while a spare of the same use and levels was there at another size
};
RecorderStats& recorder_stats();
// Vertices decoded on the GPU (gx.hpp's GpuRun): RP_GPU_VERTICES=1 at start, or this (tests).
void set_gpu_vertices(bool on);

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

// The TEV colour registers and konstants as BP writes (sixteen: register in the
// top byte, value below), for a frame capture's start: BP memory keeps only
// whichever of the two was written last at each address.
void tev_register_writes(const Registers& r, uint32_t out[16]);

// Nanoseconds on a steady clock, for the counters.
uint64_t now_ns();

}  // namespace rp::gx
