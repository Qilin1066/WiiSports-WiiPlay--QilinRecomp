// The renderer end to end, without the game: GX register writes as a game
// makes them go through the real recorder (rp/src/recorder.cpp) and
// renderer (renderer.cpp) on a Vulkan device, and the frame copied to the
// external frame buffer is read back and checked pixel by pixel.
//
// Covers what the game's boot screens don't reach: logic ops (with the GPU's
// own and with the blending approximation), line widths and point sizes (and
// their one-pixel fallbacks), Z textures (late and early Z), EFB copies of
// depth, and the RG8/GB8 copy formats; and pictures between two frames
// (Renderer::render_between, Mario Kart's cases). Exit 77 (skipped) without a
// Vulkan 1.3 device.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "gx.hpp"
#include "recorder.hpp"
#include "renderer.hpp"
#include "texture.hpp"
#include "qilin/host/image.hpp"
#include "qilin/host/vulkan.hpp"
#include "qilin/rt/system.hpp"

// The renderer's pictures between frames ask whether the tagged matrix loader is in the build
// (interp::supported): here it isn't, and the tests tag their loads themselves.
namespace rp::mtxtag {
bool installed() { return false; }
}  // namespace rp::mtxtag

namespace rt = qilin::rt;
namespace host = qilin::host;
namespace gx = rp::gx;
namespace interp = rp::interp;

namespace {

int g_failures = 0;
// RP_MSAA=n: the renderers here multisample (Renderer::set_msaa), as the setting would.
unsigned env_msaa() {
    const char* e = std::getenv("RP_MSAA");
    return e ? unsigned(std::clamp(std::atoi(e), 1, 8)) : 1u;
}

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_failures;
}

uint32_t f2u(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

constexpr uint32_t kXfb = 0x00500000u, kTexI8 = 0x00300000u, kCopyTex = 0x00400000u, kScratch = 0x00600000u;

// GX's registers, as gpu.cpp keeps them, and the writes it makes.
struct Gx {
    uint32_t cp[256] = {}, xf[0x1058] = {}, bp[256] = {};
    // Where clears copy to. The recorder's copies are global, so a second
    // renderer in the same run uses its own address (a texture one renderer
    // made, the other never did).
    uint32_t scratch = kScratch;
    // What GXInit leaves: the copy filter's default weights, 21/22/21 on the
    // line itself (64: unchanged), none on the lines above and below.
    Gx() { bp[0x53] = 0x595000, bp[0x54] = 0x15; }
    gx::Registers regs() const { return {cp, xf, bp}; }
    void BP(uint32_t reg, uint32_t v) {
        bp[reg] = v;
        gx::bp_written(reg, v, true);
    }
    void XF(uint32_t a, uint32_t v) {
        xf[a] = v;
        gx::state_changed();
    }
    void XFf(uint32_t a, float v) { XF(a, f2u(v)); }
    void CP(uint32_t reg, uint32_t v) {
        cp[reg] = v;
        gx::state_changed();
    }

    // What a 2D game sets up: a 640x528 viewport and scissor, an orthographic
    // projection with z in [-1, 0], one colour channel from the vertices, one
    // TEV stage passing the rasterised colour, depth test LEQUAL with updates.
    void setup() {
        BP(0x00, (1u << 4));                                    // genmode: 1 colour channel, 1 TEV stage, no culling
        BP(0x20, 342u | (342u << 12));                           // scissor top-left (+342)
        BP(0x21, (342u + 527u) | ((342u + 639u) << 12));         // scissor bottom-right
        BP(0x59, (342u >> 1) | ((342u >> 1) << 10));             // scissor offset
        XFf(0x101A, 320.0f), XFf(0x101B, -264.0f), XFf(0x101C, 16777215.0f);  // viewport: half sizes, z range
        XFf(0x101D, 342.0f + 320.0f), XFf(0x101E, 342.0f + 264.0f), XFf(0x101F, 16777215.0f);  // origin, far
        // Ortho over (0,0)-(640,528), near 0 and far 1 (GX's C_MTXOrtho).
        XFf(0x1020, 2.0f / 640.0f), XFf(0x1021, -1.0f), XFf(0x1022, 2.0f / -528.0f), XFf(0x1023, 1.0f);
        XFf(0x1024, -1.0f), XFf(0x1025, -1.0f), XF(0x1026, 1);
        for (uint32_t row = 0; row < 3; ++row) XFf(row * 4 + row, 1.0f);  // position matrix 0: identity
        for (uint32_t row = 0; row < 3; ++row) XFf((30 + row) * 4 + row, 1.0f);  // texture matrix 30: identity
        CP(0x30, 30u << 6);                                      // matrix indices: position 0, texture 0 -> 30
        XF(0x1009, 1), XF(0x100E, 1), XF(0x1010, 1);             // 1 colour channel, material from the vertex
        XF(0x103F, 0);                                           // no texgens
        BP(0x28, 0);                                             // stage 0: no texture, colour channel 0
        color_from(10, 5);                                       // rasterised colour and alpha
        for (uint32_t s = 0; s < 4; ++s) BP(0xF6 + 2 * s, 0 | (1u << 2)), BP(0xF7 + 2 * s, 2 | (3u << 2));  // identity swaps
        BP(0xF3, (7u << 16) | (7u << 19));                       // alpha test: always
        BP(0x40, 1u | (3u << 1) | (1u << 4));                    // Z: on, LEQUAL, updates
        BP(0x41, 1u << 3);                                       // colour updates, no blending
        BP(0x43, 0);                                             // RGB8_Z24, Z after texturing
        // Vertex format 0: position xyz f32, colour RGBA8, both direct.
        CP(0x50, (1u << 9) | (1u << 13));
        CP(0x60, 0);
        CP(0x70, 1u | (4u << 1) | (5u << 14));
        clear();
    }
    // TEV stage 0's colour and alpha outputs: input d (colour 10 rasc, 8 texc; alpha 5 rasa, 4 texa).
    void color_from(uint32_t c, uint32_t a) {
        BP(0xC0, c | (15u << 4) | (15u << 8) | (15u << 12) | (1u << 19));
        BP(0xC1, (a << 4) | (7u << 7) | (7u << 10) | (7u << 13) | (1u << 19));
    }
    // Texture map 0 sampled by stage 0 from texgen 0 (texture coordinate 0).
    void texture(uint32_t address, uint32_t w, uint32_t h, uint32_t format) {
        BP(0x80, 0), BP(0x84, 0);                                // clamp, nearest, no mips
        BP(0x88, (w - 1) | ((h - 1) << 10) | (format << 20));
        BP(0x94, address >> 5);
        BP(0x30, w - 1), BP(0x31, h - 1);                        // texture coordinate scale
        XF(0x103F, 1);
        XF(0x1040, 5u << 7);                                     // texgen 0: from texture coordinate 0, ST
        BP(0x28, 1u << 6);                                       // stage 0: texture map 0, coordinate 0, colour 0
        CP(0x50, (1u << 9) | (1u << 13));
        CP(0x60, 1u);                                            // texture coordinate 0 direct
        CP(0x70, 1u | (4u << 1) | (5u << 14) | (1u << 21) | (4u << 22));  // + tc0: s,t f32
    }
    void no_texture() {
        XF(0x103F, 0);
        BP(0x28, 0);
        CP(0x60, 0);
        CP(0x70, 1u | (4u << 1) | (5u << 14));
    }
    // A clear of the whole EFB (black, far), by a copy as games make them.
    void clear() {
        BP(0x4F, 0), BP(0x50, 0), BP(0x51, 0xFFFFFF);
        BP(0x49, 0), BP(0x4A, 639u | (527u << 10));
        BP(0x4B, scratch >> 5);
        const uint32_t cmd = (1u << 11) | (3u << 3);             // clear, RGBA8 texture copy
        BP(0x52, cmd);
        gx::record_copy(regs(), cmd);
    }
};

struct V {
    float x, y, z;
    uint8_t r, g, b, a;
    float s = 0, t = 0;
};
void put_be32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 3; i >= 0; --i) out.push_back(uint8_t(v >> (8 * i)));
}
void draw(Gx& g, uint8_t opcode, std::initializer_list<V> vs, bool tex = false) {
    std::vector<uint8_t> data;
    for (const V& v : vs) {
        put_be32(data, f2u(v.x)), put_be32(data, f2u(v.y)), put_be32(data, f2u(v.z));
        data.insert(data.end(), {v.r, v.g, v.b, v.a});
        if (tex) put_be32(data, f2u(v.s)), put_be32(data, f2u(v.t));
    }
    gx::record_primitive(g.regs(), opcode, data.data(), uint32_t(vs.size()));
}
void quad(Gx& g, float x0, float y0, float x1, float y1, float z, uint8_t r, uint8_t gr, uint8_t b, bool tex = false) {
    draw(g, 0x80, {{x0, y0, z, r, gr, b, 255, 0, 0}, {x1, y0, z, r, gr, b, 255, 1, 0}, {x1, y1, z, r, gr, b, 255, 1, 1},
                   {x0, y1, z, r, gr, b, 255, 0, 1}},
         tex);
}

// The Vulkan side: render each frame the recorder hands over, read the XFB back.
struct Target {
    host::Gpu& gpu;
    rp::Renderer renderer;
    Target(host::Gpu& g, unsigned scale = 1) : gpu(g), renderer(g, scale, 1, env_msaa()) {}

    std::vector<uint8_t> finish(Gx& g, bool clear_after = true) {
        g.BP(0x49, 0), g.BP(0x4A, 639u | (527u << 10));
        g.BP(0x4B, kXfb >> 5), g.BP(0x4D, 640 / 16), g.BP(0x4E, 256);
        const uint32_t cmd = 1u << 14;
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);  // ends the frame
        auto px = shown();
        if (clear_after) g.clear();  // the next scenario starts black and far
        return px;
    }
    // A frame ended by its copy to the XFB, which also clears the EFB (black, and far where
    // `clearing`; else its depth is left, as a frame may leave it). `hold`: the renderer
    // keeps it, for pictures between.
    std::vector<uint8_t> end_frame(Gx& g, bool hold, bool clearing = true) {
        g.BP(0x4F, 0), g.BP(0x50, 0), g.BP(0x51, 0xFFFFFF);
        g.BP(0x49, 0), g.BP(0x4A, 639u | (527u << 10));
        g.BP(0x4B, kXfb >> 5), g.BP(0x4D, 640 / 16), g.BP(0x4E, 256);
        const uint32_t z = g.bp[0x40];
        if (!clearing) g.BP(0x40, z & ~(1u << 4));  // (a clear writes depth where Z updates are on)
        const uint32_t cmd = (1u << 14) | (1u << 11);
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        if (!clearing) g.BP(0x40, z);
        return shown(hold);
    }
    // The frames recorded are drawn, and the frame buffer read back.
    std::vector<uint8_t> shown(bool hold = false) {
        while (auto f = gx::next_frame(0)) {
            if (hold) {
                renderer.render_held(std::move(f));
            } else {
                renderer.render(*f);
                gx::recycle_frame(std::move(f));
            }
        }
        return read(renderer.xfb(kXfb));
    }
    // The picture between the two frames held, at `phase`; empty if the renderer gives none.
    std::vector<uint8_t> between(float phase) {
        const host::Image* x = renderer.render_between(phase);
        return x ? read(x) : std::vector<uint8_t>{};
    }
    std::vector<uint8_t> read(const host::Image* x) {
        if (!x) rt::fatal(nullptr, "render_test: no XFB image");
        return host::read_image(gpu, *x, rp::kXfbLayout);
    }
};

const uint8_t* at(const std::vector<uint8_t>& px, int x, int y) { return &px[size_t(y * 640 + x) * 4]; }
std::string rgb(const uint8_t* p) {
    char s[32];
    std::snprintf(s, sizeof s, "%u,%u,%u", p[0], p[1], p[2]);
    return s;
}
bool near(const uint8_t* p, int r, int g, int b, int tolerance = 2) {
    return std::abs(p[0] - r) <= tolerance && std::abs(p[1] - g) <= tolerance && std::abs(p[2] - b) <= tolerance;
}
// How many pixels in a window are lit.
int lit(const std::vector<uint8_t>& px, int x0, int y0, int x1, int y1) {
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) n += at(px, x, y)[0] > 128;
    return n;
}
// The light in a window, in whole pixels' worth of white (the red channel).
double light(const std::vector<uint8_t>& px, int x0, int y0, int x1, int y1) {
    double sum = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) sum += at(px, x, y)[0] / 255.0;
    return sum;
}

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

// ---- the scenarios

// Multisampling (Renderer::set_msaa; Billy Hatcher's case): 4x mixes the pixels along a diagonal
// edge, which 1x never does, and along an alpha test's edge; a quad on pixel edges is the same
// either way. A change carries the EFB's picture over, both ways (from the samples, into the samples).
void multisampling(Target& t, Gx& g) {
    const unsigned before = t.renderer.msaa();
    t.renderer.set_msaa(4);
    const unsigned four = t.renderer.msaa();
    check(four == std::min(4u, t.renderer.max_msaa()) && four <= 4, "multisampling: 4x, or the device's most below it (" + std::to_string(four) + ")");
    const auto drawn = [&](unsigned n, int& mixed) {
        t.renderer.set_msaa(n);
        quad(g, 100, 100, 300, 300, -0.5f, 255, 255, 255);  // (on pixel edges)
        draw(g, 0x90, {{400, 100, -0.5f, 255, 255, 255, 255}, {600, 300, -0.5f, 255, 255, 255, 255}, {400, 300, -0.5f, 255, 255, 255, 255}});
        const auto px = t.finish(g);
        mixed = 0;
        for (int y = 90; y < 310; ++y)
            for (int x = 390; x < 610; ++x) mixed += at(px, x, y)[0] > 0 && at(px, x, y)[0] < 255;
        return px;
    };
    int mixed1 = 0, mixed4 = 0;
    const auto one = drawn(1, mixed1), more = drawn(4, mixed4);
    bool same = true;
    for (int y = 90; y < 310; ++y)
        for (int x = 90; x < 310; ++x) same = same && std::memcmp(at(one, x, y), at(more, x, y), 3) == 0;
    check(mixed1 == 0, "multisampling off: no pixel between the colours on a diagonal edge (" + std::to_string(mixed1) + ")");
    if (four > 1) {
        check(mixed4 >= 150 && mixed4 <= 260, "multisampling: a 200-pixel diagonal edge's pixels mixed (" + std::to_string(mixed4) + ")");
        // The middle of a mixed pixel: about half (at 4x a pixel the edge crosses through its centre has 2 of 4, or 1 or 3).
        check(at(more, 500, 200)[0] > 40 && at(more, 500, 200)[0] < 215, "multisampling: a pixel on the edge is between the colours (" + rgb(at(more, 500, 200)) + ")");
    }
    check(same, "multisampling: a quad on pixel edges is the same as without");
    // A cut-out's edge (the alpha test, gx.frag's COVERAGE): a band whose alpha rises 10.75 a line down
    // and 40 across its 500 columns (from 0 at its top left), drawn where it passes "greater than 128":
    // a shallow slope. Without multisampling the edge is hard; with it, the pixels it crosses between
    // their samples are mixed (the test made for each sample), and nothing else is.
    const auto cut = [&](unsigned n, int& mixed) {
        t.renderer.set_msaa(n);
        g.BP(0xF3, 128u | (4u << 16) | (7u << 19));
        draw(g, 0x80, {{100, 200, -0.5f, 255, 255, 255, 0}, {600, 200, -0.5f, 255, 255, 255, 40}, {600, 220, -0.5f, 255, 255, 255, 255},
                       {100, 220, -0.5f, 255, 255, 255, 215}});
        g.BP(0xF3, (7u << 16) | (7u << 19));
        const auto px = t.finish(g);
        mixed = 0;
        for (int y = 190; y < 230; ++y)
            for (int x = 90; x < 610; ++x) mixed += at(px, x, y)[0] > 0 && at(px, x, y)[0] < 255;
        return px;
    };
    int cut1 = 0, cut4 = 0;
    const auto hard = cut(1, cut1), soft = cut(4, cut4);
    check(cut1 == 0 && near(at(hard, 300, 203), 0, 0, 0) && near(at(hard, 300, 217), 255, 255, 255),
          "multisampling off: the alpha test's edge is hard (" + std::to_string(cut1) + " pixels mixed)");
    if (four > 1)
        check(cut4 >= 200 && cut4 <= 1000 && near(at(soft, 300, 203), 0, 0, 0) && near(at(soft, 300, 217), 255, 255, 255),
              "multisampling: the alpha test's edge is smoothed, one pixel deep (" + std::to_string(cut4) + " pixels mixed)");
    // Centroid inputs (renderer.cpp's with_centroid): two triangles sharing a diagonal edge, both white,
    // the first from a texture whose texture coordinate reaches the black half's border at the edge, steeply,
    // and would cross it a little way past. A pixel whose centre is past the edge but some of whose
    // samples are inside is shaded from inside: no grey along the edge, at 1x or at 4x.
    const auto seam = [&](unsigned n) {
        t.renderer.set_msaa(n);
        constexpr uint32_t kSeamTex = 0x009B0000u;
        uint8_t* tile = rt::guest_ptr(0x80000000u | kSeamTex);  // I8, one 8x4 tile: white left of u 0.5, black right
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 8; ++x) tile[y * 8 + x] = x < 4 ? 255 : 0;
        g.texture(kSeamTex, 8, 4, 1);
        g.color_from(8, 4);  // texture colour
        draw(g, 0x90, {{100, 100, -0.5f, 255, 255, 255, 255, -60.0f, 0.5f}, {300, 100, -0.5f, 255, 255, 255, 255, 0.49f, 0.5f},
                       {100, 300, -0.5f, 255, 255, 255, 255, 0.49f, 0.5f}}, true);
        draw(g, 0x90, {{300, 100, -0.5f, 255, 255, 255, 255, 0.25f, 0.5f}, {300, 300, -0.5f, 255, 255, 255, 255, 0.25f, 0.5f},
                       {100, 300, -0.5f, 255, 255, 255, 255, 0.25f, 0.5f}}, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        int grey = 0;
        for (int y = 102; y < 298; ++y)
            for (int x = 102; x < 298; ++x) grey += at(px, x, y)[0] < 250;
        return grey;
    };
    const int seam1 = seam(1), seam4 = four > 1 ? seam(4) : 0;
    check(seam1 == 0 && seam4 == 0, "multisampling: no colour from past a triangle's edge along a shared edge (" + std::to_string(seam1) + " at 1x, " +
                                         std::to_string(seam4) + " at 4x)");
    // Carried over: a frame left in the EFB (not cleared), the samples changed, half of it drawn over.
    const auto carried = [&](unsigned to, const char* how) {
        quad(g, 0, 0, 640, 528, -0.5f, 200, 40, 90);
        t.finish(g, false);
        t.renderer.set_msaa(to);
        quad(g, 0, 0, 320, 528, -0.5f, 10, 220, 30);
        const auto px = t.finish(g);
        check(near(at(px, 160, 264), 10, 220, 30) && near(at(px, 480, 264), 200, 40, 90) && near(at(px, 639, 527), 200, 40, 90),
              std::string("multisampling: the EFB's picture is carried over ") + how + " (" + rgb(at(px, 480, 264)) + ")");
    };
    t.renderer.set_msaa(1);
    carried(4, "into the samples");
    carried(1, "from the samples");
    t.renderer.set_msaa(before);
}

