// The DSP's AX microcode, Wii versions, run at a high level.
//
// The AX library (lifted) talks to the microcode by mail. Every 3 ms it
// sends 0xBABE0000 | n, then the address of a command list of n halfwords.
// The list sets up 96-sample mixing buffers, walks the linked list of voice
// parameter blocks (PBs), mixes each voice into the main and aux buses,
// hands the aux buses to the CPU for effects and takes them back, and
// writes the final stereo buffer that the audio DMA plays. The microcode
// then mails DSP_SYNC after the output and DSP_YIELD when the list ends,
// and waits for the task manager's next mail.
//
// A voice: the accelerator reads its samples (4-bit ADPCM, or 8- or 16-bit
// PCM) from memory, handling loops; a sample-rate converter steps through
// them; then a volume envelope, a low-pass filter, a biquad (newer
// versions) and per-bus volumes with ramps. Voices may also feed the Wii
// Remote speakers' 6 kHz buses.
//
// Three Wii versions differ in their command numbering and PB layout; the
// microcode's hash says which. The polyphase resampling coefficients live
// in the DSP's ROM: if the user puts a 4096-byte dump at
// <user folder>/dsp_coef.bin it's used, otherwise tables of this project's
// own (make_coefs) stand in for them.
//
// After Dolphin's AX.cpp, AXWii.cpp, AXVoice.h, AXStructs.h and
// DSPAccelerator.cpp: the formats, the arithmetic and the order of
// operations are facts taken from there (they decide what the game sounds
// like); the code is this project's own.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <utility>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif

#include "audio.hpp"
#include "qilin/host/paths.hpp"

namespace rp::ax {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

using s16 = int16_t;
using u16 = uint16_t;

// --- the parameter block (the newest, largest layout) ---

struct Volume { u16 volume, delta; };
struct Mixer {
    Volume main_l, main_r, auxa_l, auxa_r, auxb_l, auxb_r, auxc_l, auxc_r, main_s, auxa_s, auxb_s, auxc_s;
};
struct TimeDelay { u16 on, addr_hi, addr_lo, offset_l, offset_r, target_l, target_r; };
struct Dpop { s16 main_l, auxa_l, auxb_l, auxc_l, main_r, auxa_r, auxb_r, auxc_r, main_s, auxa_s, auxb_s, auxc_s; };
struct Updates { u16 count[3], data_hi, data_lo; };
struct Envelope { s16 volume, delta; };
struct Address { u16 looping, format, loop_hi, loop_lo, end_hi, end_lo, cur_hi, cur_lo; };
struct Adpcm { s16 coefs[16]; u16 gain, pred_scale; s16 yn1, yn2; };
struct Src { u16 ratio_hi, ratio_lo, frac; s16 last[4]; };
struct AdpcmLoop { u16 pred_scale; s16 yn1, yn2; };
struct LowPass { u16 on; s16 yn1; u16 a0; s16 b0; };
struct HighPass { u16 on, unknown[3]; };
struct Biquad { u16 on; s16 xn1, xn2, yn1, yn2, b0, b1, b2, a1, a2; };
struct RemoteMixer { Volume main0, aux0, main1, aux1, main2, aux2, main3, aux3; };
struct RemoteDpop { s16 main0, main1, main2, main3, aux0, aux1, aux2, aux3; };
struct RemoteSrc { u16 frac; s16 last[4]; };
union RemoteFilter { u16 on; LowPass lpf; Biquad biquad; };

struct PB {
    u16 next_hi, next_lo, this_hi, this_lo;
    u16 src_type, coef_select, mixer_control_hi, mixer_control_lo;
    u16 running, is_stream;
    Mixer mixer;
    TimeDelay itd;
    Dpop dpop;
    Updates updates;
    Envelope env;
    Address addr;
    Adpcm adpcm;
    Src src;
    AdpcmLoop loop;
    LowPass lpf;
    union { HighPass hpf; Biquad biquad; };
    u16 remote, remote_mixer_control;
    RemoteMixer remote_mixer;
    RemoteDpop remote_dpop;
    RemoteSrc remote_src;
    RemoteFilter remote_filter;
    u16 pad[2];
};
constexpr size_t kPbWords = sizeof(PB) / 2;
static_assert(sizeof(PB) == 310);
constexpr size_t kUpdatesBegin = offsetof(PB, updates) / 2, kUpdatesEnd = kUpdatesBegin + sizeof(Updates) / 2;
constexpr size_t kGapBegin = offsetof(PB, hpf) / 2 + sizeof(HighPass) / 2, kGapEnd = offsetof(PB, biquad) / 2 + sizeof(Biquad) / 2;
static_assert(kUpdatesBegin == 53 && kGapBegin == 106 && kGapEnd == 112);

// How a version's PB maps onto the struct: runs of words; the rest read as 0.
struct Run { size_t begin, end; };  // struct words [begin, end), consecutive in guest memory
enum class Layout { Updates_NoGap, NoUpdates_NoGap, NoUpdates_Biquad };
struct Version {
    uint32_t crc;
    const char* what;
    bool old_commands;
    Layout layout;
    bool biquad;          // the newer filter
    bool fixed_output;    // its output command carries no volume
};
constexpr Version kVersions[] = {
    {0xFA450138, "Wii Sports (Europe)", true, Layout::Updates_NoGap, false, false},
    {0x7699AF32, "the Wii start-up menu", true, Layout::Updates_NoGap, false, false},
    {0xD9C4BF34, "Wii System Menu 1.0", false, Layout::NoUpdates_NoGap, false, true},
    {0xADBC06BD, "Elebits", false, Layout::NoUpdates_NoGap, false, false},
    {0x347112BA, "Wii Sports and Wii Play (AX of December 2006; also Raving Rabbids)", false, Layout::NoUpdates_Biquad, true, false},
    {0x4CC52064, "Wii Sports Resort (AX of February 2009; also Bleach: Versus Crusade)", false, Layout::NoUpdates_Biquad, true, false},
};
const Version* g_version = nullptr;

std::array<Run, 3> runs(Layout l, size_t& count) {
    switch (l) {
        case Layout::Updates_NoGap: count = 2; return {{{0, kGapBegin}, {kGapEnd, kPbWords}, {}}};
        case Layout::NoUpdates_NoGap: count = 3; return {{{0, kUpdatesBegin}, {kUpdatesEnd, kGapBegin}, {kGapEnd, kPbWords}}};
        case Layout::NoUpdates_Biquad: count = 2; return {{{0, kUpdatesBegin}, {kUpdatesEnd, kPbWords}, {}}};
    }
    return {};
}
void copy_swapped_halves(uint8_t* dst, const uint8_t* src, size_t words) {
    size_t k = 0;
    for (; k + 4 <= words; k += 4) {
        uint64_t x;
        std::memcpy(&x, src + k * 2, sizeof x);
        x = ((x & 0x00FF00FF00FF00FFull) << 8) | ((x >> 8) & 0x00FF00FF00FF00FFull);
        std::memcpy(dst + k * 2, &x, sizeof x);
    }
    for (; k < words; ++k) {
        uint16_t x;
        std::memcpy(&x, src + k * 2, sizeof x);
        x = std::byteswap(x);
        std::memcpy(dst + k * 2, &x, sizeof x);
    }
}
void read_pb(Cpu& c, uint32_t a, PB& pb) {
    size_t n = 0;
    const auto r = runs(g_version->layout, n);
    size_t guest = 0;
    for (size_t i = 0; i < n; ++i) guest += r[i].end - r[i].begin;
    const uint8_t* p = dsp::physical(&c, a, uint32_t(guest * 2));
    auto* dst = reinterpret_cast<uint8_t*>(&pb);
    for (size_t i = 0; i < n; ++i) {
        const size_t words = r[i].end - r[i].begin;
        copy_swapped_halves(dst + r[i].begin * 2, p, words);
        p += words * 2;
    }
    for (size_t i = 1; i < n; ++i)
        std::memset(dst + r[i - 1].end * 2, 0, (r[i].begin - r[i - 1].end) * 2);
}
void write_pb(Cpu& c, uint32_t a, const PB& pb) {
    size_t n = 0;
    const auto r = runs(g_version->layout, n);
    size_t guest = 0;
    for (size_t i = 0; i < n; ++i) guest += r[i].end - r[i].begin;
    uint8_t* p = dsp::physical(&c, a, uint32_t(guest * 2));
    const auto* src = reinterpret_cast<const uint8_t*>(&pb);
    for (size_t i = 0; i < n; ++i) {
        const size_t words = r[i].end - r[i].begin;
        copy_swapped_halves(p, src + r[i].begin * 2, words);
        p += words * 2;
    }
}

uint32_t hilo(u16 hi, u16 lo) { return (uint32_t(hi) << 16) | lo; }
s16 clamp16(int64_t v) { return static_cast<s16>(std::clamp<int64_t>(v, -0x8000, 0x7FFF)); }

// --- the accelerator: reads a voice's samples from memory ---

struct Accelerator {
    PB* pb = nullptr;
    Cpu* cpu = nullptr;
    uint32_t start = 0, end = 0, current = 0;
    u16 format = 0, pred_scale = 0;
    s16 gain = 0, yn1 = 0, yn2 = 0;
    bool stopped = false;

