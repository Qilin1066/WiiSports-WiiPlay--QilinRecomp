// Vulkan 1.3 device setup (vulkan.hpp).
#include "qilin/host/vulkan.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>

#if defined(QILIN_IOS)
#include "qilin/host/ios.hpp"
#endif
#include "qilin/host/paths.hpp"

#include "qilin/program_name.hpp"

namespace qilin::host {

#if defined(QILIN_IOS)
PFN_vkGetInstanceProcAddr moltenvk_loader();  // moltenvk.cpp
#endif

namespace {
std::atomic<void (*)(const char*)> g_fatal{nullptr};
constexpr VkMemoryPropertyFlags kCoherentHostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}  // namespace

void set_fatal_handler(void (*handler)(const char* message)) { g_fatal.store(handler, std::memory_order_release); }

void die(const char* format, ...) {
    char text[2048];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (const auto handler = g_fatal.load(std::memory_order_acquire)) handler(text);  // (doesn't return)
    std::fprintf(stderr, "%s: %s\n", g_program_name, text);
    std::fflush(nullptr);
#if defined(QILIN_IOS)
    ios::show_fatal(text);  // before the game's own fatal path is set (the self test's display): nobody sees an app's stderr
#endif
    std::_Exit(70);
}

const char* result_name(VkResult r) {
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
    case VK_ERROR_OUT_OF_POOL_MEMORY: return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    case VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT: return "VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT";
    default: return "an unknown result";
    }
}

void check(VkResult r, const char* what) {
    if (r == VK_SUCCESS) return;
    // What a player can do about the commonest: a driver that stopped is the driver's (or the
    // GPU's) failure, not something a restart of this program alone prevents next time.
    const char* hint = r == VK_ERROR_DEVICE_LOST
                           ? ": the graphics driver stopped or reset the GPU (a driver crash or timeout, the GPU removed, or "
                             "the PC woken from sleep with a driver that loses its devices). Start the game again; if it "
                             "happens again, update the graphics driver"
                       : r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY
                           ? ": out of memory (a lower render resolution in the settings, F1, needs less)"
                           : "";
    die("Vulkan: %s failed with %s (%d)%s", what, result_name(r), static_cast<int>(r), hint);
}

namespace {

bool has_extension(std::span<const VkExtensionProperties> extensions, const char* name) {
    for (const auto& e : extensions)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

std::vector<VkExtensionProperties> device_extensions(VkPhysicalDevice device) {
    std::vector<VkExtensionProperties> extensions;
    check(detail::enumerate(extensions, [&](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateDeviceExtensionProperties(device, nullptr, count, entries);
    }), "vkEnumerateDeviceExtensionProperties");
    return extensions;
}

// What the renderer requires beyond 1.3's mandatory features: each is in
// v3dv's set on a Pi 4. Missing one names it.
struct Requirement {
    const char* name;
    VkBool32 VkPhysicalDeviceVulkan13Features::* f13;
};
constexpr Requirement kRequired13[] = {
    {"dynamicRendering", &VkPhysicalDeviceVulkan13Features::dynamicRendering},
    {"synchronization2", &VkPhysicalDeviceVulkan13Features::synchronization2},
};

}  // namespace

namespace {
std::string g_preferred;
}  // namespace
void Gpu::prefer(const std::string& name) { g_preferred = name; }

Gpu Gpu::create(std::span<const char* const> instance_extensions, bool want_swapchain,
                VkSurfaceKHR (*make_surface)(VkInstance, void*), void* surface_arg, VkSurfaceKHR* surface_out) {
#if defined(QILIN_IOS)
    volkInitializeCustom(moltenvk_loader());  // linked in: nothing to look for
#else
    if (volkInitialize() != VK_SUCCESS)
        die("no Vulkan loader was found: install your GPU's Vulkan 1.3 driver (on macOS, MoltenVK)");
#endif
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3)
        die("the Vulkan loader is older than 1.3: update your GPU driver");