void sanity(Target& t, Gx& g) {
    quad(g, 0, 0, 640, 528, -0.5f, 200, 40, 90);
    const auto px = t.finish(g);
    check(near(at(px, 320, 264), 200, 40, 90), "a quad's colour reaches the frame buffer (" + rgb(at(px, 320, 264)) + ")");
}

// The copy filter: deflicker weights 16/32/16 (above, the line, below)
// blend the line where white meets black, as the hardware's integer maths:
// the last white line (16*255 + 32*255) / 64 = 191, the first black one
// 16*255 / 64 = 63; lines further away are unchanged.
void copy_filter(Target& t, Gx& g) {
    quad(g, 0, 0, 640, 264, -0.5f, 255, 255, 255);
    g.BP(0x53, 8u | (8u << 6) | (10u << 12) | (12u << 18));
    g.BP(0x54, 10u | (8u << 6) | (8u << 12));
    const auto px = t.finish(g);
    g.BP(0x53, 0x595000), g.BP(0x54, 0x15);  // GXInit's again
    const int a = at(px, 320, 262)[1], b = at(px, 320, 263)[1], c = at(px, 320, 264)[1], d = at(px, 320, 265)[1];
    check(a == 255 && std::abs(b - 191) <= 1 && std::abs(c - 63) <= 1 && d == 0,
          "the copy filter blends the lines around an edge: " + std::to_string(a) + " " + std::to_string(b) + " " +
              std::to_string(c) + " " + std::to_string(d) + " (255 191 63 0)");
}

// --fsr3-test: FSR 3 turned off gives its GPU memory back once it has stayed off for 300 frames (it
// kept it for the rest of the run), and turned on again draws as before. (A process of its own: the
// texture cache is the process's, and a renderer made after another meets its textures.)
void fsr3_release(host::Gpu& gpu) {
    Target t(gpu, 2);  // (native FSR 3 needs twice the console's resolution)
    Gx g;
    g.setup();
    auto frame = [&](uint8_t r) {
        quad(g, 0, 0, 640, 528, -0.5f, r, 40, 90);
        return t.finish(g);
    };
    t.renderer.set_fsr3(rp::Fsr3::native, false, 0.8f);
    auto px = frame(200);
    if (!t.renderer.fsr3_holding()) {
        std::puts("render_test: FSR 3 isn't on this device: its release isn't checked");
        return;
    }
    check(near(at(px, 320, 264), 200, 40, 90), "FSR 3 on: the quad drawn (" + rgb(at(px, 320, 264)) + ")");
    t.renderer.set_fsr3(rp::Fsr3::off, false, 0.8f);
    for (int i = 0; i < 299; ++i) frame(100);
    check(t.renderer.fsr3_holding(), "FSR 3 just turned off keeps its memory (turned on again soon, nothing to make again)");
    px = frame(120);
    check(!t.renderer.fsr3_holding(), "FSR 3 off for 300 frames: its GPU memory given back");
    check(near(at(px, 320, 264), 120, 40, 90), "the frame it was given back in drawn (" + rgb(at(px, 320, 264)) + ")");
    t.renderer.set_fsr3(rp::Fsr3::native, false, 0.8f);
    px = frame(60);
    check(t.renderer.fsr3_holding() && near(at(px, 320, 264), 60, 40, 90),
          "FSR 3 on again: made again, the quad drawn (" + rgb(at(px, 320, 264)) + ")");
    t.renderer.set_fsr3(rp::Fsr3::off, false, 0.8f);
    frame(0);
}

void scaled_copy_filter(host::Gpu& gpu) {
    Target t(gpu, 2);
    Gx g;
    g.setup();
    quad(g, 0, 0, 640, 264, -0.5f, 255, 255, 255);
    g.BP(0x53, 8u | (8u << 6) | (10u << 12) | (12u << 18));
    g.BP(0x54, 10u | (8u << 6) | (8u << 12));
    const auto px = t.finish(g, false);
    const auto* image = t.renderer.xfb(kXfb);
    check(image && image->width == 1280 && image->height == 1056, "2x copies retain their full resolution");
    const auto green = [&](unsigned y) { return px[(size_t(y) * 1280 + 640) * 4 + 1]; };
    check(green(527) == 255 && green(528) == 0, "2x presentation keeps a sharp edge across native Wii rows");
}

// dst (255,0,255) op src (255,255,0), per channel on 0/255.
uint8_t logic(unsigned op, uint8_t s, uint8_t d) {
    const unsigned S = s ? 1 : 0, D = d ? 1 : 0;
    const unsigned nS = 1 - S, nD = 1 - D;
    const unsigned table[16] = {0, S & D, S & nD, S, nS & D, D, S ^ D, S | D, 1 - (S | D), 1 - (S ^ D), nD, S | nD, nS, nS | D, 1 - (S & D), 1};
    return table[op] ? 255 : 0;
}
void logic_ops(Target& t, Gx& g, bool exact_only, const char* how) {
    static const char* names[16] = {"clear", "and", "and-reverse", "copy", "and-inverted", "no-op", "xor", "or", "nor",
                                    "equivalent", "invert", "or-reverse", "copy-inverted", "or-inverted", "nand", "set"};
    for (unsigned op = 0; op < 16; ++op) {
        // The approximation is exact for these (Dolphin's list), and for xor, and and or on 0/255.
        const bool exact = op == 0 || op == 3 || op == 5 || op == 10 || op == 12 || op == 15 || op == 1 || op == 6 || op == 7;
        if (exact_only && !exact) continue;
        quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 255);
        g.BP(0x41, (1u << 1) | (1u << 3) | (op << 12));  // logic op on, colour updates
        quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 0);
        g.BP(0x41, 1u << 3);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        const int r = logic(op, 255, 255), gg = logic(op, 255, 0), b = logic(op, 0, 255);
        check(near(p, r, gg, b), std::string("logic op ") + names[op] + " (" + how + "): " + rgb(p));
    }
}

// Constant destination alpha (BP 0x42) under a blend by the source's alpha: the colour blends by
// the TEV's alpha (half red over black) while the frame buffer's alpha is the constant (255),
// which a second quad adding green by the destination's alpha shows. Without dual-source
// blending the colour still blends by the TEV's alpha and the frame buffer keeps it (half green).
void constant_dst_alpha(Target& t, Gx& g, bool dual_source, const char* how) {
    g.BP(0x43, 1);  // RGBA6_Z24
    g.BP(0x40, 0);  // no Z
    g.BP(0x42, (1u << 8) | 255u);
    g.BP(0x41, 1u | (1u << 3) | (1u << 4) | (5u << 5) | (4u << 8));  // src alpha, 1 - src alpha; colour and alpha
    draw(g, 0x80, {{0, 0, -0.5f, 255, 0, 0, 128}, {640, 0, -0.5f, 255, 0, 0, 128}, {640, 528, -0.5f, 255, 0, 0, 128},
                   {0, 528, -0.5f, 255, 0, 0, 128}});
    g.BP(0x42, 0);
    g.BP(0x41, 1u | (1u << 3) | (1u << 5) | (6u << 8));  // dst alpha, one; colour only
    draw(g, 0x80, {{0, 0, -0.5f, 0, 255, 0, 255}, {640, 0, -0.5f, 0, 255, 0, 255}, {640, 528, -0.5f, 0, 255, 0, 255},
                   {0, 528, -0.5f, 0, 255, 0, 255}});
    g.BP(0x41, 1u << 3);
    g.BP(0x40, 1u | (3u << 1) | (1u << 4));
    g.BP(0x43, 0);
    const auto px = t.finish(g);
    const uint8_t* p = at(px, 320, 264);
    check(near(p, 130, dual_source ? 255 : 130, 0, 8), std::string("constant destination alpha (") + how + "): " + rgb(p));
}

void lines_and_points(Target& t, Gx& g, bool wide, const char* how) {
    g.BP(0x22, 36u | (60u << 8));                        // lines 6 pixels wide, points 10 pixels
    draw(g, 0xA8, {{100.0f, 200.0f, -0.5f, 255, 255, 255, 255}, {540.0f, 200.0f, -0.5f, 255, 255, 255, 255}});
    draw(g, 0xB8, {{320.0f, 400.0f, -0.5f, 255, 255, 255, 255}});
    g.BP(0x22, 6u | (6u << 8));
    const auto px = t.finish(g);
    const int line = lit(px, 320, 180, 321, 220);   // the line's thickness, down one column
    const int point = lit(px, 300, 380, 340, 420);  // the point's area
    if (wide) {
        check(std::abs(line - 6) <= 1, "a line 6 pixels wide is " + std::to_string(line) + " (" + how + ")");
        check(std::abs(point - 100) <= 21, "a point 10 pixels across covers " + std::to_string(point) + " pixels (" + how + ")");
    } else if (t.renderer.msaa() > 1) {
        // Multisampled, a pixel-wide line or point on the pixels' boundary is shared out between the
        // pixels each side (half to each, or a quarter to four): a pixel's worth of light all the same.
        const double line_light = light(px, 320, 180, 321, 220), point_light = light(px, 300, 380, 340, 420);
        check(std::abs(line_light - 1.0) <= 0.2 && std::abs(point_light - 1.0) <= 0.2,
              std::string("without wide lines and large points, multisampled: a pixel's light each (") + how + "), got " +
                  std::to_string(line_light) + " and " + std::to_string(point_light));
    } else {
        check(line == 1 && point == 1, std::string("without wide lines and large points: 1 pixel each (") + how + "), got " +
                                           std::to_string(line) + " and " + std::to_string(point));
    }
}

// A copy's clear of the colour without the alpha (RGB8: no alpha to clear) is drawn by the clear
// pipeline, whose topology is dynamic as the draws' is: after lines or points it still covers
// its whole rectangle (left as theirs, it drew a line, or three points).
void clear_after_lines(Target& t, Gx& g) {
    for (const uint8_t opcode : {uint8_t(0xA8), uint8_t(0xB8)}) {
        quad(g, 0, 0, 640, 528, -0.5f, 255, 255, 255);
        draw(g, opcode, {{100.0f, 200.0f, -0.5f, 255, 255, 255, 255}, {540.0f, 200.0f, -0.5f, 255, 255, 255, 255}});
        g.clear();
        const auto px = t.finish(g);
        const int left = lit(px, 0, 0, 640, 528);
        check(left == 0, std::string("a clear after ") + (opcode == 0xA8 ? "lines" : "points") + " covers the frame buffer: " +
                             std::to_string(left) + " pixels left lit");
    }
}

// XF's viewport left wild (not a number, or millions of pixels across: past what a device's viewport
// can be): the draw is skipped, as one with an empty viewport, and the draws around it are as ever.
void wild_viewports(Target& t, Gx& g) {
    const float nan = std::numeric_limits<float>::quiet_NaN(), mid_x = 342.0f + 320.0f;
    const auto viewport = [&](float half_w, float z_range, float x) { g.XFf(0x101A, half_w), g.XFf(0x101C, z_range), g.XFf(0x101D, x); };
    quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 0);
    viewport(nan, 16777215.0f, mid_x);
    quad(g, 0, 0, 640, 528, -0.4f, 0, 255, 0);
    viewport(320.0f, nan, mid_x);  // (the depth range)
    quad(g, 0, 0, 640, 528, -0.4f, 0, 255, 0);
    viewport(5.0e6f, 16777215.0f, mid_x);
    quad(g, 0, 0, 640, 528, -0.4f, 0, 0, 255);
    viewport(320.0f, 16777215.0f, mid_x - 4.0e6f);
    quad(g, 0, 0, 640, 528, -0.4f, 0, 0, 255);
    viewport(320.0f, 16777215.0f, mid_x);
    quad(g, 100, 100, 200, 200, -0.3f, 255, 255, 0);
    const auto px = t.finish(g);
    const bool ok = near(at(px, 50, 50), 255, 0, 0) && near(at(px, 600, 500), 255, 0, 0) && near(at(px, 320, 264), 255, 0, 0) &&
                    near(at(px, 150, 150), 255, 255, 0);
    check(ok, "a draw with a viewport that's not a number or past the device's is skipped, the others drawn: " + rgb(at(px, 50, 50)) +
                  " | " + rgb(at(px, 320, 264)) + " | " + rgb(at(px, 150, 150)));
}

// Triangle strips and lists are drawn as Vulkan strips and lists, without
// indices: a strip's alternate triangles must keep GX's winding (with culling
// on, all of the strip shows, or none), and a list's triangles all show.
void strips_and_lists(Target& t, Gx& g) {
    const uint32_t genmode = g.bp[0x00];
    int shown[3] = {};
    for (unsigned cull = 0; cull < 3; ++cull) {  // none, back, front
        g.BP(0x00, (genmode & ~(3u << 14)) | (cull << 14));
        draw(g, 0x98, {{100, 100, -0.5f, 255, 255, 255, 255}, {100, 300, -0.5f, 255, 255, 255, 255},
                       {200, 100, -0.5f, 255, 255, 255, 255}, {200, 300, -0.5f, 255, 255, 255, 255},
                       {300, 100, -0.5f, 255, 255, 255, 255}, {300, 300, -0.5f, 255, 255, 255, 255}});
        const auto px = t.finish(g);
        shown[cull] = lit(px, 100, 100, 300, 300);
    }
    g.BP(0x00, genmode);
    const int all = 200 * 200;
    check(std::abs(shown[0] - all) <= 400, "a triangle strip covers its band: " + std::to_string(shown[0]) + " of " + std::to_string(all));
    const bool one_way = (std::abs(shown[1] - all) <= 400 && shown[2] == 0) || (std::abs(shown[2] - all) <= 400 && shown[1] == 0);
    check(one_way, "culling keeps or drops a whole strip (its triangles wind alike): back " + std::to_string(shown[1]) + ", front " +
                       std::to_string(shown[2]));
    draw(g, 0x90, {{100, 100, -0.5f, 255, 255, 255, 255}, {100, 300, -0.5f, 255, 255, 255, 255}, {300, 100, -0.5f, 255, 255, 255, 255},
                   {300, 100, -0.5f, 255, 255, 255, 255}, {100, 300, -0.5f, 255, 255, 255, 255}, {300, 300, -0.5f, 255, 255, 255, 255}});
    const auto px = t.finish(g);
    const int list = lit(px, 100, 100, 300, 300);
    check(std::abs(list - all) <= 400, "a triangle list covers its square: " + std::to_string(list) + " of " + std::to_string(all));
}

