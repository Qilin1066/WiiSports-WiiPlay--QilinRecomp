// The host Vulkan layer, headless: a frame presented into a 64x36 target at a
// 2:1 aspect must land letterboxed, with black bars above and below.
// Exit 77 (skipped) where there's no Vulkan 1.3 device.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <system_error>
#include <cmath>
#include <memory>
#include <vector>

#include <SDL3/SDL.h>

#include "qilin/host/display.hpp"
#include "qilin/host/vulkan.hpp"

namespace {
bool vulkan_13_device() {
    if (volkInitialize() != VK_SUCCESS || volkGetInstanceVersion() < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
    volkLoadInstance(inst);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst, &n, devs.data());
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}

// A gamecontrollerdb.txt in the folder use_controller_db is given: SDL reads its lines as it starts
// (a controller it had no layout for then has this one); without one, nothing is read.
int controller_db_test() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = fs::temp_directory_path(ec) / "qilin-vktest-controller-db";
    dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const std::u8string u8 = (dir / "").u8string();  // (ending in its separator, as SDL_GetBasePath's)
    const std::string folder(u8.begin(), u8.end());
    int failures = 0;
    if (qilin::host::use_controller_db(folder.c_str())) std::puts("vktest: a folder without gamecontrollerdb.txt was taken"), ++failures;
    const char* const guid = "03000000ff0000007e51000000000000";
    std::ofstream(dir / "gamecontrollerdb.txt") << "# a test\n" << guid << ",Qilin Test Pad,a:b0,b:b1,x:b2,y:b3,platform:" << SDL_GetPlatform() << ",\n";
    if (!qilin::host::use_controller_db(folder.c_str())) std::puts("vktest: the folder's gamecontrollerdb.txt wasn't taken"), ++failures;
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        std::printf("vktest: SDL can't start its gamepads: %s\n", SDL_GetError());
        ++failures;
    } else {
        char* mapping = SDL_GetGamepadMappingForGUID(SDL_StringToGUID(guid));
        if (!mapping || !std::strstr(mapping, "Qilin Test Pad")) std::printf("vktest: the file's layout isn't SDL's: %s\n", mapping ? mapping : "none"), ++failures;
        SDL_free(mapping);
        SDL_Quit();
    }
    SDL_ResetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE);
    fs::remove_all(dir, ec);
    return failures;
}

// The mouse leaving the window points off the picture, past the edge it left by, wherever the
// picture is (filling the window, or pillarboxed in it), as mouse_moved maps it.
int mouse_off_window_test() {
    struct Case {
        float x, y, w, h, pic_x, pic_y, pic_w, pic_h;
        int edge;  // 0 left, 1 right, 2 top, 3 bottom
    };
    const Case cases[] = {
        {3, 300, 1280, 720, 0, 0, 1280, 720, 0},       {1279, 300, 1280, 720, 0, 0, 1280, 720, 1},
        {640, 1, 1280, 720, 0, 0, 1280, 720, 2},       {640, 718, 1280, 720, 0, 0, 1280, 720, 3},
        {1270, 360, 1280, 720, 160, 0, 960, 720, 1},   {5, 100, 1280, 720, 160, 0, 960, 720, 0},
        {-400, 300, 1280, 720, 0, 0, 1280, 720, 0},  // (dragged out: kept where it went)
    };
    int failures = 0;
    for (const Case& c : cases) {
        float x = c.x, y = c.y;
        qilin::host::mouse_off_window(x, y, c.w, c.h, c.pic_w, c.pic_h);
        const float px = (x - c.pic_x) / c.pic_w * 2 - 1, py = 1 - (y - c.pic_y) / c.pic_h * 2;  // (mouse_moved's)
        const float before_x = (c.x - c.pic_x) / c.pic_w * 2 - 1, before_y = 1 - (c.y - c.pic_y) / c.pic_h * 2;
        const bool ok = c.edge == 0   ? px < -1.4f && py == before_y && px <= before_x
                        : c.edge == 1 ? px > 1.4f && py == before_y
                        : c.edge == 2 ? py > 1.4f && px == before_x
                                      : py < -1.4f && px == before_x;
        if (!ok) std::printf("vktest: the mouse leaving from (%g,%g) points at (%g,%g)\n", double(c.x), double(c.y), double(px), double(py)), ++failures;
    }
    return failures;
}

// A leave seen as the window lost its focus (a click on another window) is reported at the first
// poll with the focus back, once; polls without the focus report nothing.
int mouse_report_test() {
    using qilin::host::mouse_report;
    bool kept = false;
    int failures = 0;
    const auto check = [&](bool got, bool want, const char* what) {
        if (got != want) std::printf("vktest: mouse_report %s: %d\n", what, int(got)), ++failures;
    };
    check(mouse_report(true, true, kept), true, "focused, moved");
    check(mouse_report(true, false, kept), false, "focused, still");
    check(mouse_report(false, true, kept), false, "unfocused, left");
    check(mouse_report(false, false, kept), false, "unfocused, still");
    check(mouse_report(true, false, kept), true, "focus back after a leave");
    check(mouse_report(true, false, kept), false, "the poll after that");
    return failures;
}