    Gpu g;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = app_title();  // (the running game's, for drivers' per-game profiles and capture tools: was "Wii Play" for all three)
    app.apiVersion = VK_API_VERSION_1_3;
    std::vector<const char*> ext(instance_extensions.begin(), instance_extensions.end());
    // What the instance offers: a missing extension is named, not a bare
    // VK_ERROR_EXTENSION_NOT_PRESENT.
    std::vector<VkExtensionProperties> offered;
    check(detail::enumerate(offered, [](uint32_t* count, VkExtensionProperties* entries) {
        return vkEnumerateInstanceExtensionProperties(nullptr, count, entries);
    }), "vkEnumerateInstanceExtensionProperties");
    const auto offers = [&](const char* name) { return has_extension(offered, name); };
#if defined(QILIN_IOS)
    for (const char* name : ext)
        if (!offers(name)) die("Vulkan: the instance has no %s, which the window needs", name);
#endif
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
#if defined(__APPLE__) || defined(QILIN_IOS)
    // Discover portability devices when the loader exposes this extension.
    if (offers(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        ext.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
#endif
    // What VK_EXT_swapchain_maintenance1 (Gpu::present_fences) needs of the instance, where it's offered.
    // QILIN_NO_PRESENT_FENCES=1 leaves it off (a driver that misbehaves with it).
    bool surface_maintenance = false;
    if (const char* off = std::getenv("QILIN_NO_PRESENT_FENCES"); want_swapchain && !(off && *off && *off != '0')) {
        surface_maintenance = offers(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) && offers(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        if (surface_maintenance)
            for (const char* name : {VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME})
                if (std::none_of(ext.begin(), ext.end(), [&](const char* e) { return std::strcmp(e, name) == 0; })) ext.push_back(name);
    }
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = static_cast<uint32_t>(ext.size());
    ici.ppEnabledExtensionNames = ext.data();
    check(vkCreateInstance(&ici, nullptr, &g.instance), "vkCreateInstance");
    volkLoadInstance(g.instance);

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (make_surface) {
        surface = make_surface(g.instance, surface_arg);
        if (surface_out) *surface_out = surface;
    }

    // The first device with Vulkan 1.3, the required features, and one queue
    // for graphics, compute and window presentation. Prefer a discrete GPU.
    std::vector<VkPhysicalDevice> devices;
    check(detail::enumerate(devices, [&](uint32_t* count, VkPhysicalDevice* entries) {
        return vkEnumeratePhysicalDevices(g.instance, count, entries);
    }), "vkEnumeratePhysicalDevices");
    std::vector<VkExtensionProperties> selected_extensions;
    std::string rejected;
    int best_score = -1;
    VkPhysicalDeviceFeatures have{};
    VkBool32 shader_demote = VK_FALSE;
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd, &p);
        auto reject = [&](const char* why) {
            rejected += std::string("\n  ") + p.deviceName + ": " + why;
        };
        if (p.apiVersion < VK_API_VERSION_1_3) {
            reject("Vulkan older than 1.3");
            continue;
        }
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
        vkGetPhysicalDeviceFeatures2(pd, &f2);
        const Requirement* missing = nullptr;
        for (const auto& r : kRequired13)
            if (!(f13.*r.f13)) missing = &r;
        if (missing) {
            reject((std::string("no ") + missing->name).c_str());
            continue;
        }
        auto candidate_extensions = want_swapchain ? device_extensions(pd) : std::vector<VkExtensionProperties>{};
        if (want_swapchain && !has_extension(candidate_extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            reject("no swapchain");
            continue;
        }
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qs.data());
        constexpr VkQueueFlags required_queue = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        int family = -1;
        for (uint32_t i = 0; i < qn && family < 0; ++i) {
            if ((qs[i].queueFlags & required_queue) != required_queue) continue;
            // A family the query fails for (a lost surface, a driver's error) can't be shown to.
            VkBool32 present = surface ? VK_FALSE : VK_TRUE;
            if (surface && vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present) != VK_SUCCESS) present = VK_FALSE;
            if (present) family = static_cast<int>(i);
        }
        if (family < 0) {
            reject(surface ? "no queue for graphics, compute and presentation" : "no queue for graphics and compute");
            continue;
        }
        g.usable.push_back(p.deviceName);
        const int score = !g_preferred.empty() && g_preferred == p.deviceName           ? 10
                          : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU   ? 3
                          : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                                                                                   : 1;
        if (score > best_score) {
            best_score = score;
            g.physical = pd;
            g.family = static_cast<uint32_t>(family);
            g.properties = p;
            have = f2.features;
            shader_demote = f13.shaderDemoteToHelperInvocation;
            selected_extensions.swap(candidate_extensions);
        }
    }
    if (!g.physical)
        die("no GPU here has what the renderer needs (Vulkan 1.3 with dynamic rendering and synchronization2)%s",
            rejected.empty() ? ": no Vulkan devices at all" : rejected.c_str());
    g.name = g.properties.deviceName;
    if (!want_swapchain) selected_extensions = device_extensions(g.physical);
    if (!g_preferred.empty() && g.name != g_preferred)
        std::fprintf(stderr, "the settings' graphics device \"%s\" isn't here: using %s\n", g_preferred.c_str(), g.name.c_str());
    vkGetPhysicalDeviceMemoryProperties(g.physical, &g.memory);
    for (uint32_t i = 0; i < g.memory.memoryTypeCount; ++i) {
        const auto flags = g.memory.memoryTypes[i].propertyFlags;
        if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) g.device_local_types_ |= 1u << i;
        if ((flags & kCoherentHostMemory) == kCoherentHostMemory) g.coherent_host_types_ |= 1u << i;
    }

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    for (const auto& r : kRequired13) f13.*r.f13 = VK_TRUE;
    // The shaders' discard is SPIR-V's demote to a helper invocation (glslang's for Vulkan 1.3): a
    // feature every 1.3 device has, but one to enable (VUID-VkShaderModuleCreateInfo-pCode-08740).
    f13.shaderDemoteToHelperInvocation = shader_demote;
    // Optional features: on where the selected device has them.
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    f2.features.logicOp = have.logicOp;
    f2.features.wideLines = have.wideLines;
    f2.features.largePoints = have.largePoints;
    f2.features.samplerAnisotropy = have.samplerAnisotropy;
    f2.features.shaderStorageImageReadWithoutFormat = have.shaderStorageImageReadWithoutFormat;
    f2.features.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
    f2.features.shaderStorageImageExtendedFormats = have.shaderStorageImageExtendedFormats;
    g.storage_without_format = have.shaderStorageImageReadWithoutFormat && have.shaderStorageImageWriteWithoutFormat;
    if (have.samplerAnisotropy) g.max_anisotropy = g.properties.limits.maxSamplerAnisotropy;
    g.logic_op = have.logicOp;
    {
        const char* off = std::getenv("QILIN_NO_DUAL_SOURCE");
        g.dual_source = have.dualSrcBlend && g.properties.limits.maxFragmentDualSrcAttachments >= 1 && !(off && *off && *off != '0');
        f2.features.dualSrcBlend = g.dual_source;
    }
    g.wide_lines = have.wideLines;
    g.large_points = have.largePoints;
    if (g.wide_lines) g.max_line_width = g.properties.limits.lineWidthRange[1];
    if (g.large_points) g.max_point_size = g.properties.limits.pointSizeRange[1];
    std::vector<const char*> dext;
    if (want_swapchain) dext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    // Optional: waiting for a frame to reach the screen (see Gpu::present_wait).
    // QILIN_NO_PRESENT_WAIT=1 leaves it off (a driver that misbehaves with it).
    // Optional: blend state set per draw (see Gpu::dynamic_blend).
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT feds3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT feds2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    {
        const char* off = std::getenv("QILIN_NO_DYNAMIC_BLEND");
        if (!(off && *off && *off != '0') && has_extension(selected_extensions, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME)) {
            const bool has2 = has_extension(selected_extensions, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
            feds3.pNext = has2 ? &feds2 : nullptr;
            VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &feds3};
            vkGetPhysicalDeviceFeatures2(g.physical, &q);
            if (feds3.extendedDynamicState3ColorBlendEnable && feds3.extendedDynamicState3ColorBlendEquation &&
                feds3.extendedDynamicState3ColorWriteMask) {
                g.dynamic_blend = true;
                g.dynamic_logic = g.logic_op && has2 && feds2.extendedDynamicState2LogicOp && feds3.extendedDynamicState3LogicOpEnable;
                // Enable only what's used.
                VkPhysicalDeviceExtendedDynamicState3FeaturesEXT on3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
                on3.extendedDynamicState3ColorBlendEnable = on3.extendedDynamicState3ColorBlendEquation =
                    on3.extendedDynamicState3ColorWriteMask = VK_TRUE;
                on3.extendedDynamicState3LogicOpEnable = g.dynamic_logic;
                feds3 = on3;
                dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
                if (g.dynamic_logic) {
                    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT on2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
                    on2.extendedDynamicState2LogicOp = VK_TRUE;
                    feds2 = on2;
                    feds2.pNext = f13.pNext;
                    feds3.pNext = &feds2;
                    dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
                } else {
                    feds3.pNext = f13.pNext;
                }
                f13.pNext = &feds3;
            }
        }
    }
    VkPhysicalDevicePresentIdFeaturesKHR fid{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR fwait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    {
        const char* off = std::getenv("QILIN_NO_PRESENT_WAIT");
        if (want_swapchain && !(off && *off && *off != '0') && has_extension(selected_extensions, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
            has_extension(selected_extensions, VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
            fid.pNext = &fwait;
            VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fid};
            vkGetPhysicalDeviceFeatures2(g.physical, &q);
            if (fid.presentId && fwait.presentWait) {
                g.present_wait = true;
                dext.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
                dext.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                fwait.pNext = f13.pNext;
                f13.pNext = &fid;  // into the device's feature chain
            }
        }
    }
    // Optional: a fence for each present (see Gpu::present_fences).
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT fsm1{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT};
    if (surface_maintenance && has_extension(selected_extensions, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)) {
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fsm1};
        vkGetPhysicalDeviceFeatures2(g.physical, &q);
        if (fsm1.swapchainMaintenance1) {
            g.present_fences = true;
            dext.push_back(VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
            fsm1.pNext = f13.pNext;
            f13.pNext = &fsm1;
        }
    }
#if defined(__APPLE__)
    if (has_extension(selected_extensions, "VK_KHR_portability_subset")) dext.push_back("VK_KHR_portability_subset");
#endif
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dext.size());
    dci.ppEnabledExtensionNames = dext.data();
    check(vkCreateDevice(g.physical, &dci, nullptr, &g.device), "vkCreateDevice");
    volkLoadDevice(g.device);
    vkGetDeviceQueue(g.device, g.family, 0, &g.queue);
    return g;
}

