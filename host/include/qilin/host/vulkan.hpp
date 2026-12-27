// Vulkan 1.3: the instance, the one device we draw with, and small helpers.
//
// The baseline (docs/roadmap-and-design-targets.md, "Vulkan baseline"): 1.3
// core, and of its optional features only what Mesa's v3dv driver gives a
// Raspberry Pi 4. Anything required is checked when the device is created, and
// a missing piece stops the program with its name: there are no fallbacks.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <volk.h>
#if defined(__APPLE__)
#include <vulkan/vulkan_beta.h>  // VK_KHR_portability_subset
#endif

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace qilin::host {

[[noreturn]] void die(const char* format, ...);
void check(VkResult r, const char* what);  // dies with the call's name and the error, by name
const char* result_name(VkResult r);       // "VK_ERROR_DEVICE_LOST", or "an unknown result"
// VK_ERROR_DEVICE_LOST (the driver stopped or reset the GPU) as check throws it on a thread that asked
// for that with throw_lost(true): its caller makes the device again (main.cpp) or ends its thread's
// work. On any other thread it ends the program, as every other error does. throw_lost gives back
// what the thread had asked for before. (Billy Hatcher QilinRecomp's.)
struct DeviceLost {
    const char* call;  // the call that said so (a literal)
};
bool throw_lost(bool on);
// Waits for `fence`, the GPU's work named by `what` ("the frame's drawing"): said at 5 seconds, and at 30 the
// program ends with what a player can do (a hung driver, or a Vulkan layer of another program's that holds the
// queue), instead of a window that never moves again.
// `software`: the device is a software renderer (Gpu::software), which may only be slow: said, never ended for it.
void wait_fence(VkDevice device, VkFence fence, const char* what, bool software = false);
// Where die's message goes instead of only stderr: the program's own fatal
// path (its log), which doesn't return. Unset, die writes to stderr and exits.
void set_fatal_handler(void (*handler)(const char* message));

namespace detail {
// A driver's list can grow between counting and filling it. Discard partial
// results and give persistently changing lists a bounded failure path.
template <typename T, typename Query>
VkResult enumerate(std::vector<T>& entries, Query query) {
    std::vector<T> pending;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        const auto counted = query(&count, nullptr);
        if (counted != VK_SUCCESS) return counted;
        pending.resize(count);
        if (count != 0) {
            const auto result = query(&count, pending.data());
            if (result == VK_INCOMPLETE) continue;
            if (result != VK_SUCCESS) return result;
            if (count > pending.size()) return VK_ERROR_INITIALIZATION_FAILED;
            pending.resize(count);
        }
        entries.swap(pending);
        return VK_SUCCESS;
    }
    return VK_INCOMPLETE;
}
}  // namespace detail

struct Gpu {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;  // graphics, compute, transfer and (with a surface) present
    uint32_t family = 0;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::string name;
    bool software = false;  // a software renderer (llvmpipe, SwiftShader): the processor draws everything
    // For the log: the driver's name and version with the Vulkan it gives, and the layers the loader offers
    // (another program's implicit ones, an overlay or a recorder, load into the game unasked).
    std::string driver;
    std::vector<std::string> layers;
    // Optional features, enabled where the device has them (the renderer
    // approximates without them, and says so once): GX's logic ops, its line
    // widths and its point sizes.
    bool logic_op = false, wide_lines = false, large_points = false;
    // Dual-source blending (dualSrcBlend, with at least one attachment): GX's constant destination
    // alpha under a blend that reads the source's alpha. QILIN_NO_DUAL_SOURCE=1: off.
    bool dual_source = false;
    float max_line_width = 1.0f, max_point_size = 1.0f;
    // VK_KHR_present_id + VK_KHR_present_wait: the display can wait until a
    // frame is on screen, to keep at most one queued behind it (latency).
    bool present_wait = false;
    // VK_EXT_swapchain_maintenance1: a fence for each present, signalled once the presentation
    // engine is done with what it waits on (the display destroys those only then).
    bool present_fences = false;
    // VK_EXT_extended_dynamic_state3's blend enable, equation and write mask:
    // one pipeline serves every blend state, set per draw instead of compiled
    // in (no pipeline to build when the game uses a new one). dynamic_logic:
    // the logic op too (with VK_EXT_extended_dynamic_state2's). QILIN_NO_DYNAMIC_BLEND=1: off.
    bool dynamic_blend = false, dynamic_logic = false;
    // Storage images read and written without a format in the shader, and the extended storage
    // formats (AMD FSR 3's passes: host/src/fsr3): both turned on where the device has them.
    bool storage_without_format = false;
    // Anisotropic texture filtering: the most the device allows, or 1 without it.
    float max_anisotropy = 1.0f;
    // Whether a sampler's LOD bias has an effect. Metal's samplers have none (VK_KHR_portability_subset's
    // samplerMipLodBias): the shader adds it there.
    bool sampler_lod_bias = true;
    // Every device here that could draw (the settings menu offers them).
    std::vector<std::string> usable;
    // Why the device asked for (prefer) isn't the one in use; empty: it is, or none was asked for.
    std::string not_preferred;