// Two identical controllers without serials (one family), at two USB ports: unplugged and plugged in
// again in the other order, each takes its own number back. An unknown or missing path does not
// take a known device's number. Another family at the same path still has its own numbers.
int controller_key_test() {
    using qilin::host::controller_key;
    std::map<std::string, std::string> last;
    std::vector<std::string> open;
    const auto plug = [&](const std::string& family, const char* path) {
        std::string key = controller_key(family, path, open, last);
        if (path && *path) last[key] = path;
        open.push_back(key);
        return key;
    };
    int failures = 0;
    const auto expect = [&](const std::string& got, const char* want, const char* what) {
        if (got != want) std::printf("vktest: controller keys: %s is %s, not %s\n", what, got.c_str(), want), ++failures;
    };
    {
        const std::map<std::string, std::string> known{{"model:n:previous:2", "HID#A"}};
        expect(controller_key("model:n:new", "HID#A", {}, known), "model:n:previous:2", "a renamed controller");
        expect(controller_key("model:s:serial", "HID#A", {}, known), "model:n:previous:2", "a serial that appeared");
        expect(controller_key("model:n:previous", "HID#B", {}, known), "model:n:previous:2", "the only one remembered, on a new port");
        expect(controller_key("model:n:previous", nullptr, {}, known), "model:n:previous:2", "the only one remembered, without a path");
        expect(controller_key("model:n:previous", "HID#B", {"model:n:previous:2"}, known), "model:n:previous:0",
               "a twin of the only one remembered, while it is connected");
#if defined(_WIN32)
        expect(controller_key("model:n:previous", "hid#a", {}, known), "model:n:previous:2", "different case in a Windows HID path");
#endif
    }
    expect(plug("pad", "usb1"), "pad:0", "the first");
    expect(plug("pad", "usb2"), "pad:1", "the second");
    open.clear();
    expect(plug("pad", "usb2"), "pad:1", "the second, back first");
    expect(plug("pad", "usb1"), "pad:0", "the first, back second");
    open.clear();
    expect(plug("pad", nullptr), "pad:2", "one without a path");
    expect(plug("pad", "usb3"), "pad:3", "one with an unfamiliar path");
    expect(plug("pad", "usb1"), "pad:0", "the first, with its number still available");
    expect(plug("other", "usb2"), "other:0", "another kind at the second's port");
    expect(plug("pa", "usb2"), "pa:0", "a kind whose name begins the other's");
    return failures;
}