// ---- device memory for images, in blocks
// Every image had a vkAllocateMemory of its own. A scene's start makes 110 to 390 images (its
// textures, its EFB copies), and an allocation costs the driver about a millisecond here, all on
// the main thread: 0.1 to 0.4 s of a new scene's first frame went on them, and drivers allow as few
// as 4,096 allocations at once. Images the caller lets share (textures, EFB copies) up to kPooledMost
// now share blocks of kBlockSize, each at an aligned offset in one (first fit, freed ranges joined);
// larger ones, those the driver wants alone (dedicated) and the rest have their own.
// QILIN_NO_IMAGE_POOL=1: every image its own again.
namespace {
constexpr VkDeviceSize kBlockSize = VkDeviceSize(64) << 20, kPooledMost = VkDeviceSize(8) << 20;
struct ImageBlock {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t type = 0;
    VkDeviceSize used = 0;
    std::map<VkDeviceSize, VkDeviceSize> free;  // offset -> length, none adjacent
};
struct ImagePool {
    std::mutex lock;
    std::vector<std::unique_ptr<ImageBlock>> blocks;
};
// (Never destroyed: a renderer thread may give an image back as the process exits.)
std::mutex& g_pools_lock = *new std::mutex;
std::map<VkDevice, std::unique_ptr<ImagePool>>& g_pools = *new std::map<VkDevice, std::unique_ptr<ImagePool>>;

std::atomic<uint64_t> g_image_ns{0}, g_memory_ns{0}, g_view_ns{0}, g_image_bytes{0}, g_own_images{0}, g_blocks_made{0}, g_destroyed{0}, g_destroy_ns{0};
uint64_t steady_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool pool_wanted() {
    static const bool on = [] {
        const char* v = std::getenv("QILIN_NO_IMAGE_POOL");
        return !(v && *v && std::strcmp(v, "0") != 0);
    }();
    return on;
}

ImagePool& pool_for(VkDevice device) {
    const std::lock_guard l(g_pools_lock);
    auto& p = g_pools[device];
    if (!p) p = std::make_unique<ImagePool>();
    return *p;
}

// `size` bytes at a multiple of `align` (a power of two, as Vulkan's are) from the block's free ranges.
bool take(ImageBlock& b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize& at) {
    for (auto it = b.free.begin(); it != b.free.end(); ++it) {
        const VkDeviceSize from = it->first, end = it->first + it->second;
        const VkDeviceSize start = (from + align - 1) & ~(align - 1);
        if (start < from || start > end || end - start < size) continue;
        b.free.erase(it);
        if (start > from) b.free.emplace(from, start - from);
        if (start + size < end) b.free.emplace(start + size, end - start - size);
        b.used += size;
        at = start;
        return true;
    }
    return false;
}

void give_back(ImageBlock& b, VkDeviceSize at, VkDeviceSize size) {
    VkDeviceSize start = at, end = at + size;
    auto next = b.free.lower_bound(at);
    // A range given back twice (one image destroyed through two copies of it), or overlapping one
    // already free, would be handed to two images at once, each drawing over the other's pixels.
    // Kept out of the free list, and said once.
    if ((next != b.free.end() && next->first < end) || (next != b.free.begin() && std::prev(next)->first + std::prev(next)->second > start)) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true))
            std::fprintf(stderr, "%s: Vulkan: image memory at %llu (%llu bytes) given back while already free: kept out of use\n", g_program_name,
                         static_cast<unsigned long long>(at), static_cast<unsigned long long>(size));
        return;
    }
    if (next != b.free.begin()) {
        const auto prev = std::prev(next);
        if (prev->first + prev->second == start) {
            start = prev->first;
            b.free.erase(prev);
        }
    }
    if (next != b.free.end() && next->first == end) {
        end = next->first + next->second;
        b.free.erase(next);
    }
    b.free.emplace(start, end - start);
    b.used -= size;
}
}  // namespace

