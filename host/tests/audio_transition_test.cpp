// The 2 ms bridge at the edges of a gap in the sound (audio.hpp's AudioTransitions): a start, a
// trim of the queue, running dry and starting again, continuous sound left bit for bit, ramps
// across short callbacks. No device.
// (From Mario Kart: Double Dash!! QilinRecomp.)
#include "qilin/host/audio.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}
}
int main() {
    using namespace qilin::host;
    for (unsigned rate : {32000u, 48000u}) {
        AudioTransitions t;
        t.set_rate(rate);
        const size_t ramp = rate / 500;
        std::vector<int16_t> data(2 * (ramp + 1), 12000);
        t.process(data.data(), ramp + 1, ramp + 1);
        check(data[0] == 0 && data[2 * ramp] == 12000, "playback starts with a bounded fade from silence");
        std::fill(data.begin(), data.end(), int16_t(-12000));
        t.process(data.data(), ramp + 1, ramp + 1, true);
        check(data[0] == 12000 && data[2 * ramp] == -12000, "a queue trim bridges the old and new samples");
        bool smooth = true;
        for (size_t i = 1; i <= ramp; ++i) smooth &= std::abs(int(data[2 * i]) - data[2 * (i - 1)]) <= 24000 / int(ramp) + 1;
        check(smooth, "the trim does not create a full-amplitude sample jump");
        t.process(data.data(), 0, ramp + 1);
        check(data[0] == -12000 && data[2 * ramp] == 0, "running dry fades the last sample to actual silence");
        std::fill(data.begin(), data.end(), int16_t(8000));
        t.process(data.data(), ramp + 1, ramp + 1);
        check(data[0] == 0 && data[2 * ramp] == 8000, "fresh sound resumes from silence without a click");
        for (size_t i = 0; i <= ramp; ++i) data[2 * i] = int16_t(i * 5), data[2 * i + 1] = int16_t(-int(i) * 7);
        const auto expected = data;
        t.process(data.data(), ramp + 1, ramp + 1);
        check(data == expected, "continuous stereo samples pass through bit for bit");
        // Boundaries and ramps can span callbacks shorter than the ramp.
        t.set_rate(rate);
        int16_t pair[2] = {10000, -10000};
        for (size_t i = 0; i <= ramp; ++i) {
            pair[0] = 10000; pair[1] = -10000;
            t.process(pair, 1, 1);
            check(pair[0] >= 0 && pair[1] == -pair[0], "a split ramp preserves stereo polarity");
        }
        check(pair[0] == 10000 && pair[1] == -10000, "a ramp finishes across short callbacks");

        // A short refill interrupted by another gap can cross two transitions
        // within one callback. The split must sound exactly like separate callbacks.
        AudioTransitions split = t;
        std::fill(data.begin(), data.end(), int16_t(-15000));
        auto separate = data;
        t.process(data.data(), 3, ramp + 1, true);
        split.process(separate.data(), 3, 3, true);
        split.process(separate.data() + 6, 0, ramp - 2);
        check(data == separate, "a mixed callback bridges the same samples as two callbacks");

    }
    // The volume: a change (the mute when another window takes the focus) reaches the samples over
    // 10 ms, not in one step; full volume leaves them bit for bit.
    for (unsigned rate : {32000u, 48000u}) {
        AudioGain g;
        g.set_rate(rate);
        const size_t ramp = rate / 100;
        std::vector<int16_t> data(2 * (ramp + 8), 20000);
        for (size_t i = 0; i < ramp + 8; ++i) data[2 * i + 1] = -20000;
        auto copy = data;
        g.process(copy.data(), ramp + 8);
        check(copy == data, "full volume passes the samples as they are");
        g.set(0.0f);
        copy = data;
        for (size_t at = 0; at < ramp + 8; at += 7) g.process(copy.data() + 2 * at, std::min<size_t>(7, ramp + 8 - at));  // short callbacks
        bool smooth = copy[0] > 19000;
        for (size_t i = 1; i < ramp + 8; ++i)
            smooth &= copy[2 * i] <= copy[2 * (i - 1)] && copy[2 * (i - 1)] - copy[2 * i] <= 20000 / int(ramp) + 2 && copy[2 * i + 1] == -copy[2 * i];
        check(smooth, "muting fades over 10 ms, both channels alike, no step");
        check(copy[2 * ramp] == 0 && copy[2 * (ramp + 7)] == 0 && g.now() == 0.0f, "and is silent after it");
        g.set(0.5f);
        copy = data;
        g.process(copy.data(), ramp + 8);
        check(copy[0] > 0 && copy[0] < 200 && copy[2 * (ramp + 7)] == 10000, "unmuting rises to the volume over 5 ms (half way)");
        g.jump(0.25f);
        copy = data;
        g.process(copy.data(), 1);
        check(copy[0] == 5000 && copy[1] == -5000, "a device opened takes the volume at once");
    }
    // The queue's own rules (AudioQueue): past the cap the oldest sound goes, down to the target,
    // and the newest stays in order; run dry, it waits for the target's worth before it plays
    // again (one gap rather than many); a wrap round its ring keeps the order.
    {
        AudioQueue q(100, 200);
        const auto frames = [](int first, int count) {
            std::vector<int16_t> lr;
            for (int i = first; i < first + count; ++i) lr.push_back(int16_t(i)), lr.push_back(int16_t(-i));
            return lr;
        };
        auto a = frames(0, 150), b = frames(150, 100);
        check(q.push(a.data(), 150) == 0 && q.size() == 150, "a queue under its cap keeps everything");
        check(q.push(b.data(), 100) == 150 && q.size() == 100, "over the cap: trimmed to the target");
        std::vector<int16_t> out(2 * 80);
        bool dry = false;
        check(q.pull(out.data(), 40, dry) == 40 && !dry && out[0] == 150 && out[1] == -150, "what is kept is the newest, oldest first");
        check(q.pull(out.data(), 80, dry) == 60 && dry && out[0] == 190 && out[2 * 59] == 249, "running dry gives what is left");
        auto c = frames(250, 50);
        q.push(c.data(), 50);
        check(q.pull(out.data(), 40, dry) == 0 && !q.playing(), "after running dry it waits for the target's worth");
        auto d = frames(300, 60), e = frames(360, 100);
        q.push(d.data(), 60);
        bool ordered = q.pull(out.data(), 80, dry) == 80 && !dry;
        for (int i = 0; i < 80 && ordered; ++i) ordered = out[2 * i] == 250 + i && out[2 * i + 1] == -(250 + i);
        q.push(e.data(), 100);  // (from frame 110 of a ring of 150: round its end)
        out.resize(2 * 130);
        ordered = ordered && q.pull(out.data(), 130, dry) == 130 && !dry;
        for (int i = 0; i < 130 && ordered; ++i) ordered = out[2 * i] == 330 + i && out[2 * i + 1] == -(330 + i);
        check(ordered, "then plays on in order, across the ring's end");
    }
    // New limits (a device that takes a different period: set_device_period) under what is queued:
    // the oldest goes, down to the new target, and the newest plays on in order; raised limits let
    // the queue grow past its old cap, keeping what it holds.
    {
        AudioQueue q(100, 200);
        std::vector<int16_t> lr;
        for (int i = 0; i < 180; ++i) lr.push_back(int16_t(i)), lr.push_back(int16_t(-i));
        q.push(lr.data(), 180);
        q.set_limits(50, 120);
        bool dry = false;
        std::vector<int16_t> out(2 * 60);
        bool newest = q.size() == 50 && q.pull(out.data(), 50, dry) == 50 && !dry;
        for (int i = 0; i < 50 && newest; ++i) newest = out[2 * i] == 130 + i && out[2 * i + 1] == -(130 + i);
        check(newest, "limits lowered under what is queued keep the newest, down to the new target");
        q.set_limits(200, 400);
        q.push(lr.data(), 180);
        q.push(lr.data(), 180);
        check(q.size() == 360, "raised limits let the queue hold past its old cap");
        out.resize(2 * 360);
        bool kept = q.pull(out.data(), 360, dry) == 360 && !dry;
        for (int i = 0; i < 360 && kept; ++i) kept = out[2 * i] == i % 180 && out[2 * i + 1] == -(i % 180);
        check(kept, "and plays what it holds in order");
    }
    std::printf("audio_transition_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
