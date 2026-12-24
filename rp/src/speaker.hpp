// The Wii Remote's speaker, heard through the PC's sound.
//
// The game mixes each remote's speaker sound in AX (6,000 samples a second),
// encodes it 40 samples at a time with the SDK's encoder (WENC) and sends
// the 20 bytes to the remote (WPADSendStreamData), whose sound chip decodes
// them: Yamaha's 4-bit ADPCM, the high half of each byte first. Here the
// remote's side: the decoder, and a short queue per remote that the audio
// DMA's buffers draw from (dsp.cpp), resampled to their rate and added to
// both channels (alike, or each remote from its own side: speaker_gains).
//
// The decoder is checked against the game's own encoder (`wiiplay
// --check-speaker`, main.cpp): after every block the encoder's own idea of
// the decoded signal and step must be exactly the decoder's.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rp {

// Yamaha 4-bit ADPCM: each code is a sign and three bits of magnitude against
// a step that grows after large codes and shrinks after small ones.
struct SpeakerDecoder {
    int32_t signal = 0;
    int32_t step = 127;

    void reset() { signal = 0, step = 127; }
    int16_t code(unsigned n) {
        static constexpr int32_t kScale[8] = {230, 230, 230, 230, 307, 409, 512, 614};  // over 256
        // Split the step into eighths and a remainder. The table accounts for
        // the separate truncation of each fractional term.
        static constexpr auto remainder_delta = [] {
            std::array<std::array<int8_t, 16>, 8> table{};
            for (int r = 0; r < 8; ++r) {
                for (unsigned code = 0; code < 16; ++code) {
                    const int delta = (code & 4 ? r : 0) + (code & 2 ? r >> 1 : 0) + (code & 1 ? r >> 2 : 0);
                    table[r][code] = static_cast<int8_t>(code & 8 ? -delta : delta);
                }
            }
            return table;
        }();
        static constexpr int32_t multiplier[16] = {1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13, -15};
        const unsigned code = n & 15;
        const int32_t delta = (step >> 3) * multiplier[code] + remainder_delta[step & 7][code];
        signal = std::clamp(signal + delta, -32768, 32767);
        step = std::clamp(step * kScale[n & 7] >> 8, 127, 24576);
        return static_cast<int16_t>(signal);
    }
    // `bytes` of codes, two samples each, into `out`.
    void decode(const uint8_t* in, size_t bytes, int16_t* out) {
        for (size_t i = 0; i < bytes; ++i) {
            out[2 * i] = code(in[i] >> 4);
            out[2 * i + 1] = code(in[i] & 15);
        }
    }
};

// One remote's speaker: what it has been sent and not yet played.
class Speaker {
public:
    static constexpr unsigned kRate = 6000;
    // What waits is kept between one and four blocks (7 to 27 ms): the game sends a block every
    // 6.7 ms by its own alarm, and the DMA's buffers take them at their own pace.
    static constexpr size_t kBlock = 40, kMost = 4 * kBlock;

    void reset() {
        decoder_.reset();
        discard_playback();
    }

    // Dropping late audio must not change the ADPCM state for the next packet.
    void discard_playback() {
        first_ = size_ = 0;
        at_ = 0;
        last_ = 0;
        playing_ = false;
    }
    void set_volume(unsigned v) { volume_ = std::min(v, 127u); }  // the remote's own, 0 to 127
    void set_muted(bool m) { muted_ = m; }

    // A block from the game (WPADSendStreamData).
    void send(const uint8_t* bytes, size_t n) {
        if (n == 0) return;
        ++blocks_, loud_ += std::any_of(bytes, bytes + n, [](uint8_t b) { return b != 0x00 && b != 0x88 && b != 0x80 && b != 0x08; });
        for (size_t i = 0; i < n; ++i) {
            enqueue(decoder_.code(bytes[i] >> 4));
            enqueue(decoder_.code(bytes[i] & 15));
        }
    }