// A texture of one I8 value, 8x4 (one tile), in guest memory.
void i8_texture(uint32_t phys, uint8_t value) { std::memset(rt::guest_ptr(0x80000000u | phys), value, 32); }

void z_textures(Target& t, Gx& g) {
    for (int early = 0; early < 2; ++early) {
        i8_texture(kTexI8, 0x10);
        g.texture(kTexI8, 8, 4, 1);                       // I8: alpha 0x10
        g.color_from(10, 5);                              // draw the vertex colour; the texture is sampled all the same
        g.BP(0x43, early ? (1u << 6) : 0u);
        g.BP(0xF4, 0x100000), g.BP(0xF5, 0u | (2u << 2));  // Z texture: u8, replace: z = 0x100010, near
        quad(g, 0, 0, 640, 528, -0.5f, 0, 255, 0, true);   // green, at mid depth by its vertices
        g.BP(0xF5, 0), g.BP(0x43, 0);
        g.no_texture();
        quad(g, 0, 0, 640, 528, -0.5f, 255, 0, 0);         // red at mid depth, LEQUAL: hidden only if the green wrote 0x100010
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        if (!early) check(near(p, 0, 255, 0), "a Z texture (replace, Z after texturing) writes depth: " + rgb(p));
        else check(near(p, 255, 0, 0), "a Z texture with the Z test before texturing leaves depth alone: " + rgb(p));
    }
}

// A frame with more textures than a pool of descriptor sets holds (4096 and some): drawn, not
// fatal. 4500 I8 textures, each one tile; the last one drawn is white over the middle.
void many_textures(Target& t, Gx& g) {
    constexpr uint32_t kMany = 0x00700000u, kCount = 4500;
    uint8_t* tiles = rt::guest_ptr(0x80000000u | kMany);
    std::memset(tiles, 0x00, size_t{kCount} * 32);
    std::memset(tiles + size_t{kCount - 1} * 32, 0xFF, 32);
    g.color_from(8, 4);  // the texture's colour
    for (uint32_t i = 0; i < kCount; ++i) {
        g.texture(kMany + i * 32, 8, 4, 1);
        quad(g, 300, 250, 340, 280, -0.5f, 255, 255, 255, true);
    }
    g.color_from(10, 5);
    g.no_texture();
    const auto px = t.finish(g);
    check(near(at(px, 320, 264), 255, 255, 255), "a frame of 4500 textures is drawn, the last one over the rest: " + rgb(at(px, 320, 264)));
}

// A texture's LOD bias, the game's (in 1/32) and the player's (set_lod_bias, as Billy Hatcher's):
// drawn one texel a pixel, a bias of +1 takes the second level (black here; the first is white),
// not the third (grey): the game's bias counted once, though both the sampler and the shader could give it.
void lod_bias(Target& t, Gx& g) {
    constexpr uint32_t kMip = 0x00380000u;
    uint8_t* levels = rt::guest_ptr(0x80000000u | kMip);
    std::memset(levels, 0xFF, 256), std::memset(levels + 256, 0x00, 64);  // I8 16x16, then 8x8
    std::memset(levels + 320, 0x80, 32);                                  // and 4x4 (one 8x4 tile)
    int got[3] = {};
    for (int pass = 0; pass < 3; ++pass) {  // no bias, the game's, the player's
        t.renderer.set_lod_bias(pass == 2 ? 1.0f : 0.0f);
        g.texture(kMip, 16, 16, 1);
        g.BP(0x80, 1u | (1u << 2) | (1u << 5) | (pass == 1 ? 32u << 9 : 0u));  // repeat; the nearest level, nearest texel
        g.BP(0x84, 32u << 8);                                                // levels 0 to 2
        g.color_from(8, 5);                                                  // the texture's colour
        quad(g, 0, 0, 16, 16, -0.5f, 255, 255, 255, true);
        // (Off the quad's diagonals: multisampled, the pixels along the edge its two triangles share
        // take their texture coordinates at a covered sample, not the centre, which upsets the
        // level of detail there; one texel a pixel is just where a slip picks the next level.)
        got[pass] = at(t.finish(g), 4, 8)[0];
    }
    t.renderer.set_lod_bias(0.0f);
    g.no_texture();
    check(got[0] == 255 && got[1] == 0 && got[2] == 0, "a LOD bias of +1, the game's or the player's, samples the next mip level (once): " +
                                                       std::to_string(got[0]) + " without, " + std::to_string(got[1]) + " the game's, " +
                                                       std::to_string(got[2]) + " the player's");
}

// A texture without mipmaps drawn at half its size (two texels a pixel, its LOD 1) takes GX's
// minification filter, not its magnification one: nearest where the game asks for it there (an
// odd column's white, whole), linear where it asks for that (each pixel's centre a quarter texel
// past an edge: three quarters white, a quarter black). Vulkan's maxLod of 0 gave the reverse.
void min_filter(Target& t, Gx& g) {
    constexpr uint32_t kStripes = 0x00381000u;
    uint8_t* tile = rt::guest_ptr(0x80000000u | kStripes);
    for (int i = 0; i < 32; ++i) tile[i] = (i & 1) ? 0xFF : 0x00;  // I8 8x4: black and white columns
    int got[2] = {};
    for (int pass = 0; pass < 2; ++pass) {  // magnifying linear and minifying nearest; then the reverse
        g.texture(kStripes, 8, 4, 1);
        g.BP(0x80, 1u | (1u << 2) | (pass == 0 ? 1u << 4 : 1u << 7));  // repeat; no mipmaps
        g.color_from(8, 5);                                             // the texture's colour
        constexpr float s0 = 1.0f / 32.0f;                              // (a quarter of a texel)
        draw(g, 0x80,
             {{0, 0, -0.5f, 255, 255, 255, 255, s0, 0}, {16, 0, -0.5f, 255, 255, 255, 255, s0 + 4, 0},
              {16, 8, -0.5f, 255, 255, 255, 255, s0 + 4, 4}, {0, 8, -0.5f, 255, 255, 255, 255, s0, 4}},
             true);
        got[pass] = at(t.finish(g), 5, 4)[0];  // (off the quad's diagonal, as lod_bias's)
    }
    g.no_texture();
    // (Linear: a blend of the two columns, neither whole; where between depends on the driver's
    // texel snapping, so only that it isn't one column, as nearest would give, is checked.)
    check(got[0] >= 253 && got[1] >= 96 && got[1] <= 245,
          "a texture drawn smaller without mipmaps takes the minification filter: " + std::to_string(got[0]) +
              " nearest (255), " + std::to_string(got[1]) + " linear (between)");
}