    // The 4 KB of guest memory the last sample came from: a voice reads its samples in order,
    // so the lookup (and its range check) is made once a page rather than once a sample.
    uint32_t page = ~0u;
    const uint8_t* page_data = nullptr;

    void setup(Cpu& c, PB& p) {
        cpu = &c;
        pb = &p;
        start = hilo(p.addr.loop_hi, p.addr.loop_lo) & 0x3FFFFFFF;
        end = hilo(p.addr.end_hi, p.addr.end_lo) & 0x3FFFFFFF;
        current = hilo(p.addr.cur_hi, p.addr.cur_lo) & 0xBFFFFFFF;
        format = p.addr.format;
        yn1 = p.adpcm.yn1;
        set_yn2(p.adpcm.yn2);
        gain = static_cast<s16>(p.adpcm.gain);
        pred_scale = p.adpcm.pred_scale & 0x7F;
        // A format the accelerator can't read from memory (a block the game hasn't finished
        // setting up, or a game's bug) stopped the whole game with a fatal error; on the console
        // only that voice is wrong. It plays silence here, said once a format.
        const unsigned decode = (format >> 2) & 3;
        const char* why = (format & 3) == 3 ? "sample size 3"
                          : (decode == 1 || decode == 3) ? "samples from the accelerator's input register"
                          : (decode == 2 && ((format >> 4) & 3) == 3) ? "gain scale 3"
                                                                      : nullptr;
        if (why) {
            static uint16_t said[8];
            static unsigned said_count = 0;
            if (std::find(said, said + said_count, format) == said + said_count && said_count < std::size(said)) {
                said[said_count++] = format;
                rt::log("dsp: a voice has sample format %04X (%s): not handled, it plays silence", format, why);
            }
            stopped = true;  // (after set_yn2, which clears it)
        }
    }
    void set_yn2(s16 v) {
        yn2 = v;
        stopped = false;
    }
    uint8_t memory(uint32_t a) {
        a &= 0x13FFFFFFu;
        const uint32_t p = a & ~0xFFFu;
        if (p != page) {
            // Outside MEM1 and MEM2 (a voice's addresses run past its sound): the console's DSP reads
            // something and the game plays on. It ended the game here; now it reads silence, said once.
            if (!(p < 0x01800000u || p >= 0x10000000u)) {
                static bool said = false;
                if (!std::exchange(said, true)) rt::log("dsp: a voice reads its samples at %08X, outside MEM1 and MEM2: read as silence", a);
                return 0;
            }
            page = p;
            page_data = dsp::physical(cpu, p, 0x1000);  // (MEM1's and MEM2's ends are on 4 KB boundaries)
        }
        return page_data[a & 0xFFF];
    }
    u16 raw() {
        switch (format & 3) {
            case 0: {
                const u16 b = memory(current >> 1);
                return (current & 1) ? (b & 0xF) : (b >> 4);
            }
            case 1: return memory(current);
            default: return u16((memory(current * 2) << 8) | memory(current * 2 + 1));  // (size 3 is refused in setup)
        }
    }
    void end_reached() {  // the voice's last sample was read
        if (pb->addr.looping) {
            pred_scale = pb->loop.pred_scale & 0x7F;
            if (pb->is_stream != 1) {
                yn1 = pb->loop.yn1;
                set_yn2(pb->loop.yn2);
            } else {
                set_yn2(yn2);
            }
        } else {
            pb->running = 0;
        }
    }
    s16 sample(const s16* coefs) {
        if (stopped) return 0;
        const unsigned decode = (format >> 2) & 3;  // (0 ADPCM or 2 PCM: the others are refused in setup)
        s16 in = static_cast<s16>(raw());
        const unsigned k = (pred_scale >> 4) & 7;
        const int32_t c1 = coefs[2 * k], c2 = coefs[2 * k + 1];
        s16 out;
        unsigned step;
        if (decode == 0) {  // ADPCM
            int32_t nibble = in & 0xF;
            if (nibble >= 8) nibble -= 16;
            const int32_t v = (1 << (pred_scale & 0xF)) * nibble + ((0x400 + c1 * yn1 + c2 * yn2) >> 11);
            out = clamp16(v);
            step = 2;
            yn2 = yn1;
            yn1 = out;
            current += 1;
            if ((end & 0xF) == 0 && current == end) current = start + 1;
            else if ((end & 0xF) == 1 && current == end - 1) current = start;
            else if ((current & 15) == 0) {  // a frame header: the next frame's predictor and scale
                pred_scale = memory((current & ~15u) >> 1);
                current += 2;
                step += 2;
            }
        } else {  // PCM
            unsigned shift = 0;
            switch ((format >> 4) & 3) {
                case 0: shift = 11; break;
                case 1: shift = 0; break;
                default: shift = 16; break;  // (2; 3 is refused in setup)
            }
            const int32_t v = ((int32_t(gain) * in) >> shift) + ((c1 * yn1) >> shift) + ((c2 * yn2) >> shift);
            out = static_cast<s16>(v);
            yn2 = yn1;
            yn1 = out;
            step = 2;
            current += 1;
        }
        if (current == end + step - 1) {
            current = start;
            stopped = true;
            end_reached();
        }
        current &= 0xBFFFFFFF;
        return out;
    }
};

// --- resampling ---

std::array<s16, 0x800> g_coefs;

// Without the ROM's tables, tables of this project's own, made to do the same job: four of 128
// phases of 4 taps (oldest input first), each phase a Hann-windowed sinc centred between the
// second and third taps at the phase's fraction, summing to unity (0x7FFF). The SDK's 4-tap
// choices are tables 0, 1 and 2, picked by pitch (8, 12 and 16 kHz, cut at a half, three
// quarters and all of the input's Nyquist frequency so a voice played faster doesn't alias);
// table 3 is full band too. Every polyphase voice, the usual kind, was resampled linearly
// instead: dull at low pitches, aliasing at high ones.
void make_coefs() {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kCutoff[4] = {0.5, 0.75, 1.0, 1.0};
    for (unsigned table = 0; table < 4; ++table) {
        for (unsigned phase = 0; phase < 128; ++phase) {
            const double x = 1.0 + phase / 128.0;  // where the output falls among the taps
            double w[4], sum = 0;
            for (unsigned k = 0; k < 4; ++k) {
                const double d = double(k) - x, b = kCutoff[table];
                const double sinc = d == 0 ? 1.0 : std::sin(kPi * b * d) / (kPi * b * d);
                const double window = std::fabs(d) >= 2.0 ? 0.0 : 0.5 + 0.5 * std::cos(kPi * d / 2.0);
                w[k] = sinc * window;
                sum += w[k];
            }
            s16* c = &g_coefs[table * 0x200 + phase * 4];
            int total = 0, largest = 0;
            for (unsigned k = 0; k < 4; ++k) {
                c[k] = s16(std::lround(w[k] / sum * 32767.0));
                total += c[k];
                if (std::abs(c[k]) > std::abs(c[largest])) largest = int(k);
            }
            c[largest] = s16(c[largest] + (32767 - total));  // (the rounding's remainder: exactly unity)
        }
    }
}

template <class Input>
uint32_t resample(Input&& input, s16* out, unsigned count, s16* last, uint32_t pos, uint32_t ratio, u16 type, const s16* coefs) {
    if ((type == 1 || (type == 0 && !coefs)) && pos == 0 && ratio == 0x10000 && count >= 4) {
        // At unity pitch the linear converter emits the oldest sample after
        // each input, retaining three samples of delay and four of history.
        std::memcpy(out, last + 1, 3 * sizeof(s16));
        for (unsigned i = 0; i < count - 3; ++i) out[i + 3] = input(i);
        last[0] = out[count - 1];
        for (unsigned i = count - 3; i < count; ++i) last[i - (count - 4)] = input(i);
        return 0;
    }
    if (type == 0 && coefs) {  // polyphase, 4 taps
        s16 t[4];
        unsigned i4 = 0, read = 0;
        for (int k = 0; k < 4; ++k) t[i4++ & 3] = last[k];
        for (unsigned i = 0; i < count; ++i) {
            pos += ratio;
            for (; pos >= 0x10000; pos -= 0x10000) t[i4++ & 3] = input(read++);
            const s16* c = &coefs[(((pos & 0xFFFF) >> 9) << 2)];
            int64_t s = 0;
            for (int k = 0; k < 4; ++k) s += int64_t(t[i4++ & 3]) * c[k];
            out[i] = clamp16(s >> 15);
        }
        for (int k = 3; k >= 0; --k) last[k] = t[--i4 & 3];
    } else if (type == 0 || type == 1) {  // linear
        s16 t[4];
        unsigned i4 = 0, read = 0;
        for (int k = 0; k < 4; ++k) t[i4++ & 3] = last[k];
        for (unsigned i = 0; i < count; ++i) {
            pos += ratio;
            for (; pos >= 0x10000; pos -= 0x10000) t[i4++ & 3] = input(read++);
            const u16 frac = pos & 0xFFFF;
            if (frac) {
                const int32_t s0 = t[i4++ & 3], s1 = t[i4++ & 3];
                out[i] = static_cast<s16>((s0 * u16(-frac) + s1 * frac) >> 16);
                i4 += 2;
            } else {
                out[i] = t[i4++ & 3];
                i4 += 3;
            }
        }
        for (int k = 3; k >= 0; --k) last[k] = t[--i4 & 3];
    } else {  // none: one input sample per output sample
        for (unsigned i = 0; i < count; ++i) out[i] = input(i);
        std::memcpy(last, out + count - 4, 4 * sizeof(s16));
    }
    return pos;
}

// --- mixing ---

constexpr unsigned kSamples = 96, kRemoteSamples = 18;  // 3 ms at 32 kHz and at 6 kHz

enum : uint32_t {
    MainL = 1u << 0, MainLRamp = 1u << 1, MainR = 1u << 2, MainRRamp = 1u << 3, MainS = 1u << 4, MainSRamp = 1u << 5,
    AuxAL = 1u << 6, AuxALRamp = 1u << 7, AuxAR = 1u << 8, AuxARRamp = 1u << 9, AuxAS = 1u << 10, AuxASRamp = 1u << 11,
    AuxBL = 1u << 12, AuxBLRamp = 1u << 13, AuxBR = 1u << 14, AuxBRRamp = 1u << 15, AuxBS = 1u << 16, AuxBSRamp = 1u << 17,
    AuxCL = 1u << 18, AuxCLRamp = 1u << 19, AuxCR = 1u << 20, AuxCRRamp = 1u << 21, AuxCS = 1u << 22, AuxCSRamp = 1u << 23,
};
uint32_t mixer_control(uint32_t m) {  // each group of five guest bits encodes one bus
    static constexpr auto kRoutes = [] {
        std::array<uint8_t, 32> table{};
        for (unsigned bits = 0; bits < table.size(); ++bits) {
            const unsigned left = (bits & 1) ? 1 : 0;
            const unsigned right = (bits & 2) ? 4 : 0;
            const unsigned stereo_ramp = (bits & 4) ? 15 : 0;
            const unsigned surround = (bits & 8) ? 16 : 0;
            const unsigned surround_ramp = (bits & 16) ? 48 : 0;
            table[bits] = static_cast<uint8_t>(left | right | stereo_ramp | surround | surround_ramp);
        }
        return table;
    }();
    return uint32_t(kRoutes[m & 31]) | (uint32_t(kRoutes[(m >> 16) & 31]) << 6) |
           (uint32_t(kRoutes[(m >> 21) & 31]) << 12) | (uint32_t(kRoutes[(m >> 26) & 31]) << 18);
}

struct Buses {
    int main_l[kSamples], main_r[kSamples], main_s[kSamples];
    int auxa_l[kSamples], auxa_r[kSamples], auxa_s[kSamples];
    int auxb_l[kSamples], auxb_r[kSamples], auxb_s[kSamples];
    int auxc_l[kSamples], auxc_r[kSamples], auxc_s[kSamples];
    int wm[8][kRemoteSamples];  // main0, aux0, main1, aux1, ...
};
Buses g_bus;
u16 g_last_main_volume = 0x8000;
u16 g_last_aux_volume[3] = {0x8000, 0x8000, 0x8000};
u16 g_compressor = 0;

struct BusPtrs {  // where a voice mixes this millisecond (the old versions mix 3 x 1 ms)
    int* regular[12];
    int* remote[8];
};
BusPtrs bus_ptrs() {
    Buses& b = g_bus;
    return {{b.main_l, b.main_r, b.main_s, b.auxa_l, b.auxa_r, b.auxa_s, b.auxb_l, b.auxb_r, b.auxb_s, b.auxc_l, b.auxc_r, b.auxc_s},
            {b.wm[0], b.wm[1], b.wm[2], b.wm[3], b.wm[4], b.wm[5], b.wm[6], b.wm[7]}};
}

s16 scale_sample(s16 sample, u16 volume) {
    // The full signed-sample and unsigned-volume product fits in int32_t.
    return static_cast<s16>(std::clamp((int32_t(sample) * volume) >> 15, -0x8000, 0x7FFF));
}
void mix_add(int* out, const s16* in, unsigned count, Volume& v, s16& dpop, bool ramp) {
    if (!count) return;
    if (!ramp || !v.delta) {
        if (!v.volume) {
            dpop = 0;
        } else if (v.volume == 0x8000) {
            for (unsigned i = 0; i < count; ++i) out[i] += in[i];
            dpop = in[count - 1];
        } else {
            const u16 volume = v.volume;
            unsigned i = 0;
#if defined(__x86_64__) || defined(_M_X64)
            if (count >= 8) {
                // Correct the signed high product for the unsigned Q15 gain.
                const __m128i gain = _mm_set1_epi16(static_cast<s16>(volume));
                const __m128i unsigned_gain = _mm_srai_epi16(gain, 15);
                for (; count - i >= 8; i += 8) {
                    const __m128i samples = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
                    const __m128i low = _mm_mullo_epi16(samples, gain);
                    const __m128i high = _mm_add_epi16(_mm_mulhi_epi16(samples, gain), _mm_and_si128(unsigned_gain, samples));
                    const __m128i scaled = _mm_packs_epi32(_mm_srai_epi32(_mm_unpacklo_epi16(low, high), 15),
                                                          _mm_srai_epi32(_mm_unpackhi_epi16(low, high), 15));
                    const __m128i sign = _mm_srai_epi16(scaled, 15);
                    auto* lo = reinterpret_cast<__m128i*>(out + i);
                    auto* hi = reinterpret_cast<__m128i*>(out + i + 4);
                    _mm_storeu_si128(lo, _mm_add_epi32(_mm_loadu_si128(lo), _mm_unpacklo_epi16(scaled, sign)));
                    _mm_storeu_si128(hi, _mm_add_epi32(_mm_loadu_si128(hi), _mm_unpackhi_epi16(scaled, sign)));
                }
            }
#endif
            for (; i < count; ++i) out[i] += scale_sample(in[i], volume);
            dpop = scale_sample(in[count - 1], volume);
        }
        return;
    }
    u16 volume = v.volume;
    for (unsigned i = 0; i < count; ++i) {
        dpop = scale_sample(in[i], volume);
        out[i] += dpop;
        volume = u16(volume + v.delta);
    }
    v.volume = volume;
}
void low_pass(s16* s, unsigned count, LowPass& f) {
    for (unsigned i = 0; i < count; ++i) f.yn1 = s[i] = clamp16((f.a0 * int32_t(s[i]) + f.b0 * int32_t(f.yn1)) >> 15);
}
void biquad(s16* s, unsigned count, Biquad& f) {
    for (unsigned i = 0; i < count; ++i) {
        const s16 x = s[i];
        int64_t t = int64_t(f.b0) * x + int64_t(f.b1) * f.xn1 + int64_t(f.b2) * f.xn2 + int64_t(f.a1) * f.yn1 + int64_t(f.a2) * f.yn2;
        t <<= 2;
        t += (t & 0x10000) ? 0x8000 : 0x7FFF;
        t >>= 16;
        const s16 y = clamp16(t);
        f.xn2 = f.xn1;
        f.yn2 = f.yn1;
        f.xn1 = x;
        f.yn1 = y;
        s[i] = y;
    }
}

void process_voice(Cpu& c, PB& pb, const BusPtrs& out, unsigned count) {
    if (pb.running != 1) return;
    // Four tables of 0x200 in the DSP's coefficient ROM (or make_coefs'): a voice block naming
    // another (a game's bug, a block not yet set up) would read past the copy here, on the host; it
    // resamples linearly.
    const s16* coefs = pb.coef_select < g_coefs.size() / 0x200 ? &g_coefs[size_t(pb.coef_select) * 0x200] : nullptr;
    s16 s[kSamples];
    Accelerator acc;
    acc.setup(c, pb);
    const uint32_t pos = resample([&](unsigned) { return acc.sample(pb.adpcm.coefs); }, s, count, pb.src.last, pb.src.frac,
                                  hilo(pb.src.ratio_hi, pb.src.ratio_lo), pb.src_type, coefs);
    pb.src.frac = u16(pos);
    pb.addr.cur_hi = u16(acc.current >> 16);
    pb.addr.cur_lo = u16(acc.current);
    pb.adpcm.yn1 = acc.yn1;
    pb.adpcm.yn2 = acc.yn2;
    pb.adpcm.pred_scale = acc.pred_scale;

    if (!pb.env.delta) {
        const u16 volume = static_cast<u16>(pb.env.volume);
        if (!volume) std::fill_n(s, count, s16{0});
        else if (volume != 0x8000)
            for (unsigned i = 0; i < count; ++i) s[i] = scale_sample(s[i], volume);
    } else {
        for (unsigned i = 0; i < count; ++i) {
            s[i] = clamp16((int32_t(s[i]) * int32_t(u16(pb.env.volume))) >> 15);
            pb.env.volume = s16(pb.env.volume + pb.env.delta);
        }
    }
    if (pb.lpf.on) low_pass(s, count, pb.lpf);
    if (g_version->biquad && pb.biquad.on) biquad(s, count, pb.biquad);

    pb.dpop = {};
    pb.remote_dpop = {};
    const uint32_t m = mixer_control(hilo(pb.mixer_control_hi, pb.mixer_control_lo));
    struct Route { uint32_t on, ramp; int* out; Volume* v; s16* dpop; };
    const Route routes[] = {
        {MainL, MainLRamp, out.regular[0], &pb.mixer.main_l, &pb.dpop.main_l},
        {MainR, MainRRamp, out.regular[1], &pb.mixer.main_r, &pb.dpop.main_r},
        {MainS, MainSRamp, out.regular[2], &pb.mixer.main_s, &pb.dpop.main_s},
        {AuxAL, AuxALRamp, out.regular[3], &pb.mixer.auxa_l, &pb.dpop.auxa_l},
        {AuxAR, AuxARRamp, out.regular[4], &pb.mixer.auxa_r, &pb.dpop.auxa_r},
        {AuxAS, AuxASRamp, out.regular[5], &pb.mixer.auxa_s, &pb.dpop.auxa_s},
        {AuxBL, AuxBLRamp, out.regular[6], &pb.mixer.auxb_l, &pb.dpop.auxb_l},
        {AuxBR, AuxBRRamp, out.regular[7], &pb.mixer.auxb_r, &pb.dpop.auxb_r},
        {AuxBS, AuxBSRamp, out.regular[8], &pb.mixer.auxb_s, &pb.dpop.auxb_s},
        {AuxCL, AuxCLRamp, out.regular[9], &pb.mixer.auxc_l, &pb.dpop.auxc_l},
        {AuxCR, AuxCRRamp, out.regular[10], &pb.mixer.auxc_r, &pb.dpop.auxc_r},
        {AuxCS, AuxCSRamp, out.regular[11], &pb.mixer.auxc_s, &pb.dpop.auxc_s},
    };
    for (const Route& r : routes)
        if (m & r.on) mix_add(r.out, s, count, *r.v, *r.dpop, (m & r.ramp) != 0);

    if (pb.remote) {  // the Wii Remote speakers: 6 kHz
        if (g_version->biquad && pb.remote_filter.on) {
            if (pb.remote_filter.on == 2) biquad(s, count, pb.remote_filter.biquad);
            else low_pass(s, count, pb.remote_filter.lpf);
        }
        const unsigned n = count == kSamples ? kRemoteSamples : 6;
        s16 wm[kRemoteSamples];
        pb.remote_src.frac = u16(resample([&](unsigned i) { return s[i]; }, wm, n, pb.remote_src.last, pb.remote_src.frac, 0x55555, 0, coefs));
        Volume* v[8] = {&pb.remote_mixer.main0, &pb.remote_mixer.aux0, &pb.remote_mixer.main1, &pb.remote_mixer.aux1,
                        &pb.remote_mixer.main2, &pb.remote_mixer.aux2, &pb.remote_mixer.main3, &pb.remote_mixer.aux3};
        s16* d[8] = {&pb.remote_dpop.main0, &pb.remote_dpop.aux0, &pb.remote_dpop.main1, &pb.remote_dpop.aux1,
                     &pb.remote_dpop.main2, &pb.remote_dpop.aux2, &pb.remote_dpop.main3, &pb.remote_dpop.aux3};
        for (unsigned k = 0; k < 8; ++k) {
            const unsigned bits = (pb.remote_mixer_control >> (2 * k)) & 3;
            if (bits) mix_add(out.remote[k], wm, n, *v[k], *d[k], (bits & 2) != 0);
        }
    }
}

void process_list(Cpu& c, uint32_t a) {
    PB pb;
    // A list whose links come round again (a block freed and linked twice, memory overwritten)
    // made the guest's thread mix forever: the game froze, where on the console the DSP is on its
    // own and only the sound goes wrong. AX has 96 voices: past 256 blocks the list is cut, said once.
    constexpr unsigned kMostBlocks = 256;
    for (unsigned walked = 0; a; ++walked) {
        if (walked == kMostBlocks) {
            static bool said = false;
            if (!std::exchange(said, true)) rt::log("dsp: the AX voice list goes past %u blocks (its links loop?): the rest are skipped", kMostBlocks);
            break;
        }
        // A voice that isn't playing (most of the 96, most of the time) mixes nothing, and its block
        // would go back as it came: only its link to the next is read. (Not with the older versions'
        // timed updates, which change a block whether or not it plays.) The words read are the first
        // run's, the same place in every layout.
        static_assert(offsetof(PB, running) / 2 < kUpdatesBegin);
        if (!g_version->old_commands) {
            const uint8_t* p = dsp::physical(&c, a, uint32_t(offsetof(PB, running) + 2));
            const auto word = [p](size_t i) { return u16((p[2 * i] << 8) | p[2 * i + 1]); };
            if (word(offsetof(PB, running) / 2) != 1) {
                a = hilo(word(offsetof(PB, next_hi) / 2), word(offsetof(PB, next_lo) / 2));
                continue;
            }
        }
        read_pb(c, a, pb);
        BusPtrs out = bus_ptrs();
        if (g_version->old_commands && (pb.updates.count[0] | pb.updates.count[1] | pb.updates.count[2])) {
            // Parameter changes timed to the millisecond: 32 (offset, value) pairs in memory.
            u16 upd[64];
            const uint8_t* p = dsp::physical(&c, hilo(pb.updates.data_hi, pb.updates.data_lo), sizeof upd);
            for (unsigned i = 0; i < 64; ++i) upd[i] = u16((p[2 * i] << 8) | p[2 * i + 1]);
            const u16 counts[3] = {pb.updates.count[0], pb.updates.count[1], pb.updates.count[2]};
            // An update's offset is a word of the guest's block, which lacks some of the struct's (this
            // layout's gap before the biquad): mapped through the layout's runs, so one aimed past the
            // gap (the remote's volumes and the rest) reaches its own field, not the one 6 words on.
            size_t run_count = 0;
            const auto layout_runs = runs(g_version->layout, run_count);
            const auto struct_word = [&](size_t guest) -> size_t {
                for (size_t r = 0; r < run_count; ++r) {
                    const size_t length = layout_runs[r].end - layout_runs[r].begin;
                    if (guest < length) return layout_runs[r].begin + guest;
                    guest -= length;
                }
                return kPbWords;  // past the guest's block
            };
            unsigned first = 0;
            bool counted = false;
            for (unsigned ms = 0; ms < 3; ++ms) {
                // (A count past the 32 pairs: what fits is applied, where the whole millisecond was skipped.)
                const unsigned n = first < 32 ? std::min<unsigned>(counts[ms], 32 - first) : 0;
                for (unsigned i = first; i < first + n; ++i) {
                    const u16 value = upd[2 * i + 1];
                    const size_t off = struct_word(upd[2 * i]);
                    if (off < kPbWords) {
                        // Apply a native-endian word to the PB image without staging the whole block.
                        std::memcpy(reinterpret_cast<unsigned char*>(&pb) + off * sizeof(value), &value, sizeof(value));
                    }
                }
                first += counts[ms];
                // (A voice-frame for the log once a frame, as for the newer versions, not once a millisecond.)
                if (pb.running == 1 && !std::exchange(counted, true)) ++dsp::stats().voices;
                process_voice(c, pb, out, 32);
                for (auto& r : out.regular) r += 32;
                for (auto& r : out.remote) r += 6;
            }
        } else {
            if (pb.running == 1) ++dsp::stats().voices;
            process_voice(c, pb, out, kSamples);
        }
        write_pb(c, a, pb);
        a = hilo(pb.next_hi, pb.next_lo);
    }
}

// --- the commands ---

void read_ints(Cpu& c, int* dst, uint32_t a, unsigned n) {
    const uint8_t* p = dsp::physical(&c, a, n * 4);
    for (unsigned i = 0; i < n; ++i) {
        uint32_t word;
        std::memcpy(&word, p + 4 * i, sizeof word);
        dst[i] = static_cast<int32_t>(std::byteswap(word));
    }
}
void write_ints(Cpu& c, uint32_t a, const int* src, unsigned n) {
    uint8_t* p = dsp::physical(&c, a, n * 4);
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t word = std::byteswap(static_cast<uint32_t>(src[i]));
        std::memcpy(p + 4 * i, &word, sizeof word);
    }
}
void volume_ramp(u16* out, u16 from, u16 to, unsigned n) {
    if (!n) return;
    if (from == to) {
        std::fill_n(out, n, from);
        return;
    }
    const float delta = float(int(to) - int(from)) / float(n);
    float v = from;
    for (unsigned i = 0; i < n; ++i) {
        v += delta;
        out[i] = u16(v);
    }
}