// Every controller together: a real Wii Remote lying idle doesn't take the pointer and motion from a
// controller (or the mouse) in use; one in use does, the others' buttons counting too; alone, it always does.
int merge_test() {
    using qilin::host::MergingPad;
    constexpr uint64_t s = 1'000'000'000;
    int failures = 0;
    const auto expect = [&](const std::vector<MergingPad>& pads, uint64_t others, uint64_t now, int remote, bool leads, int motion,
                            const char* what) {
        const qilin::host::MergedControllers m = qilin::host::merge_controllers(pads, others, now);
        if (m.remote != remote || m.leads != leads || m.motion != motion)
            std::printf("vktest: merged controllers, %s: remote %d (%s), motion %d\n", what, m.remote, m.leads ? "played" : "idle", m.motion), ++failures;
    };
    expect({{true, 0, true}, {false, 3 * s, true}}, 0, 3 * s, 0, false, 1, "an idle remote and a pad in use");
    expect({{true, 1 * s, true}, {false, 10 * s, false}}, 0, 10 * s, 0, false, -1, "a remote idle 9 s and a pad in use");
    expect({{true, 10 * s, true}, {false, 2 * s, true}}, 0, 10 * s, 0, true, 0, "a remote in use and an idle pad");
    expect({{true, 9 * s, true}, {false, 10 * s, true}}, 0, 10 * s, 0, true, 0, "both in use");
    expect({{true, 0, true}, {false, 0, true}}, 0, 10 * s, 0, true, 0, "neither used yet");
    expect({{true, 0, true}}, 0, 10 * s, 0, true, 0, "a remote alone");
    expect({{true, 1 * s, true}}, 8 * s, 8 * s, 0, false, -1, "an idle remote and the mouse in use");
    expect({{false, 0, false}, {false, 0, true}}, 0, s, -1, false, 1, "no remote");
    expect({{true, 2 * s, true}, {true, 4 * s, true}}, 0, 10 * s, 1, true, 1, "two remotes: the one used last");
    // Times stamped within a poll, after the time it's merged at: the remote moved, then the mouse.
    expect({{true, 10 * s + 2000, true}, {false, 0, true}}, 10 * s + 3000, 10 * s, 0, true, 0, "the remote and the mouse in one poll");
    // Both used every poll: the remote plays every poll, whichever was stamped last.
    for (uint64_t t = 10 * s; t < 10 * s + 50'000'000; t += 16'000'000) {
        expect({{true, t, true}, {false, t, true}}, t, t, 0, true, 0, "both used each poll");
        expect({{true, t - 1000, true}, {false, t, true}}, t, t, 0, true, 0, "both used each poll, the pad stamped later");
    }
    expect({{true, s, true}, {false, 2 * s, true}, {false, 10 * s, true}}, 0, 10 * s, 0, false, 2,
           "the last-used motion pad takes over from an idle remote");
    expect({{false, 2 * s, true}, {false, 10 * s, false}, {false, 6 * s, true}}, 0, 10 * s, -1, false, 2,
           "the last-used pad with motion wins over newer input without sensors");

    qilin::host::WiiRemoteState::Dot aimed{};
    using qilin::host::remote_pointing;
    const bool acquired = remote_pointing(aimed, {500, 300, 1});
    const bool jitter = remote_pointing(aimed, {501, 298, 1});
    const bool moved = remote_pointing(aimed, {533, 300, 1});
    const bool disappeared = remote_pointing(aimed, {});
    const bool reacquired = remote_pointing(aimed, {533, 300, 1});
    if (!acquired || jitter || !moved || disappeared || !reacquired) {
        std::printf("vktest: remote pointing must detect acquisition, movement and reacquisition\n");
        ++failures;
    }

    // A remote at rest, with its sensors' noise, isn't in use; tipped or turned, it is.
    qilin::host::RemoteRest rest;
    const auto moving = [&](float ax, float ay, float az, float turn) {
        qilin::host::MotionReading r;
        r.accel[0] = ax, r.accel[1] = ay, r.accel[2] = az, r.gyro[1] = turn;
        return qilin::host::remote_moving(rest, r);
    };
    const bool noise = moving(0, 9.8f, 0, 0.02f) || moving(0.3f, 9.6f, 0.2f, -0.03f) || moving(-0.3f, 10.0f, -0.2f, 0.01f);
    const bool tipped = moving(0, 9.8f, 0, 0) || moving(1.5f, 9.6f, 0, 0) || moving(3.0f, 9.3f, 0, 0);  // (slowly: a quarter of gravity all told)
    const bool turned = moving(3.0f, 9.3f, 0, 1.0f), still = moving(3.0f, 9.3f, 0.1f, 0.01f);
    if (noise || !tipped || !turned || still) std::printf("vktest: a remote at rest %s, tipped %s, turned %s, still again %s\n", noise ? "moves" : "doesn't move",
                                                          tipped ? "moves" : "doesn't move", turned ? "moves" : "doesn't move", still ? "moves" : "doesn't move"), ++failures;
    return failures;
}

// The window's pixel format: 8-bit UNORM where offered, a 10-bit UNORM one on a display offering only
// that and _SRGB formats (never an _SRGB one: the picture would be encoded twice, pale), the first otherwise.
int surface_format_test() {
    using F = VkSurfaceFormatKHR;
    constexpr VkColorSpaceKHR srgb = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, hdr = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    int failures = 0;
    const auto expect = [&](const std::vector<F>& offered, VkFormat want, const char* what) {
        const F got = qilin::host::choose_surface_format(offered);
        if (got.format != want || (want != VK_FORMAT_UNDEFINED && got.colorSpace != srgb))
            std::printf("vktest: the window's format, %s: %d (colour space %d)\n", what, int(got.format), int(got.colorSpace)), ++failures;
    };
    expect({{VK_FORMAT_B8G8R8A8_SRGB, srgb}, {VK_FORMAT_B8G8R8A8_UNORM, srgb}, {VK_FORMAT_A2B10G10R10_UNORM_PACK32, srgb}},
           VK_FORMAT_B8G8R8A8_UNORM, "8-bit among others");
    expect({{VK_FORMAT_B8G8R8A8_SRGB, srgb}, {VK_FORMAT_A2B10G10R10_UNORM_PACK32, srgb}}, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
           "10-bit and sRGB-encoded only");
    expect({{VK_FORMAT_A2B10G10R10_UNORM_PACK32, hdr}, {VK_FORMAT_R16G16B16A16_SFLOAT, srgb}}, VK_FORMAT_R16G16B16A16_SFLOAT,
           "HDR10's colour space and a float format");
    expect({{VK_FORMAT_B8G8R8A8_UNORM, hdr}, {VK_FORMAT_B8G8R8A8_UNORM, srgb}}, VK_FORMAT_B8G8R8A8_UNORM, "8-bit in two colour spaces");
    expect({{VK_FORMAT_B8G8R8A8_SRGB, srgb}, {VK_FORMAT_R16G16B16A16_SFLOAT, srgb}}, VK_FORMAT_R16G16B16A16_SFLOAT, "sRGB-encoded or float");
    expect({}, VK_FORMAT_UNDEFINED, "none");
    // A lone UNDEFINED: the surface takes any format. A8B8G8R8 is 8 bits a channel, as good as B8G8R8A8.
    expect({{VK_FORMAT_UNDEFINED, srgb}}, VK_FORMAT_B8G8R8A8_UNORM, "any format");
    expect({{VK_FORMAT_A2B10G10R10_UNORM_PACK32, srgb}, {VK_FORMAT_A8B8G8R8_UNORM_PACK32, srgb}}, VK_FORMAT_A8B8G8R8_UNORM_PACK32,
           "8-bit packed among 10-bit");
    return failures;
}
}  // namespace