    // `instance_extensions`: what the window system needs (none when headless).
    // `surface`: if given, the queue must be able to present to it.
    static Gpu create(std::span<const char* const> instance_extensions, bool want_swapchain,
                      VkSurfaceKHR (*make_surface)(VkInstance, void*) = nullptr, void* surface_arg = nullptr,
                      VkSurfaceKHR* surface_out = nullptr);
    void destroy();
    // Whether a graphics card takes work just now: after a lost device its driver may be away for a while
    // (being updated, or started again). `software`: the processor counts too (it drew before). Asked
    // with an instance of its own, so not while a Gpu is in use. QILIN_TEST_NO_CARD=<n> (tests): the
    // first n answers are no.
    static bool offered(bool software);

    // The device to use when it's there (by its name; empty: the best one).
    // Set before create.
    static void prefer(const std::string& name);

    // Other programs' overlay and capture layers (Steam's, OBS's, RivaTuner's, ...): whether a layer's name
    // is one of theirs, and keeping them out of this program (before create; by the loader's filter and the
    // makers' own switches).
    static bool overlay_layer(const std::string& name);
    static void leave_out_overlays();
    static bool overlays_left_out();

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) const;
    // Whether saved pipeline cache data (vkGetPipelineCacheData's) is this device's and driver's, by its
    // header: Vulkan takes only such data, and some drivers fail badly on another's or a damaged one.
    bool pipeline_cache_fits(const void* data, size_t size) const;

private:
    VkResult open_device(const VkPhysicalDeviceFeatures& have, VkBool32 shader_demote, bool want_swapchain, bool surface_maintenance);
    uint32_t device_local_types_ = 0;
    uint32_t coherent_host_types_ = 0;
};

// Saving the pipeline cache and its keys: a save that fails is tried again later, but once
// kTries in a row have failed (a read-only or full folder) not again this session.
struct SaveFailures {
    static constexpr int kTries = 3;
    int in_a_row = 0;
    bool given_up() const { return in_a_row >= kTries; }
    // Counts a save; true for the failure that gives up (to be told once).
    bool record(bool saved) {
        if (given_up()) return false;
        in_a_row = saved ? 0 : in_a_row + 1;
        return given_up();
    }
};

// One submission, as vkQueueSubmit2. On Windows a submission is where a card another program has filled
// says so (out of memory): nothing of it has run then, and it may go through once the frames before are
// done, or in a moment. So those are waited for, `make_room` gives back what it can, and it is tried
// again for three seconds before the game ends. The caller must be the one thread submitting to gpu.queue.
void queue_submit(const Gpu& gpu, const VkSubmitInfo2& info, VkFence fence, const std::function<void()>& make_room = {});