void setup(Cpu& c, uint32_t a) {  // each bus starts as value + i * delta
    int* regular[12];
    int* remote[8];
    const BusPtrs b = bus_ptrs();
    std::copy(std::begin(b.regular), std::end(b.regular), regular);
    std::copy(std::begin(b.remote), std::end(b.remote), remote);
    const uint8_t* p = dsp::physical(&c, a, 20 * 6);
    for (unsigned i = 0; i < 20; ++i) {
        const auto w = [&](unsigned k) { return u16((p[6 * i + 2 * k] << 8) | p[6 * i + 2 * k + 1]); };
        const int32_t value = int32_t((uint32_t(w(0)) << 16) | w(1));
        const s16 delta = s16(w(2));
        int* buf = i < 12 ? regular[i] : remote[i - 12];
        const unsigned n = i < 12 ? kSamples : kRemoteSamples;
        if (!value || !delta) std::fill_n(buf, n, value);
        else
            for (unsigned k = 0; k < n; ++k) buf[k] = value + int(k) * delta;
    }
}
void add_to_lr(Cpu& c, uint32_t a, int l_sign, int r_sign, bool two) {
    int v[2 * kSamples];
    read_ints(c, v, a, two ? 2 * kSamples : kSamples);
    for (unsigned i = 0; i < kSamples; ++i) {
        if (two) {
            g_bus.main_l[i] += v[i];
            g_bus.main_r[i] -= v[kSamples + i];
        } else {
            g_bus.main_l[i] += l_sign * v[i];
            g_bus.main_r[i] += r_sign * v[i];
        }
    }
}
void mix_aux(Cpu& c, unsigned aux, uint32_t write, uint32_t read, u16 volume) {
    u16 ramp[kSamples];
    volume_ramp(ramp, g_last_aux_volume[aux], volume, kSamples);
    g_last_aux_volume[aux] = volume;
    int* const src[3][3] = {{g_bus.auxa_l, g_bus.auxa_r, g_bus.auxa_s}, {g_bus.auxb_l, g_bus.auxb_r, g_bus.auxb_s}, {g_bus.auxc_l, g_bus.auxc_r, g_bus.auxc_s}};
    if (write)
        for (unsigned k = 0; k < 3; ++k) write_ints(c, write + k * kSamples * 4, src[aux][k], kSamples);
    int* const main[3] = {g_bus.main_l, g_bus.main_r, g_bus.main_s};
    int back[kSamples];
    for (unsigned k = 0; k < 3; ++k) {
        read_ints(c, back, read + k * kSamples * 4, kSamples);
        for (unsigned i = 0; i < kSamples; ++i) main[k][i] += int32_t((int64_t(back[i]) * ramp[i]) >> 15);
    }
}
void upload_aux_mix_lrsc(Cpu& c, unsigned aux, const uint32_t* addr, u16 volume) {
    int* l = aux ? g_bus.auxb_l : g_bus.auxa_l;
    int* r = aux ? g_bus.auxb_r : g_bus.auxa_r;
    int* s = aux ? g_bus.auxb_s : g_bus.auxa_s;
    write_ints(c, addr[0], l, kSamples);
    write_ints(c, addr[0] + kSamples * 4, r, kSamples);
    write_ints(c, addr[0] + 2 * kSamples * 4, s, kSamples);
    write_ints(c, addr[1], aux ? g_bus.auxc_s : g_bus.auxc_r, kSamples);
    u16 ramp[kSamples];
    volume_ramp(ramp, g_last_aux_volume[aux], volume, kSamples);
    g_last_aux_volume[aux] = volume;
    int* const dest[4] = {g_bus.main_l, g_bus.main_r, g_bus.main_s, g_bus.auxc_l};
    for (unsigned k = 0; k < 4; ++k) {
        read_ints(c, l, addr[2 + k], kSamples);  // the aux bus's left buffer is the scratch, as on the DSP
        for (unsigned i = 0; i < kSamples; ++i) dest[k][i] += int32_t((int64_t(l[i]) * ramp[i]) >> 15);
    }
}
void compressor(Cpu& c, u16 threshold, u16 release_frames, uint32_t table) {
    bool over = false;
    for (unsigned i = 0; i < kSamples && !over; ++i)
        over = std::abs(g_bus.main_l[i]) > int(threshold) || std::abs(g_bus.main_r[i]) > int(threshold);
    constexpr uint32_t kFrameBytes = kSamples * 2, kAttackEntries = 11;
    uint32_t offset;
    if (over) {
        offset = g_compressor * kFrameBytes;
        g_compressor = release_frames;
    } else if (g_compressor) {
        --g_compressor;
        offset = (kAttackEntries + g_compressor) * kFrameBytes;
    } else {
        return;
    }
    const uint8_t* p = dsp::physical(&c, table + offset, kFrameBytes);
    for (unsigned i = 0; i < kSamples; ++i) {
        const u16 k = u16((p[2 * i] << 8) | p[2 * i + 1]);
        g_bus.main_l[i] = int32_t((int64_t(g_bus.main_l[i]) * k) >> 15);
        g_bus.main_r[i] = int32_t((int64_t(g_bus.main_r[i]) * k) >> 15);
    }
}
void output(Cpu& c, uint32_t lr, uint32_t surround, u16 volume, bool with_auxc) {
    const u16 previous = g_last_main_volume;
    g_last_main_volume = volume;
    write_ints(c, surround, g_bus.main_s, kSamples);
    if (with_auxc) write_ints(c, surround + kSamples * 4, g_bus.auxc_l, kSamples);
    uint8_t* p = dsp::physical(&c, lr, kSamples * 4);
    const auto write = [&](unsigned i, s16 l, s16 r) {
        g_bus.main_l[i] = l;
        g_bus.main_r[i] = r;
        // The DMA buffer stores the right sample first, both in big-endian order.
        const uint32_t packed = std::byteswap((uint32_t(u16(r)) << 16) | u16(l));
        std::memcpy(p + i * 4, &packed, sizeof packed);
    };
    if (previous == 0x8000 && volume == 0x8000) {
#if defined(__x86_64__) || defined(_M_X64)
        static_assert(kSamples % 8 == 0);
        for (unsigned i = 0; i < kSamples; i += 8) {
            const auto saturate = [i](int* bus) {
                auto* lo = reinterpret_cast<__m128i*>(bus + i);
                auto* hi = reinterpret_cast<__m128i*>(bus + i + 4);
                const auto samples = _mm_packs_epi32(_mm_loadu_si128(lo), _mm_loadu_si128(hi));
                const auto sign = _mm_srai_epi16(samples, 15);
                _mm_storeu_si128(lo, _mm_unpacklo_epi16(samples, sign));
                _mm_storeu_si128(hi, _mm_unpackhi_epi16(samples, sign));
                return _mm_or_si128(_mm_slli_epi16(samples, 8), _mm_srli_epi16(samples, 8));
            };
            const auto l = saturate(g_bus.main_l);
            const auto r = saturate(g_bus.main_r);
            // Each packed pair contains the right sample before the left.
            _mm_storeu_si128(reinterpret_cast<__m128i*>(p + i * 4), _mm_unpacklo_epi16(r, l));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(p + i * 4 + 16), _mm_unpackhi_epi16(r, l));
        }
#else
        for (unsigned i = 0; i < kSamples; ++i) {
            const auto l = static_cast<s16>(std::clamp(g_bus.main_l[i], -0x8000, 0x7FFF));
            const auto r = static_cast<s16>(std::clamp(g_bus.main_r[i], -0x8000, 0x7FFF));
            write(i, l, r);
        }
#endif
    } else {
        u16 ramp[kSamples];
        volume_ramp(ramp, previous, volume, kSamples);
        for (unsigned i = 0; i < kSamples; ++i) {
            const s16 l = clamp16((int64_t(g_bus.main_l[i]) * ramp[i]) >> 15);
            const s16 r = clamp16((int64_t(g_bus.main_r[i]) * ramp[i]) >> 15);
            write(i, l, r);
        }
    }
    dsp::push_mail(0xDCD10004, true);  // DSP_SYNC
}
void output_remotes(Cpu& c, const uint32_t* addr) {
    for (unsigned k = 0; k < 4; ++k) {
        uint8_t* p = dsp::physical(&c, addr[k], kRemoteSamples * 2);
        for (unsigned i = 0; i < kRemoteSamples; ++i) {
            const u16 s = u16(clamp16(g_bus.wm[2 * k][i]));
            p[2 * i] = uint8_t(s >> 8);
            p[2 * i + 1] = uint8_t(s);
        }
    }
}

