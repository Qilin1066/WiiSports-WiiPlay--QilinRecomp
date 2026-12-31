// The renderer (renderer.hpp).
//
// The EFB is an RGBA8 colour image and a depth image at `scale` times the
// console's 640x528; both stay in the GENERAL layout, drawn to with dynamic
// rendering and read by EFB copies. Draws use one pipeline layout and the GX
// shaders (rp/shaders/), with the frame's states in a storage buffer;
// a pipeline is made for each blend and topology combination the game uses
// (the rest is dynamic state). EFB copies become textures (sampled later by
// the id the recorder gave them) or external frame buffers, kept by address
// for VI to show.
//
// With multisampling (set_msaa) the draws go into a multisampled twin of each (efb_ms,
// efb_depth_ms), which keeps its samples from one EFB pass to the next; a pass that something
// reads the EFB after (a copy, a conversion) resolves into the two above at its end, in the pass
// (a tiled GPU writes the resolved pixels from its tile memory): colour averaged, depth from
// sample 0. Every reader reads those as without. (From Billy Hatcher QilinRecomp's renderer.)
//
// Copies end the EFB's rendering, several times a frame, and a pass that loads and stores the
// whole of both images each time costs a phone's GPU (which draws in its own small memory) more
// than the draws. The EFB's passes are therefore planned (begin_planned): one begins only when
// something is drawn, covers only that, starts from the clear the last copy asked for instead of
// loading, and leaves unwritten what the next copy clears unread. With multisampling it resolves
// only what it covers, joined with what the next copy reads that isn't resolved yet (`stale`). (From
// Mario Kart: Double Dash QilinRecomp's renderer.)
//
// Three frames are in flight at most (RP_GPU_SLOTS=2 for two): each has its own command
// buffer, fence, buffers and descriptor pool, and frees what the guest released once its fence
// says the GPU is done with it. With two, a GPU that took longer than usual over one frame (a
// busy GPU: other programs, a high internal resolution) had the main thread wait for it before
// it could record the next, the GPU thread wait for the main thread, and the game for the GPU
// thread; at 60 frames a second with the GPU keeping up the third is never filled, so it adds
// no latency. (From Grabbed by the Ghoulies QilinRecomp's renderer.)
//
// Runtime code: no std::format (macOS 10.15).
#include "renderer.hpp"
#include "qilin/host/cache_file.hpp"
#include "kept_geometry.hpp"
#include "qilin/host/phone_cores.hpp"
#include "recorder.hpp"
#include "texture.hpp"
#include "priority.hpp"
#include "qilin/rt/needed_thread.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <new>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <future>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <version>

#if defined(__cpp_lib_memory_resource)
#include <memory_resource>
#endif

#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/options.hpp"
#include "qilin/rt/system.hpp"
#include "shaders.inc"
#include "fsr3_shaders.inc"  // kFsr3MotionVert (rp/shaders/fsr3)
#include "fsr3_fg.hpp"
#include "fsr3_inputs.hpp"
#include "fsr3_upscale.hpp"
#include "pipeline_seed.inc"  // kPipelineSeed: pipelines.keys as this build's runs left it

namespace {
const uint8_t* g_game_seed = nullptr;  // set_pipeline_seed's
size_t g_game_seed_size = 0;
}  // namespace

namespace rp {
namespace host = qilin::host;
namespace rt = qilin::rt;

// Tests: a smaller storage-buffer range than the device's, for the vertex decode pass (set_decode_range_for_tests).
static std::atomic<uint64_t> g_decode_range_for_tests{0};
void set_decode_range_for_tests(uint64_t bytes) { g_decode_range_for_tests.store(bytes, std::memory_order_relaxed); }
using host::Buffer;
using host::check;
using host::Image;

namespace {

constexpr uint32_t kEfbWidth = 640, kEfbHeight = 528;
constexpr VkFormat kColor = VK_FORMAT_R8G8B8A8_UNORM;

struct Push {
    uint32_t blocks[gx::States::kBlocks];  // where the draw's state's blocks are in the states' buffer (state.glsl)
    uint32_t has, flags;
    float scale;
    float point_size;
};
static_assert(gx::States::kBlocks == 20 && offsetof(Push, has) == 80 && sizeof(Push) == 96, "state.glsl's push block: the blocks as five vectors");
// FSR 3's motion pass (fsr3/motion.vert), after the fragment shader's 8 bytes.
struct MotionPush {
    uint32_t blocks[gx::States::kBlocks];
    uint32_t state;
};
constexpr uint32_t kMotionPushAt = 16;
// A frame's states up to this lie in the GPU's own memory (most frames': well under 1 MB): every vertex and
// pixel reads them, from an ordinary buffer over the bus.
constexpr size_t kLocalStates = size_t(8) << 20;
static_assert(sizeof(Push) <= 128 && kMotionPushAt + sizeof(MotionPush) <= 128, "push constants: Vulkan promises 128 bytes");

// GX's logic ops as blending, for GPUs without logic ops. On single bits each op is a polynomial in
// the source s and the destination d (and is s d; xor is s (1 - d) + d (1 - s)), and blending makes
// s times one factor plus d times another. So each op's factors are its polynomial's, for alpha as for
// colour; where it needs another source than s, the shader puts it out (help: 1 zero, 2 one, 3 the
// inverse of s). `subtract` is Vulkan's reverse subtract, which none of them needs.
//
// Exact for clear, copy, no-op, invert, copy-inverted and set. The others are exact where a channel
// is all zeros or all ones, and between those in between, but for or-reverse and nand: with d = 0
// both are one whatever s is, so that s would have to be put out as a one and be lost where d = 1.
// They are drawn as the copy that is right in three of the four cases.
struct LogicBlend {
    bool blend, subtract;
    VkBlendFactor src, dst;
    uint32_t help;
};
constexpr LogicBlend kLogicBlend[16] = {
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 1},                                        // clear: 0
    {true, false, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ZERO, 0},                                   // and: s d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 0},                         // and reverse: s (1 - d)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0},                                        // copy: s
    {true, false, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},                         // and inverted: d (1 - s)
    {true, false, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, 0},                                         // no-op: d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},          // xor: s (1 - d) + d (1 - s)
    {true, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 0},                          // or: s + d (1 - s)
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 3},                         // nor: s' (1 - d), s' = 1 - s
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 3},          // equivalent: s' xor d
    {true, false, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_ZERO, 2},                         // invert: 1 - d
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 0},                                        // or reverse: as copy (wrong for s = d = 0)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 3},                                        // copy inverted: s'
    {true, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, 3},                          // or inverted: s' + d (1 - s')
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 3},                                        // nand: as copy inverted (wrong for s = 1, d = 0)
    {false, false, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, 2},                                        // set: 1
};

// Once per run: something drawn differently from the console on this GPU.
void approximated(bool& said, const char* what) {
    if (said) return;
    said = true;
    rt::log("render: %s", what);
}
struct FullscreenPush {
    float src[4];
    float color[4];
    float depth;
    uint32_t format, flags;
    float gamma;
    uint32_t filter[3];   // copies: the copy filter's weights for the line above, the line, the line below
    float clamp_top, clamp_bottom;  // copies: the lines the filter may read, in the EFB's 0..1
    float line;           // copies: one line of the console's EFB, in the EFB's 0..1
};

// An image no longer in use, kept to be used again rather than destroyed:
// creating and destroying images every frame (EFB copies, textures that
// change) costs more than drawing them.
struct Spare {
    Image image;
    VkImageUsageFlags usage = 0;
    uint64_t since = 0;  // the frame it became spare
    int8_t lod_shift = 0;  // a texture pack's replacement: its draws' LOD range moves by this (gx::Texture::lod_shift)
};
constexpr VkImageUsageFlags kUploaded = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kCopied = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;  // read back by RP_PROBE
constexpr VkImageUsageFlags kEfbUsage =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
// The EFB's depth: drawn into, sampled by depth copies, and copied whole (pictures between frames).
constexpr VkImageUsageFlags kDepthUsage =
    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags kXfb = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;  // sampled: the window draws it through a look
constexpr uint64_t kSpareFrames = 120;  // spares unused for two seconds are destroyed
constexpr size_t kMaxSpares = 64;
constexpr unsigned kMaxSlots = 3;  // frames in flight at most (slot_count: 3, or RP_GPU_SLOTS's 2)
unsigned slot_count() {
    static const unsigned n = [] {
        const char* e = std::getenv("RP_GPU_SLOTS");
        return e && std::atoi(e) == 2 ? 2u : kMaxSlots;
    }();
    return n;
}

struct CopyDescriptor {
    VkDescriptorImageInfo image;
    VkImageView palette;  // (copy.frag's binding 1)
    VkDescriptorSet set;
};

struct Slot {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandBufferSubmitInfo command_submit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    VkSubmitInfo2 submission{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    Buffer vertices, indices, states, staging;
    Buffer gpu_runs, gpu_stream, gpu_pages, gpu_table;  // vertices decoded on the GPU (decode_vertices)
    // ... and the same in the GPU's own memory, copied into before the pass (where the mapped ones aren't in it)
    Buffer local_runs, local_stream, local_pages, local_table;
    // The frame's compact vertices in the GPU's own memory, where the pass writes them and the draws read
    // them, the CPU's own copied in between the runs (decode_vertices, where the mapped buffers are the host's).
    Buffer local_small;
    // Where this slot's draws read its compact vertices from: the vertex buffer at small_at, or local_small.
    VkBuffer small_buffer = VK_NULL_HANDLE;
    VkDeviceSize small_offset = 0;
    Buffer motion_states;  // FSR 3's motion: the frame's states with the frame before's matrices (draw_motion)
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    // A copy that lasts (keep_lasting), read back by this slot's frame.
    Buffer lasting;
    int32_t lasting_id = -1;
    uint32_t lasting_w = 0, lasting_h = 0;
    // More descriptor sets for a frame that needs more than `descriptors` holds (made as they're
    // first needed, kept for the frames after); `more_used`: those this frame has drawn from.
    std::vector<VkDescriptorPool> more_descriptors;
    size_t more_used = 0;
    std::vector<Buffer> old_buffers;  // buffers this frame outgrew that frames before it may still read: gone once its fence has passed
    // Reuse the allocation request for this slot until the next pool reset.
    VkDescriptorSetLayout allocation_layout = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    std::vector<CopyDescriptor> copy_descriptors;  // only a few EFB, depth and effect views per slot
    std::vector<VkImageMemoryBarrier2> upload_barriers;  // reusable host scratch for this slot's uploads
    std::vector<VkBufferImageCopy> upload_regions;  // initialized mip templates reused by this slot
    std::vector<Spare> garbage;  // images this frame stopped using: spare once its fence has passed
    std::vector<VkImageView> views;  // views of one mip level this frame made (compose): destroyed once its fence has passed
    // The game's EFB depth reads (gx::Peek) this slot's frame made, the depths copied into `peeks`
    // as it drew, handed to the recorder once its fence has passed (peek_serial: its frame).
    Buffer peeks;
    std::vector<gx::Peek> peek_points;
    uint64_t peek_serial = 0;
    uint32_t staging_quiet = 0;  // frames in a row whose uploads needed under a quarter of a large staging
    // A slot for pictures between frames: the images its pictures make copies again into (draw_picture),
    // each with the picture that last used it; never one of the frame's.
    std::vector<std::pair<Image, uint64_t>> scratch;
};

struct SamplerKey {
    gx::Sampler s;
    bool operator<(const SamplerKey& o) const { return std::memcmp(&s, &o.s, sizeof s) < 0; }
};
// GX's three kinds of primitive as Vulkan lists (a pipeline's class).
constexpr VkPrimitiveTopology kTopologyLists[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                   VK_PRIMITIVE_TOPOLOGY_POINT_LIST};

// A draw's eight (view, sampler) pairs: its texture descriptor set's key.
struct TextureSetKey {
    std::array<uint64_t, 16> v;
    bool operator==(const TextureSetKey&) const = default;
};
struct TextureSetHash {
    size_t operator()(const TextureSetKey& k) const {
        constexpr uint64_t seed = 1469598103934665603ull, prime = 1099511628211ull;
        // Hash the fixed-size key in independent FNV-1a chains.
        uint64_t a = seed, b = seed, c = seed, d = seed;
        for (size_t i = 0; i < k.v.size(); i += 4) {
            a = (a ^ k.v[i]) * prime;
            b = (b ^ k.v[i + 1]) * prime;
            c = (c ^ k.v[i + 2]) * prime;
            d = (d ^ k.v[i + 3]) * prime;
        }
        const uint64_t h = a ^ std::rotl(b, 13) ^ std::rotl(c, 29) ^ std::rotl(d, 47);
        return size_t(h ^ (h >> 32));
    }
};
// Topology, vertex layout and depth output don't change the dynamic color state.
bool same_blend_state(const gx::PipelineKey& a, const gx::PipelineKey& b) {
    constexpr size_t begin = offsetof(gx::PipelineKey, blend);
    constexpr size_t count = offsetof(gx::PipelineKey, depth_out) - begin;
    return std::memcmp(reinterpret_cast<const char*>(&a) + begin, reinterpret_cast<const char*>(&b) + begin, count) == 0;
}

// Keep the bytewise key ordering, comparing two words rather than calling memcmp.
int compare_pipeline_keys(const gx::PipelineKey& lhs, const gx::PipelineKey& rhs) {
    static_assert(sizeof(gx::PipelineKey) == 12 && std::has_unique_object_representations_v<gx::PipelineKey>);
    uint64_t front_a, front_b;
    std::memcpy(&front_a, &lhs, sizeof front_a);
    std::memcpy(&front_b, &rhs, sizeof front_b);
    if constexpr (std::endian::native == std::endian::little) {
        front_a = std::byteswap(front_a);
        front_b = std::byteswap(front_b);
    } else if constexpr (std::endian::native != std::endian::big) {
        return std::memcmp(&lhs, &rhs, sizeof lhs);
    }
    if (front_a != front_b) return front_a < front_b ? -1 : 1;
    uint32_t back_a, back_b;
    std::memcpy(&back_a, reinterpret_cast<const uint8_t*>(&lhs) + 8, sizeof back_a);
    std::memcpy(&back_b, reinterpret_cast<const uint8_t*>(&rhs) + 8, sizeof back_b);
    if constexpr (std::endian::native == std::endian::little) {
        back_a = std::byteswap(back_a);
        back_b = std::byteswap(back_b);
    }
    return back_a < back_b ? -1 : back_a > back_b ? 1 : 0;
}

// A pipeline's key: the game's (pipelines.keys keeps these) and the samples a pixel it draws with
// (Renderer::set_msaa; the device's choice, not the game's, so not in the file).
struct PipelineKey {
    gx::PipelineKey k;
    uint32_t samples = 1;
    bool operator<(const PipelineKey& o) const {
        const int c = compare_pipeline_keys(k, o.k);
        return c != 0 ? c < 0 : samples < o.samples;
    }
};

// gx.frag's inputs (the colours and texture coordinates: every Input variable with a Location and
// not Flat) interpolated at the centroid, for multisampled draws: a pixel whose centre is outside
// the triangle but some of whose samples are inside is shaded from inside it, not from values
// carried past the edge (which, where a mesh's texture coordinates or colours jump at an edge,
// left dots of the wrong colour along it). One Centroid decoration a variable, beside its
// Location, rather than a second copy of every module in shaders.inc.
std::vector<uint32_t> with_centroid(const uint32_t* code, size_t bytes) {
    std::vector<uint32_t> spv(code, code + bytes / 4);
    std::set<uint32_t> inputs, located, skip;
    size_t first_decorate = 0;
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 59 && i + 3 < spv.size() && spv[i + 3] == 1) inputs.insert(spv[i + 2]);  // OpVariable, Input
        if (op == 71 && words >= 3) {                                                     // OpDecorate
            if (!first_decorate) first_decorate = i;
            if (spv[i + 2] == 30) located.insert(spv[i + 1]);                              // Location
            if (spv[i + 2] == 14 || spv[i + 2] == 11 || spv[i + 2] == 16) skip.insert(spv[i + 1]);  // Flat, BuiltIn, Centroid already
        }
        i += words;
    }
    if (!first_decorate) rt::fatal(nullptr, "render: a pixel shader with no decorations to put centroid inputs beside");
    std::vector<uint32_t> add;
    for (uint32_t id : inputs)
        if (located.contains(id) && !skip.contains(id)) add.insert(add.end(), {(3u << 16) | 71u, id, 16u});  // OpDecorate Centroid
    spv.insert(spv.begin() + long(first_decorate), add.begin(), add.end());
    return spv;
}

// The same pixel shader with its depth and stencil tests before it runs (SPIR-V's
// EarlyFragmentTests, GLSL's early_fragment_tests), for draws whose Z test GX makes before
// texturing (gx::PipelineKey::depth_out 2): a pixel the alpha test then discards has written its
// depth all the same, as on the console. One execution mode beside the module's others, rather
// than another copy of every module in shaders.inc.
std::vector<uint32_t> with_early_tests(std::vector<uint32_t> spv) {
    uint32_t entry = 0;
    size_t at = 0;
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 15 && words >= 3 && !entry) entry = spv[i + 2];  // OpEntryPoint: its function
        if (op == 16 && !at) at = i;                                // the first OpExecutionMode
        i += words;
    }
    if (!entry || !at) rt::fatal(nullptr, "render: a pixel shader with no entry point or execution mode to put early tests beside");
    const uint32_t mode[3] = {(3u << 16) | 16u, entry, 9u};  // OpExecutionMode %entry EarlyFragmentTests
    spv.insert(spv.begin() + long(at), mode, mode + 3);
    return spv;
}

// gx.frag's second output (`factor`, at location 1, where no attachment is) made dual-source
// blending's second source: location 0, index 1 (SPIR-V's Location 0 and Index 1), for a device
// with dualSrcBlend. Constant destination alpha (BP 0x42) with a blend that reads the source's
// alpha then writes the constant to the frame buffer's alpha, as the console does, while the
// colour blends by the TEV's alpha (the factors SRC1_ALPHA: recorder.cpp's pipeline_key). One
// decoration changed and one added, rather than another copy of every module in shaders.inc.
std::vector<uint32_t> with_dual_source(std::vector<uint32_t> spv) {
    std::set<uint32_t> outputs;
    size_t location = 0;
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 59 && words >= 4 && i + 3 < spv.size() && spv[i + 3] == 3) outputs.insert(spv[i + 2]);  // OpVariable, Output
        i += words;
    }
    for (size_t i = 5; i < spv.size() && (spv[i] >> 16);) {
        const uint32_t op = spv[i] & 0xFFFFu, words = spv[i] >> 16;
        if (op == 71 && words == 4 && spv[i + 2] == 30 && spv[i + 3] == 1 && outputs.contains(spv[i + 1])) location = i;  // Location 1
        i += words;
    }
    if (!location) rt::fatal(nullptr, "render: a pixel shader with no second output for dual-source blending");
    const uint32_t id = spv[location + 1];
    spv[location + 3] = 0;
    const uint32_t index[4] = {(4u << 16) | 71u, id, 32u, 1u};  // OpDecorate %id Index 1
    spv.insert(spv.begin() + long(location + 4), index, index + 4);
    return spv;
}

// Dual-source blending's factors as the plain ones (a device without dualSrcBlend: the shader's
// second source is never read, and the blend takes the TEV's alpha from the first).
constexpr uint8_t single_source(uint8_t f) {
    return f == VK_BLEND_FACTOR_SRC1_COLOR             ? uint8_t(VK_BLEND_FACTOR_SRC_COLOR)
           : f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR ? uint8_t(VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR)
           : f == VK_BLEND_FACTOR_SRC1_ALPHA           ? uint8_t(VK_BLEND_FACTOR_SRC_ALPHA)
           : f == VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA ? uint8_t(VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA)
                                                       : f;
}

VkShaderModule module(VkDevice dev, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m;
    check(vkCreateShaderModule(dev, &ci, nullptr, &m), "vkCreateShaderModule");
    return m;
}

// Reserve for ordinary caches so the read doesn't repeatedly copy data as it grows.
template<class Byte>
std::vector<Byte> read_pipeline_file(const std::filesystem::path& path) {
    std::vector<Byte> data;
    if (FILE* stream = rt::open_file(path, "rb")) {
        std::error_code error;
        const auto size = std::filesystem::file_size(path, error);
        constexpr uintmax_t max_reserve = 64u * 1024u * 1024u;
        if (!error && size <= max_reserve) data.reserve(static_cast<size_t>(size));
        Byte buffer[65536];
        for (size_t n; (n = std::fread(buffer, 1, sizeof buffer, stream)) > 0;)
            data.insert(data.end(), buffer, buffer + n);
        std::fclose(stream);
    }
    return data;
}

// What interrupted cache writes left beside the cache (host/src/cache_file.cpp's temporary,
// ".qilin.tmp.cache.<pid>.<n>", and "pipelines.bin.tmp.<pid>.<n>" of earlier builds): a whole copy
// of the pipelines each, tens of MB, that nothing removed (a data folder was found holding twenty,
// 570 MB). One copy of the game runs on a data folder at a time (main.cpp's lock), and a write
// takes seconds: one an hour old is no running copy's.
void remove_stale_cache_temporaries(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    unsigned removed = 0;
    uintmax_t bytes = 0;
    const fs::path temporary_prefix(".qilin.tmp.cache.");
    const fs::path legacy_prefix("pipelines.bin.tmp.");
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const auto filename = it->path().filename();
        const auto& name = filename.native();
        if (!name.starts_with(temporary_prefix.native()) && !name.starts_with(legacy_prefix.native())) continue;
        std::error_code e;
        if (!it->is_regular_file(e) || e) continue;
        const auto written = it->last_write_time(e);
        if (e || now - written < std::chrono::hours(1)) continue;
        const uintmax_t size = it->file_size(e);
        if (fs::remove(it->path(), e) && !e) ++removed, bytes += size;
    }
    if (removed)
        rt::log("render: removed %u temporary files that interrupted cache writes left in %s (%llu MB)", removed,
                qilin::utf8_path(folder).c_str(), static_cast<unsigned long long>(bytes >> 20));
}

}  // namespace