void depth_copy(Target& t, Gx& g) {
    // Depth 0.3 of the way: 0x4CCCCC, so Z8 (the high byte) is 0x4C and Z8M (the
    // middle byte) 0xCC. Z8M is what shows the bytes are split: reading the
    // depth image as a colour gets the high byte about right by itself.
    const uint32_t z = uint32_t(0.3 * 16777215.0);
    struct Case { uint32_t fmt4; const char* name; int want; };
    const Case cases[] = {{1, "Z8 (the high byte)", int(z >> 16)}, {3, "Z8M (the middle byte)", int((z >> 8) & 255)}};
    for (const Case& k : cases) {
        quad(g, 0, 0, 640, 528, -0.3f, 0, 0, 0);
        g.BP(0x43, 3);                                    // Z24: the copy reads depth
        g.BP(0x49, 0), g.BP(0x4A, 63u | (63u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 64 * 32 / 8 / 32);  // (a row of 8x4 tiles, in 32 bytes)
        const uint32_t cmd = k.fmt4 << 3;                 // texture copy: R8 (8) or G8 (9)
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        g.BP(0x43, 0);
        g.texture(kCopyTex, 64, 64, 1);                   // sampled as I8
        g.color_from(8, 4);                               // texture colour
        quad(g, 0, 0, 640, 528, -0.1f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        char want[8];
        std::snprintf(want, sizeof want, "0x%02X", k.want);
        check(near(p, k.want, k.want, k.want, 2), std::string("an EFB copy of depth as ") + k.name + " is " + want + ": " + rgb(p));
    }
    // The copy filter isn't for a copy of depth (its bytes are one number, not channels to blend):
    // with deflicker weights of 16/32/16 set, the last line above a step in depth keeps its own
    // value. Blended with the line below it would be 0x4C + (0xB3 - 0x4C) / 4 = 0x65.
    {
        quad(g, 0, 0, 640, 32, -0.3f, 0, 0, 0);
        quad(g, 0, 32, 640, 528, -0.7f, 0, 0, 0);
        g.BP(0x53, 8u | (8u << 6) | (10u << 12) | (12u << 18));
        g.BP(0x54, 10u | (8u << 6) | (8u << 12));
        g.BP(0x43, 3);                                    // Z24: the copy reads depth
        g.BP(0x49, 0), g.BP(0x4A, 63u | (63u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 64 * 32 / 8 / 32);  // (a row of 8x4 tiles, in 32 bytes)
        const uint32_t cmd = 1u << 3;                     // Z8
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        g.BP(0x53, 0x595000), g.BP(0x54, 0x15);           // GXInit's again
        g.BP(0x43, 0);
        g.texture(kCopyTex, 64, 64, 1);
        g.color_from(8, 4);
        quad(g, 0, 0, 640, 528, -0.1f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 259);              // the copy's line 31, the last above the step
        check(near(p, int(z >> 16), int(z >> 16), int(z >> 16), 2),
              "the copy filter leaves a copy of depth alone (0x4C above a step, not 0x65): " + rgb(p));
    }
}

// An EFB copy is drawn from while the memory under it holds what it did then (the copy itself
// isn't written there): the CPU writing past its first 4 KB, the texture is drawn from memory.
void copy_memory_rewritten(Target& t, Gx& g) {
    uint8_t* const m = rt::guest_ptr(0x80000000u | kCopyTex);
    std::memset(m, 0x20, 128 * 128);
    quad(g, 0, 0, 640, 528, -0.3f, 0, 0, 0);
    g.BP(0x43, 3);                                        // Z24: a Z8 copy, 0x4C, at 128x128 I8 (16 KB)
    g.BP(0x49, 0), g.BP(0x4A, 127u | (127u << 10));
    g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 128 * 32 / 8 / 32);
    g.BP(0x52, 1u << 3);
    gx::record_copy(g.regs(), 1u << 3);
    g.BP(0x43, 0);
    const auto drawn = [&] {
        g.texture(kCopyTex, 128, 128, 1);
        g.color_from(8, 4);
        quad(g, 0, 0, 640, 528, -0.1f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        return t.finish(g);
    };
    const auto copied = drawn();
    std::memset(m + 8192, 0xFF, 8192);                    // the copy's lower half, by the CPU
    const auto rewritten = drawn();
    check(near(at(copied, 320, 400), 0x4C, 0x4C, 0x4C) && near(at(rewritten, 320, 100), 0x20, 0x20, 0x20) &&
              near(at(rewritten, 320, 400), 255, 255, 255),
          "a copy's memory rewritten past its first 4 KB is drawn as written: " + rgb(at(copied, 320, 400)) + " then " +
              rgb(at(rewritten, 320, 100)) + " | " + rgb(at(rewritten, 320, 400)));
}

void rg8_gb8(Target& t, Gx& g) {
    for (int gb = 0; gb < 2; ++gb) {
        quad(g, 0, 0, 640, 528, -0.5f, 0x40, 0x80, 0xC0);
        g.BP(0x49, 0), g.BP(0x4A, 63u | (63u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 64 * 32 / 4 / 32);  // (a row of 4x4 tiles)
        const uint32_t fmt4 = gb ? 9u : 7u;               // RG8 = 11, GB8 = 12: fmt/2 + (fmt & 1) * 8
        const uint32_t cmd = fmt4 << 3;
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        g.texture(kCopyTex, 64, 64, 3);                   // sampled as IA8
        g.color_from(8, 4);
        quad(g, 0, 0, 640, 528, -0.25f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        const auto px = t.finish(g);
        const uint8_t* p = at(px, 320, 264);
        const int want = gb ? 0x80 : 0x40;
        check(near(p, want, want, want), std::string(gb ? "GB8" : "RG8") + " copies sample with intensity from " +
                                             (gb ? "green" : "red") + ": " + rgb(p));
    }
}

// An indirect matrix's scale exponent is six bits, two in each of its three registers (bits 22-23 of
// BP 0x06, 0x07, 0x08): the draw's state holds 17 less it as the shader's shift. Read as five bits
// (C's bit 23 lost), an exponent of 32 or more came out 32 too small.
void indirect_scale(Target& t, Gx& g) {
    const uint32_t exponent = 0x2D;  // 101101: A's 01, B's 11, C's 10
    g.BP(0x06, (exponent & 3) << 22), g.BP(0x07, ((exponent >> 2) & 3) << 22), g.BP(0x08, ((exponent >> 4) & 3) << 22);
    quad(g, 0, 0, 64, 64, -0.5f, 255, 255, 255);
    g.BP(0x49, 0), g.BP(0x4A, 639u | (527u << 10));
    g.BP(0x4B, kXfb >> 5), g.BP(0x4D, 640 / 16), g.BP(0x4E, 256);
    g.BP(0x52, 1u << 14);
    gx::record_copy(g.regs(), 1u << 14);
    int shift = 0;
    bool found = false;
    while (auto f = gx::next_frame(0)) {
        if (!f->draws.empty()) shift = f->states[f->draws.back().state].indmtx[0][3], found = true;
        t.renderer.render(*f);  // (drawn as ever: the renderer keeps account of the frame's textures)
        gx::recycle_frame(std::move(f));
    }
    check(found && shift == 17 - int(exponent), "an indirect matrix's six-bit scale exponent (45) gives the shift -28: " + std::to_string(shift));
    g.BP(0x06, 0), g.BP(0x07, 0), g.BP(0x08, 0);
    g.clear();
}

// Indirect texturing (GXSetIndTexMtx, GXSetTevIndirect): TEV stage 0 reads a 64x4 I8 texture (texels
// 0-7 black, 8-31 grey, 32-63 white, clamped) one texel a pixel, its coordinate offset through
// indirect stage 0 (an I8 texture of one value on map 1, the same coordinate) and matrix 0. At pixel 2
// the offset picks the colour: none black, 8 texels grey, 32 or more white.
void indirect_offsets(Target& t, Gx& g) {
    constexpr uint32_t kMain = 0x00390000u, kMip = 0x00390400u, kInd = 0x00390800u;
    uint8_t* main_tex = rt::guest_ptr(0x80000000u | kMain);
    std::memset(main_tex, 0x00, 32), std::memset(main_tex + 32, 0x80, 96), std::memset(main_tex + 128, 0xFF, 128);
    uint8_t* levels = rt::guest_ptr(0x80000000u | kMip);
    std::memset(levels, 0xFF, 256), std::memset(levels + 256, 0x00, 64), std::memset(levels + 320, 0x80, 32);  // 16x16 white, 8x8 black, 4x4 grey
    uint32_t next_ind = kInd;
    // One draw: the indirect texture's value, TEV stage 0's indirect command, matrix 0's top-left
    // element (in 1/1024) and its scale (the exponent plus 17, six bits over the three registers).
    const auto run = [&](uint8_t value, uint32_t tevind, uint32_t m00, uint32_t scale, bool mips) {
        std::memset(rt::guest_ptr(0x80000000u | next_ind), value, 32);
        const uint32_t w = mips ? 16 : 64, h = mips ? 16 : 4;
        g.texture(mips ? kMip : kMain, w, h, 1);
        if (mips) g.BP(0x80, 1u | (1u << 2) | (1u << 5)), g.BP(0x84, 32u << 8);  // repeat, the nearest level, levels 0-2
        g.BP(0x81, 1u | (1u << 2)), g.BP(0x85, 0);                                // map 1: repeat, nearest, no mips
        g.BP(0x89, 7u | (3u << 10) | (1u << 20)), g.BP(0x95, next_ind >> 5);    // 8x4 I8
        next_ind += 32;
        g.BP(0x00, 1u | (1u << 4) | (1u << 16));  // 1 texgen, 1 colour channel, 1 TEV stage, 1 indirect stage
        g.BP(0x27, 1u);                            // indirect stage 0: map 1, coordinate 0
        g.BP(0x25, 0);                             // its coordinate unscaled
        g.BP(0x06, (m00 & 0x7FF) | ((scale & 3) << 22));
        g.BP(0x07, ((scale >> 2) & 3) << 22);
        g.BP(0x08, ((scale >> 4) & 3) << 22);
        g.BP(0x10, tevind);
        g.color_from(8, 4);
        const float right = float(w), bottom = float(h);
        draw(g, 0x80, {{0, 0, -0.5f, 255, 255, 255, 255, 0, 0}, {right, 0, -0.5f, 255, 255, 255, 255, 1, 0},
                       {right, bottom, -0.5f, 255, 255, 255, 255, 1, 1}, {0, bottom, -0.5f, 255, 255, 255, 255, 0, 1}},
             true);
        const auto px = t.finish(g);
        g.BP(0x10, 0), g.BP(0x06, 0), g.BP(0x07, 0), g.BP(0x08, 0), g.BP(0x27, 0), g.BP(0x00, 1u << 4);
        g.BP(0x80, 0), g.BP(0x84, 0);
        g.color_from(10, 5);
        g.no_texture();
        return int(at(px, mips ? 4 : 2, 2)[0]);
    };
    constexpr uint32_t kMtx0 = 1u << 9;  // matrix 0, format 8 bits, no bias
    const int none = run(1, kMtx0, 8, 17, false);
    check(none == 0, "indirect: an offset of 1/128 texel leaves the texel (" + std::to_string(none) + ", want 0)");
    // Exponent 15 (scale 32: only the third register's bits): 8/1024 * 1 << 15 is 256 texels, clamped to the last.
    const int high = run(1, kMtx0, 8, 32, false);
    check(high == 255, "indirect: a matrix scale of 2^15, its top bit in the third register, offsets 256 texels (" + std::to_string(high) +
                           ", want 255)");
    // Exponent 46 (scale 63): everything shifted out of the 24 bits a coordinate keeps.
    const int top = run(1, kMtx0, 8, 63, false);
    check(top == 0, "indirect: a matrix scale of 2^46 leaves no offset in the coordinate's 24 bits (" + std::to_string(top) + ", want 0)");
    // Exponent 32 (scale 49): the shift was wrapped (& 31) to none, so 1023/1024 * 255 / 128 moved
    // about 254 texels; shifted 32 places up, nothing is left in the 24 bits.
    const int past = run(0xFF, kMtx0, 1023, 49, false);
    check(past == 0, "indirect: a matrix scale of 2^32 leaves no offset, not the offset unscaled (" + std::to_string(past) + ", want 0)");
    // GX_ITF_5: the offset is a component's low 5 bits (0x21: 1), the bump alpha the 3 above; 0.5 * 1 * 2^4 = 8 texels.
    const int five = run(0x21, kMtx0 | (1u << 2), 512, 21, false);
    check(five == 0x80, "indirect: the 5-bit format offsets by the low 5 bits (" + std::to_string(five) + ", want 128)");
    // The S dynamic matrix (5) of matrix 0's scale 2^2: the coordinate plus about 4 times itself, the
    // level of detail about 2.3 (level 2, grey); with utc_lod (bit 19), from the unmodified coordinate (level 0, white).
    const int warped = run(0xFF, 5u << 9, 0, 19, true);
    const int utc = run(0xFF, (5u << 9) | (1u << 19), 0, 19, true);
    check(warped != 255 && utc == 255, "indirect: utc_lod takes the level of detail from the unmodified coordinate (" + std::to_string(warped) +
                                           " without, " + std::to_string(utc) + " with; want not 255, then 255)");
}

// Two copies to one address in a frame, each drawn from after it is made: the first is given up
// with the frame (released), so its image takes the second (renderer.cpp's plan_copy_reuse). Each
// draw still shows its own copy, and the frame makes one image for both, not two. (48x40: a size
// no spare from the cases before has.)
void copies_reused_in_frame(Target& t, Gx& g) {
    const auto copy_rg8 = [&](uint32_t src_x) {
        g.BP(0x49, src_x), g.BP(0x4A, 47u | (39u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 48 * 32 / 4 / 32);
        const uint32_t cmd = 7u << 3;                     // RG8
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
    };
    const auto sampled = [&](float x0, float x1, float z) {
        g.texture(kCopyTex, 48, 40, 3);                   // sampled as IA8: intensity from red
        g.color_from(8, 4);
        quad(g, x0, 0, x1, 528, z, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
    };
    const uint64_t made0 = gx::recorder_stats().images_made.load();
    quad(g, 0, 0, 640, 528, -0.5f, 0x40, 0x80, 0xC0);
    copy_rg8(0);
    sampled(0, 320, -0.4f);
    quad(g, 320, 0, 640, 528, -0.3f, 0xA0, 0x80, 0xC0);
    copy_rg8(400);
    sampled(320, 640, -0.2f);
    const auto px = t.finish(g);
    const uint64_t made = gx::recorder_stats().images_made.load() - made0;
    const uint8_t *left = at(px, 160, 264), *right = at(px, 480, 264);
    check(near(left, 0x40, 0x40, 0x40) && near(right, 0xA0, 0xA0, 0xA0),
          "two copies to one address in a frame: each draw shows its own (0x40 | 0xA0): " + rgb(left) + " | " + rgb(right));
    check(made == 1, "... and the frame made one image for both: " + std::to_string(made));
}

// A texture with an EFB copy over part of it (a Mii's face with its eyes and mouth, Boxing), the
// copy made again in its place each frame with another picture: the texture isn't decoded again,
// the new copy is drawn over its picture as it is (texture.cpp's recompose), and the pixels show
// the new copy over the memory. The game writing beside the texture in a page they share has only
// that part hashed again; writing the texture's own bytes has it decoded again from memory.
// (64x64 IA8 at 0x003A0100: a first page shared with the bytes before it, a whole page, a last
// page shared. The copy, RG8 16x16, at its fifth tile row and column, 512 bytes a row.)
void composite_drawn_again(Target& t, Gx& g) {
    constexpr uint32_t kFace = 0x003A0100u, kRow = 64 / 4 * 32, kAt = kFace + 4 * kRow + 4 * 32;
    uint8_t* const memory = rt::guest_ptr(0x80000000u | kFace);
    std::memset(memory - 0x100, 0x55, 0x100);
    std::memset(memory, 0x20, 64 * 64 * 2);
    gx::RecorderStats& st = gx::recorder_stats();
    struct Drawn {
        std::vector<uint8_t> px;
        uint64_t decoded, recomposed, hashed;
    };
    const auto frame_with_copy = [&](uint8_t red) {
        const uint64_t decoded = st.textures_decoded.load(), recomposed = st.recomposed.load(), hashed = st.hashed_bytes.load();
        quad(g, 0, 0, 640, 528, -0.5f, red, 0x80, 0xC0);
        g.BP(0x49, 0), g.BP(0x4A, 15u | (15u << 10));
        g.BP(0x4B, kAt >> 5), g.BP(0x4D, kRow / 32);
        const uint32_t cmd = 7u << 3;                     // RG8
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
        g.texture(kFace, 64, 64, 3);                      // IA8: intensity from the copy's red
        g.color_from(8, 4);
        quad(g, 0, 0, 640, 528, -0.25f, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
        Drawn d{t.finish(g), 0, 0, 0};
        d.decoded = st.textures_decoded.load() - decoded, d.recomposed = st.recomposed.load() - recomposed;
        d.hashed = st.hashed_bytes.load() - hashed;
        return d;
    };
    // (Texel (24, 24) is under the copy: pixel (240, 198); texel (48, 48) and (2, 2) aren't.)
    const Drawn first = frame_with_copy(0x40);
    memory[-0x80] = 0x66;                                 // beside it, in its first page
    const Drawn again = frame_with_copy(0xA0);
    std::memset(memory, 0xE0, 32);                        // its first tile, by the CPU
    const Drawn written = frame_with_copy(0x60);
    check(near(at(first.px, 240, 198), 0x40, 0x40, 0x40) && near(at(first.px, 480, 400), 0x20, 0x20, 0x20),
          "a copy over a texture is drawn over its memory: " + rgb(at(first.px, 240, 198)) + " | " + rgb(at(first.px, 480, 400)));
    check(near(at(again.px, 240, 198), 0xA0, 0xA0, 0xA0) && near(at(again.px, 480, 400), 0x20, 0x20, 0x20) &&
              near(at(again.px, 20, 16), 0x20, 0x20, 0x20),
          "the copy made again in its place with another picture is drawn over the texture's picture (0xA0 over 0x20): " +
              rgb(at(again.px, 240, 198)) + " | " + rgb(at(again.px, 480, 400)) + " | " + rgb(at(again.px, 20, 16)));
    check(again.decoded == 0 && again.recomposed == 1,
          "... without decoding it again (decoded " + std::to_string(again.decoded) + ", drawn again " + std::to_string(again.recomposed) + ")");
    if (gx::texture_watch_on())
        check(again.hashed < 64 * 64 * 2, "... the write beside it in a page they share hashing only that part again (" +
                                              std::to_string(again.hashed) + " bytes, the texture is 8192)");
    check(written.decoded == 1 && near(at(written.px, 20, 16), 0xE0, 0xE0, 0xE0) && near(at(written.px, 240, 198), 0x60, 0x60, 0x60) &&
              near(at(written.px, 480, 400), 0x20, 0x20, 0x20),
          "the texture's own memory written, it is decoded again under the copy: " + std::to_string(written.decoded) + ", " +
              rgb(at(written.px, 20, 16)) + " | " + rgb(at(written.px, 240, 198)) + " | " + rgb(at(written.px, 480, 400)));
}

// ---- pictures between frames (interp.hpp; Mario Kart's render_test cases)

// A perspective projection for the scenes below: x and y of a point ten units ahead reach the
// picture's edge at 5; near 1, far 400 (the cut and jump rules are in shares of the far
// distance: a camera step over 1.56 here is a cut, a model's over 3.1 a jump).
void perspective(Gx& g) {
    g.XFf(0x1020, 2.0f), g.XFf(0x1021, 0.0f), g.XFf(0x1022, 2.0f), g.XFf(0x1023, 0.0f);
    g.XFf(0x1024, -1.0f / 399.0f), g.XFf(0x1025, -400.0f / 399.0f), g.XF(0x1026, 0);
}
struct Mat {
    float m[12];
};
Mat camera_at(float x) { return {{1, 0, 0, -x, 0, 1, 0, 0, 0, 0, 1, 0}}; }
// A model turned `degrees` about the axis towards the camera, at (x, y) ten units ahead.
Mat model_at(float x, float y, float degrees = 0) {
    const float a = degrees * 3.14159265f / 180.0f, c = std::cos(a), s = std::sin(a);
    return {{c, -s, 0, x, s, c, 0, y, 0, 0, 1, -10}};
}
// A white rectangle (half sizes w, h) drawn with the model matrix under the view, its load
// tagged `tag` as the native loader tags it (gpu.cpp hands the recorder the same).
void object(Gx& g, const Mat& view, const Mat& model, uint32_t tag, float w = 0.25f, float h = 0.25f) {
    Mat mv = model;
    for (int r = 0; r < 3; ++r) mv.m[4 * r + 3] += view.m[4 * r + 3];  // the cameras here only move
    for (unsigned i = 0; i < 12; ++i) g.xf[i] = f2u(mv.m[i]);
    gx::xf_changed(0, 12);
    gx::matrix_loaded(0, g.xf, tag, view.m);
    quad(g, -w, h, w, -h, 0, 255, 255, 255);
}
// Vertices decoded on the GPU (RP_GPU_VERTICES=1: gx::set_gpu_vertices, decode.comp): quads drawn
// in perspective from indexed arrays (position f32, colour RGBA8, UV f32, by 8-bit indices: one of
// the recorder's common layouts) give the same pictures as the CPU's decoder, byte for byte. In
// the first frame the colours of the first quad are rewritten after it is drawn, and a third quad
// then reads them: the first keeps its old colour (the page as it was when it was drawn), the third
// has the new one (a page written after the frame took it: the CPU decodes what reads it next). In
// the second frame the first quad reads the new colour (the page copied again). Again with the
// device's storage-buffer range taken as 64 bytes (rp::set_decode_range_for_tests): the frames'
// runs, past it, decoded on the CPU by the renderer, to the same pictures.
void gpu_vertices(Target& t, Gx& g) {
    constexpr uint32_t kPos = 0x00A00000u, kCol = 0x00A01000u, kUv = 0x00A02000u;  // a page each
    const auto store = [](uint32_t address, const void* from, size_t bytes) {
        std::memcpy(rt::guest_ptr(0x80000000u | address), from, bytes);
    };
    const auto colour = [&](unsigned first, uint8_t r, uint8_t gr, uint8_t b) {
        for (unsigned i = first; i < first + 4; ++i) {
            const uint8_t c[4] = {r, gr, b, 255};
            store(kCol + 4 * i, c, 4);
        }
    };
    const auto set_up = [&] {
        perspective(g);
        for (uint32_t i = 0; i < 12; ++i) g.XFf(i, i % 5 == 0 ? 1.0f : 0.0f);  // position matrix 0: identity
        g.CP(0x50, (2u << 9) | (2u << 13));  // position and colour 0 by 8-bit indices
        g.CP(0x60, 2u);                      // texture coordinate 0 too
        g.CP(0x70, 1u | (4u << 1) | (5u << 14) | (1u << 21) | (4u << 22));
        g.CP(0xA0, kPos), g.CP(0xB0, 12), g.CP(0xA2, kCol), g.CP(0xB2, 4), g.CP(0xA4, kUv), g.CP(0xB4, 8);
        // Positions: quad A at the top left, B at the top right, C at the bottom left, ten units ahead.
        const float corners[3][2] = {{-4, 1}, {1, 1}, {-4, -4}};
        for (unsigned q = 0; q < 3; ++q)
            for (unsigned k = 0; k < 4; ++k) {
                const float x = corners[q][0] + ((k == 1 || k == 2) ? 3.0f : 0.0f), y = corners[q][1] + (k >= 2 ? 0.0f : 3.0f);
                std::vector<uint8_t> be;
                put_be32(be, f2u(x)), put_be32(be, f2u(y)), put_be32(be, f2u(-10.0f));
                store(kPos + 12 * (4 * q + k), be.data(), 12);
            }
        std::vector<uint8_t> uv(8 * 12, 0);
        store(kUv, uv.data(), uv.size());
        colour(0, 255, 0, 0), colour(4, 0, 255, 0);  // A's red, B's green
    };
    const auto quad_of = [&](uint8_t pos, uint8_t col) {
        const uint8_t v[12] = {uint8_t(pos), col, 0, uint8_t(pos + 1), uint8_t(col + 1), 0,
                               uint8_t(pos + 2), uint8_t(col + 2), 0, uint8_t(pos + 3), uint8_t(col + 3), 0};
        gx::record_primitive(g.regs(), 0x80, v, 4);
    };
    std::vector<uint8_t> pictures[3][2];
    uint64_t on_gpu = 0, on_cpu = 0, left = 0;
    for (int gpu = 0; gpu < 3; ++gpu) {
        gx::set_gpu_vertices(gpu != 0);
        rp::set_decode_range_for_tests(gpu == 2 ? 64 : 0);
        set_up();
        const uint64_t before = gx::recorder_stats().gpu_vertices.load(), cpu_before = gx::recorder_stats().cpu_fallback_vertices.load();
        quad_of(0, 0), quad_of(4, 4);
        colour(0, 0, 0, 255);  // A's colours now blue
        quad_of(8, 0);
        pictures[gpu][0] = t.end_frame(g, false);
        quad_of(0, 0);
        pictures[gpu][1] = t.end_frame(g, false);
        if (gpu == 1) on_gpu = gx::recorder_stats().gpu_vertices.load() - before;
        if (gpu == 2)  // (the colours' page, written in each of three frames in a row, is no longer watched but copied and compared)
            on_cpu = gx::recorder_stats().cpu_fallback_vertices.load() - cpu_before, left = gx::recorder_stats().gpu_vertices.load() - before;
    }
    gx::set_gpu_vertices(false);
    rp::set_decode_range_for_tests(0);
    const auto& a = pictures[1][0];
    // (RP_FULL_VERTICES=1, the full layout for every draw: none, as the GPU decodes only the compact one.)
    const char* full = std::getenv("RP_FULL_VERTICES");
    const bool compact = !(full && *full && *full != '0');
    check(compact ? on_gpu == 12 : on_gpu == 0, "GPU vertices: the recorder left the vertices it could to the GPU (" + std::to_string(on_gpu) + ")");
    check(near(at(a, 160, 130), 255, 0, 0) && near(at(a, 480, 130), 0, 255, 0) && near(at(a, 160, 400), 0, 0, 255),
          "GPU vertices: the first quad keeps its colour, the third reads the rewritten one (" + rgb(at(a, 160, 130)) + " | " +
              rgb(at(a, 480, 130)) + " | " + rgb(at(a, 160, 400)) + ")");
    check(near(at(pictures[1][1], 160, 130), 0, 0, 255), "GPU vertices: the next frame reads the page again (" + rgb(at(pictures[1][1], 160, 130)) + ")");
    check(pictures[0][0] == pictures[1][0] && pictures[0][1] == pictures[1][1], "GPU vertices: the same pictures as the CPU's decoder");
    check(compact ? on_cpu > 0 && on_cpu == left : on_cpu == 0,
          "GPU vertices: past the device's storage-buffer range the renderer decodes the runs on the CPU (" + std::to_string(on_cpu) + " of " +
              std::to_string(left) + ")");
    check(pictures[0][0] == pictures[2][0] && pictures[0][1] == pictures[2][1], "GPU vertices: the CPU's fallback gives the same pictures");
}

// Pages written while the GPU decodes from them (RP_GPU_VERTICES=1): a frame's copy of a page keeps
// serving the primitives whose own bytes in it are unchanged. In the first frame quad A is drawn,
// then colours beside its own (C's) are written in the same page, then B (whose colours weren't
// written) and C are drawn: A and B are the GPU's, C (its bytes changed since the frame copied the
// page) the CPU's, in its new colour. Then in five frames the page is written beside A's and B's
// colours before they're drawn: after three in a row it is no longer watched, and A and B stay the
// GPU's (copied as the frame first reads the page, their bytes compared). The pictures are the CPU
// decoder's, byte for byte.
void gpu_pages(Target& t, Gx& g) {
    constexpr uint32_t kPos = 0x00A40000u, kCol = 0x00A41000u, kUv = 0x00A42000u;  // a page each
    const auto store = [](uint32_t address, const void* from, size_t bytes) {
        std::memcpy(rt::guest_ptr(0x80000000u | address), from, bytes);
    };
    const auto colour = [&](unsigned first, uint8_t r, uint8_t gr, uint8_t b) {
        for (unsigned i = first; i < first + 4; ++i) {
            const uint8_t c[4] = {r, gr, b, 255};
            store(kCol + 4 * i, c, 4);
        }
    };
    const auto set_up = [&] {
        perspective(g);
        for (uint32_t i = 0; i < 12; ++i) g.XFf(i, i % 5 == 0 ? 1.0f : 0.0f);
        g.CP(0x50, (2u << 9) | (2u << 13));  // position and colour 0 by 8-bit indices
        g.CP(0x60, 2u);                      // texture coordinate 0 too
        g.CP(0x70, 1u | (4u << 1) | (5u << 14) | (1u << 21) | (4u << 22));
        g.CP(0xA0, kPos), g.CP(0xB0, 12), g.CP(0xA2, kCol), g.CP(0xB2, 4), g.CP(0xA4, kUv), g.CP(0xB4, 8);
        const float corners[3][2] = {{-4, 1}, {1, 1}, {-4, -4}};  // A top left, B top right, C bottom left
        for (unsigned q = 0; q < 3; ++q)
            for (unsigned k = 0; k < 4; ++k) {
                const float x = corners[q][0] + ((k == 1 || k == 2) ? 3.0f : 0.0f), y = corners[q][1] + (k >= 2 ? 0.0f : 3.0f);
                std::vector<uint8_t> be;
                put_be32(be, f2u(x)), put_be32(be, f2u(y)), put_be32(be, f2u(-10.0f));
                store(kPos + 12 * (4 * q + k), be.data(), 12);
            }
        std::vector<uint8_t> uv(8 * 12, 0);
        store(kUv, uv.data(), uv.size());
        colour(0, 255, 0, 0), colour(4, 0, 255, 0), colour(8, 255, 255, 0);  // A red, B green, C yellow
    };
    const auto quad_of = [&](uint8_t pos, uint8_t col) {
        const uint8_t v[12] = {uint8_t(pos), col, 0, uint8_t(pos + 1), uint8_t(col + 1), 0,
                               uint8_t(pos + 2), uint8_t(col + 2), 0, uint8_t(pos + 3), uint8_t(col + 3), 0};
        gx::record_primitive(g.regs(), 0x80, v, 4);
    };
    constexpr unsigned kFrames = 6;
    std::vector<uint8_t> pictures[2][kFrames];
    uint64_t on_gpu = 0, compared = 0, unwatched = 0;
    for (int gpu = 0; gpu < 2; ++gpu) {
        gx::set_gpu_vertices(gpu != 0);
        set_up();
        const auto& st = gx::recorder_stats();
        const uint64_t v0 = st.gpu_vertices.load(), c0 = st.pages_compared.load(), u0 = st.pages_volatile.load();
        quad_of(0, 0);
        colour(8, 0, 0, 255);  // C's colours blue, beside A's and B's
        quad_of(4, 4), quad_of(8, 8);
        pictures[gpu][0] = t.end_frame(g, false);
        for (unsigned k = 1; k < kFrames; ++k) {
            colour(12, uint8_t(k), 0, 0);  // (colours no quad reads)
            quad_of(0, 0), quad_of(4, 4);
            pictures[gpu][k] = t.end_frame(g, false);
        }
        if (gpu) on_gpu = st.gpu_vertices.load() - v0, compared = st.pages_compared.load() - c0, unwatched = st.pages_volatile.load() - u0;
    }
    gx::set_gpu_vertices(false);
    const char* full = std::getenv("RP_FULL_VERTICES");
    const bool compact = !(full && *full && *full != '0');
    if (compact && gx::texture_watch_on()) {
        check(on_gpu == 8 * kFrames, "GPU pages: A and B the GPU's in every frame, C (its colours written) the CPU's (" + std::to_string(on_gpu) +
                                         " vertices)");
        check(unwatched == 1 && compared > 0, "GPU pages: the page written in every frame unwatched, its primitives' bytes compared (" +
                                                  std::to_string(unwatched) + " unwatched, " + std::to_string(compared) + " compared)");
    }
    const auto& a = pictures[1][0];
    check(near(at(a, 160, 130), 255, 0, 0) && near(at(a, 480, 130), 0, 255, 0) && near(at(a, 160, 400), 0, 0, 255),
          "GPU pages: A and B keep their colours, C reads its new one (" + rgb(at(a, 160, 130)) + " | " + rgb(at(a, 480, 130)) + " | " +
              rgb(at(a, 160, 400)) + ")");
    bool same = true;
    for (unsigned k = 0; k < kFrames; ++k) same = same && pictures[0][k] == pictures[1][k];
    check(same, "GPU pages: the same pictures as the CPU's decoder");
}

// Display lists' index ranges kept for the GPU's decoding (gx::begin_list): a quad by 16-bit indices
// read from a "list" in guest memory, called in three frames. Its index ranges are worked out in the
// first and kept in the third; between the first two its colour indices are rewritten to point a page
// further on (another colour), which a range kept from before would leave the GPU without: the list's
// generation changes with the write, so the second frame works its ranges out again and shows the new
// colour. The pictures are the CPU decoder's.
void gpu_list_ranges(Target& t, Gx& g) {
    constexpr uint32_t kPos = 0x00A20000u, kCol = 0x00A21000u, kUv = 0x00A23000u, kList = 0x00A24000u;
    const auto store = [](uint32_t address, const void* from, size_t bytes) {
        std::memcpy(rt::guest_ptr(0x80000000u | address), from, bytes);
    };
    const auto list_of = [&](uint16_t col) {  // the quad: position, colour and UV indices, 16-bit each
        std::vector<uint8_t> v;
        for (uint16_t k = 0; k < 4; ++k) {
            const uint16_t ix[3] = {k, uint16_t(col + k), 0};
            for (const uint16_t i : ix) v.push_back(uint8_t(i >> 8)), v.push_back(uint8_t(i));
        }
        v.resize(32, 0);
        store(kList, v.data(), v.size());
    };
    const auto set_up = [&] {
        perspective(g);
        for (uint32_t i = 0; i < 12; ++i) g.XFf(i, i % 5 == 0 ? 1.0f : 0.0f);
        g.CP(0x50, (3u << 9) | (3u << 13));  // position and colour 0 by 16-bit indices
        g.CP(0x60, 3u);                      // texture coordinate 0 too
        g.CP(0x70, 1u | (4u << 1) | (5u << 14) | (1u << 21) | (4u << 22));
        g.CP(0xA0, kPos), g.CP(0xB0, 12), g.CP(0xA2, kCol), g.CP(0xB2, 4), g.CP(0xA4, kUv), g.CP(0xB4, 8);
        for (unsigned k = 0; k < 4; ++k) {
            const float x = -2.0f + ((k == 1 || k == 2) ? 4.0f : 0.0f), y = -2.0f + (k >= 2 ? 0.0f : 4.0f);
            std::vector<uint8_t> be;
            put_be32(be, f2u(x)), put_be32(be, f2u(y)), put_be32(be, f2u(-10.0f));
            store(kPos + 12 * k, be.data(), 12);
        }
        std::vector<uint8_t> uv(8, 0);
        store(kUv, uv.data(), uv.size());
        for (unsigned i = 0; i < 4; ++i) {
            const uint8_t red[4] = {255, 0, 0, 255}, blue[4] = {0, 0, 255, 255};
            store(kCol + 4 * i, red, 4), store(kCol + 0x1000 + 4 * i, blue, 4);  // indices 0-3 red, 1024-1027 blue
        }
        list_of(0);
    };
    const auto call = [&] {
        const uint8_t* bytes = rt::guest_ptr(0x80000000u | kList);
        gx::begin_list(bytes, kList, 32, gx::kListInMemory);
        gx::record_primitive(g.regs(), 0x80, bytes, 4);
        gx::end_list();
    };
    std::vector<uint8_t> pictures[2][3];
    uint64_t kept = 0, made = 0, on_gpu = 0;
    for (int gpu = 0; gpu < 2; ++gpu) {
        gx::set_gpu_vertices(gpu != 0);
        set_up();
        const auto& st = gx::recorder_stats();
        const uint64_t k0 = st.scans_kept.load(), m0 = st.scans_made.load(), v0 = st.gpu_vertices.load();
        call();
        pictures[gpu][0] = t.end_frame(g, false);
        list_of(1024);  // (the list's page written: its generation changes)
        call();
        pictures[gpu][1] = t.end_frame(g, false);
        call();
        pictures[gpu][2] = t.end_frame(g, false);
        if (gpu) kept = st.scans_kept.load() - k0, made = st.scans_made.load() - m0, on_gpu = st.gpu_vertices.load() - v0;
    }
    gx::set_gpu_vertices(false);
    const char* full = std::getenv("RP_FULL_VERTICES");
    const bool compact = !(full && *full && *full != '0');
    if (compact && gx::texture_watch_on()) {
        check(on_gpu == 12, "GPU list ranges: the list's quads left to the GPU (" + std::to_string(on_gpu) + ")");
        check(made == 2 && kept == 1, "GPU list ranges: worked out in the first two frames, kept in the third (" + std::to_string(made) +
                                          " worked out, " + std::to_string(kept) + " kept)");
    }
    check(near(at(pictures[1][0], 320, 264), 255, 0, 0) && near(at(pictures[1][1], 320, 264), 0, 0, 255) &&
              near(at(pictures[1][2], 320, 264), 0, 0, 255),
          "GPU list ranges: the rewritten list's colour is read (" + rgb(at(pictures[1][0], 320, 264)) + " | " +
              rgb(at(pictures[1][1], 320, 264)) + " | " + rgb(at(pictures[1][2], 320, 264)) + ")");
    for (int k = 0; k < 3; ++k) check(pictures[0][k] == pictures[1][k], "GPU list ranges: the same pictures as the CPU's decoder");
}

// The GPU's decode of layouts the CPU has no decoder of its own for (kFused): a quad with its
// position and texture coordinate as direct data in the vertex (f32 xyz, s16 pair) and its colour
// by an 8-bit index, and one by indices in a layout kFused lacks (position by 16-bit indices, colour
// and an s16 texture coordinate by 8-bit ones). Both are left to the GPU and give the CPU's pictures,
// byte for byte, each quad its own colours.
void gpu_layouts(Target& t, Gx& g) {
    constexpr uint32_t kPos = 0x00A30000u, kCol = 0x00A31000u, kUv = 0x00A32000u;
    const auto store = [](uint32_t address, const void* from, size_t bytes) {
        std::memcpy(rt::guest_ptr(0x80000000u | address), from, bytes);
    };
    const auto corner = [](unsigned k, float x0, std::vector<uint8_t>& be) {
        const float x = x0 + ((k == 1 || k == 2) ? 3.0f : 0.0f), y = -1.5f + (k >= 2 ? 0.0f : 3.0f);
        put_be32(be, f2u(x)), put_be32(be, f2u(y)), put_be32(be, f2u(-10.0f));
    };
    const auto set_up = [&] {
        perspective(g);
        for (uint32_t i = 0; i < 12; ++i) g.XFf(i, i % 5 == 0 ? 1.0f : 0.0f);
        // Colours: 0-3 red to yellow, 4-7 green to cyan (each vertex its own).
        for (unsigned i = 0; i < 8; ++i) {
            const uint8_t c[4] = {uint8_t(i < 4 ? 255 : 0), uint8_t(i < 4 ? 60 * i : 255), uint8_t(i < 4 ? 0 : 60 * (i - 4)), 255};
            store(kCol + 4 * i, c, 4);
        }
        for (unsigned k = 0; k < 4; ++k) {  // the second quad's positions
            std::vector<uint8_t> be;
            corner(k, 1.0f, be);
            store(kPos + 12 * k, be.data(), 12);
        }
        std::vector<uint8_t> uv(4 * 4, 0);
        store(kUv, uv.data(), uv.size());
        g.CP(0xA0, kPos), g.CP(0xB0, 12), g.CP(0xA2, kCol), g.CP(0xB2, 4), g.CP(0xA4, kUv), g.CP(0xB4, 4);
    };
    const auto draw = [&] {
        // Direct position and texture coordinate, colour by an 8-bit index: 17 bytes a vertex.
        g.CP(0x50, (1u << 9) | (2u << 13)), g.CP(0x60, 1u);
        g.CP(0x70, 1u | (4u << 1) | (5u << 14) | (1u << 21) | (3u << 22));
        std::vector<uint8_t> v;
        for (unsigned k = 0; k < 4; ++k) {
            corner(k, -4.0f, v);
            v.push_back(uint8_t(k));
            v.push_back(0), v.push_back(0), v.push_back(0), v.push_back(0);
        }
        gx::record_primitive(g.regs(), 0x80, v.data(), 4);
        // Position by a 16-bit index, colour and texture coordinate (s16) by 8-bit ones: 4 bytes a vertex.
        g.CP(0x50, (3u << 9) | (2u << 13)), g.CP(0x60, 2u);
        const uint8_t w[16] = {0, 0, 4, 0, 0, 1, 5, 1, 0, 2, 6, 2, 0, 3, 7, 3};
        gx::record_primitive(g.regs(), 0x80, w, 4);
    };
    std::vector<uint8_t> pictures[2];
    uint64_t on_gpu = 0;
    for (int gpu = 0; gpu < 2; ++gpu) {
        gx::set_gpu_vertices(gpu != 0);
        set_up();
        const uint64_t before = gx::recorder_stats().gpu_vertices.load();
        draw();
        pictures[gpu] = t.end_frame(g, false);
        if (gpu) on_gpu = gx::recorder_stats().gpu_vertices.load() - before;
    }
    gx::set_gpu_vertices(false);
    const char* full = std::getenv("RP_FULL_VERTICES");
    const bool compact = !(full && *full && *full != '0');
    if (gx::texture_watch_on())
        check(compact ? on_gpu == 8 : on_gpu == 0, "GPU layouts: direct data and a layout without a CPU decoder of its own left to the GPU (" +
                                                       std::to_string(on_gpu) + " of 8)");
    const auto& a = pictures[1];
    check(at(a, 120, 264)[0] > 200 && at(a, 120, 264)[2] < 40 && at(a, 520, 264)[1] > 200 && at(a, 520, 264)[0] < 40,
          "GPU layouts: each quad drawn in its own colours (" + rgb(at(a, 120, 264)) + " | " + rgb(at(a, 520, 264)) + ")");
    check(pictures[0] == pictures[1], "GPU layouts: the same pictures as the CPU's decoder");
}

// The same two copies in frames kept for pictures between them, and a third to the address after
// them, with a model moving so the pictures are drawn: the second copy still takes the first's
// image, and the third (kept with the frame) takes it too. A picture, which draws the frame's
// draws again, makes the first two again where the frame made them, into images of its own, so
// its left half still shows the first copy, not the second (0x40, not 0xA0), and the next frame
// still finds the third as the frame made it (0x40), not overwritten by a picture's second
// (0xA0). (56x40: a size no spare from the cases before has.)
void copies_reused_between_frames(Target& t, Gx& g) {
    const auto copy_rg8 = [&](uint32_t src_x) {
        g.BP(0x49, src_x), g.BP(0x4A, 55u | (39u << 10));
        g.BP(0x4B, kCopyTex >> 5), g.BP(0x4D, 56 * 32 / 4 / 32);
        const uint32_t cmd = 7u << 3;  // RG8
        g.BP(0x52, cmd);
        gx::record_copy(g.regs(), cmd);
    };
    const auto sampled = [&](float x0, float x1, float z) {
        g.texture(kCopyTex, 56, 40, 3);
        g.color_from(8, 4);
        quad(g, x0, 0, x1, 528, z, 255, 255, 255, true);
        g.no_texture();
        g.color_from(10, 5);
    };
    const auto frame = [&](int n) {
        g.setup();
        for (unsigned i = 0; i < 12; ++i) g.xf[i] = f2u(i % 5 == 0 ? 1.0f : 0.0f);  // (the model's matrix before: identity again)
        gx::xf_changed(0, 12);
        quad(g, 0, 0, 640, 528, -0.5f, 0x40, 0x80, 0xC0);
        copy_rg8(0);
        sampled(0, 320, -0.4f);
        quad(g, 320, 0, 640, 528, -0.3f, 0xA0, 0x80, 0xC0);
        copy_rg8(400);
        sampled(320, 640, -0.2f);
        // A third copy to the address, sampled by nothing in the frame, gives up the second within
        // the frame too; the frame keeps it.
        copy_rg8(200);
        perspective(g);
        object(g, camera_at(0), model_at(n ? -1.0f : -2.0f, 3.0f), 0x80100000u);
        return t.end_frame(g, true);
    };
    g.setup();
    t.end_frame(g, true);
    const uint64_t made0 = gx::recorder_stats().images_made.load();
    frame(0);
    const uint64_t made = gx::recorder_stats().images_made.load() - made0;
    const auto b = frame(1);
    const auto one = t.between(1.0f), half = t.between(0.5f);
    check(made == 1, "three copies to one address in a frame kept for pictures between: all three take one image: " +
                         std::to_string(made) + " images (1)");
    if (one.empty() || half.empty()) return check(false, "no picture between the frames with copies reused");
    check(one == b, "... the picture at phase 1 is the frame's own, pixel for pixel, its copies made again");
    const uint8_t *left = at(half, 160, 450), *right = at(half, 480, 450);
    check(near(left, 0x40, 0x40, 0x40) && near(right, 0xA0, 0xA0, 0xA0),
          "... and half way each draw shows its own copy (0x40 | 0xA0): " + rgb(left) + " | " + rgb(right));
    // The frame after samples the kept copy before making any.
    g.setup();
    for (unsigned i = 0; i < 12; ++i) g.xf[i] = f2u(i % 5 == 0 ? 1.0f : 0.0f);  // (the model's matrix: identity again)
    gx::xf_changed(0, 12);
    sampled(0, 640, -0.4f);
    const auto next = t.end_frame(g, true);
    const uint8_t* kept = at(next, 320, 264);
    check(near(kept, 0x40, 0x40, 0x40), "... and the frame after finds the kept copy as made (0x40), no picture's in its image: " + rgb(kept));
    t.renderer.discard_held();
    g.setup();
}

// The middle of what is lit in a window, and its extent.
struct Blob {
    double x = 0, y = 0;
    int n = 0, w = 0, h = 0;
};
Blob blob(const std::vector<uint8_t>& px, int x0, int y0, int x1, int y1) {
    Blob b;
    int lx = 1 << 20, hx = -1, ly = 1 << 20, hy = -1;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            if (at(px, x, y)[0] > 128) b.x += x + 0.5, b.y += y + 0.5, ++b.n, lx = std::min(lx, x), hx = std::max(hx, x), ly = std::min(ly, y), hy = std::max(hy, y);
    if (b.n) b.x /= b.n, b.y /= b.n, b.w = hx - lx + 1, b.h = hy - ly + 1;
    return b;
}
std::string num(double v) {
    char s[32];
    std::snprintf(s, sizeof s, "%.1f", v);
    return s;
}

// Two frames, the camera moving 0.4 to the right between them: an object that
// moves, one that turns 170 degrees, one that jumps, one only in the newer
// frame and one only in the older. Screen x of world x under a camera at e:
// 320 + 64 (x - e). `clearing`: the frames end by clearing the EFB; else the
// renderer keeps what each started from (a game may leave the depth).
void between_frames(Target& t, Gx& g, bool clearing) {
    const std::string how = clearing ? "" : " (frames that don't clear)";
    const auto frame = [&](int n) {
        perspective(g);
        const Mat cam = camera_at(n ? 0.4f : 0.0f);
        object(g, cam, model_at(n ? -1.0f : -2.0f, 3.0f), 0x80100000u);              // moves one unit
        object(g, cam, model_at(2.0f, 3.0f, n ? 170.0f : 0.0f), 0x80100040u, 0.5f, 0.05f);  // a bar, turning
        object(g, cam, model_at(n ? 3.0f : -3.0f, -1.5f), 0x80100080u);              // jumps six units
        if (n) object(g, cam, model_at(0.0f, -3.5f), 0x801000C0u);                   // new in the second frame
        else object(g, cam, model_at(3.0f, -3.5f), 0x80100100u);                     // gone from the second
        return t.end_frame(g, true, clearing);
    };
    t.end_frame(g, true, clearing);  // (the frame before the first ends as the others do)
    const auto a = frame(0), b = frame(1);
    const auto& pc = t.renderer.pairing();
    check(pc.paired == 2 && pc.jumped == 1 && pc.alone == 2 && pc.cuts == 0,
          "matrices pair by tag: " + std::to_string(pc.paired) + " paired, " + std::to_string(pc.jumped) + " jumped, " +
              std::to_string(pc.alone) + " alone (2, 1, 2)" + how);
    const auto one = t.between(1.0f), half = t.between(0.5f);
    check(!one.empty() && one == b, "the picture at phase 1 is the frame's own, pixel for pixel" + how);
    if (half.empty()) return check(false, "no picture between the two frames" + how);
    // At 0.5 the camera is at 0.2. The mover is at -1.5: x = 320 + 64 * -1.7 = 211.2 (the frames: 192 and 230.4).
    const Blob mover = blob(half, 100, 20, 300, 130);
    check(std::abs(mover.x - 211.2) < 1.0 && mover.n > 800, "half way, a moving object is half way: x " + num(mover.x) + " (211.2)" + how);
    // The bar is 64 pixels long: at 85 degrees it stands (blending the matrices' entries would leave a speck).
    const Blob bar = blob(half, 380, 20, 520, 150);
    check(bar.h > 45 && bar.w < 20 && std::abs(bar.x - (320 + 64 * 1.8)) < 1.5,
          "half way through a half turn, a bar stands on end: " + std::to_string(bar.w) + " x " + std::to_string(bar.h) + " at x " + num(bar.x) + how);
    // The jumper is where the newer frame has it (3), seen from 0.2: 499.2. Nothing at the place half way.
    const Blob jumper = blob(half, 420, 300, 600, 400), midway = blob(half, 250, 300, 400, 400);
    check(std::abs(jumper.x - 499.2) < 1.0 && midway.n == 0,
          "an object that jumps isn't shown half way: x " + num(jumper.x) + " (499.2), " + std::to_string(midway.n) + " pixels in between" + how);
    // The new object stays put in the world (0) under the blended camera: 307.2. The one that left is gone.
    const Blob fresh = blob(half, 200, 420, 420, 528), gone = blob(half, 440, 420, 640, 528);
    check(std::abs(fresh.x - 307.2) < 1.0 && gone.n == 0, "an object new in the frame stands still in the world, one gone from it isn't drawn: x " +
                                                              num(fresh.x) + " (307.2), " + std::to_string(gone.n) + " pixels of the other" + how);
    // Phase 0 with everything paired is the frame before (the same draws, its matrices).
    const auto pair = [&](int n) {
        perspective(g);
        const Mat cam = camera_at(n ? 0.4f : 0.0f);
        object(g, cam, model_at(n ? -1.0f : -2.0f, 3.0f), 0x80100000u);
        object(g, cam, model_at(2.0f, -2.0f, n ? 50.0f : 0.0f), 0x80100040u, 0.5f, 0.05f);
        return t.end_frame(g, true, clearing);
    };
    const auto a2 = pair(0);
    pair(1);
    check(t.between(0.0f) == a2, "the picture at phase 0 is the frame before, pixel for pixel" + how);
    (void)a;
    // A cut: the camera 30 units away in a tick. No picture between; the caller shows the frame.
    perspective(g);
    object(g, camera_at(30.4f), model_at(30.0f, 0.0f), 0x80100000u);
    t.end_frame(g, true, clearing);
    check(t.between(0.5f).empty() && t.renderer.pairing().cuts == 1, "a camera cut gives no picture between" + how);
    t.renderer.discard_held();
}

// Leaving interpolation or changing filtering invalidates recorded GPU resources
// and old frame history, even if no replacement frame is available yet.
void replay_changes(Target& t, Gx& g) {
    const auto frame = [&](float x, bool held) {
        perspective(g);
        object(g, camera_at(0), model_at(x, 0), 0x80100000u);
        t.end_frame(g, held);
    };
    frame(0, true), frame(0.2f, true);
    check(!t.between(0.5f).empty(), "replay history starts with consecutive frames");
    frame(0.4f, false);
    check(!t.renderer.held() && t.between(0.5f).empty(), "an ordinary frame discards old replay resources");
    frame(0.6f, true);
    check(t.between(0.5f).empty(), "resuming interpolation never blends across a gap in history");
    frame(0.8f, true);
    check(!t.between(0.5f).empty(), "the next consecutive frame resumes interpolation");
    t.renderer.discard_held();
    check(!t.renderer.held() && t.between(0.5f).empty(), "a mode change clears replay before a new frame arrives");
    frame(1.0f, true), frame(1.2f, true);
    check(!t.between(0.5f).empty(), "replay is ready before changing filtering");
    t.renderer.set_anisotropy(2);
    check(!t.renderer.held() && t.between(0.5f).empty(), "changing filtering discards descriptors using destroyed samplers");
    t.renderer.set_anisotropy(1);
    frame(1.4f, true), frame(1.6f, true);
    check(!t.between(0.5f).empty(), "replay is ready before changing the LOD bias");
    t.renderer.set_lod_bias(-0.5f);
    check(!t.renderer.held() && t.between(0.5f).empty(), "a new LOD bias discards descriptors using destroyed samplers");
    t.renderer.set_lod_bias(0.0f);
}

// The phase of each picture presented between two frames (interp::phase), as main.cpp's loop
// asks for it.
void phases() {
    interp::set_frame_rate(rp::FrameRate::display, 120.0);
    const double tick = 1e9 / 60.0;
    check(std::fabs(interp::phase(0, uint64_t(tick / 2)) - 0.5) < 1e-9 && interp::phase(0, uint64_t(tick)) == 1.0,
          "at 120 Hz, the pictures are at phases 1/2 and 1");
    check(interp::phase(0, uint64_t(3 * tick)) == 1.0 && interp::phase(1000, 0) == 1.0 / 64.0, "phases stay between 1/64 and 1");
    interp::set_frame_rate(rp::FrameRate::display, 144.0);
    check(std::fabs(interp::phase(0, uint64_t(tick * 0.3)) - 0.3) < 1e-6, "at 144 Hz, where the time says");
    check(!interp::between_frames(), "without the tagged loader in the build, no pictures between are offered");
    interp::set_frame_rate(rp::FrameRate::original, 0);
}

const rt::FunctionEntry kNoFunctions[] = {{0x80004000u, [](rt::Cpu&) {}}};

// wiiplay_render_test --pack-test: texture packs (texture.hpp), without a GPU. Names: the same bytes
// give the same name, another palette or format another; names read back. PNG files round trip.
// Then through the texture cache: textures dumped once each, as decoded; a replacement in a folder
// of the load folder drawn in its texture's place once read (the original until then), with its
// mip levels and LOD shift; the folder read again (files added, edited, removed: only those textures
// made again); a place whose texture changes every frame no longer dumped; packs off, the original again.
int pack_test() {
    namespace fs = std::filesystem;
    // Names.
    std::vector<uint8_t> bytes(512), palette_a(32), palette_b(32);
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = uint8_t(i * 7 + 3);
    for (size_t i = 0; i < palette_a.size(); ++i) palette_a[i] = uint8_t(i), palette_b[i] = uint8_t(i);
    palette_b[5] ^= 0x10;
    const gx::PackId a = gx::pack_id(8, 32, 32, 1, bytes.data(), bytes.size(), palette_a.data(), 32, 2);
    const gx::PackId a2 = gx::pack_id(8, 32, 32, 1, std::vector<uint8_t>(bytes).data(), bytes.size(), std::vector<uint8_t>(palette_a).data(), 32, 2);
    const gx::PackId b = gx::pack_id(8, 32, 32, 1, bytes.data(), bytes.size(), palette_b.data(), 32, 2);
    const gx::PackId b_format = gx::pack_id(8, 32, 32, 1, bytes.data(), bytes.size(), palette_a.data(), 32, 1);
    check(a == a2 && gx::pack_name(a, 8, 32, 32) == gx::pack_name(a2, 8, 32, 32), "packs: the same bytes and palette, the same name");
    check(a.texture == b.texture && a.palette != b.palette && gx::pack_name(a, 8, 32, 32) != gx::pack_name(b, 8, 32, 32),
          "packs: another palette, another name (" + gx::pack_name(a, 8, 32, 32) + ", " + gx::pack_name(b, 8, 32, 32) + ")");
    check(a.palette != b_format.palette, "packs: the palette's format counts");
    const gx::PackId i8 = gx::pack_id(1, 32, 16, 1, bytes.data(), bytes.size(), nullptr, 0, 0);
    check(i8.texture != a.texture && i8.palette == 0 && gx::pack_id(1, 16, 32, 1, bytes.data(), bytes.size(), nullptr, 0, 0).texture != i8.texture &&
              gx::pack_id(1, 32, 16, 2, bytes.data(), bytes.size(), nullptr, 0, 0).texture != i8.texture,
          "packs: the format, the shape and the level count count");
    bytes[300] ^= 1;
    check(gx::pack_id(1, 32, 16, 1, bytes.data(), bytes.size(), nullptr, 0, 0).texture != i8.texture, "packs: one bit of the data counts");
    bytes[300] ^= 1;
    // Fixed values: the names are a file format (texture.hpp: pack_id never changes).
    const std::string fixed = gx::pack_name(i8, 1, 32, 16);
    std::printf("     (the fixed name: %s)\n", fixed.c_str());
    check(fixed == "d78e48d37721e809_I8_32x16.png", "packs: the hash is the one it always was (" + fixed + ")");
    gx::PackId parsed;
    const std::string name_a = gx::pack_name(a, 8, 32, 32);
    std::string upper = name_a;
    for (char& c : upper) c = char(std::toupper(static_cast<unsigned char>(c)));
    check(gx::parse_pack_name(name_a, parsed) && parsed == a && gx::parse_pack_name(upper, parsed) && parsed == a &&
              gx::parse_pack_name(fixed, parsed) && parsed == i8,
          "packs: names read back (any case)");
    check(!gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x16.jpg", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d3_I8_32x16.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I9_32x16.png", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32y16.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_C8_32x16.png", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x16_0000000000000000.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_4294967297x16.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x4294967297.png", parsed) &&
              !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_+32x16.png", parsed) && !gx::parse_pack_name("c4b1ffd06c9b3d39_I8_32x16x.png", parsed) && !gx::parse_pack_name("notes.txt", parsed),
          "packs: other names aren't a texture's");

    // PNG files.
    const fs::path root = fs::current_path() / "pack_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "load" / "folder", ec);
    std::vector<uint8_t> px(3 * 2 * 4);
    for (size_t i = 0; i < px.size(); ++i) px[i] = uint8_t(i * 37 + 1);
    std::string error;
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> back;
    check(host::save_png(root / "round.png", 3, 2, px.data(), error) && host::load_png(root / "round.png", w, h, back, error) && w == 3 && h == 2 &&
              back == px,
          "packs: a PNG file reads back as written, alpha too " + error);
    // A PNG whose header says 20000 x 20000 is refused by that, before any of it is decoded (a real one
    // would take 1.6 GB, twice, first).
    if (std::FILE* f = std::fopen((root / "huge.png").string().c_str(), "wb")) {
        static constexpr unsigned char kHeader[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R',
                                                    0, 0, 0x4e, 0x20, 0, 0, 0x4e, 0x20, 8, 6, 0, 0, 0};
        std::fwrite(kHeader, 1, sizeof kHeader, f);
        std::fclose(f);
    }
    error.clear();
    check(!host::load_png(root / "huge.png", w, h, back, error) && error.find("too large picture (20000x20000;") != std::string::npos,
          "packs: a 20000x20000 PNG is refused by its header: " + error);

    // Through the texture cache: an I8 texture with five levels, and a C4 one under two palettes.
    constexpr uint32_t kI8 = 0x00300000, kC4 = 0x00310000, kPalA = 0x00320000, kPalB = 0x00320100;
    uint32_t i8_bytes = 0;
    for (uint32_t l = 0, s = 16; l < 5; ++l, s = std::max(1u, s / 2)) i8_bytes += gx::texture_bytes(1, s, s);
    for (uint32_t i = 0; i < i8_bytes; ++i) rt::guest_ptr(0x80000000u | kI8)[i] = uint8_t(i * 13);
    for (uint32_t i = 0; i < 32; ++i) rt::guest_ptr(0x80000000u | kC4)[i] = uint8_t(i * 29 + 5);
    for (uint32_t i = 0; i < 32; ++i) rt::guest_ptr(0x80000000u | kPalA)[i] = uint8_t(i * 11), rt::guest_ptr(0x80000000u | kPalB)[i] = uint8_t(255 - i * 11);
    gx::load_tlut(kPalA, 0x40000, 32);
    gx::load_tlut(kPalB, 0x40200, 32);
    uint32_t bp[256] = {};
    const auto map_i8 = [&] {
        bp[0x80] = 1 << 5, bp[0x84] = (3 * 16 + 8) << 8;  // mipmapped, LOD up to 3.5: five levels (the fifth blended in)
        bp[0x88] = 15 | 15 << 10 | 1u << 20, bp[0x94] = kI8 >> 5;
    };
    const auto map_c4 = [&](uint32_t tmem) {
        bp[0x80] = 0, bp[0x84] = 0;
        bp[0x88] = 7 | 7 << 10 | 8u << 20, bp[0x94] = kC4 >> 5, bp[0x98] = (tmem >> 9) | 2u << 10;  // RGB5A3 palette
    };
    gx::Frame frame;
    const auto texture = [&](int32_t id) -> const gx::Texture* {
        for (const gx::Texture& t : frame.textures)
            if (t.id == id) return &t;
        return nullptr;
    };
    const auto end_frame = [&] {
        gx::wait_texture_packs();
        frame.clear();
        gx::textures_end_frame(frame);
    };
    gx::set_texture_packs({}, root / "dump");
    end_frame();
    map_i8();
    const int32_t id_i8 = gx::texture_for(bp, 0, frame, w, h);
    const gx::Texture* t = texture(id_i8);
    const std::vector<uint8_t> original = t ? std::vector<uint8_t>(t->rgba.begin(), t->rgba.begin() + 16 * 16 * 4) : std::vector<uint8_t>{};
    check(t && t->levels == 5 && t->lod_shift == 0, "packs: the I8 texture decoded, five levels");
    map_c4(0x40000);
    const int32_t id_a = gx::texture_for(bp, 0, frame, w, h);
    map_c4(0x40200);
    const int32_t id_b = gx::texture_for(bp, 0, frame, w, h);
    check(id_a != id_b, "packs: the C4 texture under two palettes is two textures");
    end_frame();
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);  // (not decoded again: not dumped again)
    end_frame();
    std::vector<fs::path> dumped;
    for (const auto& e : fs::directory_iterator(root / "dump", ec)) dumped.push_back(e.path());
    std::sort(dumped.begin(), dumped.end());
    const gx::PackStats after_dump = gx::texture_pack_stats();
    check(dumped.size() == 3 && after_dump.dumped == 3, "packs: three textures, three files dumped (" + std::to_string(dumped.size()) + ")");
    // (Named by its first level alone, whatever the sampler reaches: mipmapped or not, one texture, one file.)
    const gx::PackId id_i8_pack = gx::pack_id(1, 16, 16, 1, rt::guest_ptr(0x80000000u | kI8), gx::texture_bytes(1, 16, 16), nullptr, 0, 0);
    check(gx::pack_id(1, 16, 16, 5, rt::guest_ptr(0x80000000u | kI8), i8_bytes, nullptr, 0, 0).texture != id_i8_pack.texture,
          "packs: (the old name of a mipmapped texture differs, and is still matched)");
    const fs::path i8_file = root / "dump" / gx::pack_name(id_i8_pack, 1, 16, 16);
    check(host::load_png(i8_file, w, h, back, error) && w == 16 && h == 16 && back == original,
          "packs: the I8 texture's file is its first level as decoded (" + i8_file.filename().string() + ")");
    unsigned palette_files = 0;
    for (const fs::path& p : dumped) palette_files += p.filename().string().find("_C4_8x8_") != std::string::npos;
    check(palette_files == 2, "packs: the C4 texture's two files, a palette hash each");

    // A replacement, 32x32 (twice the size: a level more, the LOD range one up), in a folder of the load folder.
    std::vector<uint8_t> yellow(32 * 32 * 4);
    for (size_t i = 0; i < yellow.size(); i += 4) yellow[i] = 250, yellow[i + 1] = 210, yellow[i + 2] = 20, yellow[i + 3] = 255;
    check(host::save_png(root / "load" / "folder" / gx::pack_name(id_i8_pack, 1, 16, 16), 32, 32, yellow.data(), error), "packs: a replacement written");
    gx::set_texture_packs(root / "load", {});
    end_frame();  // (the folder read: every texture released, to be made again)
    map_i8();
    const int32_t first = gx::texture_for(bp, 0, frame, w, h);
    t = texture(first);
    check(t && t->width == 16 && t->rgba.size() >= original.size() && std::equal(original.begin(), original.end(), t->rgba.begin()),
          "packs: the original drawn while its replacement is read");
    end_frame();  // (the replacement arrived: the texture released)
    map_i8();
    const int32_t replaced = gx::texture_for(bp, 0, frame, w, h);
    t = texture(replaced);
    size_t levels_bytes = 0;
    for (uint32_t s = 32; s >= 1; s /= 2) levels_bytes += size_t(s) * s * 4;
    check(replaced != first && t && t->width == 32 && t->height == 32 && t->levels == 6 && t->lod_shift == 1 && t->rgba.size() == levels_bytes &&
              t->rgba[0] == 250 && t->rgba[levels_bytes - 4] == 250 && t->rgba[levels_bytes - 2] == 20,
          "packs: the replacement drawn in its place, six levels, the LOD range one up");
    check(w == 16 && h == 16, "packs: the texture's size as the game has it is the original's");
    map_c4(0x40000);
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 8 && gx::texture_pack_stats().files == 1, "packs: a texture with no replacement is itself");

    // The folder read again (the menu's Reload): a file added is drawn, a file edited is read again,
    // a file removed gives the original back, and a texture whose file is unchanged isn't made again.
    const gx::PackId id_a_pack = gx::pack_id(8, 8, 8, 1, rt::guest_ptr(0x80000000u | kC4), 32, rt::guest_ptr(0x80000000u | kPalA), 32, 2);
    const fs::path c4_file = root / "load" / gx::pack_name(id_a_pack, 8, 8, 8);
    std::vector<uint8_t> green(8 * 8 * 4), blue(64 * 64 * 4);
    for (size_t i = 0; i < green.size(); i += 4) green[i] = 10, green[i + 1] = 200, green[i + 2] = 30, green[i + 3] = 255;
    for (size_t i = 0; i < blue.size(); i += 4) blue[i] = 5, blue[i + 1] = 40, blue[i + 2] = 240, blue[i + 3] = 255;
    check(host::save_png(c4_file, 8, 8, green.data(), error), "packs: a second replacement written");
    gx::set_texture_packs(root / "load", {});
    end_frame();  // (read again: the C4 texture released, the I8 one kept)
    map_i8();
    check(gx::texture_for(bp, 0, frame, w, h) == replaced && gx::texture_pack_stats().files == 2,
          "packs: read again, a texture whose file didn't change kept as it was");
    map_c4(0x40000);
    gx::texture_for(bp, 0, frame, w, h);
    end_frame();
    map_c4(0x40000);
    const int32_t green_id = gx::texture_for(bp, 0, frame, w, h);
    t = texture(green_id);
    check(t && t->width == 8 && t->rgba.size() >= 4 && t->rgba[1] == 200, "packs: read again, a file added drawn");
    const fs::path i8_load = root / "load" / "folder" / gx::pack_name(id_i8_pack, 1, 16, 16);
    check(host::save_png(i8_load, 64, 64, blue.data(), error), "packs: a replacement edited");
    fs::remove(c4_file, ec);
    gx::set_texture_packs(root / "load", {});
    end_frame();
    map_c4(0x40000);
    const int32_t c4_back = gx::texture_for(bp, 0, frame, w, h);
    t = texture(c4_back);
    check(c4_back != green_id && t && t->width == 8 && t->rgba.size() >= 4 && t->rgba[1] != 200 && gx::texture_pack_stats().files == 1,
          "packs: read again, a file removed gives the original back");
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);  // (the edited file asked for)
    end_frame();
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 64 && t->levels == 7 && t->lod_shift == 2 && t->rgba[2] == 240, "packs: read again, a file edited drawn as it now is");
    // A replacement larger than the GPU's textures may be (here 32 each way): halved until it fits.
    gx::set_largest_texture(32);
    std::vector<uint8_t> wide(128 * 64 * 4);
    for (size_t i = 0; i < wide.size(); i += 4) wide[i] = 5, wide[i + 1] = 180, wide[i + 2] = 60, wide[i + 3] = 255;
    check(host::save_png(i8_load, 128, 64, wide.data(), error), "packs: a replacement too large for the GPU written");
    gx::set_texture_packs(root / "load", {});
    end_frame();
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);
    end_frame();
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 32 && t->height == 16 && t->rgba.size() >= 4 && t->rgba[1] == 180,
          "packs: a replacement too large for the GPU halved to fit (" + std::to_string(t ? t->width : 0) + "x" + std::to_string(t ? t->height : 0) + ")");
    gx::set_largest_texture(0);

    // A place whose texture changes every frame: dumped a few times, then not while it does.
    gx::set_texture_packs({}, root / "dump2");
    end_frame();
    const uint64_t skipped = gx::texture_pack_stats().skipped;
    for (unsigned n = 0; n < 8; ++n) {
        rt::guest_ptr(0x80000000u | kC4)[0] = uint8_t(100 + n);
        gx::textures_invalidated();
        map_c4(0x40000);
        gx::texture_for(bp, 0, frame, w, h);
        end_frame();
    }
    size_t dump2 = 0;
    for (const auto& e : fs::directory_iterator(root / "dump2", ec)) dump2 += e.is_regular_file();
    check(dump2 == 3 && gx::texture_pack_stats().skipped - skipped == 5,
          "packs: a texture changing every frame dumped three times, then skipped (" + std::to_string(dump2) + " files)");

    // Dumps dropped as the writer fell 64 MB behind (a scene's loading): dumped once it has caught
    // up. They stayed in the cache, so they were never decoded again and never dumped.
    {
        gx::set_texture_packs({}, root / "dump3");
        end_frame();
        constexpr uint32_t kBig = 0x00400000;  // 1 MB of I8, read as 1024 wide and 24 heights
        for (uint32_t i = 0; i < (1u << 20); ++i) rt::guest_ptr(0x80000000u | kBig)[i] = uint8_t((i * 2654435761u) >> 13);
        constexpr unsigned kBigCount = 24;
        const auto draw_big = [&] {
            for (unsigned n = 0; n < kBigCount; ++n) {
                bp[0x80] = 0, bp[0x84] = 0;
                bp[0x88] = 1023 | (1023 - n * 4) << 10 | 1u << 20, bp[0x94] = kBig >> 5;
                gx::texture_for(bp, 0, frame, w, h);
            }
        };
        const uint64_t dropped_before = gx::texture_pack_stats().dropped;
        draw_big();
        end_frame();
        const uint64_t dropped = gx::texture_pack_stats().dropped - dropped_before;
        for (unsigned round = 0; round < 3; ++round) {
            draw_big();
            end_frame();
        }
        size_t dump3 = 0;
        for (const auto& e : fs::directory_iterator(root / "dump3", ec)) dump3 += e.is_regular_file();
        check(dump3 == kBigCount, "packs: textures whose dumps were dropped (" + std::to_string(dropped) + ") are dumped once the writer catches up (" +
                                       std::to_string(dump3) + " files of " + std::to_string(kBigCount) + ")");
    }

    // A replacement that isn't a PNG: said in the log, and the game's own texture drawn, not a stop.
    fs::create_directories(root / "load_bad", ec);
    {
        std::FILE* bad = std::fopen((root / "load_bad" / gx::pack_name(id_i8_pack, 1, 16, 16)).string().c_str(), "wb");
        if (bad) std::fputs("not a PNG", bad), std::fclose(bad);
    }
    gx::set_texture_packs(root / "load_bad", {});
    end_frame();
    map_i8();
    gx::texture_for(bp, 0, frame, w, h);
    end_frame();  // (its file tried and failed)
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 16 && t->levels == 5 && std::equal(original.begin(), original.end(), t->rgba.begin()),
          "packs: a file that can't be read leaves the original");

    // Packs off: the original again.
    gx::set_texture_packs({}, {});
    end_frame();
    map_i8();
    t = texture(gx::texture_for(bp, 0, frame, w, h));
    check(t && t->width == 16 && t->levels == 5 && std::equal(original.begin(), original.end(), t->rgba.begin()), "packs: off, the original again");

    // The cache's bound (texture.hpp): a palette changed every frame (a fade) makes a texture each
    // time. Small ones, six a frame: no more than kCacheEntries kept; large ones, one a frame: no
    // more than kCacheBytes; the one just drawn is still cached.
    {
        constexpr uint32_t kTex = 0x00400000, kPal = 0x00500000, kTmem = 0x60000;
        std::map<int32_t, size_t> live;  // made and not released: id -> bytes
        const auto churn = [&](uint32_t size, unsigned frames, unsigned per_frame) {
            for (uint32_t i = 0; i < size * size; ++i) rt::guest_ptr(0x80000000u | kTex)[i] = uint8_t(i * 7);
            bp[0x80] = 0, bp[0x84] = 0;
            bp[0x88] = (size - 1) | (size - 1) << 10 | 9u << 20, bp[0x94] = kTex >> 5, bp[0x98] = (kTmem >> 9) | 2u << 10;  // C8
            int32_t last = -1;
            for (unsigned f = 0, n = 0; f < frames; ++f) {
                for (unsigned k = 0; k < per_frame; ++k, ++n) {
                    uint8_t* pal = rt::guest_ptr(0x80000000u | kPal);
                    for (uint32_t e = 0; e < 512; e += 2) pal[e] = uint8_t(n >> 8), pal[e + 1] = uint8_t(n);
                    gx::load_tlut(kPal, kTmem, 512);
                    last = gx::texture_for(bp, 0, frame, w, h);
                }
                for (const gx::Texture& x : frame.textures) live[x.id] = x.rgba.size();
                for (int32_t id : frame.released) live.erase(id);
                frame.clear();
                gx::textures_end_frame(frame);
                for (int32_t id : frame.released) live.erase(id);
                frame.clear();
            }
            const int32_t again = gx::texture_for(bp, 0, frame, w, h);
            check(again == last && frame.textures.empty(), "cache: the texture drawn last is still cached");
            return live.size();
        };
        const size_t small = churn(8, 500, 6);
        check(small <= gx::kCacheEntries, "cache: 3000 palettes in 500 frames keep " + std::to_string(small) + " textures");
        live.clear();
        churn(1024, 200, 1);
        size_t kept = 0;
        for (const auto& [id, size] : live) kept += size;
        check(kept <= gx::kCacheBytes, "cache: 200 large textures in 200 frames keep " + std::to_string(kept >> 20) + " MB");
        frame.clear();
    }

    // Mii face textures can be copied at boot and sampled much later. The copy has no RAM
    // representation, so age alone must not make the renderer discard it.
    constexpr uint32_t kFaceCopy = 0x00710000;
    uint8_t* const face_memory = rt::guest_ptr(0x80000000u | kFaceCopy);
    std::memset(face_memory, 0, 32);
    const int32_t face = gx::texture_from_copy(kFaceCopy, 8, 4, 8, frame);
    bp[0x80] = 0, bp[0x84] = 0;
    bp[0x88] = 7 | (3 << 10) | (1 << 20), bp[0x94] = kFaceCopy >> 5;  // 8x4 I8
    for (unsigned i = 0; i < 1202; ++i) gx::textures_end_frame(frame);
    check(std::find(frame.released.begin(), frame.released.end(), face) == frame.released.end() &&
              gx::texture_for(bp, 0, frame, w, h) == face,
          "cache: an unused EFB copy survives while its backing memory is unchanged");
    face_memory[0] = 0xff;
    frame.clear();
    for (unsigned i = 0; i < 1202; ++i) gx::textures_end_frame(frame);
    check(std::find(frame.released.begin(), frame.released.end(), face) != frame.released.end(),
          "cache: the aged EFB copy is released after its backing memory changes");

    // EFB copies into part of a texture (a Mii face atlas): each copy's rows land a stride apart
    // (BP 0x4D), so a 32x8 I8 texture (rows of four 8x4 tiles, 128 bytes) with an 8x8 copy at
    // its second column of tiles and a 16x4 one at the second tile row's third is drawn as its
    // memory with the copies' pictures over those rectangles.
    constexpr uint32_t kAtlas = 0x00720000;
    std::memset(rt::guest_ptr(0x80000000u | kAtlas), 0x11, 256);
    const auto map_atlas = [&](uint32_t format, uint32_t tw, uint32_t th) {
        bp[0x80] = 0, bp[0x84] = 0;
        bp[0x88] = (tw - 1) | ((th - 1) << 10) | (format << 20), bp[0x94] = kAtlas >> 5;
    };
    frame.clear();
    const int32_t eye = gx::texture_from_copy(kAtlas + 32, 8, 8, 8, frame, 128);
    const int32_t mouth = gx::texture_from_copy(kAtlas + 128 + 64, 16, 4, 8, frame, 128);
    map_atlas(1, 32, 8);
    const int32_t atlas = gx::texture_for(bp, 0, frame, w, h);
    const auto patch_is = [&](size_t i, int32_t copy, uint32_t sx, uint32_t sy, uint32_t pw, uint32_t ph, uint32_t dx, uint32_t dy) {
        if (i >= frame.patches.size()) return false;
        const gx::Patch& q = frame.patches[i];
        return q.copy == copy && q.src[0] == sx && q.src[1] == sy && q.src[2] == pw && q.src[3] == ph && q.dst[0] == dx && q.dst[1] == dy;
    };
    check(atlas >= 0 && atlas != eye && atlas != mouth && frame.composites.size() == 1 && frame.composites[0].texture == atlas &&
              frame.composites[0].count == 2 && patch_is(frame.composites[0].first, eye, 0, 0, 8, 8, 8, 0) &&
              patch_is(frame.composites[0].first + 1, mouth, 0, 0, 16, 4, 16, 4) && !frame.packets.empty() &&
              frame.packets.back().kind == gx::Packet::kCompose,
          "copies: two copies into an atlas are drawn over its texture, each at its place (" + std::to_string(frame.patches.size()) + " rectangles)");
    check(gx::texture_for(bp, 0, frame, w, h) == atlas && frame.composites.size() == 1, "copies: the atlas looked up again is the texture made");
    // The CPU writing the atlas between the eye's two tile rows (the first row's third tile) leaves
    // the copies: a copy is the memory of its rows, not all from its first to its last.
    rt::guest_ptr(0x80000000u | kAtlas)[64] ^= 0xFF;
    gx::textures_invalidated();
    frame.clear();
    const int32_t atlas_again = gx::texture_for(bp, 0, frame, w, h);
    check(atlas_again != atlas && frame.composites.size() == 1 && frame.composites[0].count == 2 &&
              patch_is(frame.composites[0].first, eye, 0, 0, 8, 8, 8, 0) && patch_is(frame.composites[0].first + 1, mouth, 0, 0, 16, 4, 16, 4),
          "copies: the CPU writing the atlas beside the copies keeps them");
    // The copies made again in the same places the next frame (a Mii's face parts each frame in
    // Boxing), the memory under them as it was: the atlas isn't decoded again, the new copies are
    // drawn over its picture; a copy in another place is a new texture.
    gx::textures_end_frame(frame);
    frame.clear();
    const int32_t eye2 = gx::texture_from_copy(kAtlas + 32, 8, 8, 8, frame, 128);
    const int32_t mouth2 = gx::texture_from_copy(kAtlas + 128 + 64, 16, 4, 8, frame, 128);
    map_atlas(1, 32, 8);
    const int32_t atlas_kept = gx::texture_for(bp, 0, frame, w, h);
    const bool uploaded = std::any_of(frame.textures.begin(), frame.textures.end(), [&](const gx::Texture& x) { return x.id == atlas_kept; });
    check(atlas_kept == atlas_again && !uploaded && frame.composites.size() == 1 && frame.composites[0].texture == atlas_again &&
              frame.composites[0].count == 2 && patch_is(frame.composites[0].first, eye2, 0, 0, 8, 8, 8, 0) &&
              patch_is(frame.composites[0].first + 1, mouth2, 0, 0, 16, 4, 16, 4),
          "copies: copies made again in their places are drawn over the atlas as it is, not decoded again");
    gx::textures_end_frame(frame);
    frame.clear();
    const int32_t moved = gx::texture_from_copy(kAtlas + 128, 8, 4, 8, frame, 128);
    map_atlas(1, 32, 8);
    const int32_t atlas_moved = gx::texture_for(bp, 0, frame, w, h);
    check(atlas_moved != atlas_again && frame.composites.size() == 1 && frame.composites[0].texture == atlas_moved &&
              std::any_of(frame.textures.begin(), frame.textures.end(), [&](const gx::Texture& x) { return x.id == atlas_moved; }) &&
              std::any_of(frame.patches.begin(), frame.patches.end(), [&](const gx::Patch& q) { return q.copy == moved; }),
          "copies: a copy in another place has the atlas decoded again");
    // A smaller copy at an atlas copy's address, its rows as far apart, leaves the rest of the
    // bigger one in place; a copy of all of it replaces both.
    frame.clear();
    const int32_t whole = gx::texture_from_copy(kAtlas, 32, 8, 8, frame, 128);
    const int32_t corner = gx::texture_from_copy(kAtlas, 8, 4, 8, frame, 128);
    map_atlas(1, 32, 8);
    gx::texture_for(bp, 0, frame, w, h);
    check(std::find(frame.released.begin(), frame.released.end(), whole) == frame.released.end() && frame.composites.size() == 1 &&
              frame.composites[0].count == 2 && patch_is(frame.composites[0].first, whole, 0, 0, 32, 8, 0, 0) &&
              patch_is(frame.composites[0].first + 1, corner, 0, 0, 8, 4, 0, 0),
          "copies: a small copy over a bigger one at its address keeps the bigger one under it");
    const int32_t again = gx::texture_from_copy(kAtlas, 32, 8, 8, frame, 128);
    check(std::find(frame.released.begin(), frame.released.end(), whole) != frame.released.end() &&
              std::find(frame.released.begin(), frame.released.end(), corner) != frame.released.end() && gx::texture_for(bp, 0, frame, w, h) == again,
          "copies: a copy of the whole texture replaces those it covers, and is drawn as it is");
    // The texture read as another format of as many bits: an RGB565 copy (copy format 4) under an
    // IA8 texture is a patch that reads it as IA8.
    frame.clear();
    const int32_t rgb = gx::texture_from_copy(kAtlas, 8, 8, 4, frame, 64);
    map_atlas(3, 8, 8);
    gx::texture_for(bp, 0, frame, w, h);
    check(frame.composites.size() == 1 && frame.composites[0].count == 1 && patch_is(frame.composites[0].first, rgb, 0, 0, 8, 8, 0, 0) &&
              frame.patches[frame.composites[0].first].from == 4 && frame.patches[frame.composites[0].first].to == 3,
          "copies: an RGB565 copy under an IA8 texture is read as IA8");
    // A C8 texture over an I8 copy (a palette effect drawn into a copy): a patch read as C8, with
    // the TLUT's colours as a palette texture of the frame (decoded, 256 a row) released with it.
    {
        constexpr uint32_t kIndexed = 0x00730000, kPal = 0x00500000, kTmem = 0x60000;
        frame.clear();
        std::memset(rt::guest_ptr(0x80000000u | kIndexed), 0, 64);
        const int32_t drawn = gx::texture_from_copy(kIndexed, 8, 4, 8, frame, 32);
        uint8_t* pal = rt::guest_ptr(0x80000000u | kPal);
        std::memset(pal, 0, 512);
        pal[0] = 0xFC, pal[1] = 0x00;  // entry 0: RGB5A3 opaque red
        gx::load_tlut(kPal, kTmem, 512);
        bp[0x80] = 0, bp[0x84] = 0;
        bp[0x88] = 7 | (3 << 10) | (9u << 20), bp[0x94] = kIndexed >> 5, bp[0x98] = (kTmem >> 9) | 2u << 10;
        gx::texture_for(bp, 0, frame, w, h);
        const gx::Texture* palette = nullptr;
        if (frame.composites.size() == 1)
            for (const gx::Texture& x : frame.textures)
                if (x.id == frame.composites[0].palette) palette = &x;
        check(frame.composites.size() == 1 && frame.composites[0].count == 1 && patch_is(frame.composites[0].first, drawn, 0, 0, 8, 4, 0, 0) &&
                  frame.patches[frame.composites[0].first].from == 1 && frame.patches[frame.composites[0].first].to == 9 && palette &&
                  palette->width == 256 && palette->height == 1 && near(palette->rgba.data(), 255, 0, 0, 0) && palette->rgba[3] == 255 &&
                  std::find(frame.released.begin(), frame.released.end(), palette->id) != frame.released.end(),
              "copies: an I8 copy under a C8 texture is read through the texture's palette");
        frame.clear();
    }
    // A copy at a texture's second mip level (a half-scale copy made into it): a patch over that
    // level, the composite as many levels as the texture.
    {
        constexpr uint32_t kMipped = 0x00740000;
        frame.clear();
        std::memset(rt::guest_ptr(0x80000000u | kMipped), 0x22, 256);
        const int32_t half = gx::texture_from_copy(kMipped + 128, 8, 4, 8, frame, 32);  // after level 0's 16x8 I8 bytes
        bp[0x80] = 6u << 5, bp[0x84] = 16u << 8;                                          // mipmapped, max LOD 1
        bp[0x88] = 15 | (7 << 10) | (1u << 20), bp[0x94] = kMipped >> 5;
        gx::texture_for(bp, 0, frame, w, h);
        check(frame.composites.size() == 1 && frame.composites[0].levels == 2 && frame.composites[0].count == 1 &&
                  patch_is(frame.composites[0].first, half, 0, 0, 8, 4, 0, 0) && frame.patches[frame.composites[0].first].level == 1,
              "copies: a copy into a texture's second level is a patch over that level");
        frame.clear();
    }
    // The game writing beside a texture, in its first page, every frame (Boxing's Mii faces): after
    // eight frames that part is no longer protected (no fault a frame), hashed once a frame instead;
    // the texture isn't decoded again, but a write to its own bytes there is still seen the next
    // frame, or at once after a texture cache invalidation. (64x64 I8 at 0x00750100: a first page
    // shared and a last; the watch off, as under the sanitizers, it is hashed each frame anyway.)
    {
        constexpr uint32_t kBeside = 0x00750100;
        uint8_t* const m = rt::guest_ptr(0x80000000u | kBeside);
        std::memset(m, 0x30, 64 * 64);
        bp[0x80] = 0, bp[0x84] = 0;
        bp[0x88] = 63 | (63 << 10) | (1u << 20), bp[0x94] = kBeside >> 5;
        frame.clear();
        const int32_t beside_id = gx::texture_for(bp, 0, frame, w, h);
        bool unchanged = true;
        for (unsigned f = 0; f < 12; ++f) {
            gx::textures_end_frame(frame);
            frame.clear();
            m[-0x40] = uint8_t(f);
            unchanged &= gx::texture_for(bp, 0, frame, w, h) == beside_id;
        }
        const uint64_t faults = gx::texture_watch_faults();
        for (unsigned f = 0; f < 4; ++f) {
            gx::textures_end_frame(frame);
            frame.clear();
            m[-0x40] = uint8_t(0x80 + f);
            unchanged &= gx::texture_for(bp, 0, frame, w, h) == beside_id;
        }
        check(unchanged, "textures: written beside every frame, a texture isn't decoded again");
        if (gx::texture_watch_on())
            check(gx::texture_watch_faults() == faults, "textures: ... and after eight frames of it the page beside takes no faults (" +
                                                            std::to_string(gx::texture_watch_faults() - faults) + ")");
        m[0x10] = 0x99;  // its own bytes in that page
        gx::textures_end_frame(frame);
        frame.clear();
        const int32_t written = gx::texture_for(bp, 0, frame, w, h);
        m[0x11] = 0x98;
        const int32_t same_frame = gx::texture_for(bp, 0, frame, w, h);
        gx::textures_invalidated();
        const int32_t invalidated = gx::texture_for(bp, 0, frame, w, h);
        check(written != beside_id && same_frame == written && invalidated != written,
              "textures: ... its own bytes there written are seen the frame after, or after an invalidation");
        frame.clear();
    }
    // A texture format GX hasn't (7) is drawn as none, not the end of the game.
    map_atlas(7, 8, 8);
    check(gx::texture_for(bp, 0, frame, w, h) == -1, "textures: format 7 is drawn as none");
    frame.clear();

    fs::remove_all(root, ec);
    std::puts(g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--pack-test") == 0) {  // (no GPU needed)
        rt::init({kNoFunctions, {}});  // guest memory, for textures
        return pack_test();
    }
    if (!vulkan_13_device()) {
        std::puts("render_test: no Vulkan 1.3 device here: skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    rt::init({kNoFunctions, {}});  // guest memory, for textures
    host::Gpu gpu = host::Gpu::create({}, false);
    std::printf("device: %s (logic ops %s, wide lines %s, large points %s)\n", gpu.name.c_str(), gpu.logic_op ? "yes" : "no",
                gpu.wide_lines ? "yes" : "no", gpu.large_points ? "yes" : "no");
    gx::set_rendering(true);
    if (argc >= 2 && std::strcmp(argv[1], "--fsr3-test") == 0) {
        fsr3_release(gpu);
        gpu.destroy();
        return g_failures ? 1 : 0;
    }
    if (argc >= 2 && std::strcmp(argv[1], "--scaled-copy-test") == 0) {
        scaled_copy_filter(gpu);
        gpu.destroy();
        return g_failures ? 1 : 0;
    }
    {
        Target t(gpu);
        Gx g;
        g.setup();
        sanity(t, g);
        multisampling(t, g);
        copy_filter(t, g);
        if (gpu.logic_op) logic_ops(t, g, false, "the GPU's");
        constant_dst_alpha(t, g, gpu.dual_source, gpu.dual_source ? "dual-source" : "approximated");
        lines_and_points(t, g, gpu.wide_lines && gpu.large_points, "the GPU's");
        clear_after_lines(t, g);
        wild_viewports(t, g);
        strips_and_lists(t, g);
        z_textures(t, g);
        lod_bias(t, g);
        min_filter(t, g);
        many_textures(t, g);
        depth_copy(t, g);
        copy_memory_rewritten(t, g);
        rg8_gb8(t, g);
        copies_reused_in_frame(t, g);
        composite_drawn_again(t, g);
        indirect_scale(t, g);
        indirect_offsets(t, g);
        g.setup();
        gpu_vertices(t, g);
        g.setup();
        gpu_pages(t, g);
        g.setup();
        gpu_list_ranges(t, g);
        g.setup();
        gpu_layouts(t, g);
        g.setup();
        copies_reused_between_frames(t, g);
        between_frames(t, g, true);
        between_frames(t, g, false);
        g.setup();
        replay_changes(t, g);
        g.setup();
        phases();
        t.finish(g, false);  // everything this renderer's textures are in, drawn by it
    }
    {
        // As on a GPU without the optional features (Apple's, through MoltenVK).
        host::Gpu without = gpu;
        without.logic_op = without.wide_lines = without.large_points = without.dual_source = false;
        without.max_line_width = without.max_point_size = 1.0f;
        Target t(without);
        Gx g;
        g.scratch = 0x00700000u;
        g.setup();
        logic_ops(t, g, true, "approximated");
        constant_dst_alpha(t, g, false, "approximated");
        lines_and_points(t, g, false, "fallback");
        t.finish(g, false);
    }
    gpu.destroy();
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