u16 g_list[512];

void run_list(Cpu& c) {
    // The two numberings: the old one has a separate "PB address" command and
    // an output without volume; otherwise the same operations.
    enum Op { Setup, AddAdd1, SubAdd1, AddSub2, PbAddr, Process, MixA, MixB, MixC, UplA, UplB, Compress, Out, OutDpl2, OutWm, End };
    static constexpr Op kNew[] = {Setup, AddAdd1, SubAdd1, AddSub2, Process, MixA, MixB, MixC, UplA, UplB, Compress, Out, OutDpl2, OutWm, End};
    static constexpr Op kOld[] = {Setup, AddAdd1, SubAdd1, AddSub2, PbAddr, Process, MixA, MixB, MixC, UplA, UplB, Compress, Out, OutDpl2, OutWm, End};
    const bool old = g_version->old_commands;
    unsigned i = 0;
    uint32_t pb = 0;
    const auto next = [&] {
        if (i >= std::size(g_list)) rt::fatal(&c, "an AX command list runs past 512 halfwords");
        return g_list[i++];
    };
    const auto addr = [&] {
        const u16 hi = next();
        return hilo(hi, next());
    };
    for (;;) {
        const u16 cmd = next();
        const size_t n = old ? std::size(kOld) : std::size(kNew);
        if (cmd >= n) rt::fatal(&c, "AX command %u: not known to this microcode", cmd);
        switch ((old ? kOld : kNew)[cmd]) {
            case Setup: setup(c, addr()); break;
            case AddAdd1: add_to_lr(c, addr(), 1, 1, false); break;
            case SubAdd1: add_to_lr(c, addr(), -1, 1, false); break;
            case AddSub2: add_to_lr(c, addr(), 0, 0, true); break;
            case PbAddr: pb = addr(); break;
            case Process: process_list(c, old ? pb : addr()); break;
            case MixA: case MixB: case MixC: {
                const unsigned aux = cmd - (old ? 6u : 5u);
                const u16 volume = next();
                const uint32_t w = addr();
                mix_aux(c, aux, w, addr(), volume);
                break;
            }
            case UplA: case UplB: {
                const unsigned aux = cmd - (old ? 9u : 8u);
                const u16 volume = next();
                uint32_t a[6];
                for (auto& x : a) x = addr();
                upload_aux_mix_lrsc(c, aux, a, volume);
                break;
            }
            case Compress: {
                const u16 threshold = next();
                const u16 frames = next();
                compressor(c, threshold, frames, addr());
                break;
            }
            case Out: case OutDpl2: {
                const u16 volume = (old || g_version->fixed_output) ? 0x8000 : next();
                const uint32_t surround = addr();
                output(c, addr(), surround, volume, (old ? kOld : kNew)[cmd] == OutDpl2);
                break;
            }
            case OutWm: {
                uint32_t a[4];
                for (auto& x : a) x = addr();
                output_remotes(c, a);
                break;
            }
            case End: return;
        }
    }
}