// How long something has gone on failing, counting only while it is tried: a break of two seconds or
// more (the window minimised, the PC asleep) starts the time anew. One refused try, a minute away from
// the game and one more refused would else have ended the game as if it had been refused for a minute.
class FailingFor {
public:
    using Time = std::chrono::steady_clock::time_point;
    std::chrono::steady_clock::duration failed(Time now) {
        if (!since_ || now - last_ > std::chrono::seconds(2)) since_ = now;
        last_ = now;
        return now - *since_;
    }
    void worked() { since_.reset(); }

private:
    std::optional<Time> since_;
    Time last_{};
};

// A buffer with its own memory; an image with its own or a range of a shared block.
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
    static Buffer host_visible(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // The same in the GPU's own memory where the CPU can write there and there is room, else as host_visible: for
    // a small buffer written once, in order, and read by many shaders. (Slow to read back, and a graphics card
    // may have only 256 MB of such memory: nothing large.)
    // A rule that goes with it: images that are drawn into have memory of their own (Image::make, `drawn_into`).
    // After buffers were allocated in this kind of memory, NVIDIA's 581.80 loses what is drawn into an image
    // bound into an older block. (qilin_vktest checks it.)
    static Buffer host_visible_local(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // One the GPU copies into and the processor reads: in cached memory where there is some (the first
    // host-visible kind is usually write-combined, which the processor reads many times slower).
    static Buffer readback(const Gpu& gpu, VkDeviceSize size);
    // One in the GPU's own memory, not mapped; empty where there is no room for it (tests: refused as Image::try_create's are).
    static Buffer try_local(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage);
    // Mapped memory (`read`: for the processor to read); empty, instead of the program's end, where there is no
    // room for it just now.
    static Buffer try_mapped(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage, bool read);
    void destroy(const Gpu& gpu);
};
// Tests: the first `first` try_create and try_local calls from now on find no room (as QILIN_REFUSE_IMAGES).
void refuse_images_for_test(unsigned first);
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0, levels = 1;
    // Where its memory is part of a shared block (vulkan.cpp's image pool): the block, and the range in
    // it; `memory` is then the block's, not to be freed with the image.
    void* pool_block = nullptr;
    VkDeviceSize pool_offset = 0, pool_size = 0;
    // Depth formats get a depth view; others a colour view of every level. `samples`: a
    // multisampled image's, for drawing into (one level).
    // `shared`: its memory may be a range of a block shared with other images (a texture, an EFB
    // copy's); otherwise, and for an image the driver wants alone, memory of its own.
    static Image create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                        uint32_t levels = 1, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, bool shared = false);
    // The same, or an empty image (its `image` null, nothing left made) and `failed` set where the GPU has no
    // room for it, for a caller that can do without: create ends the program there.
    // QILIN_REFUSE_IMAGES=n refuses the first n of these, to try what a caller does then.
    static Image try_create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, VkResult& failed,
                            uint32_t levels = 1, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, bool shared = false);
    void destroy(const Gpu& gpu);

private:
    static Image make(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                      VkSampleCountFlagBits samples, bool shared, VkResult& failed, const char*& call);
};

// Image::create's time since the program began, in nanoseconds, by part: the driver making the image
// (and saying what memory it needs), its memory (room found in a shared block, or allocated, and
// bound), and its view. For the renderer's slow-frame line.
struct ImageCreateTimes {
    uint64_t image_ns = 0, memory_ns = 0, view_ns = 0;
    uint64_t bytes = 0;       // the memory the images needed
    uint64_t own = 0;         // images given memory of their own (not shared, too large, or wanted alone)
    uint64_t blocks = 0;      // shared blocks allocated
    uint64_t destroyed = 0, destroy_ns = 0;  // Image::destroy's count and time
};
ImageCreateTimes image_create_times();

// One layout transition with synchronization2, for everything the image needs
// (and an execution and memory dependency on all earlier work on the queue).
void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT);
bool is_depth(VkFormat format);
// A 4-byte-a-pixel colour image in TRANSFER_SRC_OPTIMAL layout, read back as
// its bytes, row by row with no padding (F9's capture). Waits for the GPU:
// the caller must be the one thread submitting to gpu.queue.
std::vector<uint8_t> read_image(const Gpu& gpu, const Image& image,
                                VkImageLayout source_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

}  // namespace qilin::host