// Saving the pipelines into a folder that can't take them: told once, at the third failure in a row,
// then never tried again; a save that works in between starts the count again.
int save_failures_test() {
    qilin::host::SaveFailures s;
    int failures = 0;
    const bool told[] = {s.record(false), s.record(true), s.record(false), s.record(false), s.record(false), s.record(false), s.record(true)};
    const bool want[] = {false, false, false, false, true, false, false};
    for (size_t i = 0; i < std::size(told); ++i)
        if (told[i] != want[i]) std::printf("vktest: save %zu: told %d\n", i, int(told[i])), ++failures;
    if (!s.given_up()) std::puts("vktest: saving goes on after three failures in a row"), ++failures;
    return failures;
}

// An image that is drawn into, made just after buffers in the memory the CPU writes the GPU's through,
// keeps what is drawn into it, whether or not images may share memory (ImageMemory: a driver that lost it).
static int drawn_into_images_test() {
    using namespace qilin::host;
    Gpu gpu = Gpu::create({}, false);
    constexpr uint32_t kSide = 64, kRounds = 6;
    constexpr VkDeviceSize kBytes = VkDeviceSize(kSide) * kSide * 4;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = gpu.family;
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<Image> images;
    std::vector<std::pair<VkBuffer, VkDeviceMemory>> buffers;
    Buffer back = Buffer::host_visible(gpu, kBytes * kRounds, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    int failures = vkCreateCommandPool(gpu.device, &pci, nullptr, &pool) != VK_SUCCESS;
    for (uint32_t round = 0; round < kRounds && !failures; ++round) {
        constexpr VkMemoryPropertyFlags kBoth = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        for (const VkDeviceSize size : {VkDeviceSize(3) << 20, VkDeviceSize(1) << 20, VkDeviceSize(256) << 10}) {
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.size = size, bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
            VkBuffer buffer = VK_NULL_HANDLE;
            if (vkCreateBuffer(gpu.device, &bci, nullptr, &buffer) != VK_SUCCESS) continue;
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(gpu.device, buffer, &req);
            VkDeviceMemory memory = VK_NULL_HANDLE;
            for (uint32_t i = 0; i < gpu.memory.memoryTypeCount && !memory; ++i) {
                if (!(req.memoryTypeBits & (1u << i)) || (gpu.memory.memoryTypes[i].propertyFlags & kBoth) != kBoth) continue;
                VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                mai.allocationSize = req.size, mai.memoryTypeIndex = i;
                if (vkAllocateMemory(gpu.device, &mai, nullptr, &memory) != VK_SUCCESS) memory = VK_NULL_HANDLE;
            }
            if (memory) (void)vkBindBufferMemory(gpu.device, buffer, memory, 0);
            buffers.emplace_back(buffer, memory);
        }
        constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        images.push_back(Image::create(gpu, kSide, kSide, VK_FORMAT_R8G8B8A8_UNORM, kUsage, 1, VK_SAMPLE_COUNT_1_BIT, true));
        const Image& im = images.back();
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (vkAllocateCommandBuffers(gpu.device, &cai, &cmd) != VK_SUCCESS || vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS) {
            ++failures;
            break;
        }
        transition(cmd, im.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo red{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        red.imageView = im.view, red.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        red.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, red.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        red.clearValue.color.float32[0] = red.clearValue.color.float32[3] = 1.0f;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea.extent = {kSide, kSide}, ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &red;
        vkCmdBeginRendering(cmd, &ri);
        vkCmdEndRendering(cmd);
        transition(cmd, im.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.bufferOffset = kBytes * round;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {kSide, kSide, 1};
        vkCmdCopyImageToBuffer(cmd, im.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, back.buffer, 1, &copy);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT, mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1, dep.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1, si.pCommandBuffers = &cmd;
        if (vkEndCommandBuffer(cmd) != VK_SUCCESS || vkQueueSubmit(gpu.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS || vkQueueWaitIdle(gpu.queue) != VK_SUCCESS) {
            ++failures;
            break;
        }
        const auto* px = static_cast<const uint8_t*>(back.mapped) + size_t(kBytes) * round;
        if (px[0] != 255 || px[1] != 0 || px[2] != 0 || px[3] != 255) {
            std::printf("vktest: image %u lost what was drawn into it: %u,%u,%u,%u\n", round, px[0], px[1], px[2], px[3]);
            ++failures;
        }
    }
    vkDeviceWaitIdle(gpu.device);
    for (Image& im : images) im.destroy(gpu);
    for (const auto& [buffer, memory] : buffers) {
        vkDestroyBuffer(gpu.device, buffer, nullptr);
        vkFreeMemory(gpu.device, memory, nullptr);
    }
    back.destroy(gpu);
    vkDestroyCommandPool(gpu.device, pool, nullptr);
    gpu.destroy();
    return failures;
}

// After a lost device: the display lets go of it and waits for a card (wait_for_card), here one that
// isn't there at the first look; a wait can be ended, and the next display draws.
static int card_wait_test() {
    using qilin::host::Display;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) std::printf("vktest: the wait for a card: %s\n", what), ++failures;
    };
#if defined(_WIN32)
    _putenv_s("QILIN_TEST_NO_CARD", "1");
#else
    setenv("QILIN_TEST_NO_CARD", "1", 1);
#endif
    Display::Options o;
    o.headless = true;
    o.width = 64, o.height = 36;
    unsigned steps = 0, missing = 0;
    {
        Display lost(o);
        const auto end = lost.wait_for_card([&](unsigned none_yet) {
            ++steps, missing = std::max(missing, none_yet);
            return true;
        });
        check(end == Display::CardWait::Back && missing == 1 && steps > 10, "it goes on once there is one, having asked again");
    }
    Display next(o);
    check(next.gpu().device != VK_NULL_HANDLE, "the next display has a device");
    check(next.wait_for_card([](unsigned) { return false; }) == Display::CardWait::Closed, "it ends when it is told to");
    return failures;
}

int main() {
    if (const int failures = controller_db_test() + save_failures_test() + mouse_off_window_test() + mouse_report_test() + controller_key_test() + merge_test() + surface_format_test()) return failures;
    if (!vulkan_13_device()) {
        std::puts("vktest: no Vulkan 1.3 device here: skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    if (const int failures = drawn_into_images_test()) return failures;
    if (const int failures = card_wait_test()) return failures;
    qilin::host::Display::Options o;
    o.headless = true;
    o.width = 64;
    o.height = 36;
    qilin::host::Display d(o);
    std::vector<uint8_t> frame(8 * 4 * 4);
    for (size_t i = 0; i < frame.size(); i += 4) frame[i] = 255, frame[i + 1] = 0, frame[i + 2] = 0, frame[i + 3] = 255;  // red
    d.present(8, 4, frame.data(), 2.0f, 4);  // 64x32 inside 64x36: bars of 2 rows
    const std::vector<uint8_t> px = d.read_back();
    auto at = [&](int x, int y) { return &px[static_cast<size_t>(y * 64 + x) * 4]; };
    int failures = 0;
    auto expect = [&](int x, int y, uint8_t r, const char* what) {
        if (at(x, y)[0] != r || at(x, y)[1] != 0 || at(x, y)[2] != 0) {
            std::printf("vktest: %s at (%d,%d) is %u,%u,%u\n", what, x, y, at(x, y)[0], at(x, y)[1], at(x, y)[2]);
            ++failures;
        }
    };
    expect(32, 0, 0, "the top bar");
    expect(32, 35, 0, "the bottom bar");
    expect(32, 18, 255, "the frame");
    expect(0, 2, 255, "the frame's corner");

    // Fill the window: no bars.
    qilin::host::Picture pic;
    pic.scaling = qilin::host::Scaling::stretch;
    d.set_picture(pic);
    d.present(8, 4, frame.data(), 2.0f, 4);
    {
        const std::vector<uint8_t> s = d.read_back();
        if (s[0] != 255 || s[(35 * 64 + 32) * 4] != 255) {
            std::puts("vktest: stretched, the picture doesn't reach the corners");
            ++failures;
        }
    }
    // Whole multiples: a 4-line, 2:1 picture is 8x4; 64x36 holds it 8 times (64x32), so it's
    // 64x32 again; with 6 lines (12x6), 5 times: 60x30, from (2,3).
    pic.scaling = qilin::host::Scaling::integer;
    d.set_picture(pic);
    d.present(8, 4, frame.data(), 2.0f, 6);
    {
        const std::vector<uint8_t> s = d.read_back();
        auto red = [&](int x, int y) { return s[static_cast<size_t>(y * 64 + x) * 4] == 255; };
        if (red(1, 18) || !red(2, 18) || !red(61, 18) || red(62, 18) || red(32, 2) || !red(32, 3) || !red(32, 32) || red(32, 33)) {
            std::puts("vktest: whole multiples: the picture isn't at 60x30 from (2,3)");
            ++failures;
        }
    }
    // A CRT: mid grey on 4 raster lines into 36 rows (9 a line, enough for the
    // gaps to show): a line's centre is bright, the gap between two dark.
    // (Bright lines spread to nearly fill their gaps, as a tube's do.)
    pic.scaling = qilin::host::Scaling::stretch;
    pic.look = qilin::host::Look::crt;
    pic.scanlines = 1.0f;
    pic.mask = 0.0f;
    d.set_picture(pic);
    std::vector<uint8_t> grey(8 * 4 * 4, 128);
    d.present(8, 4, grey.data(), 2.0f, 4);
    {
        const std::vector<uint8_t> s = d.read_back();
        auto g = [&](int y) { return int(s[static_cast<size_t>(y * 64 + 32) * 4 + 1]); };
        // 36 rows, 9 a line: centres at 4.5, 13.5 ...; the gap at 9.
        // crt.frag's beams worked out by hand for grey 128: 148 at a centre, 103 in the gap.
        if (std::abs(g(4) - 148) > 3 || std::abs(g(13) - 148) > 3 || std::abs(g(9) - 103) > 3) {
            std::printf("vktest: CRT: line centre %d, gap %d, next centre %d\n", g(4), g(9), g(13));
            ++failures;
        }
    }
    // SMAA (from Billy Hatcher's test): a staircase edge (white where x > y) shown pixel for pixel.
    // Without it every pixel is black or white; with it the steps are blended and the flat areas are untouched.
    pic = qilin::host::Picture{};
    pic.scaling = qilin::host::Scaling::stretch;
    pic.smooth = false;
    std::vector<uint8_t> stairs(64 * 36 * 4, 255);
    for (int y = 0; y < 36; ++y)
        for (int x = 0; x < 64; ++x)
            if (x <= y)
                for (int c = 0; c < 3; ++c) stairs[static_cast<size_t>(y * 64 + x) * 4 + static_cast<size_t>(c)] = 0;
    const auto shades = [&](bool smaa, bool& flat_kept) {
        pic.smaa = smaa;
        d.set_picture(pic);
        d.present(64, 36, stairs.data(), 64.0f / 36.0f, 36);
        const std::vector<uint8_t> s = d.read_back();
        int between = 0;
        for (size_t i = 0; i < s.size(); i += 4) between += s[i] > 8 && s[i] < 247;
        flat_kept = s[(30 * 64 + 2) * 4] == 0 && s[(2 * 64 + 60) * 4] == 255;  // far below and far above the edge
        return between;
    };
    {
        bool flat_plain = false, flat_smaa = false;
        const int plain = shades(false, flat_plain), smoothed = shades(true, flat_smaa);
        if (plain != 0 || smoothed < 20 || !flat_plain || !flat_smaa) {
            std::printf("vktest: SMAA: %d blended pixels without it, %d with it (the flat areas %s)\n", plain, smoothed,
                        flat_plain && flat_smaa ? "kept" : "changed");
            ++failures;
        }
        // And once more without: the pass is really off again.
        if (shades(false, flat_plain) != 0) {
            std::puts("vktest: SMAA stays on after it's switched off");
            ++failures;
        }
    }
    // FSR 1: a 16x9 picture, black on the left half and white on the right, shown four times its
    // size. Flat areas stay as they are, and the edge is sharper than bilinear filtering leaves it.
    if (d.fsr_available()) {
        std::vector<uint8_t> halves(16 * 9 * 4, 255);
        for (int y = 0; y < 9; ++y)
            for (int x = 0; x < 8; ++x)
                for (int c = 0; c < 3; ++c) halves[static_cast<size_t>(y * 16 + x) * 4 + static_cast<size_t>(c)] = 0;
        const auto row = [&](bool fsr) {
            pic = qilin::host::Picture{};
            pic.scaling = qilin::host::Scaling::stretch;
            pic.fsr = fsr;
            pic.sharpness = 0.8f;
            d.set_picture(pic);
            d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
            const std::vector<uint8_t> s = d.read_back();
            std::vector<int> out(64);
            for (int x = 0; x < 64; ++x) out[static_cast<size_t>(x)] = s[static_cast<size_t>(18 * 64 + x) * 4];
            return out;
        };
        const std::vector<int> soft = row(false), sharp = row(true);
        // Bilinear: 32 and 223 a pixel and a half either side of the edge (x = 30, 33).
        const bool soft_ok = std::abs(soft[30] - 32) <= 3 && std::abs(soft[33] - 223) <= 3;
        const bool flat = sharp[4] == 0 && sharp[20] == 0 && sharp[44] == 255 && sharp[60] == 255;
        const bool sharper = sharp[30] + (255 - sharp[33]) < soft[30] + (255 - soft[33]) - 20;
        if (!soft_ok || !flat || !sharper) {
            std::printf("vktest: FSR: across the edge bilinear gives %d %d %d %d, FSR %d %d %d %d; flat areas %d %d %d %d\n", soft[30], soft[31],
                        soft[32], soft[33], sharp[30], sharp[31], sharp[32], sharp[33], sharp[4], sharp[20], sharp[44], sharp[60]);
            ++failures;
        }
        // At whole multiples FSR stands aside (the pixels are the point): exactly the plain picture.
        pic.scaling = qilin::host::Scaling::integer, pic.smooth = false, pic.fsr = false;
        d.set_picture(pic);
        d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
        const std::vector<uint8_t> whole = d.read_back();
        pic.fsr = true;
        d.set_picture(pic);
        d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
        if (d.read_back() != whole) {
            std::puts("vktest: FSR changes the picture at whole multiples");
            ++failures;
        }
        // Both together: the flat areas are still flat.
        pic.scaling = qilin::host::Scaling::stretch, pic.smaa = true, pic.fsr = true;
        d.set_picture(pic);
        d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
        const std::vector<uint8_t> both = d.read_back();
        d.present_again();
        if (d.read_back() != both) {
            std::puts("vktest: redrawing the last frame changes its post-processing");
            ++failures;
        }
        pic.sharpness = 0.15f;
        d.set_picture(pic);
        d.present_again();
        const auto adjusted = d.read_back();
        d.present(16, 9, halves.data(), 16.0f / 9.0f, 9);
        if (d.read_back() != adjusted || adjusted == both) {
            std::puts("vktest: changing post-processing while redrawing does not match a new frame");
            ++failures;
        }
        auto flipped = halves;
        for (size_t i = 0; i < flipped.size(); ++i)
            if (i % 4 != 3) flipped[i] ^= 255;
        d.present(16, 9, flipped.data(), 16.0f / 9.0f, 9);
        const auto changed = d.read_back();
        if (changed[(18 * 64 + 4) * 4] != 255 || changed[(18 * 64 + 60) * 4] != 0) {
            std::puts("vktest: reusing the same upload image shows old pixels");
            ++failures;
        }
        if (both[(18 * 64 + 4) * 4] != 0 || both[(18 * 64 + 60) * 4] != 255) {
            std::puts("vktest: SMAA and FSR together: the flat areas changed");
            ++failures;
        }
    } else {
        std::puts("vktest: this device has no compute queue: FSR not checked");
    }
    // A window a pixel wide and a 4:1 picture: a quarter of a pixel high, it's still drawn (a pixel),
    // not given a viewport with no height.
    {
        qilin::host::Display::Options thin;
        thin.headless = true;
        thin.width = 1;
        thin.height = 36;
        qilin::host::Display t(thin);
        t.present(8, 4, frame.data(), 4.0f, 4);
        const std::vector<uint8_t> s = t.read_back();
        if (s.size() != 36 * 4 || s[17 * 4] != 255) {
            std::puts("vktest: a picture under a pixel high isn't shown in a window a pixel wide");
            ++failures;
        }
    }
    // The player's own colours: what the shader does is what picture.hpp says, whichever way the picture goes; as the game's, the same bytes.
    {
        using qilin::host::ColourAid;
        qilin::host::Display t(o);
        std::vector<uint8_t> flat(64 * 36 * 4);
        for (size_t i = 0; i < flat.size(); i += 4) flat[i] = 180, flat[i + 1] = 90, flat[i + 2] = 40, flat[i + 3] = 255;
        const struct {
            uint8_t bright, contrast, gamma, saturation;
            ColourAid aid;
        } wishes[] = {{100, 100, 100, 100, ColourAid::none}, {120, 80, 140, 100, ColourAid::none}, {100, 100, 100, 0, ColourAid::none},
                      {90, 120, 80, 150, ColourAid::protan}, {100, 100, 100, 100, ColourAid::deutan}, {100, 100, 100, 100, ColourAid::tritan}};
        for (const auto& wish : wishes)
            for (int way = 0; way < 6; ++way) {  // the picture's own size, larger, smaller (the area filter), a CRT, SMAA, FSR
                pic = qilin::host::Picture{};
                pic.scaling = qilin::host::Scaling::stretch;
                pic.look = way == 3 ? qilin::host::Look::crt : qilin::host::Look::plain;
                pic.scanlines = pic.mask = 0;
                pic.smaa = way == 4, pic.fsr = way == 5;
                const uint32_t w = way == 1 || way == 5 ? 32 : 64, h = way == 1 || way == 5 ? 18 : 36;
                qilin::host::Display::Options half = o;
                half.width = 32, half.height = 18;
                std::unique_ptr<qilin::host::Display> smaller;
                if (way == 2) smaller = std::make_unique<qilin::host::Display>(half);
                qilin::host::Display& on = smaller ? *smaller : t;
                on.set_picture(pic);
                on.present(w, h, flat.data(), 16.0f / 9.0f, h);
                const std::vector<uint8_t> plain = on.read_back();
                pic.brightness = wish.bright, pic.contrast = wish.contrast, pic.gamma = wish.gamma, pic.saturation = wish.saturation;
                pic.colour_aid = wish.aid;
                on.set_picture(pic);
                on.present(w, h, flat.data(), 16.0f / 9.0f, h);
                const std::vector<uint8_t> s = on.read_back();
                const qilin::host::Colours want = qilin::host::colours_of(pic);
                const size_t at_middle = (size_t{smaller ? 9u : 18u} * (smaller ? 32u : 64u) + 16u) * 4;
                for (size_t i = 0; i < 3; ++i) {
                    float v = want.rows[i][3];
                    for (size_t j = 0; j < 3; ++j) v += want.rows[i][j] * float(plain[at_middle + j]) / 255.0f;
                    const float out = want.any ? std::pow(std::clamp(v, 0.0f, 1.0f), want.power) * 255.0f : float(plain[at_middle + i]);
                    if (std::abs(float(s[at_middle + i]) - out) > 1.6f)
                        std::printf("vktest: colours: way %d, gamma %d, aid %d: %zu is %d, not %.1f\n", way, wish.gamma, int(wish.aid), i,
                                    s[at_middle + i], double(out)), ++failures;
                }
            }
        for (const ColourAid aid : {ColourAid::protan, ColourAid::deutan, ColourAid::tritan}) {
            pic = qilin::host::Picture{};
            pic.colour_aid = aid;
            for (const auto& row : qilin::host::colours_of(pic).rows)
                if (std::abs(row[0] + row[1] + row[2] - 1.0f) > 1e-4f) std::puts("vktest: colours: an aid tints greys"), ++failures;
        }
    }
    std::printf("vktest: %s on %s\n", failures ? "FAILED" : "passed", d.device_name().c_str());
    // Saved pipeline cache data: the device's own fits; another device's or driver's (its cache
    // UUID), a cut-off header or none doesn't.
    {
        const qilin::host::Gpu& g = d.gpu();
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        VkPipelineCache cache;
        qilin::host::check(vkCreatePipelineCache(g.device, &ci, nullptr, &cache), "vkCreatePipelineCache");
        size_t n = 0;
        vkGetPipelineCacheData(g.device, cache, &n, nullptr);
        std::vector<uint8_t> own(n);
        vkGetPipelineCacheData(g.device, cache, &n, own.data());
        vkDestroyPipelineCache(g.device, cache, nullptr);
        std::vector<uint8_t> other = own, cut(own.begin(), own.begin() + std::min<size_t>(own.size(), 31));
        if (other.size() > 16) other[16] ^= 1;
        if (!g.pipeline_cache_fits(own.data(), own.size()) || g.pipeline_cache_fits(other.data(), other.size()) ||
            g.pipeline_cache_fits(cut.data(), cut.size()) || g.pipeline_cache_fits(nullptr, 0)) {
            std::puts("vktest: the pipeline cache's header isn't told apart");
            ++failures;
        }
    }
    // An image only copied to and from has no view (Vulkan allows none: VUID-VkImageViewCreateInfo-image-04441);
    // one that is sampled or drawn into has one.
    {
        const qilin::host::Gpu& g = d.gpu();
        qilin::host::Image copied = qilin::host::Image::create(g, 16, 8, VK_FORMAT_R8G8B8A8_UNORM,
                                                               VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        qilin::host::Image sampled = qilin::host::Image::create(g, 16, 8, VK_FORMAT_R8G8B8A8_UNORM,
                                                                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        if (!copied.image || copied.view || !sampled.view) {
            std::printf("vktest: views: a copy-only image has %s, a sampled one %s\n", copied.view ? "one" : "none", sampled.view ? "one" : "none");
            ++failures;
        }
        copied.destroy(g), sampled.destroy(g);
        // try_create makes what create does, and says nothing failed.
        VkResult failed = VK_SUCCESS;
        qilin::host::Image small = qilin::host::Image::try_create(g, 64, 64, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, failed);
        if (!small.image || failed != VK_SUCCESS) {
            std::printf("vktest: try_create refused a small image (%d)\n", int(failed));
            ++failures;
        }
        small.destroy(g);
    }
    return failures ? 1 : 0;
}