// --- mail ---

enum class State { ListSize, ListAddress, NextTask, Upload };
State g_state = State::ListSize;
uint16_t g_list_size = 0;

}  // namespace

bool known(uint32_t crc) {
    for (const Version& v : kVersions)
        if (v.crc == crc) return true;
    return false;
}

void start(uint32_t crc) {
    for (const Version& v : kVersions)
        if (v.crc == crc) g_version = &v;
    rt::log("dsp: AX as in %s", g_version->what);
    // A fresh boot of the microcode starts from its own initial state, not the last run's (a reset
    // to the ROM and AX booted again): the output and aux volumes the first frame ramps from, the
    // compressor's place in its release, and the buses.
    g_last_main_volume = 0x8000;
    std::fill(std::begin(g_last_aux_volume), std::end(g_last_aux_volume), u16{0x8000});
    g_compressor = 0;
    g_bus = {};
    std::ifstream f(qilin::host::user_folder() / "dsp_coef.bin", std::ios::binary);
    char raw[0x1000];
    // Exactly the coefficient ROM's 4096 bytes: a larger file (dsp_rom.bin renamed, say) was taken
    // whole and its first 4 KB played as filter taps, noise on every polyphase voice; a smaller one
    // was reported as no file at all.
    const bool whole = f && f.read(raw, sizeof raw) && f.gcount() == sizeof raw;
    const bool exact = whole && f.peek() == std::char_traits<char>::eof();
    if (exact) {
        for (size_t i = 0; i < g_coefs.size(); ++i) g_coefs[i] = s16((uint8_t(raw[2 * i]) << 8) | uint8_t(raw[2 * i + 1]));
        rt::log("dsp: polyphase resampling with dsp_coef.bin");
    } else if (f.is_open()) {
        rt::log("dsp: dsp_coef.bin in the user folder isn't the DSP's 4096-byte coefficient ROM (it is %s): "
                "polyphase voices are resampled with built-in tables", whole ? "larger" : "smaller");
        make_coefs();
    } else {
        rt::log("dsp: no dsp_coef.bin in the user folder: polyphase voices are resampled with built-in tables");
        make_coefs();
    }
    g_state = State::ListSize;
    dsp::push_mail(0xDCD10000, true);  // DSP_INIT
}