struct Renderer::Impl {
    host::Gpu& gpu;
    unsigned scale;
    // RP_PROBE: the captured frame's texture copies, read back as they're made.
    struct CopyDump {
        Buffer buf;
        uint32_t w, h, format;
    };
    std::vector<CopyDump>* copy_dumps = nullptr;
    float anisotropy = 1.0f;  // for filtered textures (set_anisotropy)
    float lod_bias = 0.0f;    // added to mipmapped textures' own (set_lod_bias)
    bool true_color = false;  // set_true_color: the shaders' flag
    VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    Image efb, efb_depth, white;
    Image efb_other;  // made at the first change of pixel format: convert() draws into it, and the two swap
    // Multisampling (set_msaa): `samples` a pixel (1: none). With more, the draws go into efb_ms and
    // efb_depth_ms, and an EFB pass resolves into efb and efb_depth at its end what efb_resolve says
    // (render(): what reads the EFB after it; nothing at a frame's end). The pictures between frames
    // have twins of their own, and the EFB kept as a frame starts (keep_start) is kept as samples.
    static constexpr unsigned kResolveColor = 1, kResolveDepth = 2, kResolveAll = 3;
    uint32_t samples = 1, wanted_samples = 1, max_samples = 1;
    uint32_t samples_refused = UINT32_MAX;  // this many and more didn't fit in the graphics memory
    uint32_t asked_samples = 0;             // set_msaa's last
    bool between_refused = false;           // nor did the images for pictures between frames
    VkSampleCountFlags sample_counts = VK_SAMPLE_COUNT_1_BIT;  // the device's (create)
    Image efb_ms, efb_depth_ms, efb_ms_between, efb_depth_ms_between;
    unsigned efb_resolve = 0;
    std::vector<uint8_t> resolve_need;  // render(): what each pass resolves (its own comment there)
    // The EFB's passes (begin_planned). `lazy`: this frame's are planned; if not (FSR 3's scene, the
    // probe, pictures between frames), one is open all along but for what interrupts it.
    // `owed_color`, `owed_depth`: what copies clear, not done yet: the next pass begins with it, in the
    // next frame if this one has none left. settle() does it without waiting for one.
    bool lazy = false, in_pass = false;
    std::optional<gx::Copy> owed_color, owed_depth;
    // With multisampling, where the samples may have been drawn since they were last resolved: a pass over
    // part of the EFB resolves only that part, so what is read has to be looked up here (need_resolved).
    // Exact, as rectangles that may overlap: a pass may leave the samples it has resolved unwritten, and
    // those must never be resolved again.
    struct Region {
        std::vector<VkRect2D> parts;
        void add(const VkRect2D& r) {
            if (!r.extent.width || !r.extent.height) return;
            std::erase_if(parts, [&](const VkRect2D& p) { return covers(r, p); });
            for (const VkRect2D& p : parts)
                if (covers(p, r)) return;
            parts.push_back(r);
            if (parts.size() > 32) parts = {within({{0, 0}, {INT32_MAX, INT32_MAX}})};  // (all of these have their samples)
        }
        void remove(const VkRect2D& r) {
            std::vector<VkRect2D> left;
            for (const VkRect2D& p : parts) {
                const VkRect2D both = shared_part(p, r);
                if (!both.extent.width) {
                    left.push_back(p);
                    continue;
                }
                const uint32_t above = uint32_t(both.offset.y - p.offset.y), before = uint32_t(both.offset.x - p.offset.x);
                const uint32_t below = p.extent.height - above - both.extent.height, after = p.extent.width - before - both.extent.width;
                if (above) left.push_back({p.offset, {p.extent.width, above}});
                if (below) left.push_back({{p.offset.x, both.offset.y + int32_t(both.extent.height)}, {p.extent.width, below}});
                if (before) left.push_back({{p.offset.x, both.offset.y}, {before, both.extent.height}});
                if (after) left.push_back({{both.offset.x + int32_t(both.extent.width), both.offset.y}, {after, both.extent.height}});
            }
            parts = std::move(left);
        }
        // The least rectangle around what of it is in `r`.
        VkRect2D within(const VkRect2D& r) const {
            VkRect2D all{};
            for (const VkRect2D& p : parts) all = joined(all, shared_part(p, r));
            return all;
        }
    };
    struct Stale {
        Region color, depth;
    };
    Stale stale, stale_between;  // (the second: the EFB's for pictures between frames)
    EfbTraffic traffic;
    std::vector<uint8_t> held_resolve_need;  // recorded once for repeated interpolated pictures
    static constexpr VkImageUsageFlags kSampledColor =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    static constexpr VkImageUsageFlags kSampledDepth =
        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // The most samples at or below `n` the device has for the EFB's colour and depth.
    uint32_t supported_samples(unsigned n) const {
        uint32_t s = 1;
        for (uint32_t c = 2; c <= 8; c *= 2)
            if (c <= n && c < samples_refused && (sample_counts & c)) s = c;
        return s;
    }
    // A colour and a depth image, or neither (false): the graphics memory has no room for them.
    bool make_pair(Image& color, Image& depth, uint32_t w, uint32_t h, VkImageUsageFlags color_usage, VkImageUsageFlags depth_usage, uint32_t n) {
        VkResult failed = VK_SUCCESS;
        color = Image::try_create(gpu, w, h, kColor, color_usage, failed, 1, VkSampleCountFlagBits(n));
        depth = color.image ? Image::try_create(gpu, w, h, depth_format, depth_usage, failed, 1, VkSampleCountFlagBits(n)) : Image{};
        if (depth.image) return true;
        if (color.image) color.destroy(gpu);
        color = Image{};
        return false;
    }
    // Multisampled colour and depth for the EFB's size (none without multisampling); and their end.
    // False: no room for them.
    bool make_samples(Image& color, Image& depth) {
        return samples == 1 || make_pair(color, depth, efb.width, efb.height, kSampledColor, kSampledDepth, samples);
    }
    // The EFB's own, with fewer samples (or none) where these have no room.
    void make_efb_samples() {
        while (!make_samples(efb_ms, efb_depth_ms)) {
            samples_refused = samples;
            samples = wanted_samples = supported_samples(samples);
            rt::log("render: no graphics memory for %ux multisampling at this resolution: %ux instead", samples_refused, samples);
        }
    }
    // The pictures between frames turned off for want of graphics memory (until the samples change).
    void no_room_between() {
        if (!between_refused) rt::log("render: pictures between frames are off: no graphics memory for them");
        between_refused = true;
    }
    void destroy_samples(Image& color, Image& depth) {
        if (color.image) color.destroy(gpu), depth.destroy(gpu);
        color = depth = {};
    }
    // Multisampled images just made, into GENERAL: the depth at the far plane, the colour `c`
    // (none: left for fill_samples). Nothing without them.
    void clear_samples(VkCommandBuffer cmd, Image& color, Image& depth, const VkClearColorValue* c) {
        if (!color.image) return;
        host::transition(cmd, color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        host::transition(cmd, depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (c) vkCmdClearColorImage(cmd, color.image, VK_IMAGE_LAYOUT_GENERAL, c, 1, &all);
        const VkClearDepthStencilValue far{1.0f, 0};
        const VkImageSubresourceRange d{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(cmd, depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &d);
    }
    // The resolved EFB's picture drawn into every sample of efb_ms (made anew at a change of
    // samples), so the next frame goes on from it: the copy shader's RGBA8 in true colour, a byte
    // for a byte. (Outside the EFB's rendering; `s`: the slot whose descriptors it takes.)
    void fill_samples(VkCommandBuffer cmd, Slot& s) {
        if (!efb_ms.image) return;
        barrier(cmd);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = efb_ms.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {efb.width, efb.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, VkDescriptorImageInfo{efb_sampler, efb.view, VK_IMAGE_LAYOUT_GENERAL}, samples);
        FullscreenPush p{};
        p.src[2] = p.src[3] = 1.0f;
        p.format = 6;     // RGBA8
        p.flags = 4 | 8;  // with alpha, all eight bits
        p.gamma = 1.0f;
        p.filter[1] = 64;
        p.line = 1.0f / float(kEfbHeight);
        p.clamp_bottom = 1.0f;
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        const VkRect2D sc{{0, 0}, {efb.width, efb.height}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        barrier(cmd);
    }
    // The samples resolved into efb and efb_depth now (outside the EFB's rendering): an EFB pass
    // with nothing drawn, resolving both at its end.
    void resolve_now(VkCommandBuffer cmd) {
        if (samples == 1) return;
        barrier(cmd);
        const unsigned was = efb_resolve;
        efb_resolve = kResolveAll;
        begin_efb(cmd);
        vkCmdEndRendering(cmd);
        efb_resolve = was;
        barrier(cmd);
    }
    Slot slots[kMaxSlots];
    unsigned slot = 0;
    // GPU time per frame: two timestamps a slot, where the queue has them.
    VkQueryPool timestamps = VK_NULL_HANDLE;
    double ns_per_tick = 0;
    uint64_t tick_mask = 0;
    bool timed[kMaxSlots] = {};
    // ... and two more a slot around the vertex decode pass (decode_vertices), after the frames' and the
    // pictures between's.
    static constexpr uint32_t kDecodeQueries = 2 * kMaxSlots + 4;
    bool decode_timed[kMaxSlots] = {};
    uint64_t frames = 0;
    // Pictures between frames (render_held, render_between; Mario Kart's): the two frames
    // held, how the newer one's draws were drawn (to draw them again), an EFB of their own,
    // command buffers and state buffers of their own, and three pictures in turn (one may be
    // on screen while the next is drawn).
    struct Replay {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet textures = VK_NULL_HANDLE;
        int32_t key = -1;  // in replay_keys: the textures' views and samplers, where it samples a copy given up early
    };
    std::vector<TextureSetKey> replay_keys;
    std::unique_ptr<gx::Frame> held, held_prev;
    std::vector<Replay> replay;  // one for each of the held frame's draws
    bool keep_replay = false, can_blend = false;
    int why_not = -1;
    interp::Blender blender;
    gx::Copy between_clear{};    // the clearing copy the frame before ended with
    // Where the frame before didn't end by clearing the whole EFB (Wii Play's fights leave the
    // depth: docs/runtime.md), what the held frame started from: the EFB as it was, copied at the
    // start of its drawing (start_wanted), for its pictures between to start from (start_kept).
    Image start_color, start_depth;
    bool start_wanted = false, start_kept = false;
    Slot between[2];
    unsigned between_slot = 0, between_next = 0;
    Image efb_between, efb_depth_between, between_xfb[3];
    bool between_timed[2] = {};
    uint64_t between_gpu_ns = 0, between_gpu_timed = 0;
    uint64_t cost_frames = 0, cost_pictures = 0, cost_cpu_ns = 0, cost_gpu_ns = 0, cost_gpu_timed = 0;  // RP_INTERP_LOG

    VkShaderModule gx_vert, gx_frag, gx_frag_depth, fs_vert, clear_frag, copy_frag;
    VkShaderModule gx_frag_stages[16];  // specialised, by TEV stage count
    // The alpha test for each sample (build_gx): the ubershader's, and specialised to 1-4 TEV stages
    // (more: the ubershader's, specialised by its constants).
    static constexpr unsigned kCoverStages = 4;
    VkShaderModule gx_frag_cover, gx_frag_cover_stages[kCoverStages];
    // The plain modules with centroid inputs (with_centroid), for multisampled draws: the same kinds.
    VkShaderModule gx_frag_ms, gx_frag_depth_ms, gx_frag_stages_ms[16];
    // Each kind again with the depth tests before the shader (with_early_tests; depth_out 2).
    VkShaderModule early_frag, early_stages[16], early_ms, early_stages_ms[16], early_cover, early_cover_stages[kCoverStages];
    VkDescriptorSetLayout states_layout, textures_layout, copy_set_layout;
    VkPipelineLayout gx_layout, clear_layout, copy_layout;
    // The vertices the recorder left to the GPU (gx.hpp's GpuRun): decode.comp, its set and layout.
    VkShaderModule decode_comp = VK_NULL_HANDLE;
    VkDescriptorSetLayout decode_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout decode_layout = VK_NULL_HANDLE;
    VkPipeline decode_pipeline = VK_NULL_HANDLE;  // (none where the device can't take the pass: decode_able)
    // The device's limits the pass must fit, each frame (decode_vertices): a binding's range, the dispatch's groups.
    VkDeviceSize decode_range = 0;
    uint32_t decode_groups = 0;
    std::map<PipelineKey, VkPipeline> pipelines;  // the ubershader's (main thread)
    // Pipelines specialised to a draw's shape (gx.hpp, gx.frag): compiled by
    // worker threads into a pipeline cache kept on disk, the ubershader's
    // pipeline drawing until each is ready, so a new shape never stalls a
    // frame. RP_UBERSHADER=1 keeps to the ubershader.
    //
    // The ubershader's own pipelines (one per blend, write mask, logic op,
    // topology and vertex layout) can't wait: a draw needs one. So every
    // pipeline the game has used is remembered in pipelines.keys beside the
    // cache (and those seen while making this build are built in,
    // pipeline_seed.inc): the ubershader's are built before the first frame,
    // the specialised ones by the workers as the game starts; from the
    // driver's cache after the first run, a few milliseconds each. A draw
    // only compiles on the drawing thread when its pipeline is new to every
    // run so far, and the log says how long it took.
    enum class Specialize { kOff, kAsync, kSync } specialize = Specialize::kAsync;
    bool specialize_on = true;  // set_specialization
    struct SpecKey {
        gx::PipelineKey k;
        uint32_t shape;
        uint32_t samples;  // (PipelineKey's)
        bool operator<(const SpecKey& o) const {
            const int c = compare_pipeline_keys(k, o.k);
            return c != 0 ? c < 0 : shape != o.shape ? shape < o.shape : samples < o.samples;
        }
    };
    std::map<SpecKey, VkPipeline> specialized;  // ready (main thread)
    struct RequestState {
        bool promoted = false;  // main thread
        bool started = false;   // under spec_lock
    };
    // Only the main thread changes the map. Queued nodes stay in place until the workers stop.
    std::map<SpecKey, RequestState> requested;
    using Request = decltype(requested)::value_type;
    std::mutex spec_lock;
    std::condition_variable spec_wake;
    struct Job {
        bool uber;  // the ubershader's pipeline for key.k, or key specialised
        SpecKey key;
        Request* request = nullptr;  // specialised job's stable requested node
    };
    std::deque<Job> spec_queue;                                     // to compile
    // Shapes a draw is waiting for (drawn by the ubershader meanwhile): the
    // workers take these before the rest of the queue, so what's on screen now
    // (a new effect, the first time) is specialised first, not after the
    // remembered ones queued at start. A job taken from either is done once.
    std::deque<Request*> spec_urgent;
    std::vector<std::pair<SpecKey, VkPipeline>> spec_done;          // compiled, not yet taken
    std::vector<std::pair<PipelineKey, VkPipeline>> uber_done;      // the same, the ubershader's
    // Alternate buffers with the worker queues so map updates stay outside spec_lock.
    std::vector<std::pair<SpecKey, VkPipeline>> spec_taken;
    std::vector<std::pair<PipelineKey, VkPipeline>> uber_taken;
    std::atomic<bool> pipelines_ready{false};                 // both result queues are protected by spec_lock
    std::set<PipelineKey> uber_requested;                           // queued or built (main thread)
    bool spec_quit = false;
    std::vector<std::thread> spec_workers;
    // pipelines.keys: what the game used, appended to as new ones appear.
    std::filesystem::path keys_path;
    // Records not yet handed to the saver (under spec_lock: the main thread adds them; the program
    // ending, on whichever thread, writes them with Renderer::save_now). keys_waiting: some are.
    std::vector<uint8_t> keys_new;
    std::atomic<bool> keys_waiting{false};
    std::mutex save_io;  // one writer of the files at a time (the saver, or the program ending)
    // Writing the cache and the keys: a thread of its own, the keys at most every 20 s, the cache ever less (save_every)
    // (and at the end), never the drawing thread.
    std::thread saver;
    std::condition_variable save_wake;
    bool save_wanted = false, save_quit = false;
    bool save_cache_too = false;  // (under spec_lock) the cache as well as the keys
    std::atomic<bool> save_retry{false};
    host::SaveFailures save_failures;    // under spec_lock
    std::atomic<bool> saves_off{false};  // (save_failures gave up: nothing is written again)
    std::vector<uint8_t> keys_to_write;  // under spec_lock
    std::chrono::steady_clock::time_point last_save = std::chrono::steady_clock::now(), last_keys = last_save;
    // The driver hands the whole cache over as one piece, tens of megabytes, and each save hashes and writes it and
    // waits for the disk: ever more seldom as the game goes on finding a few more pipelines. (The keys, a few
    // kilobytes, have the next start compile what the cache hasn't. At the end it is saved.)
    std::chrono::seconds save_every{20};
    static constexpr size_t kFewPipelines = size_t{256} << 10;  // some thirty (save_now)
    size_t cache_file_bytes = 0;  // of the cache in the file, as read or last written (the saver's, after the start)
    uint64_t stalls = 0;      // pipelines compiled on the drawing thread
    double stall_ms = 0;
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    std::filesystem::path cache_path;
    size_t cache_saved_at = 0;  // pipelines (both kinds) when the cache was last written
    uint64_t draws_specialized = 0, draws_total = 0;
    // The kept geometry (kept_geometry.hpp), for the frames of every slot: what a frame's draws name in it
    // is never written while they may be drawn.
    // (Where the mapped memory is the host's, the draws read a copy in the GPU's own.)
    Buffer kept_vertices, kept_indices, kept_local_vertices, kept_local_indices;
    gx::KeptGeometry::Held kept_held;
    std::vector<VkBufferCopy> kept_regions[2];
    bool kept_refused = false;  // (said in the log)
    VkDeviceSize small_at = 0, zeros_at = 0;  // this frame's compact vertices and zeros, in the vertex buffer
    double spec_pending_ms = 0;  // compilation time of spec_done (under spec_lock)
    double spec_ms = 0;          // compilation time of collected pipelines (main thread)
    uint64_t spec_count = 0;
    std::map<unsigned, VkPipeline> clear_pipelines;  // colour mask | depth write << 4 | samples << 8
    std::array<VkPipeline, VK_SAMPLE_COUNT_8_BIT + 1> copy_pipelines{};  // by samples (1, 2, 4 or 8)
    std::map<SamplerKey, VkSampler> samplers;
    struct RecentSampler {
        gx::Sampler key{};
        VkSampler value = VK_NULL_HANDLE;
    };
    std::array<RecentSampler, 32> recent_samplers{};
    VkSampler unused_sampler = VK_NULL_HANDLE;  // for texture slots a draw doesn't use (one of samplers)
    VkSampler efb_sampler = VK_NULL_HANDLE, efb_depth_sampler = VK_NULL_HANDLE;  // linear for colour, nearest for depth

    std::unordered_map<int32_t, Spare> textures;  // by id, with the usage they were made for
    std::vector<Spare> spares;
    // spares and made_ahead: the drawing thread's and the recorder's (make_ahead). Held only to look
    // them up or change them, never while an image is made.
    std::mutex image_lock;
    // The game's new textures' images, made on the recorder's thread when its frame ends
    // (gx::set_texture_images) instead of on the drawing thread as the frame is drawn, where a
    // scene's first frame makes many. Taken by upload(); a frame never drawn gives its back.
    // RP_TEXTURES_AHEAD=0: all made as the frame is drawn, as before.
    std::unordered_map<uint64_t, Image> made_ahead;
    static bool ahead_on() {
        static const bool on = rt::env_integer<int>("RP_TEXTURES_AHEAD").value_or(1) != 0;
        return on;
    }
    void make_ahead(gx::Texture& t) {
        if (t.made || !t.width || !t.height || !t.levels) return;
        bool other_size = false;
        Image im = spare(t.width, t.height, t.levels, kUploaded, true, VK_NULL_HANDLE, other_size);  // (a texture is never the picture shown)
        if (!im.image) {
            VkResult failed = VK_SUCCESS;
            im = Image::try_create(gpu, t.width, t.height, kColor, kUploaded, failed, t.levels, VK_SAMPLE_COUNT_1_BIT, true);
            if (!im.image) return;  // (no room: upload finds what to do)
            auto& stats = gx::recorder_stats();
            stats.images_made.fetch_add(1, std::memory_order_relaxed);
            stats.images_ahead.fetch_add(1, std::memory_order_relaxed);
            stats.textures_made.fetch_add(1, std::memory_order_relaxed);
            if (other_size) stats.images_other_size.fetch_add(1, std::memory_order_relaxed);
        }
        static std::atomic<uint64_t> next{0};  // (no two renderers' tokens alike)
        t.made = ++next;
        std::lock_guard lock(image_lock);
        made_ahead.emplace(t.made, im);
    }
    // The image made ahead for `t`, or none (then obtain makes it).
    Image take_ahead(gx::Texture& t) {
        if (!t.made) return {};
        Image im;
        {
            std::lock_guard lock(image_lock);
            if (const auto it = made_ahead.find(t.made); it != made_ahead.end()) {
                im = it->second;
                made_ahead.erase(it);
            }
        }
        t.made = 0;
        if (im.image && (im.width != t.width || im.height != t.height || im.levels != t.levels)) im.destroy(gpu);  // (never: the texture's own size)
        return im;
    }
    // A frame not drawn: its textures' images made ahead are destroyed (never used by the GPU).
    void drop_ahead(gx::Texture& t) {
        if (Image im = take_ahead(t); im.image) im.destroy(gpu);
    }
    static void make_ahead_hook(void* self, gx::Texture& t) {
        const bool before = host::throw_lost(true);
        try {
            static_cast<Impl*>(self)->make_ahead(t);
        } catch (const host::DeviceLost&) {  // (the main thread says it, at its next call; this frame isn't drawn)
        }
        host::throw_lost(before);
    }
    static void drop_ahead_hook(void* self, gx::Texture& t) { static_cast<Impl*>(self)->drop_ahead(t); }
    // Copies made and given up within one frame (plan_copy_reuse): the packet after which each is
    // done with, in order, and the images free again before the frame ends.
    std::vector<std::pair<size_t, int32_t>> done_after;
    size_t done_next = 0;
    std::vector<int32_t> released_early;  // (sorted)
    std::vector<Image> free_in_frame;
    // A frame kept for pictures between frames (keep_replay): the copies given up early that a draw
    // samples (sorted), which a picture may make again; and each copy's image (by copy index)
    // with whether a picture makes it again (held_remake: the held frame's, null where not), and
    // the last packet of the held frame that samples it as made again (remake_until).
    std::vector<int32_t> sampled_early, planned_early;  // (planned_early: all given up early, sorted)
    std::vector<Image> copy_into;
    std::vector<uint8_t> copy_remade;
    std::vector<Image> held_remake;
    std::vector<size_t> remake_until;
    uint64_t pictures_drawn = 0;  // (the scratch images' ages)
    uint64_t spare_age_checked = 0;
    uint64_t spare_age_wait = kSpareFrames + 1;
    VkImage overdue_shown_spare = VK_NULL_HANDLE;
    std::map<uint32_t, Image> xfbs;  // by guest address
    // The picture the display shows (Renderer::set_shown): never handed out again or destroyed
    // as a spare, since the display draws it again under the menu.
    VkImage shown = VK_NULL_HANDLE;

    // ---- AMD FSR 3 (host/src/fsr3; docs/enhancements.md, C)
    // In a frame with a 3D scene (find_scene) the scene's draws are offset by AMD's jitter, a
    // fraction of a pixel, and, upscaling, drawn into the EFB's top left at the render size (the
    // EFB's over the ratio). At the scene's end its motion is drawn (draw_motion), FSR 3 makes the
    // whole EFB from it, and what follows (the HUD, the EFB copies) is drawn as ever.
    float fsr3_div = 0.0f;      // set_fsr3: 0 off, else how many times smaller the scene is drawn (1 native)
    bool fsr3_fg_wanted = false;  // ... its frame generation for the pictures between frames
    float fsr3_sharpness = 0.8f;
    int fsr3_ready = -1, fg_ready = -1;  // made (1), not on this device (0), not tried yet (-1)
    // FSR 3's pipelines (the upscaler's, and frame generation's when wanted) made on a thread of
    // their own from its first frame on (fsr3_on), so the first 3D scene doesn't wait for them; taken
    // up (fsr3_join) before anything else of FSR 3's is called.
    std::future<void> fsr3_warm;
    int fg_warm = -1;
    std::string fg_warm_why;
    uint32_t fsr3_off_frames = 0;  // frames since FSR 3 was turned off (release_fsr3)
    bool fsr3_released = true;     // its images given back (or never made)
    host::fsr3::Inputs fsr3_inputs;      // the motion image and the upscaler's output
    VkPipelineLayout motion_layout = VK_NULL_HANDLE;
    VkPipeline motion_pipelines[2] = {};  // the full and the compact vertices
    VkShaderModule motion_vs = VK_NULL_HANDLE, motion_fs = VK_NULL_HANDLE;
    // At the render size: the EFB shrunk as the scene starts (upscaling), and the scene's depth
    // as it ends (scaled up again for what's drawn after, and frame generation's).
    Image fsr3_color_small, fsr3_depth_small;
    bool depth_blits = false;  // depth_format can be blitted (else the depth isn't scaled)
    interp::Blender motion_blender;          // this frame's matrices paired with the frame before's
    std::unique_ptr<gx::Frame> motion_prev;  // the frame before (finished), for that
    std::vector<int8_t> persp;               // find_scene's: each state's projection is a perspective one (-1 not known)
    struct Scene {
        bool on = false;       // this frame's packets begin to end are FSR 3's scene
        size_t begin = 0, end = 0;
        uint32_t w = 0, h = 0;  // the render size, in the EFB's top left
        float sx = 1, sy = 1;   // EFB pixels to render pixels
        float jx = 0, jy = 0;   // this frame's jitter, render pixels
        float near_z = 0.1f, far_z = 1000.0f, fov_y = 1.0f;
        bool motion = false;    // the frame before paired: the motion is drawn
        bool reset = true;
    } scene;
    bool fsr3_reset = true;      // the next scene's history starts afresh
    uint32_t fsr3_index = 0;     // into the jitter sequence
    uint64_t fsr3_last_ns = 0;   // the last scene's time (dt)
    uint64_t fsr3_frames = 0, fsr3_motion_draws = 0;  // RP_FSR3_TRACE's counts
    // Frame generation (render_held's frames): the frame halfway between the one before and this
    // one, made from both by FSR 3 at the EFB's size, then copied to a picture as the frame's own
    // copy to the frame buffer is (fg_made), which render_between gives for the middle phases.
    Image fg_with_hud, fg_out, fg_made[3];
    unsigned fg_next = 0;
    const Image* fg_picture = nullptr;  // the held frame's made picture, or none
    uint64_t fg_frame = 0;
    host::Fsr3UpscaleInput fsr3_last{};  // what this frame's scene was upscaled with
    bool fsr3_did = false;               // this frame's scene was upscaled

    // An image of this size and use: a spare one if there is one. `shared`: its memory may be part of
    // a block shared with others (textures, EFB copies: Image::create); a spare that is never goes to
    // an image that may not (an XFB copy, a picture between frames).
    // `may_refuse`: without graphics memory for it, an empty one instead of the game's end.
    Image obtain(uint32_t w, uint32_t h, uint32_t levels, VkImageUsageFlags usage, bool shared = false, bool may_refuse = false) {
        bool other_size = false;
        if (Image found = spare(w, h, levels, usage, shared, shown, other_size); found.image) return found;
        auto& stats = gx::recorder_stats();
        stats.images_made.fetch_add(1, std::memory_order_relaxed);
        if (other_size) stats.images_other_size.fetch_add(1, std::memory_order_relaxed);
        if (usage == kUploaded) stats.textures_made.fetch_add(1, std::memory_order_relaxed);
        const uint64_t began = gx::now_ns();
        VkResult failed = VK_SUCCESS;
        Image made = may_refuse ? Image::try_create(gpu, w, h, kColor, usage, failed, levels, VK_SAMPLE_COUNT_1_BIT, shared)
                                : Image::create(gpu, w, h, kColor, usage, levels, VK_SAMPLE_COUNT_1_BIT, shared);
        const uint64_t took = gx::now_ns() - began;
        stats.images_ns.fetch_add(took, std::memory_order_relaxed);
        if (usage == kUploaded) stats.textures_ns.fetch_add(took, std::memory_order_relaxed);
        return made;
    }
    // The spare images given back to the driver, but for the one shown (the GPU idle).
    size_t give_back_spares() {
        const std::lock_guard lock(image_lock);
        return std::erase_if(spares, [this](Spare& sp) {
            if (sp.image.image == shown) return false;
            sp.image.destroy(gpu);
            return true;
        });
    }
    // A spare image of this size and use (not `not_this`), taken; or none, and whether one of another size was there.
    Image spare(uint32_t w, uint32_t h, uint32_t levels, VkImageUsageFlags usage, bool shared, VkImage not_this, bool& other_size) {
        std::lock_guard lock(image_lock);
        // Compare the adjacent dimensions together without an alignment requirement.
        static_assert(offsetof(Image, height) == offsetof(Image, width) + sizeof(uint32_t));
        const uint64_t wanted_size = std::bit_cast<uint64_t>(std::array{w, h});
        for (size_t i = 0; i < spares.size(); ++i) {
            const Image& im = spares[i].image;
            uint64_t size;
            std::memcpy(&size, reinterpret_cast<const char*>(&im) + offsetof(Image, width), sizeof size);
            if (spares[i].usage == usage && im.levels == levels && im.image != not_this && (shared || !im.pool_block)) {
                if (size != wanted_size) {
                    other_size = true;
                    continue;
                }
                Image found = im;
                spares[i] = spares.back();
                spares.pop_back();
                return found;
            }
        }
        return {};
    }
    // A frame's garbage, its fence passed: spare now. Old spares go.
    void recycle(Slot& s) {
        for (VkImageView v : s.views) vkDestroyImageView(gpu.device, v, nullptr);
        s.views.clear();
        // The cap: at least a frame's worth of what comes back. A fight makes
        // ~75 EFB copies a frame, each replacing last frame's image; capping
        // below that destroyed images every frame only to make them again.
        const size_t cap = std::max(kMaxSpares, 2 * s.garbage.size());
        std::lock_guard lock(image_lock);
        for (Spare& g : s.garbage) {
            g.since = frames;
            spares.push_back(g);
        }
        s.garbage.clear();
        // New spares cannot expire sooner than the ones already waiting.
        if (frames - spare_age_checked >= spare_age_wait ||
            (overdue_shown_spare && overdue_shown_spare != shown)) {
            spare_age_checked = frames;
            spare_age_wait = kSpareFrames + 1;
            overdue_shown_spare = VK_NULL_HANDLE;
            std::erase_if(spares, [this](Spare& sp) {
                const uint64_t age = frames - sp.since;
                if (age <= kSpareFrames) {
                    spare_age_wait = std::min(spare_age_wait, kSpareFrames + 1 - age);
                    return false;
                }
                if (sp.image.image == shown) {
                    // The displayed image can change without advancing the frame counter.
                    overdue_shown_spare = shown;
                    return false;
                }
                sp.image.destroy(gpu);
                return true;
            });
        }
        if (spares.size() > cap) {
            // A scene change can retire many images at once. Partition once
            // to keep the newest spares, including the picture still shown.
            const auto keep_age = [this](const Spare& sp) { return sp.image.image == shown ? UINT64_MAX : sp.since; };
            const auto first_old = spares.begin() + cap;
            std::nth_element(spares.begin(), first_old, spares.end(),
                             [&](const Spare& a, const Spare& b) { return keep_age(a) > keep_age(b); });
            for (auto it = first_old; it != spares.end(); ++it) it->image.destroy(gpu);
            spares.resize(cap);
        }
    }

    explicit Impl(host::Gpu& g, unsigned s) : gpu(g), scale(s) {}

    void set_anisotropy(unsigned level) {
        const float a = std::clamp(float(level), 1.0f, gpu.max_anisotropy);
        if (a == anisotropy) return;
        discard_held();  // the replay's descriptor sets name the old samplers (Mario Kart's A1)
        vkDeviceWaitIdle(gpu.device);  // the samplers may be in use
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        samplers.clear();
        recent_samplers = {};
        anisotropy = a;
    }
    // state.glsl's FLAG_LOD_BIAS and the player's bias in quarters, 8 more: for a device whose samplers have none.
    uint32_t shader_lod_bias() const { return (1u | uint32_t(std::lround(lod_bias * 4.0f) + 8) << 1) << 10; }
    void set_lod_bias(float bias) {
        const float b = std::clamp(bias, -2.0f, 2.0f);
        if (b == lod_bias) return;
        discard_held();  // the replay's descriptor sets name the old samplers, as set_anisotropy's
        vkDeviceWaitIdle(gpu.device);  // the samplers may be in use
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        samplers.clear();
        recent_samplers = {};
        lod_bias = b;
    }

    // ---- setup

    void create() {
        start_specialization();
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(gpu.physical, VK_FORMAT_D32_SFLOAT, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) depth_format = VK_FORMAT_X8_D24_UNORM_PACK32;
        // (Texture packs' replacements: at most 8192 a side, halved to fit. At the device's limit,
        // 16384 on most, one replacement took 1 GB decoded, 2 GB of staging and 1.3 GB on the GPU,
        // and running out of either ended the game.)
        gx::set_largest_texture(std::min(gpu.properties.limits.maxImageDimension2D, 8192u));
        {  // the samples the EFB's colour and depth can both have
            const VkPhysicalDeviceLimits& l = gpu.properties.limits;
            VkSampleCountFlags counts = l.framebufferColorSampleCounts & l.framebufferDepthSampleCounts;
            VkImageFormatProperties ip;
            const auto format_counts = [&](VkFormat f, VkImageUsageFlags usage) {
                return vkGetPhysicalDeviceImageFormatProperties(gpu.physical, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &ip) == VK_SUCCESS
                           ? ip.sampleCounts : VkSampleCountFlags{VK_SAMPLE_COUNT_1_BIT};
            };
            counts &= format_counts(kColor, kSampledColor);
            counts &= format_counts(depth_format, kSampledDepth);
            sample_counts = counts | VK_SAMPLE_COUNT_1_BIT;
            for (uint32_t c = 2; c <= 8; c *= 2)
                if (counts & c) max_samples = c;
            if (max_samples > 1 && !gpu.properties.limits.standardSampleLocations)  // (gx.frag's COVERAGE assumes them: a cut-out's edge a little off)
                rt::log("render: the GPU's sample locations aren't Vulkan's standard ones: alpha-tested edges are smoothed as if they were");
            samples = wanted_samples = supported_samples(wanted_samples);
            if (samples > 1) rt::log("render: %ux multisampling (the device has up to %ux)", samples, max_samples);
        }
        // Where the graphics memory hasn't room for the resolution asked for, the largest it has.
        const unsigned asked = scale;
        while (!make_pair(efb, efb_depth, kEfbWidth * scale, kEfbHeight * scale, kEfbUsage, kDepthUsage, 1))
            if (scale-- == 1) rt::fatal(nullptr, "render: the graphics card has no memory left even for the console's own resolution");
        if (scale != asked) rt::log("render: no graphics memory for %ux the console's resolution: %ux instead", asked, scale);
        make_efb_samples();
        white = Image::create(gpu, 1, 1, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        {
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> qs(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu.physical, &qn, qs.data());
            const uint32_t bits = gpu.family < qn ? qs[gpu.family].timestampValidBits : 0;
            if (bits && gpu.properties.limits.timestampPeriod > 0) {
                VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qi.queryCount = kDecodeQueries + 2 * kMaxSlots;  // two a slot, two for each of the slots pictures between frames use, two a slot for the decode pass
                check(vkCreateQueryPool(gpu.device, &qi, nullptr, &timestamps), "vkCreateQueryPool");
                ns_per_tick = gpu.properties.limits.timestampPeriod;
                tick_mask = bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1;
            }
        }
        for (Slot* each : {&slots[0], &slots[1], &slots[2], &between[0], &between[1]}) {
            Slot& s = *each;
            VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            pci.queueFamilyIndex = gpu.family;
            check(vkCreateCommandPool(gpu.device, &pci, nullptr, &s.pool), "vkCreateCommandPool");
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = s.pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            check(vkAllocateCommandBuffers(gpu.device, &cai, &s.cmd), "vkAllocateCommandBuffers");
            // Every submission for this slot uses its original command buffer, including one-time work.
            s.command_submit.commandBuffer = s.cmd;
            s.submission.commandBufferInfoCount = 1;
            s.submission.pCommandBufferInfos = &s.command_submit;
            VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            check(vkCreateFence(gpu.device, &fi, nullptr, &s.fence), "vkCreateFence");
            s.descriptors = descriptor_pool();
            // An MSAA change can allocate for a one-time copy before the first frame resets this slot.
            s.allocation.descriptorPool = s.descriptors;
            s.allocation.descriptorSetCount = 1;
            s.allocation.pSetLayouts = &s.allocation_layout;
        }
        gx_vert = module(gpu.device, kGxVert, sizeof kGxVert);
        // Every GX pixel shader: as built, with centroid inputs (multisampled draws), with the
        // depth tests before it (depth_out 2); and where the device blends with two sources,
        // its second output made the second source (with_dual_source).
        const auto frag = [&](const uint32_t* code, size_t bytes, bool ms, bool early_tests) {
            std::vector<uint32_t> spv = ms ? with_centroid(code, bytes) : std::vector<uint32_t>(code, code + bytes / 4);
            if (early_tests) spv = with_early_tests(std::move(spv));
            if (gpu.dual_source) spv = with_dual_source(std::move(spv));
            return module(gpu.device, spv.data(), spv.size() * 4);
        };
        gx_frag = frag(kGxFrag, sizeof kGxFrag, false, false);
        gx_frag_depth = frag(kGxFragDepth, sizeof kGxFragDepth, false, false);
        static constexpr struct {
            const uint32_t* code;
            size_t bytes;
        } kStages[16] = {{kGxFragStages1, sizeof kGxFragStages1}, {kGxFragStages2, sizeof kGxFragStages2}, {kGxFragStages3, sizeof kGxFragStages3}, {kGxFragStages4, sizeof kGxFragStages4}, {kGxFragStages5, sizeof kGxFragStages5}, {kGxFragStages6, sizeof kGxFragStages6}, {kGxFragStages7, sizeof kGxFragStages7}, {kGxFragStages8, sizeof kGxFragStages8}, {kGxFragStages9, sizeof kGxFragStages9}, {kGxFragStages10, sizeof kGxFragStages10}, {kGxFragStages11, sizeof kGxFragStages11}, {kGxFragStages12, sizeof kGxFragStages12}, {kGxFragStages13, sizeof kGxFragStages13}, {kGxFragStages14, sizeof kGxFragStages14}, {kGxFragStages15, sizeof kGxFragStages15}, {kGxFragStages16, sizeof kGxFragStages16}};
        for (unsigned i = 0; i < 16; ++i) gx_frag_stages[i] = frag(kStages[i].code, kStages[i].bytes, false, false);
        // With centroid inputs (with_centroid): for multisampled draws; the cover modules are only ever that.
        const auto centroid = [&](const uint32_t* code, size_t bytes) { return frag(code, bytes, true, false); };
        gx_frag_ms = centroid(kGxFrag, sizeof kGxFrag);
        gx_frag_depth_ms = centroid(kGxFragDepth, sizeof kGxFragDepth);
        for (unsigned i = 0; i < 16; ++i) gx_frag_stages_ms[i] = centroid(kStages[i].code, kStages[i].bytes);
        gx_frag_cover = centroid(kGxFragCoverage, sizeof kGxFragCoverage);
        static constexpr struct {
            const uint32_t* code;
            size_t bytes;
        } kCover[kCoverStages] = {{kGxFragCoverStages1, sizeof kGxFragCoverStages1}, {kGxFragCoverStages2, sizeof kGxFragCoverStages2},
                                  {kGxFragCoverStages3, sizeof kGxFragCoverStages3}, {kGxFragCoverStages4, sizeof kGxFragCoverStages4}};
        for (unsigned i = 0; i < kCoverStages; ++i) gx_frag_cover_stages[i] = centroid(kCover[i].code, kCover[i].bytes);
        const auto early = [&](const uint32_t* code, size_t bytes, bool ms) { return frag(code, bytes, ms, true); };
        early_frag = early(kGxFrag, sizeof kGxFrag, false);
        early_ms = early(kGxFrag, sizeof kGxFrag, true);
        for (unsigned i = 0; i < 16; ++i) early_stages[i] = early(kStages[i].code, kStages[i].bytes, false);
        for (unsigned i = 0; i < 16; ++i) early_stages_ms[i] = early(kStages[i].code, kStages[i].bytes, true);
        early_cover = early(kGxFragCoverage, sizeof kGxFragCoverage, true);
        for (unsigned i = 0; i < kCoverStages; ++i) early_cover_stages[i] = early(kCover[i].code, kCover[i].bytes, true);
        fs_vert = module(gpu.device, kFullscreenVert, sizeof kFullscreenVert);
        clear_frag = module(gpu.device, kClearFrag, sizeof kClearFrag);
        copy_frag = module(gpu.device, kCopyFrag, sizeof kCopyFrag);
        // Layouts.
        VkDescriptorSetLayoutBinding b0{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 1;
        li.pBindings = &b0;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &states_layout), "vkCreateDescriptorSetLayout");
        VkDescriptorSetLayoutBinding b1{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        li.pBindings = &b1;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &textures_layout), "vkCreateDescriptorSetLayout");
        // The copy shader's: what it reads, and a palette (copy.frag's C4, C8 and C14X2 over a copy).
        const VkDescriptorSetLayoutBinding b2[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                    {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
        li.bindingCount = 2;
        li.pBindings = b2;
        check(vkCreateDescriptorSetLayout(gpu.device, &li, nullptr, &copy_set_layout), "vkCreateDescriptorSetLayout");
        const VkDescriptorSetLayout gx_sets[] = {states_layout, textures_layout};
        VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = gx_sets;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &gx_layout), "vkCreatePipelineLayout");
        VkPushConstantRange fpr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FullscreenPush)};
        pli.setLayoutCount = 0;
        pli.pPushConstantRanges = &fpr;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &clear_layout), "vkCreatePipelineLayout");
        pli.setLayoutCount = 1;
        pli.pSetLayouts = &copy_set_layout;
        check(vkCreatePipelineLayout(gpu.device, &pli, nullptr, &copy_layout), "vkCreatePipelineLayout");
        // decode.comp: the vertex buffer it writes, then the runs, their raw vertices, the pages and their
        // table. Five storage buffers in one stage, where Vulkan promises four (some phones have no
        // more), and 64 invocations a group: on a device short of either the CPU decodes every vertex.
        const VkPhysicalDeviceLimits& dl = gpu.properties.limits;
        decode_range = dl.maxStorageBufferRange, decode_groups = dl.maxComputeWorkGroupCount[0];
        if (dl.maxPerStageDescriptorStorageBuffers < 5 || dl.maxDescriptorSetStorageBuffers < 5 || dl.maxPerStageResources < 5 ||
            dl.maxComputeWorkGroupSize[0] < 64 || dl.maxComputeWorkGroupInvocations < 64) {
            gx::set_gpu_vertices_device(false);
            rt::log("render: the GPU can't decode vertices here (%u storage buffers a stage, %u a set, %u invocations a group); the CPU "
                    "decodes them", dl.maxPerStageDescriptorStorageBuffers, dl.maxDescriptorSetStorageBuffers, dl.maxComputeWorkGroupInvocations);
        } else {
            gx::set_gpu_vertices_device(true);
            VkDescriptorSetLayoutBinding db[5];
            for (uint32_t i = 0; i < 5; ++i) db[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            dli.bindingCount = 5;
            dli.pBindings = db;
            check(vkCreateDescriptorSetLayout(gpu.device, &dli, nullptr, &decode_set_layout), "vkCreateDescriptorSetLayout");
            const VkPushConstantRange dpr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
            VkPipelineLayoutCreateInfo dpli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            dpli.setLayoutCount = 1;
            dpli.pSetLayouts = &decode_set_layout;
            dpli.pushConstantRangeCount = 1;
            dpli.pPushConstantRanges = &dpr;
            check(vkCreatePipelineLayout(gpu.device, &dpli, nullptr, &decode_layout), "vkCreatePipelineLayout");
            decode_comp = module(gpu.device, kDecodeComp, sizeof kDecodeComp);
            VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cpi.stage.module = decode_comp;
            cpi.stage.pName = "main";
            cpi.layout = decode_layout;
            check(vkCreateComputePipelines(gpu.device, VK_NULL_HANDLE, 1, &cpi, nullptr, &decode_pipeline), "vkCreateComputePipelines");
        }
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(gpu.device, &sci, nullptr, &efb_sampler), "vkCreateSampler");
        sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;  // depth: many GPUs can't filter D32
        check(vkCreateSampler(gpu.device, &sci, nullptr, &efb_depth_sampler), "vkCreateSampler");
        // First use: the EFB in GENERAL, cleared; the white texture filled.
        one_time([&](VkCommandBuffer cmd) {
            host::transition(cmd, efb.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, efb_depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
            host::transition(cmd, white.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            const VkClearColorValue black{{0, 0, 0, 1}}, one{{1, 1, 1, 1}};
            const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
            vkCmdClearColorImage(cmd, white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &one, 1, &all);
            const VkClearDepthStencilValue far{1.0f, 0};
            const VkImageSubresourceRange d{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
            vkCmdClearDepthStencilImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &d);
            host::transition(cmd, white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            clear_samples(cmd, efb_ms, efb_depth_ms, &black);
        });
        start_warmup();
    }

    template <class F>
    void one_time(F&& record) {
        Slot& s = slots[0];
        host::wait_fence(gpu.device, s.fence, "a frame", gpu.software);
        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        check(vkBeginCommandBuffer(s.cmd, &bi), "vkBeginCommandBuffer");
        record(s.cmd);
        check(vkEndCommandBuffer(s.cmd), "vkEndCommandBuffer");
        submit(s);
    }

    std::atomic<LoseAt> lose_at{LoseAt::never};  // (Renderer::lose_device)
    void submit(const Slot& s) {
        host::queue_submit(gpu, s.submission, s.fence, [this] { give_back_spares(); });
        if (lose_at.load(std::memory_order_relaxed) == LoseAt::submit) [[unlikely]] lose_at = LoseAt::never, check(VK_ERROR_DEVICE_LOST, "vkQueueSubmit2");
    }

    VkPipeline make_pipeline(VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout, bool vertices, VkPrimitiveTopology topology,
                             const VkPipelineColorBlendAttachmentState& blend, bool depth, bool depth_dynamic, int logic_op = -1,
                             bool line_width_dynamic = false, const VkSpecializationInfo* fs_constants = nullptr,
                             bool small_vertices = false, bool blend_dynamic = false, uint32_t samples_here = 1) {
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", fs_constants}};
        VkVertexInputBindingDescription binds[2] = {{0, sizeof(gx::Vertex), VK_VERTEX_INPUT_RATE_VERTEX},
                                                    {1, 0, VK_VERTEX_INPUT_RATE_VERTEX}};  // binding 1: zeros, stride 0
        std::vector<VkVertexInputAttributeDescription> attrs = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, pos)},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, normal)},
            {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, tangent)},
            {3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::Vertex, binormal)},
            {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::Vertex, color0)},
            {5, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::Vertex, color1)},
        };
        for (uint32_t i = 0; i < 8; ++i)
            attrs.push_back({6 + i, 0, VK_FORMAT_R32G32_SFLOAT, uint32_t(offsetof(gx::Vertex, uv) + 8 * i)});
        attrs.push_back({14, 0, VK_FORMAT_R32G32B32_UINT, offsetof(gx::Vertex, matrices)});
        if (small_vertices) {  // gx::SmallVertex; what it lacks reads zeros
            binds[0].stride = sizeof(gx::SmallVertex);
            attrs = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::SmallVertex, pos)},
                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(gx::SmallVertex, normal)},
                {2, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
                {3, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
                {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::SmallVertex, color0)},
                {5, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(gx::SmallVertex, color1)},
            };
            for (uint32_t i = 0; i < gx::kSmallUvs; ++i)
                attrs.push_back({6 + i, 0, VK_FORMAT_R32G32_SFLOAT, uint32_t(offsetof(gx::SmallVertex, uv) + 8 * i)});
            for (uint32_t i = gx::kSmallUvs; i < 8; ++i) attrs.push_back({6 + i, 1, VK_FORMAT_R32G32_SFLOAT, 0});
            attrs.push_back({14, 0, VK_FORMAT_R32G32B32_UINT, offsetof(gx::SmallVertex, matrices)});
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (vertices) {
            vi.vertexBindingDescriptionCount = small_vertices ? 2 : 1;
            vi.pVertexBindingDescriptions = binds;
            vi.vertexAttributeDescriptionCount = uint32_t(attrs.size());
            vi.pVertexAttributeDescriptions = attrs.data();
        }
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topology;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VkSampleCountFlagBits(samples_here);
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = depth;
        ds.depthWriteEnable = depth;
        ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        if (logic_op >= 0) {
            cb.logicOpEnable = VK_TRUE;
            cb.logicOp = VkLogicOp(logic_op);  // GX numbers its logic ops as Vulkan does
        }
        std::vector<VkDynamicState> dyn = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        if (line_width_dynamic) dyn.push_back(VK_DYNAMIC_STATE_LINE_WIDTH);
        if (blend_dynamic) {
            dyn.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT);
            dyn.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT);
            dyn.push_back(VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT);
            if (gpu.dynamic_logic) {
                dyn.push_back(VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT);
                dyn.push_back(VK_DYNAMIC_STATE_LOGIC_OP_EXT);
            }
        }
        if (depth_dynamic) {  // the GX pipelines
            dyn.insert(dyn.end(), {VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
                                   VK_DYNAMIC_STATE_DEPTH_COMPARE_OP});
            dyn.push_back(VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY);  // list or strip (Vulkan 1.3: within the class)
        }
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = uint32_t(dyn.size());
        dy.pDynamicStates = dyn.data();
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 1;
        ri.pColorAttachmentFormats = &kColor;
        ri.depthAttachmentFormat = depth ? depth_format : VK_FORMAT_UNDEFINED;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dy;
        pci.layout = layout;
        VkPipeline p;
        check(vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &p), "vkCreateGraphicsPipelines");
        return p;
    }

    // The blend state for a key, and its logic op (-1: none, or approximated
    // by blending where the GPU has no logic ops).
    VkPipelineColorBlendAttachmentState blend_for(const gx::PipelineKey& k, int& logic) const {
        VkPipelineColorBlendAttachmentState b{};
        b.blendEnable = k.blend;
        b.srcColorBlendFactor = VkBlendFactor(k.src);
        b.dstColorBlendFactor = VkBlendFactor(k.dst);
        b.colorBlendOp = VkBlendOp(k.op);
        b.srcAlphaBlendFactor = VkBlendFactor(k.src_alpha);
        b.dstAlphaBlendFactor = VkBlendFactor(k.dst_alpha);
        b.alphaBlendOp = VkBlendOp(k.op_alpha);
        b.colorWriteMask = k.write_mask;
        if (!gpu.dual_source) {
            // (The TEV's alpha is then the first source's, and constant destination alpha is
            // lost under such a blend: gx.frag's flag 1, draw_flags. Said once.)
            const auto plain = [](VkBlendFactor& f) {
                const uint8_t was = uint8_t(f);
                f = VkBlendFactor(single_source(was));
                return f != VkBlendFactor(was);
            };
            const bool src_changed = plain(b.srcColorBlendFactor);
            const bool dst_changed = plain(b.dstColorBlendFactor);
            if ((src_changed || dst_changed) && b.blendEnable) {
                static bool said = false;
                approximated(said, "constant destination alpha under a blend that reads the source's alpha keeps the source's: this GPU has no dual-source blending");
            }
        }
        logic = -1;
        if (k.logic) {
            const unsigned op = k.logic - 1u;
            if (gpu.logic_op) {
                logic = int(op);
                b.blendEnable = VK_FALSE;
            } else {
                static bool said = false;
                approximated(said, "logic ops are approximated with blending: this GPU has none");
                const LogicBlend& l = kLogicBlend[op];
                b.blendEnable = l.blend;
                b.srcColorBlendFactor = b.srcAlphaBlendFactor = l.src;
                b.dstColorBlendFactor = b.dstAlphaBlendFactor = l.dst;
                b.colorBlendOp = b.alphaBlendOp = l.subtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
            }
        }
        return b;
    }

    // With dynamic blend state (Gpu::dynamic_blend), the part of a key that
    // still needs a pipeline of its own: the blend (and the logic op, where
    // it's dynamic too or only approximated by blending) is set per draw.
    gx::PipelineKey base_key(gx::PipelineKey k) const {
        if (!gpu.dynamic_blend) return k;
        k.blend = k.src = k.dst = k.src_alpha = k.dst_alpha = k.op = k.op_alpha = 0;
        k.write_mask = 0xF;
        if (!gpu.logic_op || gpu.dynamic_logic) k.logic = 0;
        return k;
    }
    // Set a draw's blend state on the command buffer (dynamic blend only).
    void set_dynamic_blend(VkCommandBuffer cmd, const gx::PipelineKey& k) {
        int logic;
        const VkPipelineColorBlendAttachmentState b = blend_for(k, logic);
        const VkBool32 enable = b.blendEnable;
        vkCmdSetColorBlendEnableEXT(cmd, 0, 1, &enable);
        const VkColorBlendEquationEXT eq{b.srcColorBlendFactor, b.dstColorBlendFactor, b.colorBlendOp,
                                         b.srcAlphaBlendFactor, b.dstAlphaBlendFactor, b.alphaBlendOp};
        vkCmdSetColorBlendEquationEXT(cmd, 0, 1, &eq);
        const VkColorComponentFlags mask = b.colorWriteMask;
        vkCmdSetColorWriteMaskEXT(cmd, 0, 1, &mask);
        if (gpu.dynamic_logic) {
            vkCmdSetLogicOpEnableEXT(cmd, logic >= 0);
            if (logic >= 0) vkCmdSetLogicOpEXT(cmd, VkLogicOp(logic));
        }
    }

    // gx.frag's flags for a draw (its Push): 1 the blend reads the first source's alpha, so the
    // TEV's alpha is written there and not constant destination alpha (with dual-source blending
    // the blend reads the second source's, and the constant is kept); a logic op's help where
    // it is approximated by blending; true colour.
    uint32_t draw_flags(const gx::Draw& d) const {
        uint32_t flags = 0;
        const auto reads_src_alpha = [this](uint8_t factor) {
            if (!gpu.dual_source) factor = single_source(factor);
            return factor == VK_BLEND_FACTOR_SRC_ALPHA || factor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        };
        if (d.pipeline.blend && (reads_src_alpha(d.pipeline.src) || reads_src_alpha(d.pipeline.dst))) flags |= 1u;
        if (d.pipeline.logic && !gpu.logic_op) flags |= kLogicBlend[d.pipeline.logic - 1u].help << 4;
        if (true_color) flags |= 0x100u;
        if (!gpu.sampler_lod_bias) flags |= shader_lod_bias();
        return flags;
    }

    // A GX pipeline: the ubershader's, or specialised to `shape`, drawing `n` samples a pixel (thread-safe).
    VkPipeline build_gx(const gx::PipelineKey& k, const gx::ShapeWords* shape, uint32_t n) {
        if (lose_at.load(std::memory_order_relaxed) == LoseAt::pipeline) [[unlikely]] check(VK_ERROR_DEVICE_LOST, "vkCreateGraphicsPipelines");
        int logic;
        VkPipelineColorBlendAttachmentState b = blend_for(k, logic);
        if (gpu.dynamic_blend && gpu.dynamic_logic) logic = 0;  // logic op enable and op are dynamic: any value
        static constexpr VkPrimitiveTopology kTopology[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
        // Specialisation: constants 1-70 are the shape's words (constant 0, the
        // switch, is fixed on in the specialised modules; an entry for it is ignored),
        // 73 the samples (the cover modules').
        constexpr uint32_t kCount = 1 + gx::kShapeWords;
        uint32_t values[kCount + 1];
        VkSpecializationMapEntry entries[kCount + 1];
        VkSpecializationInfo info{};
        if (shape) {
            values[0] = 1;
            for (uint32_t i = 0; i < gx::kShapeWords; ++i) values[1 + i] = (*shape)[i];
            for (uint32_t i = 0; i < kCount; ++i) entries[i] = {i, uint32_t(i * sizeof(uint32_t)), sizeof(uint32_t)};
            info = {kCount, entries, sizeof values, values};
        }
        // Multisampled, a draw whose alpha test can fail (by its shape; the ubershader's, any) makes
        // the test for each sample (gx.frag's COVERAGE): a cut-out's edges smoothed as a polygon's,
        // the TEV still run once a pixel. Z-texture depth writers (rare) keep the plain test.
        const auto test_passes = [](uint32_t f3) {  // BP 0xF3 bits 16-23 (the shape's last word)
            const uint32_t a = f3 & 7, c = (f3 >> 3) & 7;  // 7 always, 0 never
            switch ((f3 >> 6) & 3) {
                case 0: return a == 7 && c == 7;
                case 1: return a == 7 || c == 7;
                case 2: return (a == 7 && c == 0) || (a == 0 && c == 7);
                default: return (a == 7 && c == 7) || (a == 0 && c == 0);
            }
        };
        const bool cover = n > 1 && k.depth_out != 1 && (k.depth_out == 0 || Renderer::early_cover()) && (!shape || !test_passes((*shape)[gx::kShapeWords - 1]));
        if (cover) {
            values[kCount] = n;
            entries[kCount] = {73, uint32_t(kCount * sizeof(uint32_t)), sizeof(uint32_t)};
            info = shape ? VkSpecializationInfo{kCount + 1, entries, sizeof values, values} : VkSpecializationInfo{1, entries + kCount, sizeof values, values};
        }
        const unsigned stages = shape ? (((*shape)[0] >> 10) & 15) : 0;  // (less one)
        const bool early = k.depth_out == 2;  // (the Z test before texturing: before the shader)
        const VkShaderModule fs = cover ? shape && stages < kCoverStages ? (early ? early_cover_stages : gx_frag_cover_stages)[stages]
                                                                         : early ? early_cover : gx_frag_cover
                                  : n > 1 ? shape ? (early ? early_stages_ms : gx_frag_stages_ms)[stages]
                                                  : k.depth_out == 1 ? gx_frag_depth_ms : early ? early_ms : gx_frag_ms
                                  : shape ? (early ? early_stages : gx_frag_stages)[stages]
                                          : k.depth_out == 1 ? gx_frag_depth : early ? early_frag : gx_frag;
        return make_pipeline(gx_vert, fs, gx_layout, true, kTopology[k.topology], b, true, true, logic,
                             k.topology == 1 && gpu.wide_lines, shape || cover ? &info : nullptr, k.small_vertices != 0, gpu.dynamic_blend, n);
    }

    // pipelines.keys records: a kind byte (0 the ubershader's, 1 specialised),
    // the key, and for 1 the shape's words.
    static constexpr char kKeysMagic[8] = {'P', 'O', 'P', 'K', 'E', 'Y', 'S', '1'};
    static constexpr size_t kKeysHeader = sizeof kKeysMagic + 8;
    void remember(bool uber, const gx::PipelineKey& k, uint32_t shape) {
        if (keys_path.empty()) return;
        std::lock_guard lock(spec_lock);
        keys_waiting.store(true, std::memory_order_relaxed);
        keys_new.push_back(uber ? 0 : 1);
        const auto* kb = reinterpret_cast<const uint8_t*>(&k);
        keys_new.insert(keys_new.end(), kb, kb + sizeof k);
        if (!uber) {
            const gx::ShapeWords w = gx::shape_words(shape);
            const auto* wb = reinterpret_cast<const uint8_t*>(w.data());
            keys_new.insert(keys_new.end(), wb, wb + sizeof w);
        }
    }
    // Queue every remembered pipeline (records after the header).
    void queue_remembered(const uint8_t* p, size_t n, std::deque<Job>& uber, std::deque<Job>& spec) {
        const size_t one = 1 + sizeof(gx::PipelineKey);
        while (n >= one) {
            const uint8_t kind = p[0];
            gx::PipelineKey k;
            std::memcpy(&k, p + 1, sizeof k);
            // A record cut short (the program stopped, or the disk full, mid-append) puts every one
            // appended after it out of step: its fields would index the tables here (kTopology,
            // kLogicBlend) and reach Vulkan as invalid enums. Stop there, keeping what came before.
            const auto factor = [](uint8_t f) { return f <= VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA; };  // (SRC1: constant destination alpha)
            if (k.topology >= 3 || k.blend > 1 || !factor(k.src) || !factor(k.dst) || !factor(k.src_alpha) || !factor(k.dst_alpha) ||
                k.op > VK_BLEND_OP_MAX || k.op_alpha > VK_BLEND_OP_MAX || k.write_mask > 15 || k.logic > 16 || k.depth_out > 2 ||
                k.small_vertices > 1)
                return;
            k = base_key(k);
            if (kind == 0) {
                if (uber_requested.insert({k, samples}).second) uber.push_back({true, {k, 0, samples}});
                p += one, n -= one;
            } else if (kind == 1 && n >= one + sizeof(gx::ShapeWords)) {
                gx::ShapeWords w;
                std::memcpy(w.data(), p + one, sizeof w);
                const SpecKey key{k, gx::intern_shape(w), samples};
                if (k.depth_out != 1) {
                    const auto [it, inserted] = requested.try_emplace(key);
                    if (inserted) spec.push_back({false, key, &*it});
                }
                p += one + sizeof w, n -= one + sizeof w;
            } else {
                return;  // damaged: keep what was read
            }
        }
    }
    static bool keys_header_ok(const uint8_t* p, size_t n) {
        uint32_t key_size, words;
        if (n < kKeysHeader || std::memcmp(p, kKeysMagic, sizeof kKeysMagic) != 0) return false;
        std::memcpy(&key_size, p + 8, 4);
        std::memcpy(&words, p + 12, 4);
        return key_size == sizeof(gx::PipelineKey) && words == gx::kShapeWords;
    }

    // Start-up: the workers, then everything remembered queued for them (the
    // ubershader's pipelines first: draws need them; then the shapes).
    void start_warmup() {
        if (specialize == Specialize::kOff) return;
        keys_path = host::user_folder() / "pipelines.keys";
        std::deque<Job> uber, spec;
        if (keys_header_ok(kPipelineSeed, sizeof kPipelineSeed))
            queue_remembered(kPipelineSeed + kKeysHeader, sizeof kPipelineSeed - kKeysHeader, uber, spec);
        if (g_game_seed && keys_header_ok(g_game_seed, g_game_seed_size))
            queue_remembered(g_game_seed + kKeysHeader, g_game_seed_size - kKeysHeader, uber, spec);
        const auto file = read_pipeline_file<uint8_t>(keys_path);
        if (keys_header_ok(file.data(), file.size())) {
            queue_remembered(file.data() + kKeysHeader, file.size() - kKeysHeader, uber, spec);
        } else {  // none yet, or from another build: start it again
            std::error_code ec;
            std::filesystem::remove(keys_path, ec);
            std::lock_guard lock(spec_lock);
            keys_waiting.store(true, std::memory_order_relaxed);
            keys_new.assign(kKeysMagic, kKeysMagic + sizeof kKeysMagic);
            const uint32_t key_size = sizeof(gx::PipelineKey), words = gx::kShapeWords;
            keys_new.insert(keys_new.end(), reinterpret_cast<const uint8_t*>(&key_size), reinterpret_cast<const uint8_t*>(&key_size) + 4);
            keys_new.insert(keys_new.end(), reinterpret_cast<const uint8_t*>(&words), reinterpret_cast<const uint8_t*>(&words) + 4);
        }
        if (gpu.dynamic_blend) {
            // Blend states are set per draw: the few pipelines left (each
            // topology, depth-writing or not, either vertex layout) are all
            // built now, so no draw ever waits for one.
            for (uint8_t topology = 0; topology < 3; ++topology)
                for (uint8_t depth_out = 0; depth_out < 3; ++depth_out)
                    for (uint8_t small = 0; small < 2; ++small) {
                        gx::PipelineKey k{};
                        k.topology = topology, k.depth_out = depth_out, k.small_vertices = small;
                        k = base_key(k);
                        if (uber_requested.insert({k, samples}).second) uber.push_back({true, {k, 0, samples}});
                    }
        }
        rt::log("pipelines: %llu of the ubershader's and %llu specialised remembered, compiling as the game starts",
                static_cast<unsigned long long>(uber.size()), static_cast<unsigned long long>(spec.size()));
        if (specialize == Specialize::kSync) {  // RP_SPECIALIZE_SYNC (the tests): each when first drawn, as before
            uber_requested.clear();
            requested.clear();
            return;
        }
        // The ubershader's now, before the first frame (a draw can't do without
        // one): a dozen or so, milliseconds each from the driver's cache after
        // the first run. The specialised ones go to the workers.
        const auto t0 = std::chrono::steady_clock::now();
        for (const Job& j : uber) pipelines[{j.key.k, j.key.samples}] = build_gx(j.key.k, nullptr, j.key.samples);
        if (!uber.empty())
            rt::log("pipelines: the ubershader's %llu built in %.0f ms before the first frame", static_cast<unsigned long long>(uber.size()),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        {
            std::lock_guard lock(spec_lock);
            spec_queue.insert(spec_queue.end(), spec.begin(), spec.end());
        }
        spec_wake.notify_all();
    }

    // The pipeline for a draw: specialised if ready, else the ubershader's
    // while a worker compiles it.
    // Keep the last draw's answer and a small cache for materials that
    // alternate. Compiled pipelines or an MSAA change invalidate cached lookups.
    struct CachedPipeline {
        gx::PipelineKey raw{};
        uint32_t shape = ~0u;
        uint64_t version = ~0ull;
        VkPipeline p = VK_NULL_HANDLE;
        bool specialized = false;
        bool specialize_on = true;
    };
    std::array<CachedPipeline, 32> recent_pipelines;
    CachedPipeline* last_pipeline = &recent_pipelines[0];
    uint64_t pipelines_version = 0;  // bumped whenever a pipeline is added to either map

    VkPipeline gx_pipeline(const gx::PipelineKey& raw, uint32_t shape) {
        const auto matches = [&](const CachedPipeline& entry) {
            return entry.version == pipelines_version && entry.shape == shape &&
                   entry.specialize_on == specialize_on && std::memcmp(&entry.raw, &raw, sizeof raw) == 0;
        };
        if (!matches(*last_pipeline)) {
            auto& entry = recent_pipelines[shape % recent_pipelines.size()];
            if (&entry == last_pipeline || !matches(entry)) {
                const uint64_t specialized_before = draws_specialized;
                VkPipeline p = gx_pipeline_lookup(raw, shape);
                entry = {raw, shape, pipelines_version, p, draws_specialized != specialized_before, specialize_on};
                last_pipeline = &entry;
                return p;
            }
            last_pipeline = &entry;
        }
        ++draws_total;
        if (last_pipeline->specialized) ++draws_specialized;
        return last_pipeline->p;
    }

    VkPipeline gx_pipeline_lookup(const gx::PipelineKey& raw, uint32_t shape) {
        ++draws_total;
        const gx::PipelineKey k = base_key(raw);
        if (specialize != Specialize::kOff && specialize_on && k.depth_out != 1) {  // depth-writing draws (rare) keep the ubershader
            const SpecKey key{k, shape, samples};
            if (auto it = specialized.find(key); it != specialized.end()) {
                ++draws_specialized;
                return it->second;
            }
            if (specialize == Specialize::kSync) {
                const gx::ShapeWords w = gx::shape_words(shape);
                ++draws_specialized;
                if (requested.try_emplace(key).second) remember(false, raw, shape);
                ++pipelines_version;
                return specialized[key] = build_gx(k, &w, samples);
            }
            const auto [request, inserted] = requested.try_emplace(key);
            if (inserted) remember(false, raw, shape);
            if (!request->second.promoted) {  // new or remembered, and on screen now
                request->second.promoted = true;
                std::lock_guard lock(spec_lock);
                spec_urgent.push_back(&*request);
                spec_wake.notify_one();
            }
        }
        auto& p = pipelines[{k, samples}];
        if (!p) {
            take_done();  // a worker may have just finished it
            if (!p) {     // new to every run so far (or not reached yet): compile it here
                const auto t0 = std::chrono::steady_clock::now();
                p = build_gx(k, nullptr, samples);
                ++pipelines_version;
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                ++stalls, stall_ms += ms;
                if (stalls <= 64)
                    rt::log("pipelines: the ubershader's pipeline for a new blend state compiled on the drawing thread in %.0f ms", ms);
                if (uber_requested.insert({k, samples}).second) remember(true, raw, 0);
            }
        }
        return p;
    }

    // A worker: compiles queued pipelines, in order.
    void compile_specialized() {
        set_this_thread_priority(Priority::background);  // the ubershaders cover it meanwhile
        host::throw_lost(true);
        try {
            compile_queued();
        } catch (const host::DeviceLost&) {  // (the drawing thread says it, at its next call)
        }
    }
    void compile_queued() {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(spec_lock);
                bool found = false;
                while (!found) {
                    spec_wake.wait(lock, [&] { return spec_quit || !spec_queue.empty() || !spec_urgent.empty(); });
                    if (spec_quit) return;
                    if (!spec_urgent.empty()) {
                        Request* request = spec_urgent.front();
                        job = {false, request->first, request};
                        spec_urgent.pop_front();
                    } else {
                        job = spec_queue.front();
                        spec_queue.pop_front();
                    }
                    // An urgent promotion and its original queue entry share this flag.
                    found = job.uber || !std::exchange(job.request->second.started, true);
                }
            }
            const auto t0 = std::chrono::steady_clock::now();
            VkPipeline p;
            if (job.uber) {
                p = build_gx(job.key.k, nullptr, job.key.samples);
            } else {
                const gx::ShapeWords w = gx::shape_words(job.key.shape);
                p = build_gx(job.key.k, &w, job.key.samples);
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::lock_guard lock(spec_lock);
            if (job.uber) {
                uber_done.push_back({{job.key.k, job.key.samples}, p});
            } else {
                spec_done.push_back({job.key, p});
                spec_pending_ms += ms;
            }
            pipelines_ready.store(true, std::memory_order_release);
        }
    }

    // Main thread: take what the workers finished.
    void take_done() {
        if (!pipelines_ready.load(std::memory_order_acquire)) return;
        double completed_ms;
        {
            std::lock_guard lock(spec_lock);
            spec_taken.swap(spec_done);
            uber_taken.swap(uber_done);
            completed_ms = std::exchange(spec_pending_ms, 0.0);
            pipelines_ready.store(false, std::memory_order_relaxed);
        }
        if (!spec_taken.empty() || !uber_taken.empty()) ++pipelines_version;
        spec_ms += completed_ms;
        spec_count += spec_taken.size();
        for (auto& [k, p] : spec_taken) specialized[k] = p;
        spec_taken.clear();
        for (auto& [k, p] : uber_taken) {
            VkPipeline& mine = pipelines[k];
            if (mine) vkDestroyPipeline(gpu.device, p, nullptr);  // the drawing thread got there first
            else mine = p;
        }
        uber_taken.clear();
    }

    // Main thread, each frame: take what the workers finished; now and then
    // have the cache and the new keys written, so the next run starts with
    // them compiled.
    void collect_specialized() {
        take_done();
        const size_t have = specialized.size() + pipelines.size();
        const bool new_keys = keys_waiting.load(std::memory_order_relaxed);
        if (!cache_path.empty() && !saves_off.load(std::memory_order_relaxed) &&
            (have > cache_saved_at || new_keys || save_retry.load(std::memory_order_relaxed))) {
            const auto now = std::chrono::steady_clock::now();
            const bool cache_due = (have > cache_saved_at || save_retry.load(std::memory_order_relaxed)) && now - last_save > save_every;
            if (cache_due || (new_keys && now - last_keys > std::chrono::seconds(20))) {
                last_keys = now;
                if (cache_due) {
                    last_save = now;
                    save_every = std::min(save_every * 2, std::chrono::seconds(320));
                    cache_saved_at = have;
                }
                std::lock_guard lock(spec_lock);
                save_cache_too |= cache_due;
                keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
                keys_new.clear();
                keys_waiting.store(false, std::memory_order_relaxed);
                save_wanted = true;
                save_wake.notify_all();
            }
        }
        if (frames % 600 == 0 && draws_total)
            rt::log("pipelines: %llu specialised (%.0f ms each to compile), %llu compiling; %.0f%% of draws specialised (last 600 frames); "
                    "%llu compiled on the drawing thread (%.0f ms in all)",
                    static_cast<unsigned long long>(specialized.size()), spec_count ? spec_ms / double(spec_count) : 0.0,
                    static_cast<unsigned long long>(requested.size() - specialized.size()),
                    100.0 * double(draws_specialized) / double(draws_total), static_cast<unsigned long long>(stalls), stall_ms);
        if (frames % 600 == 0) draws_specialized = draws_total = 0;
    }

    // The saver thread: the cache (vkGetPipelineCacheData needs no lock
    // against the workers' vkCreateGraphicsPipelines) and the new keys.
    void save_loop() {
        set_this_thread_priority(Priority::background);  // never ahead of a frame
        for (;;) {
            {
                std::unique_lock lock(spec_lock);
                save_wake.wait(lock, [&] { return save_wanted || save_quit; });
            }
            // The keys are taken and written under save_io, as Renderer::save_now does at the end:
            // records taken by one and written after the other's (the header after records) would
            // leave a file the next start throws away.
            const std::lock_guard io(save_io);
            std::vector<uint8_t> keys;
            bool quit, cache_too;
            {
                std::lock_guard lock(spec_lock);
                quit = save_quit;
                cache_too = std::exchange(save_cache_too, false) || quit;
                keys.swap(keys_to_write);
                save_wanted = false;
                save_retry.store(false, std::memory_order_relaxed);
            }
            if (!saves_off.load(std::memory_order_relaxed)) {
                const auto [keys_written, cache_written] = save_now(keys, cache_too, quit);
                std::lock_guard lock(spec_lock);
                if (save_failures.record(keys_written && cache_written)) {
                    saves_off.store(true, std::memory_order_relaxed);
                    rt::log("render: the pipelines can't be saved in %s (a read-only or full folder?): not tried again this session",
                            qilin::utf8_path(cache_path.parent_path()).c_str());
                } else if (!keys_written || !cache_written) {
                    if (!keys_written) keys_to_write.insert(keys_to_write.begin(), keys.begin(), keys.end());
                    save_retry.store(true, std::memory_order_relaxed);
                }
            }
            if (quit) return;
        }
    }
    std::pair<bool, bool> save_now(const std::vector<uint8_t>& keys, bool cache_too = true, bool last = true) {  // (under save_io)
        const bool keys_written = keys.empty() || keys_path.empty() ||
            host::cache_file::append(keys_path, {reinterpret_cast<const char*>(keys.data()), keys.size()});
        if (cache_path.empty() || !cache_too) return {keys_written, true};
        size_t size = 0;
        if (vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, nullptr) != VK_SUCCESS || size == 0)
            return {keys_written, false};
        // As large as the file's: nothing is new (a driver never drops what it was given), and the tens of megabytes
        // needn't be fetched, hashed and compared with the file's.
        const size_t whole = size;
        if (whole == cache_file_bytes) return {keys_written, true};
        // The run's last save keeps the program from ending, up to a second. For a few pipelines it isn't worth
        // that: the keys written above have the next start compile them in the background, and the cache is saved
        // with them then.
        if (last && keys_written && !keys_path.empty() && whole > cache_file_bytes &&
            whole - cache_file_bytes <= std::min(kFewPipelines, cache_file_bytes / 16)) {
            rt::log("pipelines: %zu KB of new ones left to the next start", (whole - cache_file_bytes) >> 10);
            return {true, true};
        }
        try {
            std::vector<char> data;
            data.reserve(size + sizeof(uint64_t));  // (the stamp's too: tens of megabytes aren't moved for it)
            data.resize(size);
            const VkResult result = vkGetPipelineCacheData(gpu.device, pipeline_cache, &size, data.data());
            if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || size == 0 || size > data.size())
                return {keys_written, false};
            data.resize(size);
            const uint64_t stamp = shaders_hash();
            data.insert(data.end(), reinterpret_cast<const char*>(&stamp), reinterpret_cast<const char*>(&stamp) + sizeof stamp);
            const bool written = host::cache_file::write_sealed(cache_path, {data.data(), data.size()});
            if (written) cache_file_bytes = whole;
            return {keys_written, written};
        } catch (const std::bad_alloc&) {
            return {keys_written, false};  // (no memory for the copy just now: tried again later, and the game goes on)
        }
    }

    // The shaders this program has, at the end of its saved pipelines: a driver never drops what it was given, so the
    // pipelines of each version before stayed in the file, read at every start and written again at every save.
    static uint64_t shaders_hash() {
        static const uint64_t hash = [] {
            uint64_t h = 1469598103934665603ull;  // FNV-1a over the words
            const auto add = [&h](const uint32_t* code, size_t bytes) {
                for (size_t i = 0; i < bytes / 4; ++i) h = (h ^ code[i]) * 1099511628211ull;
            };
            add(kGxVert, sizeof kGxVert), add(kGxFrag, sizeof kGxFrag), add(kGxFragDepth, sizeof kGxFragDepth);
            add(kGxFragCoverage, sizeof kGxFragCoverage), add(kGxFragCoverStages1, sizeof kGxFragCoverStages1), add(kGxFragCoverStages2, sizeof kGxFragCoverStages2);
            add(kGxFragCoverStages3, sizeof kGxFragCoverStages3), add(kGxFragCoverStages4, sizeof kGxFragCoverStages4), add(kGxFragStages1, sizeof kGxFragStages1);
            add(kGxFragStages2, sizeof kGxFragStages2), add(kGxFragStages3, sizeof kGxFragStages3), add(kGxFragStages4, sizeof kGxFragStages4);
            add(kGxFragStages5, sizeof kGxFragStages5), add(kGxFragStages6, sizeof kGxFragStages6), add(kGxFragStages7, sizeof kGxFragStages7);
            add(kGxFragStages8, sizeof kGxFragStages8), add(kGxFragStages9, sizeof kGxFragStages9), add(kGxFragStages10, sizeof kGxFragStages10);
            add(kGxFragStages11, sizeof kGxFragStages11), add(kGxFragStages12, sizeof kGxFragStages12), add(kGxFragStages13, sizeof kGxFragStages13);
            add(kGxFragStages14, sizeof kGxFragStages14), add(kGxFragStages15, sizeof kGxFragStages15), add(kGxFragStages16, sizeof kGxFragStages16);
            add(kFullscreenVert, sizeof kFullscreenVert), add(kDecodeComp, sizeof kDecodeComp), add(kClearFrag, sizeof kClearFrag);
            add(kCopyFrag, sizeof kCopyFrag);
            return h;
        }();
        return hash;
    }

    // The pipeline cache, from disk if there (the driver checks it's its own
    // and ignores it otherwise), the workers and the saver.
    void start_specialization() {
        if (const char* u = std::getenv("RP_UBERSHADER"); u && *u && *u != '0') specialize = Specialize::kOff;
        // RP_REPLAY (os.hpp's replay): nothing compiled meanwhile to change a picture.
        if (const char* r = std::getenv("RP_REPLAY"); r && *r && *r != '0') specialize = Specialize::kOff;
        if (const char* s = std::getenv("RP_SPECIALIZE_SYNC"); s && *s && *s != '0') specialize = Specialize::kSync;
        std::vector<char> data;
        if (specialize != Specialize::kOff) {
            cache_path = host::user_folder() / "pipelines.bin";
            remove_stale_cache_temporaries(host::user_folder());
            data = read_pipeline_file<char>(cache_path);
            // Another card's: it stays for that one, and this one has a file of its own (a laptop's two,
            // a card chosen in the menu: each change threw the other's away, and the stutter of the first
            // start came back). Another driver's of the same card is written over.
            uint32_t header[4] = {};
            const std::string_view there = host::cache_file::unsealed({data.data(), data.size()}).value_or(std::string_view{});
            if (there.size() >= 32) std::memcpy(header, there.data(), sizeof header);
            if (header[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
                (header[2] != gpu.properties.vendorID || header[3] != gpu.properties.deviceID)) {
                char own[48];
                std::snprintf(own, sizeof own, "pipelines-%04x-%04x.bin", gpu.properties.vendorID, gpu.properties.deviceID);
                cache_path = host::user_folder() / own;
                data = read_pipeline_file<char>(cache_path);
            }
        }
        // (Sealed: a file the disk or a power cut damaged past its header went to the driver, which could
        // then stop the game at every start.)
        std::string_view saved = host::cache_file::unsealed({data.data(), data.size()}).value_or(std::string_view{});
        if (!data.empty() && (saved.empty() || !gpu.pipeline_cache_fits(saved.data(), saved.size()))) {
            rt::log("render: the saved pipelines are another GPU's or driver's, or damaged: starting without them");
            saved = {};
        }
        if (const uint64_t stamp = shaders_hash(); !saved.empty()) {
            if (saved.size() > sizeof stamp && std::memcmp(saved.data() + saved.size() - sizeof stamp, &stamp, sizeof stamp) == 0) {
                saved.remove_suffix(sizeof stamp);
            } else {
                rt::log("render: the saved pipelines (%zu MB) are of another version's shaders: starting without them", saved.size() >> 20);
                saved = {};
            }
        }
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        ci.initialDataSize = saved.size();
        ci.pInitialData = saved.empty() ? nullptr : saved.data();
        if (vkCreatePipelineCache(gpu.device, &ci, nullptr, &pipeline_cache) != VK_SUCCESS) {
            ci.initialDataSize = 0;  // a damaged file: start empty
            ci.pInitialData = nullptr;
            check(vkCreatePipelineCache(gpu.device, &ci, nullptr, &pipeline_cache), "vkCreatePipelineCache");
        }
        cache_file_bytes = ci.initialDataSize;
        if (specialize == Specialize::kAsync) {
            // Leave a core each for the game and the drawing thread; at most 8.
            const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
            unsigned n = std::clamp(cores > 2 ? cores - 2 : 1u, 1u, 8u);
            if (const unsigned slower = qilin::host::background_cpu_count()) n = std::min(n, slower);  // (they share these: more would only take turns)
            try {
                for (unsigned i = 0; i < n; ++i) spec_workers.emplace_back([this] { compile_specialized(); });
            } catch (const std::system_error&) {  // (those there are do; without any, each is made where it's drawn)
                if (spec_workers.empty()) specialize = Specialize::kSync;
            }
        }
        if (specialize != Specialize::kOff) saver = rt::needed_thread([this] { save_loop(); });
    }
    void stop_specialization() {
        {
            std::lock_guard lock(spec_lock);
            spec_quit = true;
            spec_queue.clear(), spec_urgent.clear();
            keys_to_write.insert(keys_to_write.end(), keys_new.begin(), keys_new.end());
            keys_new.clear();
            keys_waiting.store(false, std::memory_order_relaxed);
        }
        spec_wake.notify_all();
        for (std::thread& t : spec_workers) t.join();
        take_done();
        {
            std::lock_guard lock(spec_lock);
            save_quit = true;  // final snapshot follows the compile workers
        }
        save_wake.notify_all();
        if (saver.joinable()) saver.join();  // writes the cache and the keys a last time
        for (auto& [k, p] : specialized) vkDestroyPipeline(gpu.device, p, nullptr);
        vkDestroyPipelineCache(gpu.device, pipeline_cache, nullptr);
    }
    VkPipeline clear_pipeline(unsigned mask, bool depth) {  // (into the EFB: its samples)
        auto& p = clear_pipelines[mask | (depth ? 16u : 0u) | samples << 8];
        if (p) return p;
        VkPipelineColorBlendAttachmentState b{};
        b.colorWriteMask = mask;
        p = make_pipeline(fs_vert, clear_frag, clear_layout, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, true, true, -1, false, nullptr,
                          false, false, samples);
        return p;
    }

    VkSampler sampler(const gx::Sampler& s) {
        // The same few samplers tend to recur across different textures.
        static_assert(sizeof(gx::Sampler) == 9 && offsetof(gx::Sampler, max_aniso) == 8);
        uint64_t word;
        std::memcpy(&word, &s, sizeof word);
        const size_t bucket = ((word ^ (uint64_t(s.max_aniso) << 48)) * 0x9e3779b97f4a7c15ULL) >> 59;
        auto& recent = recent_samplers[bucket];
        if (recent.value && recent.key == s) return recent.value;

        auto& v = samplers[{s}];
        if (v) {
            recent = {s, v};
            return v;
        }
        static constexpr VkSamplerAddressMode kWrap[3] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                          VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = s.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.minFilter = s.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.mipmapMode = s.mip >= 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = kWrap[std::min<unsigned>(s.wrap_s, 2)];
        sci.addressModeV = kWrap[std::min<unsigned>(s.wrap_t, 2)];
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        // The LOD as the hardware's (and Dolphin's) rules: with mipmaps, the
        // game's bias (1/32 steps) and range, a minimum above the maximum
        // taking the maximum; without, level 0 only.
        sci.maxLod = s.mip ? float(s.max_lod) / 16.0f : 0.0f;
        sci.minLod = s.mip ? float(std::min(s.min_lod, s.max_lod)) / 16.0f : 0.0f;
        // The player's bias (set_lod_bias) on top of the game's, within what the device takes (GX's
        // own reaches -4, past the 2 a device may stop at).
        const float most = gpu.properties.limits.maxSamplerLodBias;
        sci.mipLodBias = s.mip && gpu.sampler_lod_bias ? std::clamp(float(s.lod_bias) / 32.0f + lod_bias, -most, most) : 0.0f;
        // Without mipmaps GX still picks its minification filter where the texture shrinks (its
        // LOD above 0, the game's bias in it), but Vulkan clamps the LOD to maxLod before it
        // chooses, so a maxLod of 0 drew every shrunk texture with the magnification filter
        // (a point-sampled minify filtered, or the reverse). A quarter of a level lets the LOD
        // past 0, and nearest mipmapping still reads level 0 only (the spec's own way of it).
        if (!s.mip) {
            sci.maxLod = 0.25f;
            sci.mipLodBias = gpu.sampler_lod_bias ? std::clamp(float(s.lod_bias) / 32.0f, -most, most) : 0.0f;
        }
        // Anisotropic filtering: the game's own (GX filters up to 4x, a floor
        // at a grazing angle relies on it), or more as an enhancement. Linear
        // filtering throughout while it's on, as Dolphin has it.
        const float wanted = std::max(float(1u << s.max_aniso), anisotropy);
        if (wanted > 1.0f && gpu.max_anisotropy > 1.0f) {
            sci.anisotropyEnable = VK_TRUE;
            sci.maxAnisotropy = std::min(wanted, gpu.max_anisotropy);
            sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
            if (s.mip) sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        }
        check(vkCreateSampler(gpu.device, &sci, nullptr, &v), "vkCreateSampler");
        recent = {s, v};
        return v;
    }

    void ensure(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool local = false) {
        if (b.size >= size) return;
        b.destroy(gpu);
        b = (local ? Buffer::host_visible_local : Buffer::host_visible)(gpu, std::max<VkDeviceSize>(size + size / 2, 65536), usage);
    }
    // The same in the GPU's own memory, not mapped (copied into).
    void ensure_local(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
        if (b.size >= size) return;
        b.destroy(gpu);
        b.size = std::max<VkDeviceSize>(size + size / 2, 65536);
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = b.size;
        bci.usage = usage;
        check(vkCreateBuffer(gpu.device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(gpu.device, b.buffer, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(vkAllocateMemory(gpu.device, &mai, nullptr, &b.memory), "vkAllocateMemory");
        check(vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    }
    // Whether a mapped buffer's memory is the GPU's own too (one memory, as on phones and integrated GPUs,
    // or a resizable BAR): -1 not yet asked.
    int mapped_is_local = -1;
    std::vector<VkBufferCopy> copy_regions;  // (decode_vertices')

    // Whether the mapped buffers are the GPU's own memory (phones, integrated GPUs, a resizable BAR), asked once.
    bool mapped_memory_is_local() {
        if (mapped_is_local < 0) {
            Buffer probe = Buffer::host_visible(gpu, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(gpu.device, probe.buffer, &req);
            probe.destroy(gpu);
            const uint32_t type = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            mapped_is_local = (gpu.memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? 1 : 0;
            static const std::optional<int> asked = rt::env_integer<int>("RP_MAPPED_LOCAL");
            if (asked) mapped_is_local = *asked != 0;  // (rp_render_test_mapped_local_1 and _0; the pictures are the same)
            rt::log("render: the vertex decode pass reads %s", mapped_is_local ? "its mapped buffers (the GPU's own memory)"
                                                                               : "copies in the GPU's own memory (its mapped buffers are the host's)");
        }
        return mapped_is_local != 0;
    }
    // The kept geometry up to what `f` draws of it. (A longer buffer is written anew, and the one before
    // goes when this slot comes round again: every frame that read it has been waited for by then.)
    void upload_kept(VkCommandBuffer cmd, Slot& s, const gx::Frame& f) {
        for (Buffer& b : s.old_buffers) b.destroy(gpu);
        s.old_buffers.clear();
        if (f.kept_small == 0 && f.kept_indices == 0) return;
        const bool local = !mapped_memory_is_local();
        const auto room = [&](Buffer& b, Buffer& own, uint32_t n, unsigned row, VkBufferUsageFlags usage) {
            const VkDeviceSize bytes = VkDeviceSize{n} * gx::KeptGeometry::kBytes[row];
            if (b.size >= bytes) return;
            for (Buffer* old : {&b, &own})
                if (old->size) s.old_buffers.push_back(*old), *old = {};
            b = Buffer::host_visible(gpu, bytes, usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            // (Refused, on a full card: the draws read the mapped buffer, until a longer one is made.)
            if (local && !(own = Buffer::try_local(gpu, bytes, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT)).size && !std::exchange(kept_refused, true))
                rt::log("render: no graphics memory for a copy of the kept geometry: the GPU reads it from the host's");
            kept_held.room[row] = 0;
        };
        room(kept_vertices, kept_local_vertices, f.kept_small, gx::KeptGeometry::kSmall, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        room(kept_indices, kept_local_indices, f.kept_indices, gx::KeptGeometry::kIndices, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        uint8_t* const to[] = {static_cast<uint8_t*>(kept_vertices.mapped), static_cast<uint8_t*>(kept_indices.mapped)};
        for (auto& regions : kept_regions) regions.clear();
        const size_t bytes = gx::kept_geometry().copy(f, kept_held, to, [&](unsigned row, size_t at, size_t n) { kept_regions[row].push_back({at, at, n}); });
        gx::recorder_stats().upload_bytes.fetch_add(bytes, std::memory_order_relaxed);
        if (!local || bytes == 0) return;
        const Buffer* from[] = {&kept_vertices, &kept_indices};
        const Buffer* own[] = {&kept_local_vertices, &kept_local_indices};
        for (unsigned r = 0; r < 2; ++r)
            if (own[r]->size && !kept_regions[r].empty())
                vkCmdCopyBuffer(cmd, from[r]->buffer, own[r]->buffer, uint32_t(kept_regions[r].size()), kept_regions[r].data());
        barrier(cmd);
    }
    // Which of the two the draws read.
    const VkBuffer& kept_from(const Buffer& mapped, const Buffer& own) const { return own.size ? own.buffer : mapped.buffer; }
    // The buffers a draw's vertices (with the zeros for what they lack) and indices are in.
    void bind_geometry(VkCommandBuffer cmd, const Slot& s, const gx::Draw& d) {
        const VkBuffer buffers[2] = {d.kept ? kept_from(kept_vertices, kept_local_vertices) : d.pipeline.small_vertices ? s.small_buffer : s.vertices.buffer,
                                     s.vertices.buffer};
        const VkDeviceSize offsets[2] = {d.pipeline.small_vertices && !d.kept ? s.small_offset : 0, zeros_at};
        vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
        vkCmdBindIndexBuffer(cmd, d.kept ? kept_from(kept_indices, kept_local_indices) : s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    }
    // Which of them, to bind them only as it changes.
    static uint8_t geometry_of(const gx::Draw& d) { return uint8_t(d.pipeline.small_vertices | d.kept << 1); }

    // ---- a frame

    static constexpr VkRect2D joined(const VkRect2D& a, const VkRect2D& b) {
        if (!a.extent.width || !a.extent.height) return b;
        if (!b.extent.width || !b.extent.height) return a;
        const int32_t x0 = std::min(a.offset.x, b.offset.x), y0 = std::min(a.offset.y, b.offset.y);
        const int32_t x1 = std::max(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
        const int32_t y1 = std::max(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
        return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }
    static constexpr bool covers(const VkRect2D& outer, const VkRect2D& inner) {
        const VkRect2D both = joined(outer, inner);
        return both.offset.x == outer.offset.x && both.offset.y == outer.offset.y && both.extent.width == outer.extent.width &&
               both.extent.height == outer.extent.height;
    }
    // A rectangle in EFB pixels, in the image's.
    VkRect2D efb_rect(const int32_t (&r)[4]) const {
        VkRect2D v{{r[0] * int(scale), r[1] * int(scale)}, {uint32_t(r[2]) * scale, uint32_t(r[3]) * scale}};
        clamp_rect(v);
        return v;
    }
    static bool clears_color(const gx::Copy& c) { return c.clear_color && c.clear_alpha; }  // (all four channels)

    // What a pass does with the EFB's colour or depth: whether it has it at all, the copy whose clear
    // it starts from (none: what is in memory), and whether it is written back.
    struct PassUse {
        bool used = true;
        const gx::Copy* clear = nullptr;
        bool keep = true;
    };
    static constexpr VkRect2D shared_part(const VkRect2D& a, const VkRect2D& b) {
        const int32_t x0 = std::max(a.offset.x, b.offset.x), y0 = std::max(a.offset.y, b.offset.y);
        const int32_t x1 = std::min(a.offset.x + int32_t(a.extent.width), b.offset.x + int32_t(b.extent.width));
        const int32_t y1 = std::min(a.offset.y + int32_t(a.extent.height), b.offset.y + int32_t(b.extent.height));
        if (x1 <= x0 || y1 <= y0) return {};
        return {{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    }
    // What a copy may read of the EFB: its rectangle, and without the clamp bits lines above and below it.
    VkRect2D read_by(const gx::Copy& c) const {
        VkRect2D r = efb_rect(c.src);
        const int32_t above = c.clamp_top ? 0 : 4 * int32_t(scale), below = c.clamp_bottom ? 0 : 4 * int32_t(scale);
        r.offset.y -= above, r.extent.height += uint32_t(above + below);
        return shared_part(r, {{0, 0}, {efb.width, efb.height}});
    }
    // The part of the EFB a pass has to cover, besides what it draws, for `reads` (kResolve...) of `where` to
    // be resolved at its end.
    VkRect2D need_resolved(unsigned reads, const VkRect2D& where) const {
        if (samples == 1) return {};
        return joined(reads & kResolveColor ? stale.color.within(where) : VkRect2D{}, reads & kResolveDepth ? stale.depth.within(where) : VkRect2D{});
    }

    // A pass into the EFB over `area`. With multisampling, into the samples, and what efb_resolve
    // says is resolved at the end.
    void begin_pass(VkCommandBuffer cmd, const VkRect2D& area, const PassUse& of_color, const PassUse& of_depth) {
        const bool ms = samples > 1;
        const auto attachment = [](const PassUse& u, VkImageView view) {
            VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            a.imageView = view;
            a.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            a.loadOp = u.clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp = u.keep ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            return a;
        };
        VkRenderingAttachmentInfo color = attachment(of_color, ms ? efb_ms.view : efb.view);
        VkRenderingAttachmentInfo depth = attachment(of_depth, ms ? efb_depth_ms.view : efb_depth.view);
        if (of_color.clear)
            for (int i = 0; i < 4; ++i) color.clearValue.color.float32[i] = clear_channel(*of_color.clear, i);
        if (of_depth.clear) depth.clearValue.depthStencil.depth = float(of_depth.clear->clear_z) / 16777216.0f;
        if (ms && (efb_resolve & kResolveColor)) {
            color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            color.resolveImageView = efb.view;
            color.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        if (ms && (efb_resolve & kResolveDepth)) {  // (sample 0: the mode every device has)
            depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
            depth.resolveImageView = efb_depth.view;
            depth.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = area;
        ri.layerCount = 1;
        if (of_color.used) ri.colorAttachmentCount = 1, ri.pColorAttachments = &color;
        if (of_depth.used) ri.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &ri);
        in_pass = true;
        const uint64_t bytes = uint64_t{area.extent.width} * area.extent.height * 4 * samples;  // (colour or depth)
        ++traffic.passes;
        for (const PassUse* u : {&of_color, &of_depth}) {
            if (u->used && !u->clear) traffic.read += bytes;
            if (u->used && u->keep) traffic.written += bytes;
        }
        if (!ms) return;
        // (A pixel is resolved whole: a quarter of 4x's bytes, half of 2x's.)
        const auto resolved = [&](const PassUse& u, unsigned which, Region& old) {
            if (!u.used) return;
            if (efb_resolve & which) old.remove(area), traffic.written += bytes / samples;
            else old.add(area);
        };
        resolved(of_color, kResolveColor, stale.color), resolved(of_depth, kResolveDepth, stale.depth);
    }
    void begin_efb(VkCommandBuffer cmd) { begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, {}, {}); }
    void end_efb(VkCommandBuffer cmd) {
        if (!lazy || in_pass) vkCmdEndRendering(cmd);
        in_pass = false;
    }
    // begin_pass, with what is owed of the colour and depth it has: as the pass begins where the clear
    // covers it all, else in it. (`area` holds the rectangles owed.)
    void begin_owed(VkCommandBuffer cmd, const VkRect2D& area, PassUse color, PassUse depth) {
        const auto now_color = color.used ? std::exchange(owed_color, std::nullopt) : std::nullopt;
        const auto now_depth = depth.used ? std::exchange(owed_depth, std::nullopt) : std::nullopt;
        if (now_color && clears_color(*now_color) && covers(efb_rect(now_color->src), area)) color.clear = &*now_color;
        if (now_depth && covers(efb_rect(now_depth->src), area)) depth.clear = &*now_depth;
        begin_pass(cmd, area, color, depth);
        if (now_color && !color.clear) clear_now(cmd, *now_color);
        if (now_depth && !depth.clear) clear_now(cmd, *now_depth);
    }
    // The pass for the draws from packet `at` of `f` to the next copy or conversion, over their
    // scissors and what is owed. (Its state is all still to be set.)
    void begin_planned(VkCommandBuffer cmd, const gx::Frame& f, size_t at) {
        VkRect2D area = joined(owed_color ? efb_rect(owed_color->src) : VkRect2D{}, owed_depth ? efb_rect(owed_depth->src) : VkRect2D{});
        const gx::Copy* next = nullptr;  // the copy that ends it
        VkRect2D read{{0, 0}, {efb.width, efb.height}};  // (what ends it reads)
        const auto peek = std::upper_bound(f.peeks.begin(), f.peeks.end(), at, [](size_t p, const gx::Peek& r) { return p < r.at; });
        const size_t read_at = peek == f.peeks.end() ? SIZE_MAX : peek->at;  // (a depth the game reads: everything is written back for it)
        for (size_t i = at; i < f.packets.size() && i != read_at; ++i) {
            const gx::Packet& pk = f.packets[i];
            if (pk.kind == gx::Packet::kDraw) {
                const gx::Draw& d = f.draws[pk.index];
                if (d.scissor[2] > 0 && d.scissor[3] > 0) area = joined(area, efb_rect(d.scissor));
                continue;
            }
            if (pk.kind == gx::Packet::kCopy) next = &f.copies[pk.index], read = read_by(*next);
            break;
        }
        area = joined(area, need_resolved(efb_resolve, read));
        // What the next copy clears before anything else reads it needn't be written back, but
        // for what the copy itself reads (with multisampling, resolved in the pass: never the samples).
        const bool ends = next && next->clear && covers(efb_rect(next->src), area), reads_depth = next && next->from_depth && !next->to_xfb;
        PassUse color, depth;
        color.keep = !(ends && clears_color(*next) && (reads_depth || (efb_resolve & kResolveColor)));
        depth.keep = !(ends && next->clear_depth && (!reads_depth || (efb_resolve & kResolveDepth)));
        begin_owed(cmd, area, color, depth);
    }
    // The clears owed of the colour, the depth, done: before something other than a planned pass reads
    // it. Outside the EFB's rendering; what reads it waits for it with a barrier of its own.
    // With multisampling, `reads` (kResolve...) of `where` is resolved too, if it isn't yet.
    void settle(VkCommandBuffer cmd, bool color, bool depth, unsigned reads = 0, const VkRect2D& where = {}) {
        color = color && owed_color, depth = depth && owed_depth;
        const bool ms = samples > 1;
        const bool stale_color = ms && need_resolved(reads & kResolveColor, where).extent.width, stale_depth = ms && need_resolved(reads & kResolveDepth, where).extent.width;
        if (!color && !depth && !stale_color && !stale_depth) return;
        const bool drawn = color && !clears_color(*owed_color);  // (clear_now's pipeline has both)
        if (drawn) depth = owed_depth.has_value();
        const VkRect2D area = joined(joined(color ? efb_rect(owed_color->src) : VkRect2D{}, depth ? efb_rect(owed_depth->src) : VkRect2D{}), need_resolved(reads, where));
        const unsigned next_resolve = std::exchange(efb_resolve, ms ? reads : 0u);
        begin_owed(cmd, area, {.used = color || stale_color}, {.used = depth || drawn || stale_depth});
        vkCmdEndRendering(cmd);
        in_pass = false, efb_resolve = next_resolve;
    }

    static void barrier(VkCommandBuffer cmd) {  // everything before, before everything after
        static constexpr VkMemoryBarrier2 memory{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        };
        static constexpr VkDependencyInfo dependency{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .memoryBarrierCount = 1,
            .pMemoryBarriers = &memory,
        };
        vkCmdPipelineBarrier2(cmd, &dependency);
    }

    // A texture at half its size: its next level, or its only one averaged.
    static void halve(gx::Texture& t) {
        const uint32_t w = std::max(1u, t.width / 2), h = std::max(1u, t.height / 2);
        if (t.levels > 1) {
            t.rgba.erase(t.rgba.begin(), t.rgba.begin() + std::ptrdiff_t(size_t(t.width) * t.height * 4));
            --t.levels;
        } else {
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                    for (uint32_t c = 0; c < 4; ++c) {
                        const uint32_t x1 = std::min(x * 2 + 1, t.width - 1), y1 = std::min(y * 2 + 1, t.height - 1);
                        const auto at = [&](uint32_t px, uint32_t py) { return uint32_t(t.rgba[(size_t(py) * t.width + px) * 4 + c]); };
                        // (written behind what is still to be read)
                        t.rgba[(size_t(y) * w + x) * 4 + c] = uint8_t((at(x * 2, y * 2) + at(x1, y * 2) + at(x * 2, y1) + at(x1, y1) + 2) / 4);
                    }
            t.rgba.resize(size_t(w) * h * 4);
        }
        t.width = w, t.height = h, --t.lod_shift;
    }

    void upload(VkCommandBuffer cmd, Slot& s, std::vector<gx::Texture>& list) {
        VkDeviceSize total = 0;
        for (auto& t : list) total += t.rgba.size();
        // The staging grows to the frame with the most texture bytes (a pack's large replacements,
        // a scene's loading: hundreds of MB of host memory, per frame slot) and stayed that size for
        // the rest of the run. Given back once ten seconds of frames have needed under a quarter of
        // it (the slot's fence has passed: nothing reads it).
        constexpr VkDeviceSize kKeptStaging = VkDeviceSize(64) << 20;
        if (s.staging.size > kKeptStaging && total * 4 < s.staging.size) {
            if (++s.staging_quiet >= 600) {
                s.staging.destroy(gpu);
                s.staging_quiet = 0;
            }
        } else {
            s.staging_quiet = 0;
        }
        if (!total) return;
        ensure(s.staging, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);

        auto& barriers = s.upload_barriers;
        barriers.clear();
        barriers.reserve(list.size());
        for (auto& t : list) {
            Image im = take_ahead(t);
            if (!im.image) im = obtain(t.width, t.height, t.levels, kUploaded, true, t.width > 1 || t.height > 1);
            while (!im.image) {  // no room (a pack's large replacements): smaller, rather than the game's end
                static bool said = false;
                if (!said) rt::log("render: no graphics memory for a %ux%u texture: smaller ones from here on where they don't fit", t.width, t.height);
                said = true;
                halve(t);
                im = obtain(t.width, t.height, t.levels, kUploaded, true, t.width > 1 || t.height > 1);
            }
            VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = im.image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
            barriers.push_back(b);
            auto [entry, inserted] = textures.try_emplace(t.id);
            if (!inserted) s.garbage.push_back(entry->second);
            entry->second = {im, kUploaded, 0, t.lod_shift};
        }

        // The uploads target distinct images and read disjoint staging ranges.
        // Transition them as a batch so only these two points order the copies.
        VkDependencyInfo batch{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        batch.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
        batch.pImageMemoryBarriers = barriers.data();
        vkCmdPipelineBarrier2(cmd, &batch);
        VkDeviceSize at = 0;
        auto& regions = s.upload_regions;
        for (size_t i = 0; i < list.size(); ++i) {
            const auto& t = list[i];
            std::memcpy(static_cast<uint8_t*>(s.staging.mapped) + at, t.rgba.data(), t.rgba.size());
            if (const size_t previous = regions.size(); previous < t.levels) {
                regions.resize(t.levels);
                for (size_t l = previous; l < regions.size(); ++l) {
                    regions[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, static_cast<uint32_t>(l), 0, 1};
                    regions[l].imageExtent.depth = 1;
                }
            }
            VkDeviceSize off = at;
            for (uint32_t l = 0, w = t.width, h = t.height; l < t.levels; ++l, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
                auto& r = regions[l];
                r.bufferOffset = off;
                r.imageExtent.width = w;
                r.imageExtent.height = h;
                off += VkDeviceSize(w) * h * 4;
            }
            VkImageMemoryBarrier2& b = barriers[i];
            vkCmdCopyBufferToImage(cmd, s.staging.buffer, b.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   t.levels, regions.data());
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            at += t.rgba.size();
        }
        vkCmdPipelineBarrier2(cmd, &batch);
    }

    // The game's copies of the EFB to textures, in the order made. One still there after kLasting frames
    // was made once, to be shown for long (a Mii's face: Wii Sports makes it as the game starts and shows it
    // a minute later): it is read back once, one copy a frame at the most, for the renderer made after a
    // lost device (gx::keep_copy). One made anew every frame is gone by then, and costs nothing here.
    static constexpr uint64_t kLasting = 60;
    // How much of them is kept: a quarter on phones and on graphics cards with under 2 GB of their own.
    size_t kept_most() const {
#if !defined(QILIN_ANDROID) && !defined(QILIN_IOS)
        for (uint32_t i = 0; i < gpu.memory.memoryHeapCount; ++i)
            if ((gpu.memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && gpu.memory.memoryHeaps[i].size >= VkDeviceSize(1920) << 20)
                return gx::kKeptBytes;  // (a 2 GB card's heap is a little under 2 GB)
#endif
        return gx::kKeptBytes / 4;
    }
    std::deque<std::pair<int32_t, uint64_t>> lasting_from;
    void keep_lasting(VkCommandBuffer cmd, Slot& s) {
        for (; !lasting_from.empty() && frames - lasting_from.front().second >= kLasting && s.lasting_id < 0; lasting_from.pop_front()) {
            const auto it = textures.find(lasting_from.front().first);
            if (it == textures.end() || it->second.usage != kCopied || it->second.image.levels != 1) continue;
            const Image& im = it->second.image;
            const VkDeviceSize bytes = VkDeviceSize{im.width} * im.height * 4;
            if (bytes > kept_most() / 4) continue;
            s.lasting = Buffer::readback(gpu, bytes);
            s.lasting_id = it->first, s.lasting_w = im.width, s.lasting_h = im.height;
            host::transition(cmd, im.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy r{};
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {im.width, im.height, 1};
            vkCmdCopyImageToBuffer(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.lasting.buffer, 1, &r);
            host::transition(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            VkMemoryBarrier2 read{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};  // (for the host, once the fence has passed)
            read.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, read.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            read.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, read.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            di.memoryBarrierCount = 1, di.pMemoryBarriers = &read;
            vkCmdPipelineBarrier2(cmd, &di);
        }
    }
    void hand_lasting(Slot& s) {  // (its fence has passed)
        if (s.lasting_id < 0) return;
        const uint8_t* const at = static_cast<const uint8_t*>(s.lasting.mapped);
        if (textures.contains(s.lasting_id))  // (released meanwhile: of no more use)
            gx::keep_copy(s.lasting_id, s.lasting_w, s.lasting_h, {at, at + size_t{s.lasting_w} * s.lasting_h * 4}, kept_most());
        s.lasting.destroy(gpu);
        s.lasting_id = -1;
    }

    VkDescriptorPool descriptor_pool() const {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 + 5},  // (+ decode_vertices' set)
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * 4096 + 2 * 260}};  // (a copy's set has two)
        VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = 4096 + 260;
        dpi.poolSizeCount = 2;
        dpi.pPoolSizes = sizes;
        VkDescriptorPool pool;
        check(vkCreateDescriptorPool(gpu.device, &dpi, nullptr, &pool), "vkCreateDescriptorPool");
        return pool;
    }
    void reset_descriptors(Slot& s) {
        s.copy_descriptors.clear();
        check(vkResetDescriptorPool(gpu.device, s.descriptors, 0), "vkResetDescriptorPool");
        for (size_t i = 0; i < s.more_used; ++i) check(vkResetDescriptorPool(gpu.device, s.more_descriptors[i], 0), "vkResetDescriptorPool");
        s.more_used = 0;
        s.allocation.descriptorPool = s.descriptors;
    }

    VkDescriptorSet allocate(Slot& s, VkDescriptorSetLayout layout) {
        s.allocation_layout = layout;
        auto& ai = s.allocation;
        VkDescriptorSet set;
        // A pool used up (a frame with more than 4096 textures and samplers): the next one. (Another
        // answer isn't the pool's doing: a driver out of memory was asked again with 15 more pools, and
        // "out of descriptor sets" was what the player was told.)
        for (VkResult r; (r = vkAllocateDescriptorSets(gpu.device, &ai, &set)) != VK_SUCCESS;) {
            if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) check(r, "vkAllocateDescriptorSets");
            if (s.more_used == s.more_descriptors.size()) {
                if (s.more_descriptors.size() == 15) rt::fatal(nullptr, "render: out of descriptor sets in a frame");
                s.more_descriptors.push_back(descriptor_pool());
                rt::log("render: a frame needs more descriptor sets: %zu pools of them", s.more_descriptors.size() + 1);
            }
            ai.descriptorPool = s.more_descriptors[s.more_used++];
        }
        return set;
    }

    // The EFB's picture read as the other pixel format (gx::Packet::kConvert): drawn from
    // the EFB into its twin by the copy shader, pixel for pixel, and the twin is the EFB from
    // then on. (In the middle of the EFB's rendering, like a copy.) With multisampling, from
    // the resolved EFB into every sample of efb_ms (each pixel's converted average).
    void convert(VkCommandBuffer cmd, Slot& s, uint32_t kind) {
        end_efb(cmd);
        if (lazy) settle(cmd, true, false, kResolveColor, {{0, 0}, {efb.width, efb.height}});
        barrier(cmd);
        const bool ms = samples > 1;
        if (!ms && !efb_other.image) {
            VkResult failed = VK_SUCCESS;
            efb_other = Image::try_create(gpu, efb.width, efb.height, kColor, kEfbUsage, failed);
            if (!efb_other.image) {  // (the EFB stays as it is: colours a little off where a game mixes the formats)
                static bool said = false;
                if (!said) rt::log("render: no graphics memory for the EFB's change of pixel format: left out");
                said = true;
                if (!lazy) begin_efb(cmd);
                return;
            }
            host::transition(cmd, efb_other.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        }
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = ms ? efb_ms.view : efb_other.view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {efb.width, efb.height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, VkDescriptorImageInfo{efb_sampler, efb.view, VK_IMAGE_LAYOUT_GENERAL}, samples);
        const VkViewport vp{0, 0, float(efb.width), float(efb.height), 0, 1};
        const VkRect2D sc{{0, 0}, {efb.width, efb.height}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        FullscreenPush p{};
        p.src[2] = p.src[3] = 1.0f;
        p.format = kind == 0 ? 0xFFFEu : 0xFFFDu;
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        if (!ms) std::swap(efb, efb_other);  // (with: the next pass that resolves makes efb anew)
        else stale.color.add({{0, 0}, {efb.width, efb.height}});
        ++traffic.passes, traffic.read += uint64_t{efb.width} * efb.height * 4, traffic.written += uint64_t{efb.width} * efb.height * 4 * samples;
        barrier(cmd);
        if (!lazy) begin_efb(cmd);
    }

    // The copy shader bound to read `ii` (inside the copy's rendering, into `n` samples a pixel),
    // and `palette` (a C4, C8 or C14X2 patch's colours; none: the white texture).
    void bind_copy(VkCommandBuffer cmd, Slot& s, const VkDescriptorImageInfo& ii, uint32_t n = 1, VkImageView palette = VK_NULL_HANDLE) {
        if (!palette) palette = white.view;
        VkPipeline& copy_pipeline = copy_pipelines[n];
        if (!copy_pipeline) {
            VkPipelineColorBlendAttachmentState b{};
            b.colorWriteMask = 0xF;
            copy_pipeline = make_pipeline(fs_vert, copy_frag, copy_layout, false, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, b, false, false, -1, false,
                                          nullptr, false, false, n);
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pipeline);
        // Successive copies usually read the same EFB view. The set can be
        // bound again because its descriptors stay immutable until the slot's
        // fence has passed and reset_descriptors() resets the pool.
        const auto found = std::find_if(s.copy_descriptors.begin(), s.copy_descriptors.end(), [&](const CopyDescriptor& cached) {
            return cached.image.sampler == ii.sampler && cached.image.imageView == ii.imageView &&
                   cached.image.imageLayout == ii.imageLayout && cached.palette == palette;
        });
        VkDescriptorSet set;
        if (found != s.copy_descriptors.end()) {
            set = found->set;
        } else {
            set = allocate(s, copy_set_layout);
            const VkDescriptorImageInfo pi{efb_depth_sampler, palette, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            for (uint32_t b = 0; b < 2; ++b) {
                wr[b].dstSet = set;
                wr[b].dstBinding = b;
                wr[b].descriptorCount = 1;
                wr[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                wr[b].pImageInfo = b ? &pi : &ii;
            }
            vkUpdateDescriptorSets(gpu.device, 2, wr, 0, nullptr);
            s.copy_descriptors.push_back({ii, palette, set});
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, copy_layout, 0, 1, &set, 0, nullptr);
    }

    // `picture`: for a picture between frames (render_between): a texture copy only
    // clears, and the copy to the frame buffer goes to that picture.
    // `source` (FSR 3's frame generation): the copy to the frame buffer made from that image, the
    // EFB's size, instead; `clears` false: the copy doesn't clear the EFB after. `again`: a picture
    // between frames makes this texture copy again into that image, one of the picture's own
    // (held_remake, draw_picture).
    void copy(VkCommandBuffer cmd, Slot& s, const gx::Copy& c, Image* picture = nullptr, VkImageView source = VK_NULL_HANDLE, bool clears = true,
              Image* again = nullptr) {
        if (picture && !c.to_xfb && !again) return clear_after(cmd, c);
        end_efb(cmd);
        if (lazy) {  // what it reads, and what is owed that its own clear won't cover
            const bool reads_depth = c.from_depth && !c.to_xfb;
            const auto left = [&](const std::optional<gx::Copy>& owed) { return owed && !covers(efb_rect(c.src), efb_rect(owed->src)); };
            settle(cmd, !reads_depth || (c.clear && (clears_color(c) ? left(owed_color) : c.clear_color || c.clear_alpha)),
                   reads_depth || (c.clear && c.clear_depth && left(owed_depth)), reads_depth ? kResolveDepth : kResolveColor, read_by(c));
        }
        barrier(cmd);
        const uint32_t w = std::max(1u, c.dest_width * scale), h = std::max(1u, c.dest_height * scale);
        Image* target;
        if (c.to_xfb) {
            Image& x = picture ? *picture : xfbs[c.dest & 0x1FFFFFFFu];
            if (x.width != w || x.height != h) {
                if (x.image) s.garbage.push_back({x, kXfb, 0});
                x = obtain(w, h, 1, kXfb);
            }
            target = &x;
        } else if (again) {
            target = again;
        } else {
            auto [entry, inserted] = textures.try_emplace(c.texture);
            if (!inserted) s.garbage.push_back(entry->second);
            Image im;
            for (size_t i = 0; i < free_in_frame.size(); ++i)
                if (free_in_frame[i].width == w && free_in_frame[i].height == h) {
                    im = free_in_frame[i];
                    free_in_frame[i] = free_in_frame.back();
                    free_in_frame.pop_back();
                    break;
                }
            entry->second = {im.image ? im : obtain(w, h, 1, kCopied, true), kCopied, 0};
            if (!picture) lasting_from.push_back({c.texture, frames});
            target = &entry->second.image;
        }
        host::transition(cmd, target->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = target->view;
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {w, h}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        bind_copy(cmd, s, c.from_depth && !c.to_xfb ? VkDescriptorImageInfo{efb_depth_sampler, efb_depth.view, VK_IMAGE_LAYOUT_GENERAL}
                                                    : VkDescriptorImageInfo{efb_sampler, source ? source : efb.view, VK_IMAGE_LAYOUT_GENERAL});
        const VkViewport vp{0, 0, float(w), float(h), 0, 1};
        const VkRect2D sc{{0, 0}, {w, h}};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        FullscreenPush p{};
        p.src[0] = float(c.src[0]) / kEfbWidth;
        p.src[1] = float(c.src[1]) / kEfbHeight;
        p.src[2] = float(c.src[2]) / kEfbWidth;
        p.src[3] = float(c.src[3]) / kEfbHeight;
        p.format = c.to_xfb ? 0xFFFFu : c.format;
        p.flags = (c.half_scale ? 1u : 0u) | (c.from_depth && !c.to_xfb ? 2u : 0u) | (c.efb_alpha ? 4u : 0u) | (true_color ? 8u : 0u);
        p.gamma = c.gamma;
        for (int i = 0; i < 3; ++i) p.filter[i] = c.filter[i];
        // The TV deflicker filter blurs across native Wii rows even at higher resolutions.
        // Preserve unusual copy weights used for effects, and texture/depth copies.
        if (c.to_xfb && scale > 1 && c.filter[0] + c.filter[1] + c.filter[2] == 64) {
            p.filter[0] = p.filter[2] = 0;
            p.filter[1] = 64;
        }
        // Without the clamp bits the hardware reads past the rectangle, into the EFB around it.
        p.line = 1.0f / float(kEfbHeight);
        p.clamp_top = (float(c.clamp_top ? c.src[1] : 0) + 0.5f) / float(kEfbHeight);
        p.clamp_bottom = (float(c.clamp_bottom ? c.src[1] + c.src[3] : int(kEfbHeight)) - 0.5f) / float(kEfbHeight);
        vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        // Both later GX draws and presentation sample the copy.
        host::transition(cmd, target->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                         c.to_xfb ? kXfbLayout : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (copy_dumps && !c.to_xfb) {  // RP_PROBE: this copy's texture, as the draws after it sample it
            CopyDump dmp{Buffer::readback(gpu, VkDeviceSize(w) * h * 4), w, h, c.format};
            host::transition(cmd, target->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy r{};
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {w, h, 1};
            vkCmdCopyImageToBuffer(cmd, target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dmp.buf.buffer, 1, &r);
            host::transition(cmd, target->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            copy_dumps->push_back(std::move(dmp));
        }
        barrier(cmd);
        if (!lazy) begin_efb(cmd);
        if (clears) clear_after(cmd, c);
    }
    // A texture with EFB copies over it (gx::Packet::kCompose, texture.cpp's texture_lookup): its
    // picture from memory (uploaded as the frame began) drawn at the internal scale, as the
    // copies are, texel for texel (nearest), and each patch's rectangle of a copy drawn over it by
    // the copy shader, read as the texture's format (a palette format's through its palette);
    // newest last. Each mip level is made so, from the texture's own level and the patches in it
    // (a half-scale copy the game made into a level). It is that texture from then on. In the
    // middle of the EFB's rendering, like a copy.
    void compose(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, const gx::Composite& c) {
        const auto base = textures.find(c.texture);
        if (base == textures.end()) return;
        end_efb(cmd);
        barrier(cmd);
        const Image& from = base->second.image;
        // (Its levels as uploaded: a texture pack's replacement is never composited.)
        const uint32_t levels = std::clamp(std::min(c.levels, from.levels), 1u, uint32_t(std::bit_width(std::max(c.width, c.height) * scale)));
        const uint32_t w = std::max(1u, c.width * scale), h = std::max(1u, c.height * scale);
        const uint64_t made0 = gx::recorder_stats().images_made.load(std::memory_order_relaxed);
        Image im = obtain(w, h, levels, kCopied, true);
        if (gx::recorder_stats().images_made.load(std::memory_order_relaxed) != made0)
            gx::recorder_stats().composites_made.fetch_add(1, std::memory_order_relaxed);
        host::transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkImageView palette = VK_NULL_HANDLE;
        if (c.palette >= 0)
            if (auto it = textures.find(c.palette); it != textures.end()) palette = it->second.image.view;
        // A view of one level (the image's own where it has one), kept until the slot's fence passes.
        const auto level_view = [&](const Image& of, uint32_t level) {
            if (of.levels == 1) return of.view;
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = of.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = of.format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 1};
            VkImageView v;
            check(vkCreateImageView(gpu.device, &vci, nullptr, &v), "vkCreateImageView");
            s.views.push_back(v);
            return v;
        };
        for (uint32_t level = 0; level < levels; ++level) {
            const uint32_t lw = std::max(1u, w >> level), lh = std::max(1u, h >> level);    // this level's pixels
            const uint32_t gw = std::max(1u, c.width >> level), gh = std::max(1u, c.height >> level);  // ... and texels
            const float sx = float(lw) / float(gw), sy = float(lh) / float(gh);
            VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            color.imageView = level_view(im, level);
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {lw, lh}};
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            vkCmdBeginRendering(cmd, &ri);
            // `src` in texels of an image `fw` x `fh` texels big whose view is `view`; drawn at `dst`
            // (this level's texels). (Format 0x200 from and to the same: the picture as it is.)
            const auto draw = [&](VkImageView view, float fw, float fh, const uint32_t src[4], const uint32_t dst[2], uint32_t format) {
                if (fw <= 0.0f || fh <= 0.0f) return;
                bind_copy(cmd, s, VkDescriptorImageInfo{efb_depth_sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, 1, palette);
                FullscreenPush q{};
                q.src[0] = float(src[0]) / fw, q.src[1] = float(src[1]) / fh;
                q.src[2] = float(src[2]) / fw, q.src[3] = float(src[3]) / fh;
                q.format = format;
                q.gamma = 1.0f;
                q.filter[1] = 64;
                vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof q, &q);
                const VkViewport vp{float(dst[0]) * sx, float(dst[1]) * sy, float(src[2]) * sx, float(src[3]) * sy, 0, 1};
                VkRect2D sc{{int32_t(std::lround(vp.x)), int32_t(std::lround(vp.y))},
                            {uint32_t(std::lround(vp.width)), uint32_t(std::lround(vp.height))}};
                sc.extent.width = std::min(sc.extent.width, lw - std::min(lw, uint32_t(sc.offset.x)));
                sc.extent.height = std::min(sc.extent.height, lh - std::min(lh, uint32_t(sc.offset.y)));
                if (!sc.extent.width || !sc.extent.height) return;
                vkCmdSetViewport(cmd, 0, 1, &vp);
                vkCmdSetScissor(cmd, 0, 1, &sc);
                vkCmdDraw(cmd, 3, 1, 0, 0);
            };
            {
                const uint32_t whole[4] = {0, 0, gw, gh}, origin[2] = {0, 0};
                // (The uploaded level's own size: a texel of it to a texel here.)
                draw(level_view(from, level), float(gw), float(gh), whole, origin, 0x200u);
            }
            for (uint32_t i = 0; i < c.count && c.first + i < f.patches.size(); ++i) {
                const gx::Patch& p = f.patches[c.first + i];
                if (p.level != level) continue;
                const auto copy_it = textures.find(p.copy);
                if (copy_it == textures.end() || !p.src[2] || !p.src[3]) continue;  // (a copy this renderer never made)
                // (copy.frag: the copy's picture read as the texture's format; the copy is at the internal scale)
                const Image& copy_image = copy_it->second.image;
                draw(copy_image.view, float(copy_image.width) / float(scale), float(copy_image.height) / float(scale), p.src, p.dst,
                     0x200u | (uint32_t(p.from) << 4) | p.to);
            }
            vkCmdEndRendering(cmd);
        }
        host::transition(cmd, im.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        s.garbage.push_back(base->second);
        base->second = {im, kCopied, 0, 0};
        barrier(cmd);
        if (!lazy) begin_efb(cmd);
    }

    // A clear's channel as the EFB holds it: with alpha (RGBA6) six bits a channel, as a draw
    // writes them (gx.frag: n/63), the clear's eight cut to their top six as the console's are
    // (Dolphin's ClearScreen); else, or in true colour, all eight. (At 255 a channel the six-bit
    // EFB held 0x80 as 128/255, where a draw of it holds 130: blending over a cleared background
    // read another colour than over one drawn.)
    float clear_channel(const gx::Copy& c, int i) const {
        return c.efb_alpha && !true_color ? float(c.clear_rgba[i] >> 2) / 63.0f : float(c.clear_rgba[i]) / 255.0f;
    }

    // What a copy clears of the EFB once it is made: now, inside the EFB's rendering, or, planned, owed
    // to the next pass (copy() settled what this doesn't cover).
    void clear_after(VkCommandBuffer cmd, const gx::Copy& c) {
        if (!lazy) return clear_now(cmd, c);
        const VkRect2D r = efb_rect(c.src);
        if (!c.clear || !r.extent.width || !r.extent.height) return;
        if (c.clear_color || c.clear_alpha) owed_color = c, owed_color->clear_depth = false;
        if (c.clear_depth) owed_depth = c, owed_depth->clear_color = owed_depth->clear_alpha = false;
    }
    void clear_now(VkCommandBuffer cmd, const gx::Copy& c) {
        if (c.clear && (c.clear_color || c.clear_alpha || c.clear_depth)) {
            const unsigned mask = (c.clear_color ? 7u : 0u) | (c.clear_alpha ? 8u : 0u);
            if (mask == 15u || mask == 0u) {
                // All of the colour, or none, and the depth: the GPU's own clear (no
                // pixel shader; a GPU can clear a whole surface without writing it
                // pixel by pixel). Exactly the values the clear pipeline writes.
                const VkRect2D cs = efb_rect(c.src);
                if (cs.extent.width && cs.extent.height) {
                    VkClearAttachment a[2];
                    uint32_t n = 0;
                    if (mask == 15u) {
                        a[n] = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
                        for (int i = 0; i < 4; ++i) a[n].clearValue.color.float32[i] = clear_channel(c, i);
                        ++n;
                    }
                    if (c.clear_depth) {
                        a[n] = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}};
                        a[n].clearValue.depthStencil = {float(c.clear_z) / 16777216.0f, 0};
                        ++n;
                    }
                    const VkClearRect r{cs, 0, 1};
                    if (n) vkCmdClearAttachments(cmd, n, a, 1, &r);
                }
                return;
            }
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, clear_pipeline(mask, c.clear_depth));
            vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
            vkCmdSetDepthTestEnable(cmd, c.clear_depth);
            vkCmdSetDepthWriteEnable(cmd, c.clear_depth);
            vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_ALWAYS);
            // (The topology is dynamic in the clear pipeline too: left alone it was the last draw's,
            // lines or points, or never set in a frame that starts with a clear: VUID-vkCmdDraw-None-07842.)
            vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
            const VkViewport cv{float(c.src[0] * int(scale)), float(c.src[1] * int(scale)), float(c.src[2] * int(scale)),
                                float(c.src[3] * int(scale)), 0, 1};
            const VkRect2D cs = efb_rect(c.src);
            vkCmdSetViewport(cmd, 0, 1, &cv);
            vkCmdSetScissor(cmd, 0, 1, &cs);
            FullscreenPush q{};
            for (int i = 0; i < 4; ++i) q.color[i] = clear_channel(c, i);
            q.depth = float(c.clear_z) / 16777216.0f;
            vkCmdPushConstants(cmd, clear_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof q, &q);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
    }

    // A draw's viewport at the internal scale (sx across, sy down); false where it's empty or one the
    // device can't take (VUIDs 01771-01777: wider or taller than maxViewportDimensions, past
    // viewportBoundsRange, or not a number, from XF registers left wild): that draw is skipped.
    bool draw_viewport(const gx::Draw& d, float sx, float sy, VkViewport& vp) const {
        vp = {d.viewport[0] * sx, d.viewport[1] * sy, d.viewport[2] * sx, d.viewport[3] * sy,
              std::clamp(d.viewport[4], 0.0f, 1.0f), std::clamp(d.viewport[5], 0.0f, 1.0f)};
        const VkPhysicalDeviceLimits& l = gpu.properties.limits;
        const float lo = l.viewportBoundsRange[0], hi = l.viewportBoundsRange[1];
        return vp.width > 0.0f && vp.height > 0.0f && vp.width <= float(l.maxViewportDimensions[0]) &&
               vp.height <= float(l.maxViewportDimensions[1]) && vp.x >= lo && vp.y >= lo && vp.x + vp.width <= hi &&
               vp.y + vp.height <= hi && vp.minDepth == vp.minDepth && vp.maxDepth == vp.maxDepth;  // (NaN fails each)
    }

    void clamp_rect(VkRect2D& r) const {
        const int32_t W = int32_t(efb.width), H = int32_t(efb.height);
        int32_t x0 = std::clamp(r.offset.x, 0, W), y0 = std::clamp(r.offset.y, 0, H);
        int32_t x1 = std::clamp(r.offset.x + int32_t(r.extent.width), 0, W), y1 = std::clamp(r.offset.y + int32_t(r.extent.height), 0, H);
        r = {{x0, y0}, {uint32_t(std::max(0, x1 - x0)), uint32_t(std::max(0, y1 - y0))}};
    }

    // RP_PROBE's log: every packet that changed the pixel (slot i+1 is
    // after packet i), with the draw's blend, depth, TEV and texture state.
    void report_probe(const gx::Frame& f, const uint8_t* data, size_t count) {
        const auto at = [&](size_t i) { return data + i * 8; };
        for (size_t i = 0; i < f.copies.size(); ++i) {
            const gx::Copy& c = f.copies[i];
            rt::log("copy %llu: %s src %d,%d %dx%d -> %ux%u format %X%s gamma %.1f filter %u/%u/%u%s%s%s%s texture %d at %08X", static_cast<unsigned long long>(i),
                    c.to_xfb ? "XFB" : "texture", c.src[0], c.src[1], c.src[2], c.src[3], c.dest_width, c.dest_height, c.format,
                    c.half_scale ? " half" : "", c.gamma, c.filter[0], c.filter[1], c.filter[2], c.from_depth ? " depth" : "",
                    c.efb_alpha ? " alpha" : "", c.clamp_top ? " clamp-top" : "", c.clamp_bottom ? " clamp-bottom" : "", c.texture, c.dest);
        }
        for (size_t i = 0; i + 1 <= count && i < f.packets.size(); ++i) {
            const uint8_t *a = at(i), *b = at(i + 1);
            if (std::memcmp(a, b, 8) == 0) continue;
            float za, zb;
            std::memcpy(&za, a + 4, 4), std::memcpy(&zb, b + 4, 4);
            const gx::Packet& pk = f.packets[i];
            if (pk.kind == gx::Packet::kConvert) {
                rt::log("probe #%llu the pixel format, %s: rgba %u,%u,%u,%u -> %u,%u,%u,%u", static_cast<unsigned long long>(i),
                        pk.index == 0 ? "RGB8 to RGBA6" : "RGBA6 to RGB8", a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
                continue;
            }
            if (pk.kind == gx::Packet::kCompose) continue;  // (a texture made: the EFB is as it was)
            if (pk.kind == gx::Packet::kCopy) {
                const gx::Copy& c = f.copies[pk.index];
                rt::log("probe #%llu copy%s: rgba %u,%u,%u,%u -> %u,%u,%u,%u  z %.7f -> %.7f", static_cast<unsigned long long>(i), c.clear ? " (clears)" : "",
                        a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3], za, zb);
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            const gx::State st = f.states[d.state];  // (a copy: the frame keeps its states as blocks)
            const auto& bp = st.bp;
            const auto reg = [&](unsigned r) { return bp[r / 4][r % 4]; };
            const unsigned stages = ((reg(0x00) >> 10) & 15) + 1;
            rt::log("probe #%llu draw %u (primitive %u): rgba %u,%u,%u,%u -> %u,%u,%u,%u  z %.7f -> %.7f", static_cast<unsigned long long>(i), pk.index, d.primitive, a[0], a[1], a[2], a[3], b[0], b[1],
                    b[2], b[3], za, zb);
            rt::log("    blend %u src %u dst %u op %u mask %X logic %u | z test %u write %u func %u | %u vertices, cull %u, has %X",
                    d.pipeline.blend, d.pipeline.src, d.pipeline.dst, d.pipeline.op, d.pipeline.write_mask, d.pipeline.logic,
                    d.depth_test, d.depth_write, d.depth_func, d.index_count, d.cull, d.has);
            rt::log("    genmode %06X zmode(40) %06X blend(41) %06X dstalpha(42) %06X pe(43) %06X alphacmp(F3) %06X fog(EE-F2) %06X %06X",
                    reg(0x00), reg(0x40), reg(0x41), reg(0x42), reg(0x43), reg(0xF3), reg(0xEE), reg(0xF2));
            for (int k = 0; k < 4; ++k)
                rt::log("    konst %d: %d,%d,%d,%d  reg %d: %d,%d,%d,%d", k, st.konst[k][0], st.konst[k][1], st.konst[k][2],
                        st.konst[k][3], k, st.tev_regs[k][0], st.tev_regs[k][1], st.tev_regs[k][2], st.tev_regs[k][3]);
            rt::log("    channels %u: color0 %06X alpha0 %06X color1 %06X alpha1 %06X  amb0 %d,%d,%d,%d mat0 %d,%d,%d,%d",
                    st.xf[0][0], st.xf[0][1], st.xf[0][3], st.xf[0][2], st.xf[1][0], st.materials[0][0], st.materials[0][1],
                    st.materials[0][2], st.materials[0][3], st.materials[2][0], st.materials[2][1], st.materials[2][2], st.materials[2][3]);
            for (int l = 0; l < 8; ++l) {
                const auto& L = st.lights[l];
                rt::log("    light %d: color %g,%g,%g,%g cosatt %g,%g,%g distatt %g,%g,%g pos %g,%g,%g dir %g,%g,%g", l, L.color[0],
                        L.color[1], L.color[2], L.color[3], L.cosatt[0], L.cosatt[1], L.cosatt[2], L.distatt[0], L.distatt[1],
                        L.distatt[2], L.pos[0], L.pos[1], L.pos[2], L.dir[0], L.dir[1], L.dir[2]);
            }
            for (unsigned t = 0; t < stages; ++t)
                rt::log("    stage %u: order %06X color %06X alpha %06X ind %06X ksel %06X", t,
                        (reg(0x28 + t / 2) >> (t % 2 ? 12 : 0)) & 0xFFF, reg(0xC0 + 2 * t), reg(0xC1 + 2 * t), reg(0x10 + t),
                        reg(0xF6 + t / 2));
            for (int m = 0; m < 8; ++m)
                if (d.textures[m] >= 0)
                    rt::log("    texmap %d: id %d, image0 %06X mode0 %06X mode1 %06X at %08X", m, d.textures[m], reg((m < 4 ? 0x88 : 0xA8) + m % 4),
                            reg((m < 4 ? 0x80 : 0xA0) + m % 4), reg((m < 4 ? 0x84 : 0xA4) + m % 4), (reg((m < 4 ? 0x94 : 0xB4) + m % 4) & 0xFFFFFF) << 5);
        }
    }

    // Renderer::set_msaa, at a frame's start: nothing of ours is on the GPU once it is idle, so
    // the EFB's twins can be replaced. The picture is carried over (resolved from the old samples,
    // drawn into every new one); the depth too where it goes to no samples, else it starts at the
    // far plane (as Billy Hatcher's change of scale has it).
    void apply_msaa() {
        // (None while FSR 3 runs: it's the anti-aliasing then.)
        const uint32_t want = fsr3_div > 0.0f && fsr3_ready != 0 ? 1u : supported_samples(wanted_samples);
        if (want == samples) return;
        discard_held();  // (the pictures between draw with the old samples' pipelines)
        vkDeviceWaitIdle(gpu.device);
        rt::log("render: multisampling %ux (was %ux)", want, samples);
        if (owed_color || owed_depth) one_time([&](VkCommandBuffer cmd) { barrier(cmd), settle(cmd, true, true); });  // (the picture goes on into the new samples)
        if (samples > 1) one_time([&](VkCommandBuffer cmd) { resolve_now(cmd); });
        if (start_color.image) start_color.destroy(gpu), start_depth.destroy(gpu);  // (kept as the old samples: made again when next kept)
        start_color = start_depth = {};
        destroy_samples(efb_ms_between, efb_depth_ms_between);
        if (efb_between.image) efb_between.destroy(gpu), efb_depth_between.destroy(gpu);
        efb_between = efb_depth_between = {};
        Image old_ms = efb_ms, old_depth_ms = efb_depth_ms;
        samples = want;
        between_refused = false;
        efb_ms = efb_depth_ms = {};
        make_efb_samples();
        one_time([&](VkCommandBuffer cmd) {
            barrier(cmd);
            clear_samples(cmd, efb_ms, efb_depth_ms, nullptr);
            fill_samples(cmd, slots[0]);
        });
        stale = {};  // (the picture is the same in both; the depth starts anew in the samples)
        stale.depth.add({{0, 0}, {efb.width, efb.height}});
        vkDeviceWaitIdle(gpu.device);  // the old images were read by that
        destroy_samples(old_ms, old_depth_ms);
        requeue_pipelines();
    }
    // The pipelines for a new number of samples (apply_msaa, the GPU idle): every one asked for so
    // far made again as at start-up, the ubershader's now and the specialised ones by the workers.
    // Those for the old number stay (a change back costs nothing).
    void requeue_pipelines() {
        ++pipelines_version;
        if (specialize != Specialize::kAsync) return;  // (made as draws need them)
        take_done();
        std::vector<gx::PipelineKey> uber;
        for (const PipelineKey& k : uber_requested)
            if (k.samples != samples) uber.push_back(k.k);
        std::vector<Job> spec;
        for (const auto& [k, state] : requested)
            if (k.samples != samples) spec.push_back({false, {k.k, k.shape, samples}});
        const auto t0 = std::chrono::steady_clock::now();
        unsigned built = 0;
        for (const gx::PipelineKey& k : uber)
            if (uber_requested.insert({k, samples}).second) {
                VkPipeline& p = pipelines[{k, samples}];
                if (!p) p = build_gx(k, nullptr, samples), ++built;
            }
        size_t queued = 0;
        for (const Job& job : spec) {
            const auto [it, inserted] = requested.try_emplace(job.key);
            if (inserted) spec[queued++] = {false, job.key, &*it};
        }
        spec.resize(queued);
        rt::log("pipelines: %u of the ubershader's built again for %ux multisampling in %.0f ms, %zu specialised queued", built, samples,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), queued);
        {
            std::lock_guard lock(spec_lock);
            spec_queue.insert(spec_queue.end(), spec.begin(), spec.end());
        }
        spec_wake.notify_all();
    }

    // A drawn slot's depth reads to the recorder (its fence has passed), as 24-bit depths the way an
    // EFB depth copy makes them (copy.frag's efb_z).
    void hand_peeks(Slot& s) {
        if (s.peek_points.empty()) return;
        const size_t n = s.peek_points.size();
        std::vector<uint32_t> z(n);
        const uint8_t* at = static_cast<const uint8_t*>(s.peeks.mapped);
        for (size_t i = 0; i < n; ++i) {
            uint32_t raw;
            std::memcpy(&raw, at + 4 * i, 4);
            float d;
            if (depth_format == VK_FORMAT_D32_SFLOAT) std::memcpy(&d, &raw, 4);
            else d = float(raw & 0xFFFFFFu) / 16777215.0f;  // X8_D24: unorm in the low 24 bits
            d = std::isnan(d) ? 1.0f : std::clamp(d, 0.0f, 1.0f);
            z[i] = std::min(uint32_t(double(d) * 16777216.0), 0xFFFFFFu);
        }
        gx::peeks_drawn(s.peek_serial, s.peek_points.data(), z.data(), n);
        s.peek_points.clear();
    }

    // With multisampling, what each EFB pass of `f` resolves at its end: what reads the EFB next.
    // A pass ends at each copy (its colour, or its depth for a depth copy to a texture) and
    // conversion (colour), and at the frame's end (nothing). need[i]: the pass that ends at packet
    // i or after; need[n]: after the last packet (nothing). `between` (a picture between frames, its
    // held_remake): a copy to a texture only clears (it ends no pass and reads nothing) unless the
    // picture makes it again.
    static void plan_resolves(const gx::Frame& f, const std::vector<Image>* between, std::vector<uint8_t>& need) {
        const size_t n = f.packets.size();
        need.resize(n + 1);
        uint8_t next = 0;
        need[n] = next;
        // A depth read (GXPeekZ; not between frames) before packet i ends the pass before it, which
        // then resolves its depth for the read. need[i] has it too: the pass a copy at i - 1 (or the
        // frame's start) begins may be the one the read ends, and the one the read begins shares the
        // index (resolving it again costs a little, only in frames that read). (The reads are in order.)
        size_t r = f.peeks.size();
        const auto peeks_before = [&](size_t i) {
            bool any = false;
            while (r > 0 && f.peeks[r - 1].at >= i) any |= f.peeks[--r].at == i;
            if (any && !between) next = uint8_t(next | kResolveDepth), need[i] = uint8_t(need[i] | kResolveDepth);
        };
        peeks_before(n);
        for (size_t i = n; i-- > 0;) {
            const gx::Packet& pk = f.packets[i];
            if (pk.kind == gx::Packet::kCopy) {
                const gx::Copy& c = f.copies[pk.index];
                if (!between || c.to_xfb || (pk.index < between->size() && (*between)[pk.index].image)) next = c.from_depth && !c.to_xfb ? kResolveDepth : kResolveColor;
            } else if (pk.kind == gx::Packet::kConvert) {
                next = kResolveColor;
            }
            need[i] = next;
            peeks_before(i);
        }
    }

    // A scene's start can copy the EFB to over a thousand small textures in one frame (Resort's
    // Swordplay: 1,374, three in four drawn by nothing and all given up as the frame ends; at most
    // two in use at once), each a new image: making them, mostly binding their memory, took 0.2 s.
    // A copy the frame gives up (Frame::released) is done with after its last draw; its image then
    // takes a later copy of its size in the same frame (the copy's barrier orders it after those
    // draws). Not one a composite reads. When the frame is kept for pictures between frames (which
    // draw it again), a sampled copy whose image another took is made again in each picture, from
    // the picture's EFB, where the frame made it (held_remake), into an image of the picture's own,
    // and the picture's draws that sample it have descriptor sets of their own naming that image.
    // A picture so writes none of the frame's images, and any copy (one the frame keeps too) may
    // take an image given up early.
    // RP_COPY_REUSE=0: each copy its own image, as before.
    void plan_copy_reuse(const gx::Frame& f) {
        static const bool wanted = [] {
            const char* e = std::getenv("RP_COPY_REUSE");
            return !(e && std::strcmp(e, "0") == 0);
        }();
        done_after.clear();
        done_next = 0;
        released_early.clear();
        sampled_early.clear();
        planned_early.clear();
        if (!wanted || f.released.empty()) return;
        std::unordered_map<int32_t, size_t> made, last;
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pk.kind == gx::Packet::kCopy) {
                if (!f.copies[pk.index].to_xfb) made[f.copies[pk.index].texture] = pi;
            } else if (pk.kind == gx::Packet::kDraw) {
                for (const int32_t t : f.draws[pk.index].textures)
                    if (t >= 0) last[t] = pi;
            }
        }
        if (made.empty()) return;
        for (const gx::Composite& c : f.composites) {  // (never early: a composite reads them)
            made.erase(c.texture), made.erase(c.palette);
            for (uint32_t i = 0; i < c.count; ++i) made.erase(f.patches[c.first + i].copy);
        }
        for (const int32_t id : f.released) {
            const auto m = made.find(id);
            if (m == made.end()) continue;
            size_t end = m->second;
            if (const auto l = last.find(id); l != last.end()) {
                if (keep_replay) sampled_early.push_back(id);
                end = std::max(end, l->second);
            }
            done_after.emplace_back(end, id);
            made.erase(m);  // (once, should it be given up twice)
        }
        std::sort(done_after.begin(), done_after.end());
        std::sort(sampled_early.begin(), sampled_early.end());
        if (keep_replay) {
            for (const auto& done : done_after) planned_early.push_back(done.second);
            std::sort(planned_early.begin(), planned_early.end());
        }
    }
    // After a kept frame's drawing: of its sampled copies given up early, those whose image another
    // copy of the frame was made into too, and that a draw after them samples, are made again in
    // its pictures; remake_until: the last such draw, after which the picture's image is free.
    void plan_remakes(const gx::Frame& f) {
        held_remake.assign(f.copies.size(), Image{});
        remake_until.assign(f.copies.size(), SIZE_MAX);
        std::unordered_map<VkImage, uint32_t> uses;
        for (const Image& im : copy_into)
            if (im.image) ++uses[im.image];
        bool any = false;
        for (size_t i = 0; i < copy_into.size() && i < f.copies.size(); ++i)
            if (copy_remade[i] && uses[copy_into[i].image] > 1) held_remake[i] = copy_into[i], any = true;
        if (!any) return;
        std::unordered_map<int32_t, uint32_t> live;  // texture id: the remade copy it is now
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pk.kind == gx::Packet::kCopy) {
                const gx::Copy& c = f.copies[pk.index];
                if (c.to_xfb) continue;
                live.erase(c.texture);
                if (pk.index < held_remake.size() && held_remake[pk.index].image) live[c.texture] = pk.index;
            } else if (pk.kind == gx::Packet::kDraw && !live.empty()) {
                for (const int32_t t : f.draws[pk.index].textures)
                    if (const auto l = live.find(t); t >= 0 && l != live.end()) remake_until[l->second] = pi;
            }
        }
        for (size_t i = 0; i < held_remake.size(); ++i)
            if (remake_until[i] == SIZE_MAX) held_remake[i] = {};  // (nothing after it samples it)
    }
    // Before packet `pi`: the copies done with by then, their images free for this frame's later copies.
    void release_done(Slot& s, size_t pi) {
        while (done_next < done_after.size() && done_after[done_next].first < pi) {
            const int32_t id = done_after[done_next++].second;
            const auto it = textures.find(id);
            if (it == textures.end()) continue;
            if (it->second.usage == kCopied && it->second.image.levels == 1) free_in_frame.push_back(it->second.image);
            else s.garbage.push_back(it->second);
            textures.erase(it);
            released_early.insert(std::upper_bound(released_early.begin(), released_early.end(), id), id);
        }
    }
    // A draw at packet `pi` names texture `id`, which the renderer doesn't have: it is drawn
    // without it (white), as a light map so lost would leave what it lights unlit. Counted
    // (RecorderStats::textures_missing), and said once with why: its image given early to a later
    // copy of the frame while this draw still samples it (plan_copy_reuse missed a reader), the
    // copy that makes it coming later in the frame (sampled before its copy is made), or neither.
    void missing_texture(const gx::Frame& f, size_t pi, int32_t id) {
        gx::recorder_stats().textures_missing.fetch_add(1, std::memory_order_relaxed);
        static bool said = false;
        if (said) return;
        said = true;
        size_t made_at = SIZE_MAX;
        for (size_t q = pi + 1; q < f.packets.size() && made_at == SIZE_MAX; ++q)
            if (f.packets[q].kind == gx::Packet::kCopy && !f.copies[f.packets[q].index].to_xfb && f.copies[f.packets[q].index].texture == id) made_at = q;
        char why[96];
        if (std::binary_search(released_early.begin(), released_early.end(), id))
            std::snprintf(why, sizeof why, "its image went to a later copy of the frame while this draw samples it");
        else if (made_at != SIZE_MAX)
            std::snprintf(why, sizeof why, "the copy that makes it comes later, at packet %zu", made_at);
        else
            std::snprintf(why, sizeof why, "no copy or upload made it");
        rt::log("render: a draw (packet %zu of %zu, frame %llu) samples texture %d, which the renderer doesn't have (%s): drawn "
                "without it; said once, counted in the stats",
                pi, f.packets.size(), static_cast<unsigned long long>(frames), id, why);
    }

    // The compact vertices the recorder left to the GPU (gx.hpp's GpuRun): decode.comp writes them
    // into the frame's vertex buffer from its runs, raw vertices and guest pages, before anything
    // draws (the barrier after the uploads).
    // (Where the device's limits can't take the frame's pass, or there is no pass: the same work on the
    // CPU, into `small_to`, the frame's compact vertices in the mapped vertex buffer.)
    void decode_vertices(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, uint8_t* small_to) {
        s.small_buffer = s.vertices.buffer, s.small_offset = small_at;
        if (f.gpu_runs.empty()) return;
        const size_t runs_bytes = f.gpu_runs.size() * sizeof(gx::GpuRun), stream_bytes = std::max<size_t>((f.gpu_stream.size() + 3) / 4 * 4, 4);
        const size_t pages = f.gpu_pages.size(), pages_bytes = std::max<size_t>(pages, 1) * gx::kGuestPageBytes;
        const size_t table_bytes = size_t(gx::kGuestPages) * 4;
        const uint32_t begin = f.gpu_runs[0].first, end = f.gpu_runs.back().first + f.gpu_runs.back().count;
        const uint32_t groups = (end - begin + 63) / 64;
        // The compact vertices bound from an offset the device allows: only they count against its range.
        const VkDeviceSize align = std::max<VkDeviceSize>(1, gpu.properties.limits.minStorageBufferOffsetAlignment);
        const VkDeviceSize out_from = small_at / align * align, out_range = zeros_at - out_from;
        VkDeviceSize range = decode_range;
        if (const uint64_t t = g_decode_range_for_tests.load(std::memory_order_relaxed)) range = std::min<VkDeviceSize>(range, t);
        if (!decode_pipeline || groups > decode_groups || out_range > range || runs_bytes > range || stream_bytes > range ||
            pages_bytes > range || table_bytes > range) {
            static bool told = false;
            if (!told && decode_pipeline)
                rt::log("render: a frame's vertex decoding is past the GPU's limits (%llu bytes a storage buffer, %u groups): the CPU decodes such frames",
                        static_cast<unsigned long long>(decode_range), decode_groups);
            told = true;
            gx::decode_gpu_runs(f, reinterpret_cast<gx::SmallVertex*>(small_to));
            gx::recorder_stats().cpu_fallback_vertices.fetch_add(end - begin, std::memory_order_relaxed);
            return;
        }
        static bool said = false;
        if (!said) rt::log("render: vertices decoded on the GPU (RP_GPU_VERTICES=1): %zu runs in the first frame with them", f.gpu_runs.size());
        said = true;
        constexpr VkBufferUsageFlags kMapped = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        ensure(s.gpu_runs, runs_bytes, kMapped);
        ensure(s.gpu_stream, stream_bytes, kMapped);
        ensure(s.gpu_pages, pages_bytes, kMapped);
        ensure(s.gpu_table, table_bytes, kMapped);
        mapped_memory_is_local();
        std::memcpy(s.gpu_runs.mapped, f.gpu_runs.data(), runs_bytes);
        if (!f.gpu_stream.empty()) std::memcpy(s.gpu_stream.mapped, f.gpu_stream.data(), f.gpu_stream.size());
        auto* table = static_cast<uint32_t*>(s.gpu_table.mapped);  // (only the frame's pages are looked up: the rest may be old)
        auto* to = static_cast<uint8_t*>(s.gpu_pages.mapped);
        for (size_t i = 0; i < pages; ++i) {
            std::memcpy(to + i * gx::kGuestPageBytes, f.gpu_pages[i]->data(), gx::kGuestPageBytes);
            table[f.gpu_page_ids[i]] = uint32_t(i);
        }
        gx::recorder_stats().upload_bytes.fetch_add(runs_bytes + f.gpu_stream.size() + pages * gx::kGuestPageBytes, std::memory_order_relaxed);
        // (Its own time: from the work before it done to the pass done, the copies below included.)
        const uint32_t q = kDecodeQueries + 2 * slot;
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, q, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, timestamps, q);
        }
        // Where the mapped buffers are the host's memory (a discrete GPU), the shader would read them
        // across the bus a byte at a time: 9-11 ms a frame of 110,000-130,000 vertices on a GTX 1080 Ti,
        // in place of 2 ms for the whole frame. So they are copied into the GPU's own memory first, in
        // bulk (a page only where the frame took it: the table's other entries aren't read).
        const Buffer* from[4] = {&s.gpu_runs, &s.gpu_stream, &s.gpu_pages, &s.gpu_table};
        if (!mapped_is_local) {
            constexpr VkBufferUsageFlags kLocal = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            ensure_local(s.local_runs, runs_bytes, kLocal);
            ensure_local(s.local_stream, stream_bytes, kLocal);
            ensure_local(s.local_pages, pages_bytes, kLocal);
            ensure_local(s.local_table, table_bytes, kLocal);
            const Buffer* to_local[4] = {&s.local_runs, &s.local_stream, &s.local_pages, &s.local_table};
            const VkDeviceSize bytes[4] = {runs_bytes, stream_bytes, pages * gx::kGuestPageBytes, table_bytes};
            for (unsigned i = 0; i < 4; ++i) {
                if (bytes[i]) {
                    const VkBufferCopy region{0, 0, bytes[i]};
                    vkCmdCopyBuffer(cmd, from[i]->buffer, to_local[i]->buffer, 1, &region);
                }
                from[i] = to_local[i];
            }
            barrier(cmd);
        }
        VkDescriptorSet set = allocate(s, decode_set_layout);
        // Where the vertex buffer is the host's memory, the pass would write a vertex's 19 words one by one
        // across the bus. So the frame's compact vertices are a buffer of the GPU's own: the pass writes its
        // runs there and the draws read them there (no copy back), and the CPU's own vertices between the
        // runs, written into the vertex buffer as ever, are copied in, in bulk.
        const VkDeviceSize small_bytes = zeros_at - small_at;
        if (!mapped_is_local) {
            ensure_local(s.local_small, std::max<VkDeviceSize>(small_bytes, 4),
                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            copy_regions.clear();
            VkDeviceSize done = 0;  // (bytes of the compact vertices)
            const auto cpu_part = [&](VkDeviceSize upto) {
                if (upto > done) copy_regions.push_back({small_at + done, done, upto - done});
            };
            for (const gx::GpuRun& run : f.gpu_runs) {
                cpu_part(VkDeviceSize(run.first) * sizeof(gx::SmallVertex));
                done = VkDeviceSize(run.first + run.count) * sizeof(gx::SmallVertex);
            }
            cpu_part(small_bytes);
            if (!copy_regions.empty())
                vkCmdCopyBuffer(cmd, s.vertices.buffer, s.local_small.buffer, uint32_t(copy_regions.size()), copy_regions.data());
            s.small_buffer = s.local_small.buffer, s.small_offset = 0;
        }
        const VkDescriptorBufferInfo out_to = mapped_is_local ? VkDescriptorBufferInfo{s.vertices.buffer, out_from, out_range}
                                                              : VkDescriptorBufferInfo{s.local_small.buffer, 0, std::max<VkDeviceSize>(small_bytes, 4)};
        const VkDescriptorBufferInfo bi[5] = {out_to, {from[0]->buffer, 0, runs_bytes},
                                              {from[1]->buffer, 0, stream_bytes}, {from[2]->buffer, 0, pages_bytes},
                                              {from[3]->buffer, 0, table_bytes}};
        VkWriteDescriptorSet wr[5];
        for (uint32_t i = 0; i < 5; ++i) {
            wr[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            wr[i].dstSet = set, wr[i].dstBinding = i, wr[i].descriptorCount = 1;
            wr[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, wr[i].pBufferInfo = &bi[i];
        }
        vkUpdateDescriptorSets(gpu.device, 5, wr, 0, nullptr);
        const uint32_t push[4] = {mapped_is_local ? uint32_t((small_at - out_from) / 4) : 0u, uint32_t(f.gpu_runs.size()), begin, end};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, decode_pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, decode_layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, decode_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
        vkCmdDispatch(cmd, groups, 1, 1);  // (the barrier after decode_vertices: before the draws read them)
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, timestamps, q + 1);
            decode_timed[slot] = true;
        }
    }

    // The GPU times of the frame slot `sl` drew last (its fence passed): the frame's, and its decode pass's.
    void read_times(unsigned sl) {
        const auto add = [&](uint32_t q, std::atomic<uint64_t>& ns, std::atomic<uint64_t>& n) {
            uint64_t t[2];
            if (vkGetQueryPoolResults(gpu.device, timestamps, q, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                ns.fetch_add(static_cast<uint64_t>(double((t[1] - t[0]) & tick_mask) * ns_per_tick), std::memory_order_relaxed);
                n.fetch_add(1, std::memory_order_relaxed);
            }
        };
        gx::RecorderStats& st = gx::recorder_stats();
        if (timed[sl]) add(sl * 2, st.gpu_ns, st.gpu_timed), timed[sl] = false;
        if (decode_timed[sl]) add(kDecodeQueries + 2 * sl, st.decode_gpu_ns, st.decode_gpu_timed), decode_timed[sl] = false;
    }
    // Every slot's frame finished, and its times read (--render-dff's totals: the last frames' too).
    void collect_times() {
        for (unsigned sl = 0; sl < slot_count(); ++sl) {
            host::wait_fence(gpu.device, slots[sl].fence, "a frame", gpu.software);
            read_times(sl);
        }
    }

    void render(gx::Frame& f) {
        apply_msaa();
        if (!keep_replay) discard_held();  // returning to frames as they come ends the history
        collect_specialized();
        // Pictures between frames read the slots' buffers, sets and images: none may be left drawing.
        if (held) {
            for (const Slot& b : between) host::wait_fence(gpu.device, b.fence, "a picture between frames", gpu.software);
        }
        if (keep_replay) replay.assign(f.draws.size(), Replay{}), replay_keys.clear();
        if (++slot == slot_count()) slot = 0;
        Slot& s = slots[slot];
        const uint64_t w0 = gx::now_ns();  // the GPU finishing the frame slot_count() frames back
        host::wait_fence(gpu.device, s.fence, "a frame", gpu.software);
        gx::recorder_stats().gpu_wait_ns.fetch_add(gx::now_ns() - w0, std::memory_order_relaxed);
        read_times(slot);  // the frame this slot drew last: done (its fence passed)
        hand_peeks(s);
        for (unsigned i = 0; i < slot_count(); ++i)  // (others done already: their reads sooner)
            if (!slots[i].peek_points.empty() && vkGetFenceStatus(gpu.device, slots[i].fence) == VK_SUCCESS) hand_peeks(slots[i]);
        hand_lasting(s);
        recycle(s);
        reset_descriptors(s);
        // One buffer: the full vertices, the compact ones, then zeros for the
        // attributes the compact layout lacks.
        const size_t full_bytes = f.vertices.size() * sizeof(gx::Vertex), small_bytes = f.small.size() * sizeof(gx::SmallVertex);
        small_at = full_bytes;
        zeros_at = full_bytes + small_bytes;
        ensure(s.vertices, zeros_at + 64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT);  // (decode_vertices writes, or copies from)
        ensure(s.indices, std::max<size_t>(1, f.indices.size()) * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        ensure(s.states, std::max(sizeof(gx::State), f.states.gpu_bytes()), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
               f.states.gpu_bytes() <= kLocalStates);
        // (An empty vector's data() may be null, which memcpy mustn't be given even for no bytes.)
        const auto put = [](void* to, const void* from, size_t bytes) { if (bytes) std::memcpy(to, from, bytes); };
        const uint64_t u0 = gx::now_ns();  // (the vertices, indices and states copied, and decode_vertices': upload_ns)
        put(s.vertices.mapped, f.vertices.data(), full_bytes);
        {  // the compact vertices but those the GPU decodes (decode_vertices)
            uint8_t* const to = static_cast<uint8_t*>(s.vertices.mapped) + small_at;
            size_t done = 0, copied = 0;
            for (const gx::GpuRun& run : f.gpu_runs) {
                put(to + done * sizeof(gx::SmallVertex), f.small.data() + done, (run.first - done) * sizeof(gx::SmallVertex));
                copied += run.first - done;
                done = size_t(run.first) + run.count;
            }
            put(to + done * sizeof(gx::SmallVertex), f.small.data() + done, (f.small.size() - done) * sizeof(gx::SmallVertex));
            copied += f.small.size() - done;
            gx::recorder_stats().upload_bytes.fetch_add(full_bytes + copied * sizeof(gx::SmallVertex) + f.indices.size() * 4 +
                                                            f.states.gpu_bytes(), std::memory_order_relaxed);
        }
        std::memset(static_cast<uint8_t*>(s.vertices.mapped) + zeros_at, 0, 64);
        put(s.indices.mapped, f.indices.data(), f.indices.size() * 4);
        // The states as the frame keeps them, each block once (each draw pushes where its state's are: state.glsl).
        put(s.states.mapped, f.states.gpu_data(), f.states.gpu_bytes());
        const uint64_t u_put = gx::now_ns();

        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBuffer cmd = s.cmd;
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, slot * 2, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps, slot * 2);
        }
        if (keep_replay && start_wanted) {
            settle(cmd, true, true);
            keep_start(cmd);  // (before anything of this frame is drawn)
        }
        upload(cmd, s, f.textures);
        keep_lasting(cmd, s);
        const uint64_t u1 = gx::now_ns();
        upload_kept(cmd, s, f);
        decode_vertices(cmd, s, f, static_cast<uint8_t*>(s.vertices.mapped) + small_at);
        const uint64_t u2 = gx::now_ns();
        gx::recorder_stats().upload_ns.fetch_add(u2 - u1 + (u_put - u0), std::memory_order_relaxed);
        if (!f.gpu_runs.empty()) {
            gx::recorder_stats().decode_cpu_ns.fetch_add(u2 - u1, std::memory_order_relaxed);
            gx::recorder_stats().decode_frames.fetch_add(1, std::memory_order_relaxed);
        }

        VkDescriptorSet states_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = states_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);

        // RP_PROBE=x,y (EFB pixels, at 1x): for the frame RP_DFF
        // captured, read that pixel's colour and depth after every packet and
        // log the packets that change it, with their state. For finding which
        // draw makes a pixel differ from a reference render. (With multisampling every pass
        // resolves, for the probe to read.)
        static const int probe_x = [] { const char* e = std::getenv("RP_PROBE"); return e ? std::atoi(e) : -1; }();
        static const int probe_y = [] { const char* e = std::getenv("RP_PROBE"); const char* c = e ? std::strchr(e, ',') : nullptr; return c ? std::atoi(c + 1) : -1; }();
        const bool probing = f.captured && probe_x >= 0 && probe_y >= 0;
        // RP_MSAA_RESOLVE_ALL=1: every pass resolves both (to check plan_resolves against).
        static const bool resolve_all = [] { const char* e = std::getenv("RP_MSAA_RESOLVE_ALL"); return e && *e && *e != '0'; }();
        if (samples > 1) plan_resolves(f, nullptr, resolve_need);
        const auto resolve_from = [&](size_t i) {  // the pass begun before packet i
            if (samples > 1) efb_resolve = probing || resolve_all ? kResolveAll : resolve_need[std::min(i, f.packets.size())];
        };
        resolve_from(0);
        find_scene(f, probing);
        // Frame generation: before the frame's last copy to the frame buffer (render_held's frames).
        size_t last_xfb = SIZE_MAX;
        if (scene.on && keep_replay && fsr3_fg_wanted)
            for (size_t i = 0; i < f.packets.size(); ++i)
                if (f.packets[i].kind == gx::Packet::kCopy && f.copies[f.packets[i].index].to_xfb) last_xfb = i;
        // RP_EFB_PASSES=whole: every pass loads and stores the whole EFB (to check begin_planned against).
        static const bool whole_passes = [] { const char* e = std::getenv("RP_EFB_PASSES"); return e && std::strcmp(e, "whole") == 0; }();
        lazy = !scene.on && !probing && !whole_passes;
        in_pass = false;
        if (!lazy) settle(cmd, true, true);
        barrier(cmd);
        if (!lazy) begin_efb(cmd);
        VkPipeline bound = VK_NULL_HANDLE;
        gx::PipelineKey blend_key{};  // the blend state last set (dynamic blend)
        bool blend_set = false;
        unused_sampler = sampler(gx::Sampler{});  // (samplers are remade when the anisotropy changes)
#if defined(__cpp_lib_memory_resource)
        // Allocations for lookup entries and buckets only live while recording
        // this frame. Most frames fit in the local buffer.
        alignas(std::max_align_t) std::byte texture_set_storage[16 * 1024];
        std::pmr::monotonic_buffer_resource texture_set_pool(texture_set_storage, sizeof texture_set_storage);
        std::pmr::unordered_map<TextureSetKey, VkDescriptorSet, TextureSetHash> texture_sets(&texture_set_pool);
#else
        std::unordered_map<TextureSetKey, VkDescriptorSet, TextureSetHash> texture_sets;
#endif
        VkDescriptorSet bound_textures = VK_NULL_HANDLE;
        // What the last draw set, so a draw that changes nothing records
        // nothing (most draws share their neighbours' textures and state).
        // Copies bind pipelines of their own: everything is set again after one.
        bool same_valid = false;
        const gx::Draw* last_normal_rect = nullptr;
        int32_t last_textures[8];
        gx::Sampler last_samplers[8];
        int32_t last_key = -1;  // (replay_keys: the last draw's, where a picture may name other images for it)
        VkViewport last_viewport{};
        VkRect2D last_scissor{};
        uint8_t last_cull = 0, last_depth_test = 0, last_depth_write = 0, last_depth_func = 0;
        Push last_push{};
        // The topology, dynamic within its class: strips and lists share pipelines.
        VkPrimitiveTopology last_topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        bool topology_valid = false;
        bool need_bind = true;
        uint8_t bound_geometry = 0;
        // RP_PROBE_SOLO=<draw>: that draw of the captured frame unblended,
        // writing RGBA, so the probe shows what its pixel shader gives.
        static const int solo = [] { const char* e = std::getenv("RP_PROBE_SOLO"); return e ? std::atoi(e) : -1; }();
        if (probing && solo >= 0 && size_t(solo) < f.draws.size()) {
            f.draws[size_t(solo)].pipeline.blend = 0;
            f.draws[size_t(solo)].pipeline.write_mask = 0xF;
            f.draws[size_t(solo)].pipeline.logic = 0;
            // RP_PROBE_SOLO_MODE: z = depth test ALWAYS (the last triangle on the pixel wins);
            // c adds culling off.
            if (const char* m = std::getenv("RP_PROBE_SOLO_MODE")) {
                if (std::strchr(m, 'z')) f.draws[size_t(solo)].depth_func = VK_COMPARE_OP_ALWAYS;
                if (std::strchr(m, 'c')) f.draws[size_t(solo)].cull = VK_CULL_MODE_NONE;
            }
        }
        Buffer probe_buf;
        if (probing) probe_buf = Buffer::readback(gpu, VkDeviceSize(f.packets.size() + 1) * 8);
        size_t probe_i = 0;
        const auto probe = [&](size_t at_slot) {
            vkCmdEndRendering(cmd);
            barrier(cmd);
            VkBufferImageCopy r{};
            r.bufferOffset = VkDeviceSize(at_slot) * 8;
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageOffset = {probe_x * int32_t(scale), probe_y * int32_t(scale), 0};
            r.imageExtent = {1, 1, 1};
            vkCmdCopyImageToBuffer(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, probe_buf.buffer, 1, &r);
            r.bufferOffset += 4;
            r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImageToBuffer(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, probe_buf.buffer, 1, &r);
            barrier(cmd);
            begin_efb(cmd);
        };
        std::vector<CopyDump> dumps;
        if (probing) probe(probe_i), copy_dumps = &dumps;
        // After FSR 3's passes (or a copy's), everything is set again.
        const auto forget = [&] {
            bound = VK_NULL_HANDLE;
            blend_set = false;
            same_valid = false;
            topology_valid = false;
            bound_textures = VK_NULL_HANDLE;
            need_bind = true;
        };
        // The game's depth reads (GXPeekZ), each where it was made: the pass ends (resolving its
        // depth), the pixel's depth is copied out, and the next pass begins. Inside FSR 3's scene the
        // EFB holds it drawn smaller, at its top left.
        size_t peek_i = 0;
        s.peek_points.clear();
        if (!f.peeks.empty()) {
            if (s.peeks.size < f.peeks.size() * 4) {
                s.peeks.destroy(gpu);
                s.peeks = Buffer::readback(gpu, std::max<size_t>(1024, f.peeks.size()) * 4);
            }
            s.peek_points = f.peeks;
            s.peek_serial = f.serial;
        }
        const auto peeks_at = [&](size_t at) {
            if (peek_i >= f.peeks.size() || f.peeks[peek_i].at != at) return;
            end_efb(cmd);
            settle(cmd, false, true, kResolveDepth, {{0, 0}, {efb.width, efb.height}});
            barrier(cmd);
            const bool in_small = scene.on && at >= scene.begin && at < scene.end;
            for (; peek_i < f.peeks.size() && f.peeks[peek_i].at == at; ++peek_i) {
                const gx::Peek& pr = f.peeks[peek_i];
                const float fx = (float(std::min<uint32_t>(pr.x, kEfbWidth - 1)) + 0.5f) * (in_small ? scene.sx : float(scale));
                const float fy = (float(std::min<uint32_t>(pr.y, kEfbHeight - 1)) + 0.5f) * (in_small ? scene.sy : float(scale));
                VkBufferImageCopy region{};
                region.bufferOffset = VkDeviceSize(peek_i) * 4;
                region.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
                region.imageOffset = {std::min(int32_t(fx), int32_t(efb.width) - 1), std::min(int32_t(fy), int32_t(efb.height) - 1), 0};
                region.imageExtent = {1, 1, 1};
                vkCmdCopyImageToBuffer(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, s.peeks.buffer, 1, &region);
            }
            barrier(cmd);
            resolve_from(at);
            if (!lazy) begin_efb(cmd);
            forget();
        };
        plan_copy_reuse(f);
        if (keep_replay) copy_into.assign(f.copies.size(), Image{}), copy_remade.assign(f.copies.size(), 0);
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pi == f.packets.size() / 2 && lose_at.load(std::memory_order_relaxed) == LoseAt::middle) [[unlikely]]
                lose_at = LoseAt::never, check(VK_ERROR_DEVICE_LOST, "a frame's draws");
            if (done_next < done_after.size()) release_done(s, pi);
            if (probing && probe_i > 0) probe(probe_i);
            if (probing) ++probe_i;
            if (scene.on && pi == scene.begin) start_scene(cmd, s);
            if (scene.on && pi == scene.end) finish_scene(cmd, s, f, states_set), forget();
            peeks_at(pi);
            if (pk.kind != gx::Packet::kDraw) {
                resolve_from(pi + 1);  // (for the pass the copy or conversion begins; this one's was set as it began)
                if (pi == last_xfb && fsr3_did) make_between(cmd, s, f.copies[pk.index]);
                if (pk.kind == gx::Packet::kCopy) {
                    const gx::Copy& c = f.copies[pk.index];
                    copy(cmd, s, c);
                    if (keep_replay && !c.to_xfb)
                        if (const auto it = textures.find(c.texture); it != textures.end()) {
                            copy_into[pk.index] = it->second.image;
                            copy_remade[pk.index] = std::binary_search(sampled_early.begin(), sampled_early.end(), c.texture);
                        }
                } else if (pk.kind == gx::Packet::kCompose) compose(cmd, s, f, f.composites[pk.index]);
                else convert(cmd, s, pk.index);
                bound = VK_NULL_HANDLE;
                blend_set = false;
                same_valid = false;
                topology_valid = false;
                bound_textures = VK_NULL_HANDLE;
                need_bind = true;
                continue;
            }
            const gx::Draw& d = f.draws[pk.index];
            // The scene's draws: at the render size and jittered (FSR 3).
            const bool in_scene = scene.on && pi >= scene.begin && pi < scene.end;
            // Identical GX rectangles already have the right Vulkan state outside the jittered scene.
            const bool same_rect = same_valid && !in_scene && last_normal_rect &&
                std::memcmp(d.viewport, last_normal_rect->viewport, sizeof d.viewport) == 0 &&
                std::memcmp(d.scissor, last_normal_rect->scissor, sizeof d.scissor) == 0;
            VkViewport vp{};
            VkRect2D r{};
            if (!same_rect) {
                if (d.scissor[2] <= 0 || d.scissor[3] <= 0) continue;
                if (in_scene) {
                    if (!scene_viewport(d, vp, r)) continue;
                } else {
                    if (!draw_viewport(d, float(scale), float(scale), vp)) continue;
                    r = {{d.scissor[0] * int(scale), d.scissor[1] * int(scale)}, {uint32_t(d.scissor[2]) * scale, uint32_t(d.scissor[3]) * scale}};
                    clamp_rect(r);
                }
            }
            if (lazy && !in_pass && r.extent.width && r.extent.height) begin_planned(cmd, f, pi), forget();  // (the first draw since a copy, or of the frame)
            VkPipeline p = gx_pipeline(d.pipeline, d.shape);
            if (p != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
                bound = p;
            }
            if (gpu.dynamic_blend && (!blend_set || !same_blend_state(d.pipeline, blend_key))) {
                set_dynamic_blend(cmd, d.pipeline);  // kept across GX pipelines; copies and clears reset it below
                blend_key = d.pipeline, blend_set = true;
            }
            if (need_bind || geometry_of(d) != bound_geometry) bind_geometry(cmd, s, d), bound_geometry = geometry_of(d);
            if (need_bind) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, 0, nullptr);
                need_bind = false;
            }
            // The draw's textures, as a descriptor set (shared by draws with the
            // same ones). Unused slots get the white texture and one sampler, so
            // they don't split sets.
            if (!same_valid || std::memcmp(d.textures, last_textures, sizeof last_textures) != 0 ||
                std::memcmp(d.samplers, last_samplers, sizeof last_samplers) != 0) {
                TextureSetKey key;
                for (int m = 0; m < 8; ++m) {
                    VkImageView view = white.view;
                    VkSampler smp = unused_sampler;
                    if (d.textures[m] >= 0) {
                        int shift = 0;
                        if (auto it = textures.find(d.textures[m]); it != textures.end()) view = it->second.image.view, shift = it->second.lod_shift;
                        else missing_texture(f, pi, d.textures[m]);
                        gx::Sampler sm = d.samplers[m];
                        if (shift && sm.mip) [[unlikely]]  // (a replacement larger or smaller by 2^shift: the same distances, the same detail)
                            sm.min_lod = uint8_t(std::clamp(sm.min_lod + 16 * shift, 0, 255)), sm.max_lod = uint8_t(std::clamp(sm.max_lod + 16 * shift, 0, 255));
                        smp = sampler(sm);
                    }
                    key.v[2 * m] = reinterpret_cast<uint64_t>(view);
                    key.v[2 * m + 1] = reinterpret_cast<uint64_t>(smp);
                }
                VkDescriptorSet& ts = texture_sets[key];
                if (!ts) {
                    VkDescriptorImageInfo infos[8];
                    for (int m = 0; m < 8; ++m)
                        infos[m] = {reinterpret_cast<VkSampler>(key.v[2 * m + 1]), reinterpret_cast<VkImageView>(key.v[2 * m]),
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                    ts = allocate(s, textures_layout);
                    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                    w.dstSet = ts;
                    w.descriptorCount = 8;
                    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                    w.pImageInfo = infos;
                    vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
                }
                if (ts != bound_textures) {
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &ts, 0, nullptr);
                    bound_textures = ts;
                }
                std::memcpy(last_textures, d.textures, sizeof last_textures);
                std::memcpy(last_samplers, d.samplers, sizeof last_samplers);
                last_key = -1;
                if (keep_replay && !sampled_early.empty())
                    for (const int32_t t : d.textures)
                        if (t >= 0 && std::binary_search(sampled_early.begin(), sampled_early.end(), t)) {
                            last_key = int32_t(replay_keys.size());
                            replay_keys.push_back(key);
                            break;
                        }
            }
            if (keep_replay) replay[pk.index] = {p, bound_textures, last_key};
            const float sc = in_scene ? scene.sx : float(scale);
            if (!same_rect) {
                if (r.extent.width == 0 || r.extent.height == 0) continue;
                if (!same_valid || std::memcmp(&vp, &last_viewport, sizeof vp) != 0) vkCmdSetViewport(cmd, 0, 1, &vp), last_viewport = vp;
                if (!same_valid || std::memcmp(&r, &last_scissor, sizeof r) != 0) vkCmdSetScissor(cmd, 0, 1, &r), last_scissor = r;
            }
            if (!same_valid || d.cull != last_cull) vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull)), last_cull = d.cull;
            if (!same_valid || d.depth_test != last_depth_test) vkCmdSetDepthTestEnable(cmd, d.depth_test), last_depth_test = d.depth_test;
            if (!same_valid || d.depth_write != last_depth_write) vkCmdSetDepthWriteEnable(cmd, d.depth_write), last_depth_write = d.depth_write;
            if (!same_valid || d.depth_func != last_depth_func)
                vkCmdSetDepthCompareOp(cmd, VkCompareOp(d.depth_func)), last_depth_func = d.depth_func;
            // Lines and points: GX's widths are in sixths of an EFB pixel.
            float point = 1.0f;
            if (d.pipeline.topology == 1) {
                const float width = float(d.line_width) / 6.0f * sc;
                if (gpu.wide_lines) {
                    // Always: only line pipelines have it dynamic, so another
                    // pipeline in between forgets it (lines are rare).
                    vkCmdSetLineWidth(cmd, std::clamp(width, 1.0f, gpu.max_line_width));
                } else if (d.line_width != 6) {
                    static bool said = false;
                    approximated(said, "lines are one pixel wide: this GPU has no wide lines");
                }
            } else if (d.pipeline.topology == 2) {
                point = std::clamp(float(d.point_size) / 6.0f * sc, 1.0f, gpu.max_point_size);
                if (!gpu.large_points && d.point_size != 6) {
                    static bool said = false;
                    approximated(said, "points are one pixel: this GPU has no large points");
                }
            }
            // (Pushed only when they change: a state's draws one after another push the same
            // twenty bytes, and every GX pipeline has the one layout, so what was pushed stays.)
            Push push{{}, d.has, draw_flags(d), sc, point};
            f.states.starts(d.state, push.blocks);
            if (!same_valid || std::memcmp(&push, &last_push, sizeof push) != 0) {
                vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
                last_push = push;
            }
            if (d.direct) {
                // Lists and strips need no indices: the topology says which.
                static constexpr VkPrimitiveTopology kList[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                                 VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
                static constexpr VkPrimitiveTopology kStrip[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                                  VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
                const VkPrimitiveTopology t = (d.direct == 2 ? kStrip : kList)[d.pipeline.topology];
                if (!topology_valid || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t, topology_valid = true;
                vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            } else {
                const VkPrimitiveTopology t = kTopologyLists[d.pipeline.topology];
                if (!topology_valid || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t, topology_valid = true;
                vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            }
            last_normal_rect = in_scene ? nullptr : &d;
            same_valid = true;
        }
        if (scene.on && scene.end == f.packets.size()) finish_scene(cmd, s, f, states_set);
        peeks_at(f.packets.size());
        if (probing) probe(probe_i);
        end_efb(cmd);
        ++traffic.frames;
        if (!f.peeks.empty()) {  // the depths read, for the host once the fence passes
            VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(cmd, &dep);
        }
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, slot * 2 + 1);
            timed[slot] = true;
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        submit(s);
        if (probing) {
            vkDeviceWaitIdle(gpu.device);
            report_probe(f, static_cast<const uint8_t*>(probe_buf.mapped), probe_i);
            probe_buf.destroy(gpu);
            copy_dumps = nullptr;
            // The texture copies as PAM files (RGBA), numbered in order as Dolphin's DumpEFBTarget numbers its.
            const char* dir = std::getenv("RP_PROBE_DIR");
            for (size_t i = 0; i < dumps.size(); ++i) {
                CopyDump& dmp = dumps[i];
                if (dir) {
                    char name[512];
                    std::snprintf(name, sizeof name, "%s/copy_n%06u_%ux%u_%u.pam", dir, unsigned(i), dmp.w, dmp.h, dmp.format & 0xFF);
                    if (FILE* fp = std::fopen(name, "wb")) {
                        std::fprintf(fp, "P7\nWIDTH %u\nHEIGHT %u\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", dmp.w, dmp.h);
                        std::fwrite(dmp.buf.mapped, 1, size_t(dmp.w) * dmp.h * 4, fp);
                        std::fclose(fp);
                    }
                }
                dmp.buf.destroy(gpu);
            }
            rt::log("probe: %llu texture copies in the frame%s", static_cast<unsigned long long>(dumps.size()), dir ? " (saved)" : "");
        }
        // What the frame released, after drawing it: a texture can be made and
        // released in the same frame (two copies to one address), and draws
        // before the release still use it. Spare once this frame's fence passes.
        for (Image& im : free_in_frame) s.garbage.push_back({im, kCopied, 0});
        free_in_frame.clear();
        if (keep_replay) plan_remakes(f);
        for (int32_t id : f.released) {
            gx::copy_gone(id);
            if (!released_early.empty() && std::binary_search(released_early.begin(), released_early.end(), id)) continue;
            auto it = textures.find(id);
            if (it == textures.end()) rt::fatal(nullptr, "render: texture %d released but never made", id);
            s.garbage.push_back(it->second);
            textures.erase(it);
        }
        gx::recorder_stats().gpu_textures.store(textures.size(), std::memory_order_relaxed);
        {
            std::lock_guard lock(image_lock);
            gx::recorder_stats().gpu_spares.store(spares.size(), std::memory_order_relaxed);
        }
        ++frames;
    }

    // ---- AMD FSR 3 (docs/enhancements.md, C)

    // Whether FSR 3 is to run (set, and the device has it: made on the first call).
    // FSR 3 turned off in the menu kept its images (the upscaler's history and work images at the
    // display size, frame generation's, the scene copies: hundreds of MB of GPU memory at 4K) for the
    // rest of the run. Given back once it has stayed off for five seconds of frames (not at once:
    // a player trying it on and off doesn't wait for them made again each time); made again when
    // it's turned on, as at the first time.
    void fsr3_join() {
        if (!fsr3_warm.valid()) return;
        fsr3_warm.get();
        if (fg_warm >= 0 && fg_ready < 0) {
            fg_ready = fg_warm;
            if (!fg_ready) rt::log("render: FSR 3 frame generation is off: %s", fg_warm_why.c_str());
        }
    }
    void release_fsr3() {
        fsr3_join();
        vkDeviceWaitIdle(gpu.device);
        host::fsr3_upscale_release();
        if (fg_ready == 1) host::fsr3_fg_release();
        for (Image* x : {&fg_made[0], &fg_made[1], &fg_made[2], &fg_with_hud, &fg_out, &fsr3_color_small, &fsr3_depth_small})
            if (x->image) x->destroy(gpu);
        fg_picture = nullptr;
        fsr3_reset = true;  // (its history is gone)
        fsr3_released = true;
        rt::log("render: FSR 3 is off: its GPU memory is given back");
    }
    bool fsr3_on() {
        if (fsr3_div <= 0.0f) {
            if (fsr3_ready == 1 && !fsr3_released && ++fsr3_off_frames >= 300) release_fsr3();
            return false;
        }
        fsr3_off_frames = 0;
        fsr3_released = false;
        if (fsr3_ready == 0) return false;
        if (fsr3_ready < 0) {
            std::string why;
            host::Fsr3UpscaleDevice dev;
            dev.gpu = gpu.physical, dev.device = gpu.device, dev.cache = pipeline_cache;
            dev.storage_without_format = gpu.storage_without_format;
            host::fsr3_upscale_init(dev);
            if (!host::fsr3_upscale_available(&why) && why.empty()) why = "no FSR 3 upscaler (its formats or features)";
            if (why.empty() && !fsr3_inputs.init(gpu.physical, gpu.device, pipeline_cache, slot_count(), &why)) fsr3_inputs.destroy();
            if (why.empty() && !make_motion()) why = "no motion pipelines";
            fsr3_ready = why.empty() ? 1 : 0;
            if (!fsr3_ready) rt::log("render: FSR 3 is off (%s)", why.c_str());  // (why is a reason or a failed call, not always a lack)
            else rt::log("render: FSR 3 %s", fsr3_div > 1.0f ? "upscaling" : "at the internal resolution");
            VkFormatProperties fp;
            vkGetPhysicalDeviceFormatProperties(gpu.physical, depth_format, &fp);
            const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
            depth_blits = (fp.optimalTilingFeatures & blit) == blit;
            if (fsr3_ready == 1) {
                // (The pipeline cache is safe to share with the threads compiling the game's pipelines.)
                const bool fg = fsr3_fg_wanted && fg_ready < 0;
                const uint32_t n_slots = slot_count();
                const auto warm = [this, fg, n_slots] {
                    host::fsr3_upscale_prepare();
                    if (fg) fg_warm = host::fsr3_fg_init(gpu.physical, gpu.device, pipeline_cache, n_slots, &fg_warm_why) ? 1 : 0;
                };
                try {
                    fsr3_warm = std::async(std::launch::async, warm);
                } catch (const std::system_error&) {  // (no thread to be had: here, then)
                    warm();
                    std::promise<void> done;
                    done.set_value();
                    fsr3_warm = done.get_future();
                }
            }
        }
        return fsr3_ready == 1;
    }

    // The motion pass's pipelines (draw_motion): its vertex shader (rp/shaders/fsr3/motion.vert)
    // reads both frames' states, the fragment shader writes the difference into the RG16F motion
    // image; depth tested against the scene's own, nothing written to it.
    bool make_motion() {
        static_assert(sizeof(gx::State) == 312 * 16 && offsetof(gx::State, projection) == 200 * 16 &&
                          offsetof(gx::State, pixel_center) == 204 * 16,
                      "motion.vert's numbers for gx::State");
        motion_vs = module(gpu.device, kFsr3MotionVert, sizeof kFsr3MotionVert);
        size_t bytes = 0;
        const uint32_t* fs = host::fsr3::object_motion_shader(&bytes);
        motion_fs = module(gpu.device, fs, bytes);
        const VkDescriptorSetLayout sets[2] = {states_layout, states_layout};
        const VkPushConstantRange push[2] = {{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8}, {VK_SHADER_STAGE_VERTEX_BIT, kMotionPushAt, sizeof(MotionPush)}};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2;
        pli.pSetLayouts = sets;
        pli.pushConstantRangeCount = 2;
        pli.pPushConstantRanges = push;
        if (vkCreatePipelineLayout(gpu.device, &pli, nullptr, &motion_layout) != VK_SUCCESS) return false;
        for (int small = 0; small < 2; ++small) {
            const VkPipelineShaderStageCreateInfo stages[2] = {
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, motion_vs, "main", nullptr},
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, motion_fs, "main", nullptr}};
            const VkVertexInputBindingDescription bind{0, small ? uint32_t(sizeof(gx::SmallVertex)) : uint32_t(sizeof(gx::Vertex)),
                                                       VK_VERTEX_INPUT_RATE_VERTEX};
            const VkVertexInputAttributeDescription attrs[2] = {
                {0, 0, VK_FORMAT_R32G32B32_SFLOAT, small ? uint32_t(offsetof(gx::SmallVertex, pos)) : uint32_t(offsetof(gx::Vertex, pos))},
                {14, 0, VK_FORMAT_R32G32B32_UINT, small ? uint32_t(offsetof(gx::SmallVertex, matrices)) : uint32_t(offsetof(gx::Vertex, matrices))}};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            vi.vertexBindingDescriptionCount = 1;
            vi.pVertexBindingDescriptions = &bind;
            vi.vertexAttributeDescriptionCount = 2;
            vi.pVertexAttributeDescriptions = attrs;
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;  // (strips too: dynamic within the class)
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.frontFace = VK_FRONT_FACE_CLOCKWISE;  // (as the GX pipelines)
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            ds.depthTestEnable = VK_TRUE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            VkPipelineColorBlendAttachmentState att{};
            att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = 1;
            cb.pAttachments = &att;
            const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
                                          VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY};
            VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dy.dynamicStateCount = uint32_t(std::size(dyn));
            dy.pDynamicStates = dyn;
            const VkFormat motion_format = VK_FORMAT_R16G16_SFLOAT;
            VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            ri.colorAttachmentCount = 1;
            ri.pColorAttachmentFormats = &motion_format;
            ri.depthAttachmentFormat = depth_format;
            VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
            pci.stageCount = 2;
            pci.pStages = stages;
            pci.pVertexInputState = &vi;
            pci.pInputAssemblyState = &ia;
            pci.pViewportState = &vp;
            pci.pRasterizationState = &rs;
            pci.pMultisampleState = &ms;
            pci.pDepthStencilState = &ds;
            pci.pColorBlendState = &cb;
            pci.pDynamicState = &dy;
            pci.layout = motion_layout;
            if (vkCreateGraphicsPipelines(gpu.device, pipeline_cache, 1, &pci, nullptr, &motion_pipelines[small]) != VK_SUCCESS) return false;
        }
        return true;
    }

    // Whether a state's projection is a perspective one (interp.cpp's test: its last row 0 0 -1 0).
    bool perspective(const gx::Frame& f, uint32_t state) {
        if (state >= persp.size()) return false;
        if (persp[state] < 0) {
            float row[4];
            f.states.read(state, offsetof(gx::State, projection) + 3 * sizeof row, row, sizeof row);
            persp[state] = row[2] == -1.0f && row[3] == 0.0f;
        }
        return persp[state] == 1;
    }

    // The frame's 3D scene: of the runs of draws between EFB copies and conversions, the one with
    // the most perspective draws, from its first to its last such draw (what's after it, the HUD
    // and the copies that read the EFB, is drawn whole afterwards). Its size, jitter and lens
    // into `scene`; off when the frame has none (menus) or FSR 3 isn't on.
    void find_scene(const gx::Frame& f, bool probing) {
        const bool had = scene.on;
        scene.on = false;
        fsr3_did = false;
        if (probing || !fsr3_on()) {
            fsr3_reset = true;
            return;
        }
        persp.assign(f.states.size(), int8_t(-1));
        size_t best = 0, run = 0, begin = 0, end = 0, run_begin = 0, run_end = 0;
        uint32_t state = 0, run_state = 0;
        for (size_t i = 0; i <= f.packets.size(); ++i) {
            if (i == f.packets.size() || f.packets[i].kind != gx::Packet::kDraw) {
                if (run > best) best = run, begin = run_begin, end = run_end, state = run_state;
                run = 0;
                continue;
            }
            const gx::Draw& d = f.draws[f.packets[i].index];
            if (!perspective(f, d.state)) continue;
            if (run++ == 0) run_begin = i, run_state = d.state;
            run_end = i + 1;
        }
        if (!best) {
            fsr3_reset = true;
            return;
        }
        scene.on = true;
        scene.begin = begin, scene.end = end;
        const float ratio = std::clamp(fsr3_div, 1.0f, 3.0f);
        const uint32_t w = std::max(uint32_t(float(efb.width) / ratio), 1u), h = std::max(uint32_t(float(efb.height) / ratio), 1u);
        if (!had || w != scene.w || h != scene.h) fsr3_reset = true;
        scene.w = w, scene.h = h;
        scene.sx = float(w) / float(kEfbWidth), scene.sy = float(h) / float(kEfbHeight);
        host::fsr3_upscale_jitter(int32_t(fsr3_index++), std::max(host::fsr3_upscale_phase_count(w, efb.width), 1), &scene.jx, &scene.jy);
        // The lens, from the first perspective draw's projection (XF 0x1020-0x1025): GX's
        // perspective rows give z' = a z + b, w' = -z, so far = b / a and near = b / (a - 1).
        float p[4][4];
        f.states.read(state, offsetof(gx::State, projection), p, sizeof p);
        const float a = p[2][2], b = p[2][3];
        const float n = b / (a - 1.0f), fa = b / a, fov = 2.0f * std::atan(1.0f / p[1][1]);
        const bool lens = std::isfinite(n) && std::isfinite(fa) && std::isfinite(fov) && n > 0.0f && fa > n && fov > 0.0f && fov < 3.1f;
        scene.near_z = lens ? n : 0.1f, scene.far_z = lens ? fa : 1000.0f, scene.fov_y = lens ? fov : 1.0f;
        // The motion: this frame's matrices paired with the frame before's (interp.hpp).
        const gx::Frame* prev = keep_replay ? held.get() : motion_prev.get();
        scene.motion = prev && prev->serial + 1 == f.serial && motion_blender.pair(*prev, f);
        scene.reset = fsr3_reset || !scene.motion || motion_blender.counts().cuts > 0;
        fsr3_reset = false;
    }

    // A draw of the scene: its viewport and scissor at the render size, the viewport moved by the jitter.
    bool scene_viewport(const gx::Draw& d, VkViewport& vp, VkRect2D& r) const {
        if (!draw_viewport(d, scene.sx, scene.sy, vp)) return false;
        vp.x += scene.jx, vp.y += scene.jy;
        const int32_t x0 = int32_t(std::floor(float(d.scissor[0]) * scene.sx)), y0 = int32_t(std::floor(float(d.scissor[1]) * scene.sy));
        const int32_t x1 = int32_t(std::ceil(float(d.scissor[0] + d.scissor[2]) * scene.sx)), y1 = int32_t(std::ceil(float(d.scissor[1] + d.scissor[3]) * scene.sy));
        r = {{x0, y0}, {uint32_t(std::max(0, x1 - x0)), uint32_t(std::max(0, y1 - y0))}};
        clamp_rect(r);
        return r.extent.width && r.extent.height;
    }

    // A render-size image in GENERAL, made (again) where it isn't that size; false without room for it.
    bool small_image(VkCommandBuffer cmd, Slot& s, Image& im, VkFormat format, VkImageUsageFlags usage) {
        if (im.image && im.width == scene.w && im.height == scene.h) return true;
        if (im.image) s.garbage.push_back({im, 0, 0});
        VkResult failed = VK_SUCCESS;
        im = Image::try_create(gpu, scene.w, scene.h, format, usage, failed);
        if (!im.image) {
            rt::log("render: FSR 3 is off: no graphics memory for its images");
            fsr3_ready = 0;
            return false;
        }
        host::transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                         host::is_depth(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
        return true;
    }

    // As the scene starts, upscaling: the EFB as it is, shrunk into its top left at the render size
    // (where the scene is drawn). Inside the EFB's rendering, which goes on after.
    void start_scene(VkCommandBuffer cmd, Slot& s) {
        if (scene.w == efb.width && scene.h == efb.height) return;
        vkCmdEndRendering(cmd);
        if (!small_image(cmd, s, fsr3_color_small, kColor, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
            !small_image(cmd, s, fsr3_depth_small, depth_format, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
            scene.on = false;  // (nothing of it drawn yet: at the EFB's size, as without FSR 3)
            begin_efb(cmd);
            return;
        }
        barrier(cmd);
        VkImageBlit b{};
        b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        b.srcOffsets[1] = {int32_t(efb.width), int32_t(efb.height), 1};
        b.dstOffsets[1] = {int32_t(scene.w), int32_t(scene.h), 1};
        vkCmdBlitImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, fsr3_color_small.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
        if (depth_blits) {
            b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdBlitImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
        }
        barrier(cmd);
        VkImageCopy c{};
        c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.extent = {scene.w, scene.h, 1};
        vkCmdCopyImage(cmd, fsr3_color_small.image, VK_IMAGE_LAYOUT_GENERAL, efb.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        if (depth_blits) {
            c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            vkCmdCopyImage(cmd, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        }
        barrier(cmd);
        begin_efb(cmd);
    }

    // The scene's motion: every draw of it that tests and writes depth drawn again into the motion
    // image (zeros first) with its position from this frame's state and from the last frame's,
    // depth tested against the scene's depth as it was drawn (the same viewport, jitter and
    // scissor), nothing written to that. Draws with nothing of the frame before to pair with
    // (interp.hpp) move with nothing, as the newer frame has them.
    void draw_motion(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, VkDescriptorSet now_set) {
        fsr3_inputs.motion(cmd, slot, efb_depth.view, VK_IMAGE_LAYOUT_GENERAL, nullptr, scene.jx, scene.jy);
        if (!scene.motion) return;
        ensure(s.motion_states, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        motion_blender.states(f, 0.0f, static_cast<gx::State*>(s.motion_states.mapped));
        VkDescriptorSet before_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.motion_states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = before_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        // (The depth attachment is stored as well: the camera's motion pass and finish_scene's copy of
        // it read the depth, and must be done before the depth tests' stores, or a write follows a read
        // unordered.)
        mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
        mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                           VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = fsr3_inputs.motion_view();
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.imageView = efb_depth.view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {scene.w, scene.h}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        ri.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &ri);
        const VkDescriptorSet sets[2] = {now_set, before_set};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_layout, 0, 2, sets, 0, nullptr);
        int bound = -1, bound_geometry = -1;
        for (size_t pi = scene.begin; pi < scene.end; ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pk.kind != gx::Packet::kDraw) continue;
            const gx::Draw& d = f.draws[pk.index];
            if (d.pipeline.topology != 0 || !d.depth_test || !d.depth_write) continue;
            // The draw's own test, made to pass where it is what's seen (equal).
            VkCompareOp op;
            switch (VkCompareOp(d.depth_func)) {
                case VK_COMPARE_OP_LESS: case VK_COMPARE_OP_LESS_OR_EQUAL: case VK_COMPARE_OP_EQUAL: op = VK_COMPARE_OP_LESS_OR_EQUAL; break;
                case VK_COMPARE_OP_GREATER: case VK_COMPARE_OP_GREATER_OR_EQUAL: op = VK_COMPARE_OP_GREATER_OR_EQUAL; break;
                default: continue;
            }
            VkViewport vp;
            VkRect2D r;
            if (!scene_viewport(d, vp, r) || d.scissor[2] <= 0 || d.scissor[3] <= 0) continue;
            const int small = d.pipeline.small_vertices ? 1 : 0;
            if (small != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_pipelines[small]);
                bound = small;
            }
            if (geometry_of(d) != bound_geometry) {
                const VkDeviceSize at = small && !d.kept ? s.small_offset : 0;
                vkCmdBindVertexBuffers(cmd, 0, 1, d.kept ? &kept_from(kept_vertices, kept_local_vertices) : small ? &s.small_buffer : &s.vertices.buffer, &at);
                vkCmdBindIndexBuffer(cmd, d.kept ? kept_from(kept_indices, kept_local_indices) : s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                bound_geometry = geometry_of(d);
            }
            const float half[2] = {vp.width * 0.5f, vp.height * 0.5f};
            vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof half, half);
            MotionPush push;
            f.states.starts(d.state, push.blocks);
            push.state = d.state;
            vkCmdPushConstants(cmd, motion_layout, VK_SHADER_STAGE_VERTEX_BIT, kMotionPushAt, sizeof push, &push);
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &r);
            vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull));
            vkCmdSetDepthCompareOp(cmd, op);
            if (d.direct) {
                vkCmdSetPrimitiveTopology(cmd, d.direct == 2 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            } else {
                vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
                vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            }
            ++fsr3_motion_draws;
        }
        vkCmdEndRendering(cmd);
    }

    // At the scene's end (inside the EFB's rendering, which goes on after): its motion, then FSR 3
    // from the scene's colour, depth and motion into its output, which is copied over the whole EFB;
    // upscaling, the scene's depth is scaled up over the EFB's too, for what's drawn after.
    void finish_scene(VkCommandBuffer cmd, Slot& s, const gx::Frame& f, VkDescriptorSet now_set) {
        fsr3_join();
        vkCmdEndRendering(cmd);
        if (fsr3_inputs.needs_images(scene.w, scene.h, efb.width, efb.height)) {
            vkDeviceWaitIdle(gpu.device);  // (the old images may be read by a frame still drawing)
            if (!fsr3_inputs.make_images(cmd, scene.w, scene.h, efb.width, efb.height)) {
                rt::log("render: FSR 3 is off: its images couldn't be made");
                fsr3_ready = 0;
                begin_efb(cmd);
                return;
            }
            scene.reset = true;
        }
        if (!small_image(cmd, s, fsr3_depth_small, depth_format, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) {
            begin_efb(cmd);
            return;
        }
        barrier(cmd);
        VkImageCopy c{};
        c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        c.extent = {scene.w, scene.h, 1};
        vkCmdCopyImage(cmd, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        draw_motion(cmd, s, f, now_set);
        barrier(cmd);
        host::Fsr3UpscaleInput in{};
        in.color = efb.view, in.depth = efb_depth.view, in.motion = fsr3_inputs.motion_view(), in.output = fsr3_inputs.output_view();
        in.render_w = scene.w, in.render_h = scene.h, in.out_w = efb.width, in.out_h = efb.height;
        in.jitter_x = scene.jx, in.jitter_y = scene.jy;
        const uint64_t now = gx::now_ns();
        in.dt_ms = fsr3_last_ns ? std::clamp(float(double(now - fsr3_last_ns) / 1e6), 1.0f, 100.0f) : 16.7f;
        fsr3_last_ns = now;
        in.near_z = scene.near_z, in.far_z = scene.far_z, in.fov_y = scene.fov_y;
        in.reset = scene.reset;
        in.hdr = false;
        in.sharpness = fsr3_sharpness;
        if (!host::fsr3_upscale_record(cmd, in)) {
            rt::log("render: FSR 3 is off: the upscaler failed");  // (from the next frame; this one's scene stays as drawn)
            fsr3_ready = 0;
            begin_efb(cmd);
            return;
        }
        fsr3_last = in;
        fsr3_did = true;
        barrier(cmd);
        c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.extent = {efb.width, efb.height, 1};
        vkCmdCopyImage(cmd, fsr3_inputs.output_image(), VK_IMAGE_LAYOUT_GENERAL, efb.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        if (depth_blits && (scene.w != efb.width || scene.h != efb.height)) {
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            b.srcOffsets[1] = {int32_t(scene.w), int32_t(scene.h), 1};
            b.dstOffsets[1] = {int32_t(efb.width), int32_t(efb.height), 1};
            vkCmdBlitImage(cmd, fsr3_depth_small.image, VK_IMAGE_LAYOUT_GENERAL, efb_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
        }
        barrier(cmd);
        begin_efb(cmd);
        static const bool trace = [] { const char* e = std::getenv("RP_FSR3_TRACE"); return e && *e && *e != '0'; }();
        if (trace && ++fsr3_frames % 60 == 0) {
            rt::log("fsr3: scene packets %llu-%llu of %llu, %ux%u, jitter %.3f %.3f, near %.3f far %.1f fov %.3f, motion %d (%llu draws a frame), reset %d, pairs %u/%u, cuts %u",
                    static_cast<unsigned long long>(scene.begin), static_cast<unsigned long long>(scene.end), static_cast<unsigned long long>(f.packets.size()),
                    scene.w, scene.h, scene.jx, scene.jy, scene.near_z, scene.far_z, scene.fov_y, int(scene.motion),
                    static_cast<unsigned long long>(fsr3_motion_draws / 60), int(in.reset), motion_blender.counts().paired, motion_blender.counts().loads,
                    motion_blender.counts().cuts);
            fsr3_motion_draws = 0;
        }
    }

    // Frame generation, before the frame's (last) copy to the frame buffer `c`, after a scene FSR 3
    // upscaled: the whole EFB (the HUD and all) beside the scene's output (without), and from those,
    // the depth and the motion, the frame halfway between the one before and this one, into fg_out;
    // then that copied to a picture as `c` copies the EFB (fg_picture). Inside the EFB's rendering.
    void make_between(VkCommandBuffer cmd, Slot& s, const gx::Copy& c) {
        fg_picture = nullptr;
        fsr3_join();
        if (fg_ready < 0) {
            std::string why;
            fg_ready = host::fsr3_fg_init(gpu.physical, gpu.device, pipeline_cache, slot_count(), &why) ? 1 : 0;
            if (!fg_ready) rt::log("render: FSR 3 frame generation is off: %s", why.c_str());
        }
        if (fg_ready != 1) return;
        vkCmdEndRendering(cmd);
        if (!fg_out.image || fg_out.width != efb.width || fg_out.height != efb.height) {
            vkDeviceWaitIdle(gpu.device);
            if (fg_out.image) fg_out.destroy(gpu), fg_with_hud.destroy(gpu);
            VkResult failed = VK_SUCCESS;
            fg_with_hud = Image::try_create(gpu, efb.width, efb.height, kColor, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, failed);
            fg_out = fg_with_hud.image ? Image::try_create(gpu, efb.width, efb.height, kColor, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, failed) : Image{};
            if (!fg_out.image) {
                if (fg_with_hud.image) fg_with_hud.destroy(gpu);
                fg_with_hud = Image{};
                rt::log("render: FSR 3 frame generation is off: no graphics memory for its images");
                fg_ready = 0;
                begin_efb(cmd);
                return;
            }
            host::transition(cmd, fg_with_hud.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, fg_out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        }
        barrier(cmd);
        VkImageCopy r{};
        r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.extent = {efb.width, efb.height, 1};
        vkCmdCopyImage(cmd, efb.image, VK_IMAGE_LAYOUT_GENERAL, fg_with_hud.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        barrier(cmd);
        host::Fsr3FgInput in{};
        in.hudless = fsr3_inputs.output_image(), in.with_hud = fg_with_hud.image, in.out = fg_out.image;
        in.hudless_v = fsr3_inputs.output_view(), in.with_hud_v = fg_with_hud.view, in.out_v = fg_out.view;
        in.fmt = kColor;
        in.w = efb.width, in.h = efb.height;
        in.depth = fsr3_depth_small.view, in.motion = fsr3_inputs.motion_view();
        in.render_w = fsr3_last.render_w, in.render_h = fsr3_last.render_h;
        in.jitter_x = fsr3_last.jitter_x, in.jitter_y = fsr3_last.jitter_y;
        in.near_z = fsr3_last.near_z, in.far_z = fsr3_last.far_z, in.fov_y = fsr3_last.fov_y, in.dt_ms = fsr3_last.dt_ms;
        in.reset = fsr3_last.reset;
        in.frame_id = ++fg_frame;
        in.slot = slot;
        if (host::fsr3_fg_needs_images(in)) vkDeviceWaitIdle(gpu.device);
        if (!host::fsr3_fg_record(cmd, in)) {
            rt::log("render: FSR 3 frame generation is off: it failed");
            fg_ready = 0;
            begin_efb(cmd);
            return;
        }
        barrier(cmd);
        begin_efb(cmd);
        fg_next = (fg_next + 1) % 3;
        copy(cmd, s, c, &fg_made[fg_next], fg_out.view, false);
        // Not after a reset: nothing to go from (the made frame is this one).
        if (!in.reset) fg_picture = &fg_made[fg_next];
    }

    // Frames done with (Renderer::finished): kept while FSR 3 runs, for the next one's motion.
    void finished(std::unique_ptr<gx::Frame> f) {
        if (fsr3_div > 0.0f && fsr3_ready != 0) std::swap(f, motion_prev);
        else if (motion_prev) gx::recycle_frame(std::move(motion_prev));
        if (f) gx::recycle_frame(std::move(f));
    }

    // ---- pictures between frames (interp.hpp; Mario Kart's)

    // The EFB as this frame starts (colour and depth), into start_color and start_depth.
    // With multisampling, the samples (a frame's last pass resolves nothing): start_color and
    // start_depth are multisampled too, and a picture between copies them into its own samples.
    void keep_start(VkCommandBuffer cmd) {
        const bool fresh = !start_color.image;
        if (fresh) {
            if (!(samples > 1 ? make_samples(start_color, start_depth)
                              : make_pair(start_color, start_depth, efb.width, efb.height, kEfbUsage, kDepthUsage, 1))) {
                start_wanted = false;  // (not kept: no pictures between for this frame, nor from here on)
                no_room_between();
                return;
            }
            host::transition(cmd, start_color.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            host::transition(cmd, start_depth.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
        }
        if (samples > 1) copy_whole(cmd, efb_ms, efb_depth_ms, start_color, start_depth);
        else copy_whole(cmd, efb, efb_depth, start_color, start_depth);
    }
    // Colour and depth images of the EFB's size, all in GENERAL layout, from one pair to the other.
    void copy_whole(VkCommandBuffer cmd, const Image& from_color, const Image& from_depth, const Image& to_color, const Image& to_depth) {
        barrier(cmd);
        VkImageCopy r{};
        r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.extent = {efb.width, efb.height, 1};
        vkCmdCopyImage(cmd, from_color.image, VK_IMAGE_LAYOUT_GENERAL, to_color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        r.srcSubresource.aspectMask = r.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        vkCmdCopyImage(cmd, from_depth.image, VK_IMAGE_LAYOUT_GENERAL, to_depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        barrier(cmd);
    }

    void discard_held() {
        // Replay commands read the held frame's slot buffers and descriptors.
        // Finish them before an ordinary frame can reuse either slot.
        if (held) {
            for (const Slot& b : between) host::wait_fence(gpu.device, b.fence, "a picture between frames", gpu.software);
        }
        if (held_prev) gx::recycle_frame(std::move(held_prev));
        if (held) gx::recycle_frame(std::move(held));
        replay.clear();
        replay_keys.clear();
        held_remake.clear();
        remake_until.clear();
        fg_picture = nullptr;
        can_blend = start_kept = false;
        blender = {};
        why_not = -1;
    }

    // The frame just drawn is kept, with the one before it, for render_between.
    void render_held(std::unique_ptr<gx::Frame> f) {
        // RP_INTERP_LOG: what the pictures between cost, every 600 frames (with interp.cpp's lines in its file).
        static const bool costs = [] { const char* e = std::getenv("RP_INTERP_LOG"); return e && *e; }();
        if (costs && ++cost_frames >= 600) {
            rt::log("render: pictures between frames, the last 600 frames: %llu pictures, %.3f ms each on this thread, %.3f ms on the GPU (%u views, %llu draws in the newest frame)",
                    static_cast<unsigned long long>(cost_pictures), cost_pictures ? double(cost_cpu_ns) / 1e6 / double(cost_pictures) : 0.0,
                    cost_gpu_timed ? double(cost_gpu_ns) / 1e6 / double(cost_gpu_timed) : 0.0, blender.counts().views,
                    static_cast<unsigned long long>(held ? held->draws.size() : 0));
            cost_frames = cost_pictures = cost_cpu_ns = cost_gpu_ns = cost_gpu_timed = 0;
        }
        // The frame before didn't clear the whole EFB as it ended: this one's start is kept.
        const auto clears = [](const gx::Frame& fr) {
            if (fr.copies.empty()) return false;
            const gx::Copy& c = fr.copies.back();
            return c.to_xfb && c.clear && c.clear_color && c.clear_depth;
        };
        start_wanted = !between_refused && held && !held->copies.empty() && held->copies.back().to_xfb && !clears(*held);
        // The frame generation's picture belongs to the held frame: this one makes its own or has
        // none (no 3D scene, frame generation switched off, a failed upscale). Kept, the last one
        // made was shown again between every later frame, a frozen picture flashing.
        fg_picture = nullptr;
        keep_replay = true;
        render(*f);
        keep_replay = false;
        start_kept = start_wanted;
        start_wanted = false;
        if (held_prev) gx::recycle_frame(std::move(held_prev));
        held_prev = std::move(held);
        held = std::move(f);
        held_resolve_need.clear();
        can_blend = false;
        // Why a frame has no pictures between, said when the reason changes.
        const auto because = [this](int why, const char* text) {
            if (why != why_not) rt::log("render: pictures between frames: %s", text);
            why_not = why;
        };
        if (between_refused || !held_prev || held_prev->copies.empty() || held->copies.empty()) return;
        // A picture between starts from what the frame started from. That is known
        // without keeping a copy of the EFB when the frame before ended by clearing
        // it; otherwise it was kept as the frame started (keep_start).
        const gx::Copy& last = held_prev->copies.back();
        if (!last.to_xfb || !held->copies.back().to_xfb || (!start_kept && !clears(*held_prev))) {
            const int reason = 1 + last.to_xfb + 2 * last.clear + 4 * last.clear_color + 8 * last.clear_depth;
            if (reason == why_not) return;
            char text[160];
            std::snprintf(text, sizeof text, "none, the frame before didn't end by clearing the EFB (to the frame buffer %d, clear %d, colour %d, depth %d)",
                          last.to_xfb, last.clear, last.clear_color, last.clear_depth);
            return because(reason, text);
        }
        between_clear = last;
        can_blend = blender.pair(*held_prev, *held);
        // (Nothing moved since the frame before: the frame is shown again, not drawn again. Not said:
        // a scene can stand still every other frame.)
        if (!can_blend && blender.counts().still) return;
        because(can_blend ? 0 : 21, can_blend ? "drawn" : "none, nothing pairs with the frame before (a change of scene)");
    }

    // The held frame's picture at `phase` between the frame before (0) and itself
    // (1): its draws again, into an EFB of their own, with the blended states.
    // Texture copies aren't made again (the frame's own, made when it was drawn,
    // are what its draws sample, and what the next frame finds): only what they
    // clear is cleared. (Except those whose image a later copy of the frame took:
    // held_remake, plan_copy_reuse.) Null when this frame can't be blended; the caller then
    // shows the frame's own picture.
    const Image* render_between(float phase) {
        // With FSR 3 the frame drawn again would be without it: its frame generation's made frame
        // for the middle phases instead (the one between the frame before and the held one), and
        // otherwise the held frame's own.
        if (fsr3_div > 0.0f && fsr3_ready != 0) return held && phase >= 0.25f && phase < 0.75f ? fg_picture : nullptr;
        if (!held || !can_blend) return nullptr;
        between_next = (between_next + 1) % 3;
        return draw_picture(phase, between_xfb[between_next]);
    }
    const Image* draw_picture(float phase, Image& picture) {
        const uint64_t cost0 = gx::now_ns();
        ++cost_pictures;
        const gx::Frame& f = *held;
        between_slot ^= 1u;
        Slot& s = between[between_slot];
        host::wait_fence(gpu.device, s.fence, "a frame", gpu.software);
        recycle(s);  // (a picture made again at a new size left its old image here)
        const unsigned q = 2 * kMaxSlots + 2 * between_slot;
        if (between_timed[between_slot]) {
            uint64_t t[2];
            if (vkGetQueryPoolResults(gpu.device, timestamps, q, 2, sizeof t, t, sizeof t[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                const uint64_t ns = uint64_t(double((t[1] - t[0]) & tick_mask) * ns_per_tick);
                between_gpu_ns += ns, ++between_gpu_timed, cost_gpu_ns += ns, ++cost_gpu_timed;
            }
            between_timed[between_slot] = false;
        }
        reset_descriptors(s);
        ensure(s.states, std::max<size_t>(1, f.states.size()) * sizeof(gx::State), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        blender.states(f, phase, static_cast<gx::State*>(s.states.mapped));
        if (!efb_between.image) {
            if (!make_pair(efb_between, efb_depth_between, efb.width, efb.height, kEfbUsage, kDepthUsage, 1) ||
                !make_samples(efb_ms_between, efb_depth_ms_between)) {
                if (efb_between.image) efb_between.destroy(gpu), efb_depth_between.destroy(gpu);
                efb_between = efb_depth_between = {};
                no_room_between();
                can_blend = false;
                return nullptr;  // (the frame's own picture is shown)
            }
            one_time([&](VkCommandBuffer c) {
                host::transition(c, efb_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                host::transition(c, efb_depth_between.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_ASPECT_DEPTH_BIT);
                clear_samples(c, efb_ms_between, efb_depth_ms_between, nullptr);
            });
        }
        check(vkResetFences(gpu.device, 1, &s.fence), "vkResetFences");
        check(vkResetCommandBuffer(s.cmd, 0), "vkResetCommandBuffer");
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkCommandBuffer cmd = s.cmd;
        check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, q, 2);
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, timestamps, q);
        }
        VkDescriptorSet states_set = allocate(s, states_layout);
        VkDescriptorBufferInfo bufi{s.states.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = states_set;
        wr.descriptorCount = 1;
        wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wr.pBufferInfo = &bufi;
        vkUpdateDescriptorSets(gpu.device, 1, &wr, 0, nullptr);
        // The frame's vertices and indices are where its own drawing left them.
        const Slot& drawn = slots[slot];
        swap_between();  // (copies and clears go by these)
        barrier(cmd);
        lazy = false;  // (one pass but for its copies and conversions; what is owed stays the frame's own EFB's)
        // With multisampling, what each pass resolves: only copies to the frame buffer and conversions read the EFB.
        if (samples > 1 && held_resolve_need.empty()) plan_resolves(f, &held_remake, held_resolve_need);
        if (samples > 1) efb_resolve = held_resolve_need[0];
        if (start_kept) {  // the EFB as the frame started, kept as it was drawn
            if (samples > 1) copy_whole(cmd, start_color, start_depth, efb_ms, efb_depth_ms);
            else copy_whole(cmd, start_color, start_depth, efb, efb_depth);
            begin_efb(cmd);
        } else {  // the frame before's clear
            begin_pass(cmd, {{0, 0}, {efb.width, efb.height}}, {.clear = &between_clear}, {.clear = &between_clear});
        }
        VkPipeline bound = VK_NULL_HANDLE;
        VkDescriptorSet bound_textures = VK_NULL_HANDLE;
        bool fresh = true;  // nothing set since the pass began or a copy
        // The copies made again (held_remake) go into this slot's own images: each taken as its copy
        // comes and free after the last draw sampling it (remake_until); the draws that sample one
        // have a descriptor set naming it in place of the frame's image. Images unused for 240
        // pictures go. (Each with memory of its own, as the pictures and EFBs: from the shared blocks,
        // the render test's picture lost its remade copies in 2 of 60 runs four at once; 0 of 120 so.)
        ++pictures_drawn;
        std::vector<uint8_t> scratch_busy(s.scratch.size(), 0);
        std::vector<std::pair<size_t, size_t>> scratch_until;  // (last packet, scratch index)
        std::unordered_map<int32_t, size_t> remade_now;        // texture id: its scratch index
        std::unordered_map<TextureSetKey, VkDescriptorSet, TextureSetHash> picture_sets;
        gx::PipelineKey blend_key{};
        uint8_t bound_geometry = 0;
        const float sc = float(scale);
        // What the draw before set (valid unless fresh), as the frame's own loop keeps: the
        // picture between frames set all of it again for every draw, seven calls and a push each.
        VkViewport last_vp{};
        VkRect2D last_r{};
        uint8_t last_cull = 0, last_depth_test = 0, last_depth_write = 0, last_depth_func = 0;
        Push last_push{};
        VkPrimitiveTopology last_topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        for (size_t pi = 0; pi < f.packets.size(); ++pi) {
            const gx::Packet& pk = f.packets[pi];
            if (pk.kind != gx::Packet::kDraw && samples > 1) efb_resolve = held_resolve_need[pi + 1];  // (for the pass it begins, if it ends one)
            for (size_t k = 0; k < scratch_until.size();)
                if (scratch_until[k].first < pi) scratch_busy[scratch_until[k].second] = 0, scratch_until[k] = scratch_until.back(), scratch_until.pop_back();
                else ++k;
            if (pk.kind == gx::Packet::kCopy) {
                const gx::Copy& c = f.copies[pk.index];
                Image* again = nullptr;
                if (!c.to_xfb) remade_now.erase(c.texture);
                if (!c.to_xfb && pk.index < held_remake.size() && held_remake[pk.index].image) {
                    const uint32_t w = std::max(1u, c.dest_width * scale), h = std::max(1u, c.dest_height * scale);
                    size_t k = 0;
                    while (k < s.scratch.size() && (scratch_busy[k] || s.scratch[k].first.width != w || s.scratch[k].first.height != h)) ++k;
                    if (k == s.scratch.size()) s.scratch.push_back({obtain(w, h, 1, kCopied), 0}), scratch_busy.push_back(0);
                    scratch_busy[k] = 1;
                    s.scratch[k].second = pictures_drawn;
                    scratch_until.emplace_back(remake_until[pk.index], k);
                    remade_now[c.texture] = k;
                    again = &s.scratch[k].first;
                }
                copy(cmd, s, c, &picture, VK_NULL_HANDLE, true, again);
                bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
                continue;
            }
            if (pk.kind == gx::Packet::kCompose) continue;  // (the texture was made as the frame was drawn)
            if (pk.kind == gx::Packet::kConvert) {
                // A change of the EFB's pixel format (Wii Play's frames make one part way: Mario
                // Kart's renderer gave those no pictures between): converted again, as drawn.
                convert(cmd, s, pk.index);
                bound = VK_NULL_HANDLE, bound_textures = VK_NULL_HANDLE, fresh = true;
                continue;
            }
            const Replay& rp = replay[pk.index];
            if (!rp.pipeline) continue;  // not drawn in the frame either (an empty viewport or scissor)
            const gx::Draw& d = f.draws[pk.index];
            VkRect2D r{{d.scissor[0] * int(scale), d.scissor[1] * int(scale)}, {uint32_t(d.scissor[2]) * scale, uint32_t(d.scissor[3]) * scale}};
            clamp_rect(r);
            if (r.extent.width == 0 || r.extent.height == 0) continue;
            if (rp.pipeline != bound) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, rp.pipeline), bound = rp.pipeline;
            if (gpu.dynamic_blend && (fresh || !same_blend_state(d.pipeline, blend_key)))
                set_dynamic_blend(cmd, d.pipeline), blend_key = d.pipeline;
            if (fresh || geometry_of(d) != bound_geometry) bind_geometry(cmd, drawn, d), bound_geometry = geometry_of(d);
            if (fresh) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 0, 1, &states_set, 0, nullptr);
            }
            VkDescriptorSet textures_set = rp.textures;
            if (rp.key >= 0 && !remade_now.empty()) {  // (a copy made again: the picture's image in its place)
                TextureSetKey key = replay_keys[size_t(rp.key)];
                bool other = false;
                for (int m = 0; m < 8; ++m)
                    if (const auto it = d.textures[m] >= 0 ? remade_now.find(d.textures[m]) : remade_now.end(); it != remade_now.end())
                        key.v[2 * m] = reinterpret_cast<uint64_t>(s.scratch[it->second].first.view), other = true;
                if (other) {
                    VkDescriptorSet& ts = picture_sets[key];
                    if (!ts) {
                        VkDescriptorImageInfo infos[8];
                        for (int m = 0; m < 8; ++m)
                            infos[m] = {reinterpret_cast<VkSampler>(key.v[2 * m + 1]), reinterpret_cast<VkImageView>(key.v[2 * m]),
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                        ts = allocate(s, textures_layout);
                        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                        w.dstSet = ts;
                        w.descriptorCount = 8;
                        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                        w.pImageInfo = infos;
                        vkUpdateDescriptorSets(gpu.device, 1, &w, 0, nullptr);
                    }
                    textures_set = ts;
                }
            }
            if (textures_set != bound_textures)
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gx_layout, 1, 1, &textures_set, 0, nullptr), bound_textures = textures_set;
            // (The dynamic state set where it differs from the draw before's.)
            const VkViewport vp{d.viewport[0] * sc, d.viewport[1] * sc, d.viewport[2] * sc, d.viewport[3] * sc,
                                std::clamp(d.viewport[4], 0.0f, 1.0f), std::clamp(d.viewport[5], 0.0f, 1.0f)};
            if (fresh || std::memcmp(&vp, &last_vp, sizeof vp) != 0) vkCmdSetViewport(cmd, 0, 1, &vp), last_vp = vp;
            if (fresh || std::memcmp(&r, &last_r, sizeof r) != 0) vkCmdSetScissor(cmd, 0, 1, &r), last_r = r;
            if (fresh || d.cull != last_cull) vkCmdSetCullMode(cmd, VkCullModeFlags(d.cull)), last_cull = d.cull;
            if (fresh || d.depth_test != last_depth_test) vkCmdSetDepthTestEnable(cmd, d.depth_test), last_depth_test = d.depth_test;
            if (fresh || d.depth_write != last_depth_write) vkCmdSetDepthWriteEnable(cmd, d.depth_write), last_depth_write = d.depth_write;
            if (fresh || d.depth_func != last_depth_func) vkCmdSetDepthCompareOp(cmd, VkCompareOp(d.depth_func)), last_depth_func = d.depth_func;
            float point = 1.0f;
            // (Always: only line pipelines have it dynamic, so another pipeline between forgets it.)
            if (d.pipeline.topology == 1 && gpu.wide_lines) vkCmdSetLineWidth(cmd, std::clamp(float(d.line_width) / 6.0f * sc, 1.0f, gpu.max_line_width));
            else if (d.pipeline.topology == 2) point = std::clamp(float(d.point_size) / 6.0f * sc, 1.0f, gpu.max_point_size);
            Push push{{}, d.has, draw_flags(d), sc, point};
            gx::States::whole_starts(d.state, push.blocks);  // (blended ones, each whole)
            if (fresh || std::memcmp(&push, &last_push, sizeof push) != 0) {
                vkCmdPushConstants(cmd, gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
                last_push = push;
            }
            static constexpr VkPrimitiveTopology kStrip[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
                                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
            const VkPrimitiveTopology t = d.direct == 2 ? kStrip[d.pipeline.topology] : kTopologyLists[d.pipeline.topology];
            if (fresh || t != last_topology) vkCmdSetPrimitiveTopology(cmd, t), last_topology = t;
            if (d.direct) vkCmdDraw(cmd, d.index_count, 1, d.first_index, 0);
            else vkCmdDrawIndexed(cmd, d.index_count, 1, d.first_index, 0, 0);
            fresh = false;
        }
        vkCmdEndRendering(cmd);
        swap_between();
        // (The slot's fence passed before this picture was recorded, so an image of it no picture
        // since has used is no longer read.)
        std::erase_if(s.scratch, [&](std::pair<Image, uint64_t>& own) {
            if (pictures_drawn - own.second < 240) return false;
            s.garbage.push_back({own.first, kCopied, 0});
            return true;
        });
        if (timestamps) {
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, q + 1);
            between_timed[between_slot] = true;
        }
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        submit(s);
        cost_cpu_ns += gx::now_ns() - cost0;
        return picture.image ? &picture : nullptr;
    }

    void swap_between() {  // the EFB's images and those for pictures between frames
        std::swap(efb, efb_between), std::swap(efb_depth, efb_depth_between);
        std::swap(efb_ms, efb_ms_between), std::swap(efb_depth_ms, efb_depth_ms_between);
        std::swap(stale, stale_between);
    }

    void destroy() {
        gx::set_texture_images(nullptr, this);  // (waits for a make_ahead under way)
        vkDeviceWaitIdle(gpu.device);
        destroy_samples(efb_ms, efb_depth_ms);
        destroy_samples(efb_ms_between, efb_depth_ms_between);
        if (efb_between.image) efb_between.destroy(gpu), efb_depth_between.destroy(gpu);
        if (start_color.image) start_color.destroy(gpu), start_depth.destroy(gpu);
        for (Image& x : between_xfb)
            if (x.image) x.destroy(gpu);
        for (Image* x : {&fg_made[0], &fg_made[1], &fg_made[2], &fg_with_hud, &fg_out, &fsr3_color_small, &fsr3_depth_small})
            if (x->image) x->destroy(gpu);
        fsr3_join();
        host::fsr3_fg_shutdown();
        host::fsr3_upscale_shutdown();
        fsr3_inputs.destroy();
        for (VkPipeline p : motion_pipelines)
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
        if (motion_layout) vkDestroyPipelineLayout(gpu.device, motion_layout, nullptr);
        for (VkShaderModule m : {motion_vs, motion_fs})
            if (m) vkDestroyShaderModule(gpu.device, m, nullptr);
        if (motion_prev) gx::recycle_frame(std::move(motion_prev));
        for (Slot* each : {&slots[0], &slots[1], &slots[2], &between[0], &between[1]}) {
            Slot& s = *each;
            for (Spare& g : s.garbage) g.image.destroy(gpu);
            for (Buffer& b : s.old_buffers) b.destroy(gpu);
            for (auto& own : s.scratch) own.first.destroy(gpu);
            for (VkImageView v : s.views) vkDestroyImageView(gpu.device, v, nullptr);
            s.vertices.destroy(gpu);
            for (Buffer* b : {&s.gpu_runs, &s.gpu_stream, &s.gpu_pages, &s.gpu_table, &s.local_runs, &s.local_stream, &s.local_pages,
                              &s.local_table, &s.local_small})
                b->destroy(gpu);
            s.indices.destroy(gpu);
            s.states.destroy(gpu);
            s.staging.destroy(gpu);
            s.lasting.destroy(gpu);
            s.peeks.destroy(gpu);
            s.motion_states.destroy(gpu);
            vkDestroyDescriptorPool(gpu.device, s.descriptors, nullptr);
            for (VkDescriptorPool more : s.more_descriptors) vkDestroyDescriptorPool(gpu.device, more, nullptr);
            vkDestroyFence(gpu.device, s.fence, nullptr);
            vkDestroyCommandPool(gpu.device, s.pool, nullptr);
        }
        for (Buffer* b : {&kept_vertices, &kept_indices, &kept_local_vertices, &kept_local_indices}) b->destroy(gpu);
        for (auto& [k, t] : textures) t.image.destroy(gpu);
        if (efb_depth_sampler) vkDestroySampler(gpu.device, efb_depth_sampler, nullptr);
        for (Spare& sp : spares) sp.image.destroy(gpu);
        for (auto& [k, im] : made_ahead) im.destroy(gpu);
        made_ahead.clear();
        for (auto& [k, x] : xfbs) x.destroy(gpu);
        stop_specialization();
        for (auto& [k, p] : pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, p] : clear_pipelines) vkDestroyPipeline(gpu.device, p, nullptr);
        for (VkPipeline p : copy_pipelines)
            if (p) vkDestroyPipeline(gpu.device, p, nullptr);
        for (auto& [k, v] : samplers) vkDestroySampler(gpu.device, v, nullptr);
        vkDestroySampler(gpu.device, efb_sampler, nullptr);
        vkDestroyPipeline(gpu.device, decode_pipeline, nullptr);
        vkDestroyPipelineLayout(gpu.device, decode_layout, nullptr);
        vkDestroyDescriptorSetLayout(gpu.device, decode_set_layout, nullptr);
        vkDestroyShaderModule(gpu.device, decode_comp, nullptr);
        for (VkPipelineLayout l : {gx_layout, clear_layout, copy_layout}) vkDestroyPipelineLayout(gpu.device, l, nullptr);
        for (VkDescriptorSetLayout l : {states_layout, textures_layout, copy_set_layout}) vkDestroyDescriptorSetLayout(gpu.device, l, nullptr);
        for (VkShaderModule m : {gx_vert, gx_frag, gx_frag_depth, fs_vert, clear_frag, copy_frag}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        vkDestroyShaderModule(gpu.device, gx_frag_cover, nullptr);
        for (VkShaderModule m : gx_frag_cover_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : {gx_frag_ms, gx_frag_depth_ms}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : gx_frag_stages_ms) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : {early_frag, early_ms, early_cover}) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : early_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : early_stages_ms) vkDestroyShaderModule(gpu.device, m, nullptr);
        for (VkShaderModule m : early_cover_stages) vkDestroyShaderModule(gpu.device, m, nullptr);
        if (timestamps) vkDestroyQueryPool(gpu.device, timestamps, nullptr);
        efb.destroy(gpu);
        if (efb_other.image) efb_other.destroy(gpu);
        efb_depth.destroy(gpu);
        white.destroy(gpu);
    }
};

void Renderer::set_specialization(bool on) { impl_->specialize_on = on; }
Renderer::Renderer(host::Gpu& gpu, unsigned scale, unsigned anisotropy, unsigned msaa) : impl_(std::make_unique<Impl>(gpu, scale)) {
    impl_->wanted_samples = msaa;  // (create keeps what the device has of it)
    impl_->create();
    impl_->set_anisotropy(anisotropy);
    if (Impl::ahead_on()) {
        const gx::TextureImages hooks{&Impl::make_ahead_hook, &Impl::drop_ahead_hook, impl_.get()};
        gx::set_texture_images(&hooks, impl_.get());
    }
}
void Renderer::set_anisotropy(unsigned level) { impl_->set_anisotropy(level); }
void Renderer::give_back_memory() {
    host::check(vkDeviceWaitIdle(impl_->gpu.device), "vkDeviceWaitIdle before memory is given back");
    rt::log("render: the system is short of memory: %zu spare images given back", impl_->give_back_spares());
}
void Renderer::set_lod_bias(float bias) { impl_->set_lod_bias(bias); }
void Renderer::set_true_color(bool on) { impl_->true_color = on; }
void Renderer::set_msaa(unsigned samples) {
    // Another number asked for: what had no room before may have it now (another program closed, a
    // smaller window). A refusal held until the game was started again.
    if (std::exchange(impl_->asked_samples, samples) != samples) impl_->samples_refused = UINT32_MAX;
    impl_->wanted_samples = impl_->supported_samples(samples);
}
void Renderer::set_fsr3(Fsr3 mode, bool frame_generation, float sharpness) {
    Impl& m = *impl_;
    const float div = fsr3_allowed(mode, m.scale) ? fsr3_ratio(mode) : 0.0f;
    if (div != m.fsr3_div) m.fsr3_reset = true, m.fg_picture = nullptr;
    m.fsr3_div = div;
    m.fsr3_fg_wanted = frame_generation;
    m.fsr3_sharpness = std::clamp(sharpness, 0.0f, 1.0f);
}
void Renderer::finished(std::unique_ptr<gx::Frame> frame) { impl_->finished(std::move(frame)); }
EfbTraffic Renderer::efb_traffic() const { return impl_->traffic; }
bool Renderer::early_cover() {
#if defined(__APPLE__)
    return false;
#else
    static const bool on = [] { const char* e = std::getenv("RP_EARLY_COVER"); return !e || std::strcmp(e, "0") != 0; }();
    return on;
#endif
}
unsigned Renderer::msaa() const { return impl_->wanted_samples; }
unsigned Renderer::scale() const { return impl_->scale; }
unsigned Renderer::max_msaa() const { return impl_->max_samples; }
bool Renderer::fsr3_holding() const { return impl_->fsr3_ready == 1 && !impl_->fsr3_released; }
void set_pipeline_seed(const uint8_t* data, size_t size) { g_game_seed = data, g_game_seed_size = data ? size : 0; }
VkPipelineCache Renderer::pipeline_cache() const { return impl_->pipeline_cache; }
void Renderer::save_now() {
    if (impl_->saves_off.load(std::memory_order_relaxed)) return;
    // The records the saver hasn't taken, and those the main thread hasn't handed it yet (the
    // pipelines first seen in the last 20 s: they were lost when the program ended, so a sport
    // started just before quitting compiled them all again at the next start).
    const std::lock_guard io(impl_->save_io);
    std::vector<uint8_t> keys;
    {
        std::lock_guard lock(impl_->spec_lock);
        keys.swap(impl_->keys_to_write);
        keys.insert(keys.end(), impl_->keys_new.begin(), impl_->keys_new.end());
        impl_->keys_new.clear();
        impl_->keys_waiting.store(false, std::memory_order_relaxed);
    }
    impl_->save_now(keys);
}
bool Renderer::kept_copied() const { return impl_->kept_local_vertices.size && impl_->kept_local_indices.size; }
Renderer::~Renderer() { impl_->destroy(); }
void Renderer::lose_device(LoseAt at) { impl_->lose_at = at; }
void Renderer::render(gx::Frame& frame) {
    const uint64_t t0 = gx::now_ns();
    impl_->render(frame);
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
void Renderer::render_held(std::unique_ptr<gx::Frame> frame) {
    const uint64_t t0 = gx::now_ns();
    impl_->render_held(std::move(frame));
    gx::RecorderStats& st = gx::recorder_stats();
    st.render_ns.fetch_add(gx::now_ns() - t0, std::memory_order_relaxed);
    st.rendered.fetch_add(1, std::memory_order_relaxed);
}
const host::Image* Renderer::render_between(float phase) { return impl_->render_between(phase); }
const gx::Frame* Renderer::held() const { return impl_->held.get(); }
void Renderer::discard_held() { impl_->discard_held(); }
void Renderer::collect_times() { impl_->collect_times(); }
const interp::Blender::Counts& Renderer::pairing() const { return impl_->blender.counts(); }
uint64_t Renderer::between_gpu_ns() const { return impl_->between_gpu_ns; }
uint64_t Renderer::between_timed() const { return impl_->between_gpu_timed; }
double Renderer::between_gpu_ms() const {
    return impl_->between_gpu_timed ? double(impl_->between_gpu_ns) / 1e6 / double(impl_->between_gpu_timed) : 0.0;
}
void Renderer::set_shown(const host::Image* image) { impl_->shown = image ? image->image : VK_NULL_HANDLE; }
const host::Image* Renderer::xfb(uint32_t address) const {
    const auto it = impl_->xfbs.find(address & 0x1FFFFFFFu);
    return it == impl_->xfbs.end() ? nullptr : &it->second;
}

}  // namespace rp