    // Add its sound to `stereo` (left, right pairs) at the gains left and right (256: whole); the DMA
    // mixer clips after combining all speakers.
    void mix(int32_t* stereo, size_t frames, unsigned rate, bool on, int32_t left = 256, int32_t right = 256) {
        if (frames == 0 || rate == 0) return;
        if (!playing_) {
            if (size_ < 2 * kBlock) return;  // a block in hand before it starts, so the next arrives in time
            playing_ = true;
        }
        constexpr uint32_t one = 0x10000;
        const uint32_t step = static_cast<uint32_t>((uint64_t{kRate} << 16) / rate);
        if (!on || muted_ || volume_ == 0) {
            // Advance the same fixed-point playback position without producing
            // samples. Check for a drained buffer before multiplying by frames.
            const uint32_t until_empty = static_cast<uint32_t>(size_) * one - at_;
            if (step != 0 && frames > (until_empty - 1) / step) {
                discard_playback();
            } else {
                at_ += static_cast<uint32_t>(frames) * step;
                consume(at_ / one, first_, size_, last_, at_);
            }
            return;
        }
        // Keep the playback cursor local while writing the caller's mix buffer.
        size_t first = first_, remaining = size_;
        int16_t last = last_;
        uint32_t phase = at_;
        const int32_t volume = static_cast<int32_t>(volume_);
        for (size_t i = 0; i < frames; ++i) {
            const int32_t a = last, b = queue_[first];
            const int32_t s = a + (((b - a) * static_cast<int32_t>(phase >> 4)) >> 12);
            const int32_t v = s * volume / 127;
            stereo[2 * i] += v * left / 256;
            stereo[2 * i + 1] += v * right / 256;
            phase += step;
            const size_t played = phase / one;
            if (played >= remaining) {
                // Rearm buffering even when the last frame in this call drains the queue.
                discard_playback();
                return;
            }
            consume(played, first, remaining, last, phase);
        }
        first_ = first;
        size_ = remaining;
        last_ = last;
        at_ = phase;
    }

    size_t queued() const { return size_; }
    // Blocks sent since the last call, and how many of them weren't silence (for the log).
    void take_counts(uint64_t& blocks, uint64_t& loud) { blocks = blocks_, loud = loud_, blocks_ = loud_ = 0; }

private:
    void consume(size_t played, size_t& first, size_t& remaining, int16_t& last, uint32_t& phase) const {
        if (!played) return;
        last = queue_[(first + played - 1) % kMost];
        first = (first + played) % kMost;
        remaining -= played;
        phase &= 0xFFFFu;
    }

    void enqueue(int16_t sample) {
        if (size_ == kMost) {
            // Keep the preceding sample for interpolation into the retained audio.
            if (playing_) last_ = queue_[first_];
            queue_[first_] = sample;
            first_ = (first_ + 1) % kMost;
        } else {
            queue_[(first_ + size_) % kMost] = sample;
            ++size_;
        }
    }

    SpeakerDecoder decoder_;
    std::array<int16_t, kMost> queue_{};
    size_t first_ = 0, size_ = 0;
    uint32_t at_ = 0;      // 16.16 of the way from last_ to the queue's front
    int16_t last_ = 0;
    unsigned volume_ = 64;
    uint64_t blocks_ = 0, loud_ = 0;
    bool muted_ = false, playing_ = false;
};

// The remotes' speakers (wpad.cpp sends; dsp.cpp mixes them into each buffer the audio DMA
// plays). All on guest threads, which run one at a time.
inline Speaker g_speakers[4];  // (one for each remote, wpad.cpp)
inline std::atomic<bool> g_speakers_on{true};  // the settings': heard at all (the main thread sets it)
// The settings': each remote's speaker heard from its own place, left to right by player (remote 1 at
// the left), so that with several players it is heard whose remote made a sound; off, all four in the
// middle, as from one speaker. (From Wii Party QilinRecomp.)
inline std::atomic<bool> g_speakers_spread{false};
// The left and right gains (256: whole) of remote `r` when spread: a balance, the nearer side whole.
inline void speaker_gains(int r, bool spread, int32_t& left, int32_t& right) {
    static constexpr int32_t kLeft[4] = {256, 256, 160, 64}, kRight[4] = {64, 160, 256, 256};
    left = spread ? kLeft[r & 3] : 256;
    right = spread ? kRight[r & 3] : 256;
}

}  // namespace rp