void mail(Cpu& c, uint32_t m) {
    switch (g_state) {
        case State::ListSize:
            if ((m & 0xFFFF0000u) != 0xBABE0000u) rt::fatal(&c, "AX expected a command list and got mail %08X", m);
            g_list_size = static_cast<uint16_t>(m);
            if (g_list_size >= std::size(g_list)) rt::fatal(&c, "an AX command list of %u halfwords: 512 or more, past its buffer", g_list_size);
            g_state = State::ListAddress;
            return;
        case State::ListAddress: {
            const uint8_t* p = dsp::physical(&c, m, g_list_size * 2u);
            for (unsigned i = 0; i < g_list_size; ++i) g_list[i] = u16((p[2 * i] << 8) | p[2 * i + 1]);
            ++dsp::stats().command_lists;
            run_list(c);
            dsp::push_mail(0xDCD10002, true);  // DSP_YIELD: the list is done
            g_state = State::NextTask;
            return;
        }
        case State::NextTask:
            m = 0xCDD10000u | (m & 0xFFFF);  // the task manager's mails
            switch (m) {
                case 0xCDD10000: dsp::push_mail(0xDCD10001, true); g_state = State::ListSize; return;  // resume
                case 0xCDD10001: rt::fatal(&c, "a DSP task asked AX to load another microcode: not handled");
                case 0xCDD10002: dsp::reset_to_rom(); return;
                case 0xCDD10003: g_state = State::ListSize; return;  // continue
                default: rt::fatal(&c, "AX got task mail %08X: not known", m);
            }
        case State::Upload: return;
    }
}

}  // namespace rp::ax