void Gpu::destroy() {
    if (device) {
        std::unique_ptr<ImagePool> pool;
        {
            const std::lock_guard l(g_pools_lock);
            if (const auto it = g_pools.find(device); it != g_pools.end()) {
                pool = std::move(it->second);
                g_pools.erase(it);
            }
        }
        if (pool)
            for (const auto& b : pool->blocks) vkFreeMemory(device, b->memory, nullptr);
    }
    if (device) vkDestroyDevice(device, nullptr);
    if (instance) vkDestroyInstance(instance, nullptr);
    device = VK_NULL_HANDLE;
    instance = VK_NULL_HANDLE;
}

uint32_t Gpu::memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
    const auto mask = want == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? device_local_types_
                      : want == kCoherentHostMemory ? coherent_host_types_ : 0;
    // Pick the same first memory type as the general property scan.
    if (const auto available = bits & mask) return std::countr_zero(available);
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) return i;
    die("Vulkan: no memory type with properties %#x", static_cast<unsigned>(want));
}

bool Gpu::pipeline_cache_fits(const void* data, size_t size) const {
    // VkPipelineCacheHeaderVersionOne: its length and version, then the device and driver that made it.
    struct {
        uint32_t length, version, vendor, device;
        uint8_t uuid[VK_UUID_SIZE];
    } h;
    static_assert(sizeof h == 32);
    if (!data || size < sizeof h) return false;
    std::memcpy(&h, data, sizeof h);
    return h.length >= sizeof h && h.length <= size && h.version == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           h.vendor == properties.vendorID && h.device == properties.deviceID &&
           std::memcmp(h.uuid, properties.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

Buffer Buffer::host_visible(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) {
    Buffer b;
    b.size = size;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = size;
    bci.usage = usage;
    check(vkCreateBuffer(gpu.device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(gpu.device, b.buffer, &req);
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = gpu.memory_type(req.memoryTypeBits, kCoherentHostMemory);
    check(vkAllocateMemory(gpu.device, &mai, nullptr, &b.memory), "vkAllocateMemory");
    check(vkBindBufferMemory(gpu.device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    check(vkMapMemory(gpu.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "vkMapMemory");
    return b;
}

void Buffer::destroy(const Gpu& gpu) {
    if (buffer) vkDestroyBuffer(gpu.device, buffer, nullptr);
    if (memory) vkFreeMemory(gpu.device, memory, nullptr);
    *this = {};
}

bool is_depth(VkFormat f) {
    return f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D16_UNORM ||
           f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

ImageCreateTimes image_create_times() {
    return {g_image_ns.load(std::memory_order_relaxed), g_memory_ns.load(std::memory_order_relaxed), g_view_ns.load(std::memory_order_relaxed),
            g_image_bytes.load(std::memory_order_relaxed), g_own_images.load(std::memory_order_relaxed), g_blocks_made.load(std::memory_order_relaxed),
            g_destroyed.load(std::memory_order_relaxed), g_destroy_ns.load(std::memory_order_relaxed)};
}

Image Image::create(const Gpu& gpu, uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, uint32_t levels,
                    VkSampleCountFlagBits samples, bool shared) {
    const uint64_t t0 = steady_ns();
    Image im;
    im.format = format;
    im.width = width;
    im.height = height;
    im.levels = levels;
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {width, height, 1};
    ici.mipLevels = levels;
    ici.arrayLayers = 1;
    ici.samples = samples;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(vkCreateImage(gpu.device, &ici, nullptr, &im.image), "vkCreateImage");
    VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 req2{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    req2.pNext = &dedicated;
    VkImageMemoryRequirementsInfo2 rqi{VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2};
    rqi.image = im.image;
    vkGetImageMemoryRequirements2(gpu.device, &rqi, &req2);
    const VkMemoryRequirements& req = req2.memoryRequirements;
    const uint64_t t1 = steady_ns();
    g_image_ns.fetch_add(t1 - t0, std::memory_order_relaxed);
    g_image_bytes.fetch_add(req.size, std::memory_order_relaxed);
    const uint32_t type = gpu.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    // (One the driver wants alone, or would rather have alone, gets memory of its own.)
    const bool alone = dedicated.requiresDedicatedAllocation || dedicated.prefersDedicatedAllocation;
    // Only the images the caller says may share a block do (`shared`): the renderer's textures and
    // EFB copies. Its EFBs, depth buffers and pictures keep memory of their own: with them in a block,
    // several programs drawing on one GPU at once lost draws into the EFB (the render test's pictures
    // between frames, 4 to 11 runs in 16 failing; none with those images alone).
    if (shared && !alone && samples == VK_SAMPLE_COUNT_1_BIT && pool_wanted() && req.size <= kPooledMost && req.alignment != 0 && std::has_single_bit(req.alignment)) {
        ImagePool& pool = pool_for(gpu.device);
        const std::lock_guard l(pool.lock);
        ImageBlock* in = nullptr;
        VkDeviceSize at = 0;
        for (const auto& b : pool.blocks)
            if (b->type == type && take(*b, req.size, req.alignment, at)) {
                in = b.get();
                break;
            }

        if (!in) {
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = kBlockSize;
            mai.memoryTypeIndex = type;
            auto b = std::make_unique<ImageBlock>();
            b->type = type;
            // (A device short of memory for a whole block: the image gets its own below.)
            if (vkAllocateMemory(gpu.device, &mai, nullptr, &b->memory) == VK_SUCCESS) {
                g_blocks_made.fetch_add(1, std::memory_order_relaxed);
                b->free.emplace(0, kBlockSize);
                if (take(*b, req.size, req.alignment, at)) in = b.get();
                pool.blocks.push_back(std::move(b));
            }
        }
        if (in) {
            im.memory = in->memory;
            im.pool_block = in;
            im.pool_offset = at;
            im.pool_size = req.size;
            check(vkBindImageMemory(gpu.device, im.image, im.memory, at), "vkBindImageMemory");
        }
    }
    if (!im.pool_block) {
        g_own_images.fetch_add(1, std::memory_order_relaxed);
        VkMemoryDedicatedAllocateInfo dai{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dai.image = im.image;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        if (alone) mai.pNext = &dai;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        check(vkAllocateMemory(gpu.device, &mai, nullptr, &im.memory), "vkAllocateMemory");
        check(vkBindImageMemory(gpu.device, im.image, im.memory, 0), "vkBindImageMemory");
    }
    const uint64_t t2 = steady_ns();
    g_memory_ns.fetch_add(t2 - t1, std::memory_order_relaxed);
    // An image only copied to and from (FSR 3's shrunk scene) has no view: Vulkan allows one only on
    // an image some view can be used for (VUID-VkImageViewCreateInfo-image-04441).
    constexpr VkImageUsageFlags kViewed = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT |
                                          VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    if (!(usage & kViewed)) return im;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = im.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {is_depth(format) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT) : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT), 0, levels, 0, 1};
    check(vkCreateImageView(gpu.device, &vci, nullptr, &im.view), "vkCreateImageView");
    g_view_ns.fetch_add(steady_ns() - t2, std::memory_order_relaxed);
    return im;
}

void Image::destroy(const Gpu& gpu) {
    const uint64_t t0 = image ? steady_ns() : 0;
    if (view) vkDestroyImageView(gpu.device, view, nullptr);
    if (image) vkDestroyImage(gpu.device, image, nullptr);
    if (pool_block) {
        // Its range given back; a block left empty is freed while another empty one is kept.
        ImagePool& pool = pool_for(gpu.device);
        const std::lock_guard l(pool.lock);
        auto* const block = static_cast<ImageBlock*>(pool_block);
        give_back(*block, pool_offset, pool_size);
        if (block->used == 0) {
            const bool another_empty = std::any_of(pool.blocks.begin(), pool.blocks.end(), [block](const auto& b) {
                return b.get() != block && b->used == 0 && b->type == block->type;
            });
            if (another_empty) {
                vkFreeMemory(gpu.device, block->memory, nullptr);
                std::erase_if(pool.blocks, [block](const auto& b) { return b.get() == block; });
            }
        }
    } else if (memory) {
        vkFreeMemory(gpu.device, memory, nullptr);
    }
    if (t0) {
        g_destroyed.fetch_add(1, std::memory_order_relaxed);
        g_destroy_ns.fetch_add(steady_ns() - t0, std::memory_order_relaxed);
    }
    *this = {};
}

void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

std::vector<uint8_t> read_image(const Gpu& gpu, const Image& image, VkImageLayout source_layout) {
    if (!image.image || image.width == 0 || image.height == 0) return {};
    Buffer out = Buffer::host_visible(gpu, VkDeviceSize{image.width} * image.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pci.queueFamilyIndex = gpu.family;
    VkCommandPool pool = VK_NULL_HANDLE;
    check(vkCreateCommandPool(gpu.device, &pci, nullptr, &pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(gpu.device, &cai, &cmd), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    transition(cmd, image.image, source_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {image.width, image.height, 1};
    vkCmdCopyImageToBuffer(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out.buffer, 1, &region);
    {
        // The copy made visible to the host's reads after the fence (a fence alone doesn't).
        VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo hd{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        hd.memoryBarrierCount = 1;
        hd.pMemoryBarriers = &host;
        vkCmdPipelineBarrier2(cmd, &hd);
    }
    if (source_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
        transition(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, source_layout);
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    check(vkCreateFence(gpu.device, &fci, nullptr, &fence), "vkCreateFence");
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    check(vkQueueSubmit2(gpu.queue, 1, &si, fence), "vkQueueSubmit2");
    check(vkWaitForFences(gpu.device, 1, &fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
    const auto* bytes = static_cast<const uint8_t*>(out.mapped);
    std::vector<uint8_t> pixels(bytes, bytes + out.size);
    vkDestroyFence(gpu.device, fence, nullptr);
    vkDestroyCommandPool(gpu.device, pool, nullptr);
    out.destroy(gpu);
    return pixels;
}

}  // namespace qilin::host
