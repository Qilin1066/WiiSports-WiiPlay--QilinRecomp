// The 2 ms bridge at the edges of a gap in the sound (audio.hpp's AudioTransitions): a start, a
// trim of the queue, running dry and starting again, continuous sound left bit for bit, ramps
// across short callbacks. No device.
// (From Mario Kart: Double Dash!! QilinRecomp.)
#include "qilin/host/audio.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <utility>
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
    // A drop goes from what would have played next into what is kept, crossfaded (AV-Flipper's); across the
    // ring's end as well.
    for (const size_t fade : {size_t{0}, size_t{32}}) {
        AudioQueue q(100, 200);
        std::vector<int16_t> warm(2 * 130, 0), old(2 * 150, 100), fresh(2 * 100, 1700), out(2 * 100);
        bool dry = false;
        q.push(warm.data(), 130);
        q.pull(out.data(), 100, dry);
        q.pull(out.data(), 29, dry);
        q.set_crossfade(fade);
        q.push(old.data(), 150);
        q.pull(out.data(), 1, dry);
        const size_t dropped = q.push(fresh.data(), 100);
        check(q.pull(out.data(), 100, dry) == 100 && dropped == 150 && q.crossfaded() == (fade != 0), "a drop says whether it was crossfaded");
        if (fade) check(std::abs(int(out[0]) - 100) < 100 && std::abs(int(out[2 * (fade - 1)]) - 1700) < 60 && out[2 * fade] == 1700,
                        "it goes over from the next frame into the kept sound, then leaves it as it is");
        else check(out[0] == 1700, "with no crossfade the drop is a plain jump");
        AudioQueue trim(100, 200);
        trim.set_crossfade(fade);
        trim.push(old.data(), 150);
        trim.set_limits(20, 60);
        check(trim.size() == 20 && trim.crossfaded() == (fade != 0), "a trim to a shorter cap crossfades as well");
    }
    // The queue made again at another rate: the same time's worth, the same pitch, playing on.
    {
        AudioQueue q(100, 4000);
        std::vector<int16_t> tone;
        const auto wave = [](double seconds) { return 10000.0 * std::sin(6.283185307179586 * 440.0 * seconds); };
        for (int i = 0; i < 3200; ++i) tone.push_back(int16_t(std::lround(wave(i / 32000.0)))), tone.push_back(tone.back());
        q.push(tone.data(), 3200);
        q.resample(32000, 48000);
        std::vector<int16_t> out(2 * 4800);
        bool dry = false;
        bool good = q.size() == 4800 && q.pull(out.data(), 4800, dry) == 4800;
        for (int i = 4; i < 4790 && good; ++i) good = std::fabs(double(out[2 * size_t(i)]) - wave(i / 48000.0)) < 120.0;
        check(good, "a new rate keeps the queue's length in time, its pitch and its shape");
        q.resample(48000, 32000);
        check(q.size() == 0, "an empty queue has nothing to make again");
    }
    // More is held while the queue keeps running dry, and less again after a calm minute.
    {
        AudioCushion c;
        check(!c.dry(1000, 5) && !c.dry(2000, 5) && c.ms(2000) == 0, "two dry moments are not yet a habit");
        check(c.dry(3000, 5) && c.ms(3000) == 10, "the third within ten seconds adds 10 ms");
        check(!c.dry(4000, 400) && c.ms(4000) == 10, "a stall of the game doesn't count");
        for (int i = 0; i < 30; ++i) c.dry(uint64_t(5000 + i * 100), 5);
        check(c.ms(8000) == 40, "at most 40 ms");
        check(c.ms(8000 + 61'000) == 30, "a calm minute takes 10 ms off");
        AudioCushion rare;
        for (int i = 0; i < 10; ++i) rare.dry(uint64_t(1 + i * 9000), 5);
        check(rare.ms(90000) == 0, "a gap now and then adds nothing");
    }
    {
        std::vector<std::string> names;
        for (const char* name : {"Headset", "Speakers", "Headset", "Headset"}) names.push_back(numbered_name(name, names));
        check(names[0] == "Headset" && names[1] == "Speakers" && names[2] == "Headset (2)" && names[3] == "Headset (3)",
              "devices of one name are numbered, the first keeps its plain name");
    }
    // A steady volume: every sample to its nearest value (cut off towards 0, all were up to a step short).
    for (const float volume : {0.01f, 0.3f, 0.5f, 0.99f}) {
        AudioGain g;
        g.set_rate(32000);
        g.jump(volume);
        std::vector<int16_t> all(65536);
        for (int i = 0; i < 65536; ++i) all[size_t(i)] = static_cast<int16_t>(i - 32768);
        g.process(all.data(), 32768);
        bool nearest = true;
        for (int i = 0; i < 65536; ++i) nearest &= std::lround(float(i - 32768) * volume) == all[size_t(i)];
        check(nearest, "a volume below the full one rounds to the nearest sample");
    }
    // Mono, balance and night mode.
    {
        AudioShaper s;
        s.set_rate(48000);
        std::vector<int16_t> data(2 * 4800);
        for (size_t i = 0; i < data.size() / 2; ++i) data[2 * i] = 20000, data[2 * i + 1] = -4000;
        auto copy = data;
        s.process(copy.data(), 4800);
        check(copy == data && s.idle(), "without a shape the samples pass as they are");
        s.set({.mono = true});
        s.process(copy.data(), 4800);
        bool smooth = true;
        for (size_t i = 1; i < 4800; ++i) smooth &= std::abs(copy[2 * i] - copy[2 * (i - 1)]) <= 20000 / 480 * 32;
        check(smooth && copy[2 * 4799] == 8000 && copy[2 * 4799 + 1] == 8000, "mono: both sides reach their middle in small steps");
        s.jump({.balance = 50});
        copy = data;
        s.process(copy.data(), 4800);
        check(copy[0] == 10000 && copy[1] == -4000, "balance to the right takes from the left only");
        s.jump({.balance = -100});
        copy = data;
        s.process(copy.data(), 4800);
        check(copy[0] == 20000 && copy[1] == 0, "all the way left: the right is silent");
        s.jump({.night = true});
        std::vector<int16_t> loud(2 * 48000), quiet(2 * 48000);
        for (size_t i = 0; i < 48000; ++i) {
            loud[2 * i] = loud[2 * i + 1] = i % 100 < 50 ? 32767 : -32768;
            quiet[2 * i] = quiet[2 * i + 1] = i % 100 < 50 ? 1000 : -1000;
        }
        s.process(loud.data(), 48000);
        check(std::abs(loud[2 * 47000]) > 10000 && std::abs(loud[2 * 47000]) < 16000, "night mode brings loud sound down");
        s.jump({.night = true});
        s.process(quiet.data(), 48000);
        check(std::abs(quiet[2 * 47000]) == 2000, "and quiet sound up");
        // A loud sound after a quiet moment: raised with it, it went past full scale for the first milliseconds.
        for (const size_t callback : {size_t(4800), size_t(480), size_t(441)}) {
            s.jump({.night = true});
            std::vector<float> onset(2 * 9600);
            for (size_t i = 0; i < 9600; ++i)
                onset[2 * i] = onset[2 * i + 1] = (i < 4810 ? 300.0f : 30000.0f) * std::sin(float(i) * 0.05f);
            const auto game = onset;
            for (size_t at = 0; at < 9600; at += callback) s.process(onset.data() + 2 * at, std::min(callback, 9600 - at));
            size_t flat = 0;
            for (size_t i = 0; i < onset.size(); ++i) flat += std::fabs(onset[i]) >= 32767.0f;
            check(flat == 0, "night mode doesn't cut a sudden loud sound off");
            check(onset[2 * 4700] == game[2 * 4700] * 2, "the quiet before it is raised");
        }
        std::vector<int16_t> six = {100, 200, 300, 400, 500, 700};
        s.jump({.mono = true});
        s.process(six.data(), 1, 6);
        check(six == std::vector<int16_t>({150, 150, 300, 400, 600, 600}), "5.1: the front and rear pairs, the centre left alone");
        s.jump({.mono = true});
        s.process(six.data(), 6, 1);
        check(six[0] == 150, "one channel has no sides");
    }
    {
        // A steady sound while the balance, mono and night mode are moved about: no step to be heard in it.
        AudioShaper shaper;
        std::vector<float> part;
        unsigned seed = 7;
        const auto next = [&](unsigned n) { return (seed = seed * 1103515245u + 12345u) / 65536u % n; };
        float last[2] = {8000, -2000}, step = 0;
        for (int k = 0; k < 4000; ++k) {
            if (next(6) == 0) shaper.set({next(2) != 0, next(2) != 0, int(next(201)) - 100});
            const size_t frames = 1 + next(700);
            part.resize(frames * 2);
            for (size_t i = 0; i < frames; ++i) part[i * 2] = 8000, part[i * 2 + 1] = -2000;
            shaper.process(part.data(), frames);
            for (size_t i = 0; i < part.size(); ++i) step = std::max(step, std::fabs(part[i] - std::exchange(last[i & 1], part[i])));
        }
        std::printf("the largest step while the sound's settings change: %.1f of 8000\n", double(step));
        check(step < 120, "changing the balance, mono and night mode makes no steps");
    }
    std::printf("audio_transition_test: %d failures\n", failures);
    return failures ? 1 : 0;
}
