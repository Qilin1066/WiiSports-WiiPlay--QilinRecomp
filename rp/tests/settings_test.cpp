// The settings file (rp/src/settings.cpp): what it writes reads back
// the same, edits are read, and mistakes are reported with their line.
#include <chrono>
#include <cstdio>
#include <limits>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "settings.hpp"
#include "qilin/host/pad.hpp"
#include "qilin/rt/file_worker.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

bool same(const rp::Settings& a, const rp::Settings& b) {
    if (a.scale != b.scale || a.fullscreen != b.fullscreen || a.monitor != b.monitor ||
        a.scaling != b.scaling || a.smooth != b.smooth || a.smaa != b.smaa || a.fsr != b.fsr || a.sharpness != b.sharpness || a.look != b.look || a.scanlines != b.scanlines || a.mask != b.mask ||
        a.anisotropy != b.anisotropy || a.msaa != b.msaa || a.fsr3 != b.fsr3 || a.fsr3_frame_generation != b.fsr3_frame_generation || a.draw_distance != b.draw_distance || a.lod_bias != b.lod_bias || a.true_color != b.true_color || a.vsync != b.vsync || a.low_latency != b.low_latency || a.gpu != b.gpu || a.rumble != b.rumble || a.second_player != b.second_player || a.speaker != b.speaker || a.speaker_spread != b.speaker_spread ||
        a.controller1 != b.controller1 || a.controller2 != b.controller2 || a.stick_threshold != b.stick_threshold ||
        a.trigger_threshold != b.trigger_threshold || a.pointer_deadzone != b.pointer_deadzone || a.rumble_strength != b.rumble_strength ||
        a.volume != b.volume || a.mute_unfocused != b.mute_unfocused || a.pause_unfocused != b.pause_unfocused || a.pause_on_disconnect != b.pause_on_disconnect || a.pause_asleep != b.pause_asleep || a.menu_language != b.menu_language || a.language != b.language || a.widescreen != b.widescreen || a.sound != b.sound || a.eurgb60 != b.eurgb60 ||
        a.aspect_w != b.aspect_w || a.aspect_h != b.aspect_h || a.aspect_auto != b.aspect_auto || a.hud != b.hud || a.sound_device != b.sound_device || a.sound_latency_ms != b.sound_latency_ms || a.hud_placement != b.hud_placement || a.hud_inset_x != b.hud_inset_x || a.hud_inset_y != b.hud_inset_y || a.frame_rate != b.frame_rate ||
        a.texture_dump != b.texture_dump || a.texture_load != b.texture_load || a.variable_refresh != b.variable_refresh ||
        a.window_width != b.window_width || a.window_height != b.window_height || a.window_x != b.window_x || a.window_y != b.window_y ||
        a.window_maximized != b.window_maximized || a.sticks != b.sticks || a.nunchuk != b.nunchuk || a.motion_controls != b.motion_controls)
        return false;
    if (a.muted != b.muted || a.phone_rumble != b.phone_rumble || a.mono != b.mono || a.night_mode != b.night_mode || a.balance != b.balance || a.brightness != b.brightness ||
        a.contrast != b.contrast || a.gamma != b.gamma || a.saturation != b.saturation || a.colour_aid != b.colour_aid ||
        a.colour_aid_strength != b.colour_aid_strength)
        return false;
    for (unsigned c = 0; c < rp::kBindingCount; ++c) {
        if (a.controls[c].size() != b.controls[c].size()) return false;
        for (size_t i = 0; i < a.controls[c].size(); ++i) {
            const auto &x = a.controls[c][i], &y = b.controls[c][i];
            if (x.kind != y.kind || x.pad != y.pad || x.key != y.key) return false;
        }
    }
    return true;
}

// The error a text gives, or "" if it reads.
std::string error_of(const std::string& text, bool legacy = false) {
    rp::Settings s;
    std::string e;
    return rp::parse_settings(text, s, e, legacy) ? "" : e;
}

#include "settings_cross_regressions.inc"

}  // namespace

int main() try {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    {
        rp::Settings display;
        display.scale = 3;
        display.anisotropy = 8;
        display.scaling = qilin::host::Scaling::stretch;
        const std::string saved = rp::settings_text(display);
        rp::set_original_display(display, true);
        check(display.scaling == qilin::host::Scaling::fit, "Original keeps the console picture's shape");
        check(display.scale == 1 && display.anisotropy == 1, "Original uses native resolution and filtering");
        check(rp::settings_text(display) == saved, "Original does not change the saved picture settings");
        // What the log and "Copy details for a report" say of the settings.
        rp::Settings changed = rp::default_settings();
        check(rp::changed_settings(changed) == "none", "nothing changed from the defaults");
        changed.pause_unfocused = true, changed.sound_device = "Somebody's headset";
        const std::string said = rp::changed_settings(changed);
        check(said.find("display.pause_unfocused = true") != std::string::npos && said.find("sound_device = (set)") != std::string::npos &&
                  said.find("Somebody") == std::string::npos,
              "the changed settings are named, a device's own name is not");
        rp::set_original_display(display, false);
        check(display.scaling == qilin::host::Scaling::stretch, "leaving Original restores stretch scaling");
        check(display.scale == 3 && display.anisotropy == 8, "leaving Original restores the enhanced settings");
        display.draw_distance = 4;
        rp::set_original_display(display, true);
        check(display.draw_distance == 1, "Original draws as far as the console (the far plane wasn't reset)");
        rp::set_original_display(display, false);
        check(display.draw_distance == 4, "leaving Original restores the draw distance");
    }
    {
        // The menu's places: picked under one second-player mode, written under another that uses both.
        rp::Settings two;
        two.second_player = 1;
        two.controller1 = "pad", two.controller2 = "pad";
        rp::Settings back;
        std::string e;
        check(rp::parse_settings(rp::settings_text(two), back, e) && back.controller1 == "pad" && back.controller2.empty(),
              "two used places naming one controller are written with the later automatic, so the next start reads the file");
    }
    test_cross_game_settings();
    {
        std::vector<std::string> errors;
        const auto settings = rp::parse_settings_keeping_going("[display]\nvsync = invalid\nvsync = false\nvsync = true\n", errors);
        check(!settings.vsync && errors.size() == 2 && errors.back().find("set twice") != std::string::npos,
              "settings recovery keeps the first valid declaration of a key");
        errors.clear();
        const auto recovered = rp::parse_settings_keeping_going("[old]\nfuture = \"unterminated\n  [display]\nvsync = false\n", errors);
        check(!recovered.vsync && errors.size() == 1, "recovery skips unknown section contents until the next header");
    }
    using rp::Binding;
    namespace host = qilin::host;
    const rp::Settings d = rp::default_settings();
    {
        // A Switch Pro Controller (south B, east A, west Y, north X): the defaults put the Wii Remote's
        // A on its button printed A (east), B on B (south), 1 on X (north) and 2 on Y (west).
        using L = host::FaceLabel;
        const auto sw = host::face_buttons({L::b, L::a, L::y, L::x});
        const auto first_pad = [&](rp::Control c) { return d.controls[c].empty() ? 0u : d.controls[c][0].pad; };
        check(first_pad(rp::kCtlA) == sw[1] && first_pad(rp::kCtlB) == sw[0] && first_pad(rp::kCtlOne) == sw[3] &&
                  first_pad(rp::kCtlTwo) == sw[2],
              "the defaults put A on a Switch pad's A (its east button)");
    }

    {
        rp::Settings s;
        std::string e;
        check(rp::parse_settings(rp::settings_text(d), s, e) && same(s, d), "the defaults read back as written");
    }
    {
        rp::Settings s;
        std::string e;
        check(rp::parse_settings("", s, e) && same(s, d), "an empty file means the defaults");
    }
    {
        rp::Settings s, written = d, back;
        std::string e;
        written.texture_dump = true, written.texture_load = false;
        check(!d.texture_dump && d.texture_load &&
                  rp::parse_settings("[display]\ntexture_dump = true\ntexture_load = false\n", s, e) && s.texture_dump && !s.texture_load &&
                  error_of("[display]\ntexture_dump = yes\n").find("texture_dump is true or false") != std::string::npos &&
                  rp::parse_settings(rp::settings_text(written), back, e) && same(back, written),
              "texture packs: dumping off and loading on by default, both switches read and written");
    }
    {
        rp::Settings s;
        std::string e;
        const bool ok = rp::parse_settings(
            "[Display]\n"
            "internal_scale = 3   # sharper\n"
            "\n"
            "[controls]\n"
            "  TWO = pad:Y , KEY:Right Shift,mouse\n"
            "home =\n",
            s, e);
        check(ok && s.scale == 3, "internal_scale is read, sections and names in any case");
        check(ok && s.controls[rp::kCtlTwo].size() == 3 && s.controls[rp::kCtlTwo][0].pad == host::kPadY &&
                  s.controls[rp::kCtlTwo][1].kind == Binding::kKey &&
                  s.controls[rp::kCtlTwo][1].key == "Right Shift" &&
                  s.controls[rp::kCtlTwo][2].kind == Binding::kMouse,
              "a control takes pads, keys with spaces in their names, and the mouse");
        check(ok && s.controls[rp::kCtlHome].empty(), "an empty list leaves a control unused");
        rp::Settings untouched = s;
        untouched.scale = d.scale;
        untouched.controls[rp::kCtlTwo] = d.controls[rp::kCtlTwo];
        untouched.controls[rp::kCtlHome] = d.controls[rp::kCtlHome];
        check(ok && same(untouched, d), "controls not mentioned keep their defaults");
    }
    check(error_of("[controls]\njab = pad:A\n").rfind("line 2: 'jab' isn't a Wii Remote button", 0) == 0,
          "an unknown control is reported with its line");
    check(error_of("[controls]\none = pad:Z\n").rfind("line 2: 'Z' isn't a pad button", 0) == 0, "an unknown pad button");
    check(error_of("[controls]\none = Z\n").rfind("line 2: 'Z' isn't an input", 0) == 0, "an input without its kind");
    check(error_of("[display]\ninternal_scale = 9\n").rfind("line 2: internal_scale is a whole number from 1 to 8", 0) == 0,
          "a scale out of range");
    {
        rp::Settings s;
        std::string e;
        check(rp::parse_settings("[display]\ninternal_scale = auto\nmatch_refresh = true\nvariable_refresh = true\n", s, e) &&
                  s.scale == 0 && !rp::picture_of(s).match_refresh && s.variable_refresh,
              "auto scale and the refresh switches");
        rp::set_guest_rate(50);
        const unsigned pal = rp::picture_of(s).guest_hz;
        rp::set_guest_rate(60);
        check(pal == 50 && rp::picture_of(s).guest_hz == 60, "the full-screen mode is chosen for the game's own 50 or 60 Hz");
    }
    {
        // The presets set everything they cover, whatever came before (a wide shape, pictures between frames, FSR 3).
        rp::Settings s;
        std::string e;
        check(rp::parse_settings("[display]\naspect = 32:9\nframe_rate = unlimited\nfsr3 = native\nfsr3_frame_generation = true\n"
                                 "draw_distance = 8\ntexture_lod_bias = -1\npreset = low-end\n", s, e) &&
                  s.aspect_w == 0 && s.aspect_h == 0 && !s.aspect_auto && s.frame_rate == rp::FrameRate::original &&
                  s.fsr3 == rp::Fsr3::off && !s.fsr3_frame_generation && s.draw_distance == 1 && s.lod_bias == 0 && s.scale == 1,
              "the low-end preset: the console's shape and frame rate, nothing over frames");
        rp::Settings desk = rp::default_settings();
        check(rp::apply_preset(desk, "desktop") && desk.aspect_auto && desk.widescreen && desk.frame_rate == rp::FrameRate::display &&
                  desk.anisotropy == 16 && desk.msaa == 4 && desk.scale == 0 && !rp::apply_preset(desk, "huge"),
              "the desktop preset: the screen's shape, the display's frame rate; an unknown name refused");
    }
    check(error_of("[video]\nscale = 2\n").rfind("line 1: there's no section [video]", 0) == 0, "v0.17.0's [video] only in the old file");
    {
        rp::Settings s;
        std::string e;
        const bool ok = rp::parse_settings("[video]\nscale = 4\n[controls]\nhome = pad:Guide, key:Escape\n", s, e, true);
        check(ok && s.scale == 4, "the old file's scale carries over");
        check(ok && s.controls[rp::kCtlHome].size() == 2 && s.controls[rp::kCtlHome][1].key == "H",
              "the old file's Escape (now the menu's) becomes H");
    }
    check(error_of("[controls]\nplus = key:F1\n").find("kept for the program") != std::string::npos, "F1 can't be bound");
    check(error_of("[controls]\nplus = key:escape\n").find("kept for the program") != std::string::npos, "nor Escape");
    check(error_of("[controls]\nplus = key:F9\n").find("kept for the program") != std::string::npos, "nor F9 (a capture)");
    {  // the comma key, as the menu binds it (SDL names it ","), is written key:, and read back
        rp::Settings s = rp::default_settings(), back;
        s.controls[rp::kCtlA] = {Binding{Binding::kKey, 0, ","}, Binding{Binding::kPad, host::kPadB, {}}};
        s.controls[rp::kCtlOne] = {Binding{Binding::kPad, host::kPadA, {}}, Binding{Binding::kKey, 0, ","}};
        s.controls[rp::kCtlTwo] = {Binding{Binding::kKey, 0, "Keypad ,"}, Binding{Binding::kPad, host::kPadX, {}}};  // the keypad's
        s.controls[rp::kCtlPlus] = {Binding{Binding::kPad, host::kPadY, {}}, Binding{Binding::kKey, 0, "Keypad ,"}};
        std::string e;
        check(rp::parse_settings(rp::settings_text(s), back, e) && back.controls[rp::kCtlA] == s.controls[rp::kCtlA] &&
                  back.controls[rp::kCtlOne] == s.controls[rp::kCtlOne] && back.controls[rp::kCtlTwo] == s.controls[rp::kCtlTwo] &&
                  back.controls[rp::kCtlPlus] == s.controls[rp::kCtlPlus],
              "the comma key reads back from the file, first or last in a list");
        check(error_of("[controls]\na = key:, pad:B\n").find("needs a key's name") != std::string::npos,
              "but key: followed by another input is still a key without a name");
    }
    {  // a key whose name has a # (SDL's "Keypad #") isn't cut short there, as a comment
        rp::Settings s = rp::default_settings(), back;
        s.controls[rp::kCtlA] = {Binding{Binding::kKey, 0, "Keypad #"}, Binding{Binding::kPad, host::kPadB, {}}};
        std::string e;
        check(rp::parse_settings(rp::settings_text(s), back, e) && back.controls[rp::kCtlA] == s.controls[rp::kCtlA],
              "a key named with a # reads back from the file");
    }
    {
        rp::Settings s;
        std::string e;
        const bool ok = rp::parse_settings("[display]\npreset = desktop\nanisotropy = 4\n", s, e);
        check(ok && s.scale == 0 && s.anisotropy == 4, "a preset, then a key that overrides it");
        check(!rp::parse_settings("[display]\npreset = huge\n", s, e) && e.find("presets are") != std::string::npos,
              "an unknown preset");
        check(error_of("[display]\nanisotropy = 3\n").find("1, 2, 4, 8 or 16") != std::string::npos, "anisotropy is a power of two");
        check(!error_of("[display]\nmenu_language = klingon\n").empty(), "a language the menu doesn't have");
        check(s.msaa == 4 && rp::Settings{}.msaa == 1, "multisampling: off by default, 4x in the desktop preset");
        {
            rp::Settings o, l;
            std::string eo;
            check(rp::parse_settings("[display]\npreset = original\n", o, eo) && o.msaa == 1 &&
                      rp::parse_settings("[display]\npreset = low-end\n", l, eo) && l.msaa == 1,
                  "multisampling: off in the original and low-end presets");
        }
        check(rp::parse_settings("[display]\nmsaa = off\n", s, e) && s.msaa == 1 && rp::parse_settings("[display]\nmsaa = 2\n", s, e) &&
                  s.msaa == 2 && rp::settings_text(s).find("\nmsaa = 2\n") != std::string::npos &&
                  rp::settings_text(rp::Settings{}).find("\nmsaa = off\n") != std::string::npos,
              "msaa: off, 2, 4 or 8, written back as read");
        check(error_of("[display]\nmsaa = 3\n").find("msaa is off, 2, 4 or 8") != std::string::npos &&
                  error_of("[display]\nmsaa = 16\n").find("msaa is off, 2, 4 or 8") != std::string::npos &&
                  error_of("[display]\nmsaa = lots\n").find("msaa is off, 2, 4 or 8") != std::string::npos,
              "msaa that isn't off or a power of two up to 8");
        check(rp::Settings{}.fsr3 == rp::Fsr3::off && !rp::Settings{}.fsr3_frame_generation &&
                  rp::settings_text(rp::Settings{}).find("\nfsr3 = off\nfsr3_frame_generation = false\n") != std::string::npos,
              "FSR 3: off by default, and written so");
        check(rp::parse_settings("[display]\nfsr3 = quality\nfsr3_frame_generation = true\n", s, e) && s.fsr3 == rp::Fsr3::quality &&
                  s.fsr3_frame_generation && rp::settings_text(s).find("\nfsr3 = quality\nfsr3_frame_generation = true\n") != std::string::npos &&
                  error_of("[display]\nfsr3 = ultra\n").find("fsr3 is off, native") != std::string::npos,
              "fsr3: its modes, written back as read");
        check(!rp::fsr3_allowed(rp::Fsr3::native, 1) && rp::fsr3_allowed(rp::Fsr3::native, 2) &&
                  !rp::fsr3_allowed(rp::Fsr3::quality, 2) && rp::fsr3_allowed(rp::Fsr3::quality, 3) &&
                  !rp::fsr3_allowed(rp::Fsr3::balanced, 3) && rp::fsr3_allowed(rp::Fsr3::balanced, 4) &&
                  !rp::fsr3_allowed(rp::Fsr3::performance, 3) && rp::fsr3_allowed(rp::Fsr3::performance, 4) &&
                  !rp::fsr3_allowed(rp::Fsr3::off, 8),
              "FSR 3 is offered where it's given at least twice the console's resolution");
        rp::Settings o, l, t;
        std::string eo;
        check(rp::parse_settings("[display]\npreset = original\n", o, eo) && !o.true_color &&
                  rp::parse_settings("[display]\npreset = low-end\n", l, eo) && l.true_color &&
                  rp::parse_settings("[display]\npreset = original\ntrue_color = true\n", t, eo) && t.true_color && s.true_color,
              "true colour: off in the original preset alone, and a key of its own");
    }
    {
        rp::Settings s = d;
        s.window_width = 1280, s.window_height = 720, s.window_x = -1900, s.window_y = 40, s.window_maximized = true;
        s.fullscreen = true, s.monitor = "DELL U2720Q", s.scaling = qilin::host::Scaling::integer;
        s.smooth = false, s.look = qilin::host::Look::crt, s.scanlines = 80, s.mask = 0, s.scale = 5, s.anisotropy = 8, s.msaa = 8, s.fsr3 = rp::Fsr3::balanced, s.fsr3_frame_generation = true;
        s.vsync = false, s.gpu = "AMD Radeon RX 6600", s.rumble = false, s.second_player = 1, s.speaker = false, s.speaker_spread = true, s.language = 3, s.widescreen = false, s.sound = 0, s.eurgb60 = false;
        s.controller1 = "guid:n:70616431:0", s.controller2 = "guid:n:70616432:0";
        s.stick_threshold = 20, s.trigger_threshold = 30, s.pointer_deadzone = 10, s.rumble_strength = 45;
        s.volume = 65, s.mute_unfocused = true, s.pause_unfocused = true, s.pause_on_disconnect = true, s.pause_asleep = false;
        s.smaa = true, s.fsr = true, s.sharpness = 35;
        s.sound_device = "Speakers (High Definition Audio Device)", s.sound_latency_ms = 15;
        s.hud_placement = rp::HudPlacement::custom, s.hud_inset_x = 5, s.hud_inset_y = 25;
        s.aspect_w = 64, s.aspect_h = 27, s.hud = rp::Hud::middle, s.frame_rate = rp::FrameRate::unlimited, s.frame_rate_hz = 144, s.menu_scale = 125, s.menu_language = 3;
        s.low_latency = false, s.variable_refresh = true, s.performance_overlay = true;
        s.texture_dump = true, s.texture_load = false, s.draw_distance = 16, s.lod_bias = -3, s.true_color = false;
        s.controller3 = "guid:n:70616433:0", s.controller4 = "guid:n:70616434:0", s.nunchuk = 2, s.motion_controls = false;
        s.sticks = rp::Sticks::angle_strokes;
        s.muted = s.mono = s.night_mode = s.phone_rumble = true, s.balance = 60;
        s.brightness = 120, s.contrast = 90, s.gamma = 140, s.saturation = 0, s.colour_aid = host::ColourAid::deutan, s.colour_aid_strength = 40;
        for (unsigned c = 0; c < rp::kBindingCount; ++c) s.controls[c] = {{Binding::kKey, 0, "Keypad " + std::to_string(c)}};
        s.controls[rp::kCtlOne] = {{Binding::kPad, host::kPadLT, {}}, {Binding::kKey, 0, "Left Shift"}};
        rp::Settings back;
        std::string e;
        check(rp::parse_settings(rp::settings_text(s), back, e) && same(back, s), "every setting reads back as written");
        // ... every one: each key the file has is written otherwise for s than for the defaults (a key
        // added to the file and not to s above would read back unchecked).
        const auto keys = [](const std::string& text) {
            std::map<std::string, std::string> out;
            std::string section;
            std::istringstream in(text);
            for (std::string l; std::getline(in, l);) {
                if (l.empty() || l[0] == '#') continue;
                if (l[0] == '[') section = l;
                else if (const size_t eq = l.find(" ="); eq != std::string::npos) out[section + l.substr(0, eq)] = l.substr(eq);
            }
            return out;
        };
        const auto written = keys(rp::settings_text(s)), defaults = keys(rp::settings_text(d));
        std::string unchanged;
        for (const auto& [key, value] : defaults)
            if (!written.contains(key) || written.at(key) == value) unchanged += " " + key;
        check(!defaults.empty() && unchanged.empty(), ("every key of the file is in that check (unchanged:" + unchanged + ")").c_str());
        check(rp::settings_text(back) == rp::settings_text(s), "and every one is written back as it was read");
        s.aspect_w = s.aspect_h = 0, s.aspect_auto = true, s.hud = rp::Hud::stretched;
        check(rp::parse_settings(rp::settings_text(s), back, e) && same(back, s), "aspect auto and a stretched HUD read back");
    }
    {
        // The picture's shape: the console's own unless asked for wider, never past 4:1.
        rp::Settings s;
        std::string e;
        check(d.aspect_w == 0 && d.aspect_h == 0 && !d.aspect_auto && d.hud == rp::Hud::edges, "the console's shape by default");
        check(rp::aspect_ratio(d, 3.0f, 4.0f / 3.0f) == 4.0f / 3.0f,
              "a console that started 4:3 stays 4:3 when Widescreen is ticked before its next start");
        check(rp::aspect_ratio(d, 3.0f) == 16.0f / 9.0f, "by default the console's 16:9 whatever the screen");
        check(rp::parse_settings("[display]\naspect = 21:9\nhud = middle\n", s, e) && s.aspect_w == 21 && s.aspect_h == 9 &&
                  s.hud == rp::Hud::middle && rp::aspect_ratio(s, 1.0f) == 21.0f / 9.0f,
              "aspect width:height and the HUD's place");
        check(rp::parse_settings("[display]\naspect = auto\n", s, e) && s.aspect_auto && rp::aspect_ratio(s, 2.4f) == 2.4f &&
                  rp::aspect_ratio(s, 1.25f) == 16.0f / 9.0f && rp::aspect_ratio(s, 6.0f) == 4.0f,
              "auto: the screen's, between the console's and 4:1");
        check(rp::parse_settings("[display]\naspect = 4:3\n[console]\nwidescreen = false\n", s, e) &&
                  rp::aspect_ratio(s, 2.0f) == 4.0f / 3.0f && rp::console_aspect(s) == 4.0f / 3.0f,
              "4:3 with the console's widescreen off");
        check(rp::parse_settings("[display]\naspect = 4:3\n", s, e) && rp::aspect_ratio(s, 2.0f) == 16.0f / 9.0f,
              "never narrower than the console's own");
        check(error_of("[display]\naspect = 5:1\n").find("from 4:3 to 4:1") != std::string::npos, "wider than 4:1 is refused");
        check(error_of("[display]\naspect = 1:1\n").find("from 4:3 to 4:1") != std::string::npos, "narrower than 4:3 is refused");
        check(error_of("[display]\naspect = wide\n").find("aspect is console, auto") != std::string::npos, "an aspect that isn't one");
        check(error_of("[display]\nhud = left\n").find("hud is edges, middle or stretched") != std::string::npos, "a HUD place that isn't one");
        check(d.frame_rate == rp::FrameRate::original, "the game's own frame rate by default");
        check(rp::parse_settings("[display]\nframe_rate = own\nframe_rate_hz = 75\nmenu_scale = 150\n", s, e) &&
                  s.frame_rate == rp::FrameRate::own && s.frame_rate_hz == 75 && s.menu_scale == 150, "a frame rate of one's own, a larger menu");
        s.gpu = "Mine", s.monitor = "Left", s.msaa = 8, s.volume = 30;
        rp::picture_defaults(s);
        check(s.frame_rate == d.frame_rate && s.msaa == d.msaa && s.gpu == "Mine" && s.monitor == "Left" && s.volume == 30 && s.menu_scale == 150,
              "the picture's defaults leave the device, the display and the rest alone");
        s = d;
        check(rp::parse_settings("[display]\nframe_rate = display\n", s, e) && s.frame_rate == rp::FrameRate::display,
              "frame_rate display");
        check(error_of("[display]\nframe_rate = 120\n").find("frame_rate is original, display, unlimited or own") != std::string::npos,
              "a frame rate that isn't one");
    }
    {
        // SMAA and FSR 1 (from Billy Hatcher's): off by default and in the original preset, the display told.
        rp::Settings s;
        std::string e;
        check(!d.smaa && !d.fsr && d.sharpness == 80, "SMAA and FSR off by default, sharpness 80");
        check(rp::parse_settings("[display]\nsmaa = true\nfsr = true\nsharpness = 0\n", s, e) && s.smaa && s.fsr && s.sharpness == 0,
              "SMAA, FSR and its sharpness");
        const auto pic = rp::picture_of(s);
        check(pic.smaa && pic.fsr && pic.sharpness == 0.0f, "and the display is told");
        check(rp::parse_settings("[display]\nsmaa = true\nfsr = true\npreset = original\n", s, e) && !s.smaa && !s.fsr &&
                  rp::parse_settings("[display]\npreset = original\nsmaa = true\n", s, e) && s.smaa,
              "the original preset turns SMAA and FSR off; a key after it turns one on");
        check(error_of("[display]\nsmaa = on\n").find("smaa is true or false") != std::string::npos &&
                  error_of("[display]\nfsr = yes\n").find("fsr is true or false") != std::string::npos,
              "SMAA and FSR are switches");
        check(error_of("[display]\nsharpness = 101\n").find("from 0 to 100") != std::string::npos, "sharpness out of range");
    }
    {
        // The HUD moved in from the edges (Simpsons Road Rage's hud_placement): original by default, 0-25 percent.
        rp::Settings s;
        std::string e;
        check(d.hud_placement == rp::HudPlacement::original && d.hud_inset_x == 0 && d.hud_inset_y == 0, "the HUD where the game puts it by default");
        check(rp::parse_settings("[display]\nhud_placement = custom\nhud_inset_x = 7\nhud_inset_y = 25\n", s, e) &&
                  s.hud_placement == rp::HudPlacement::custom && s.hud_inset_x == 7 && s.hud_inset_y == 25,
              "hud_placement custom and its insets");
        check(error_of("[display]\nhud_placement = moved\n").find("hud_placement is original or custom") != std::string::npos,
              "a placement that isn't one");
        check(error_of("[display]\nhud_inset_x = 26\n").find("from 0 to 25") != std::string::npos &&
                  error_of("[display]\nhud_inset_y = -1\n").find("from 0 to 25") != std::string::npos,
              "insets past 25 percent, or negative, don't read");
    }
    check(error_of("[display]\nlook = vhs\n").find("look is plain or crt") != std::string::npos, "an unknown look");
    check(error_of("[display]\nscanlines = 101\n").find("from 0 to 100") != std::string::npos, "scanlines out of range");
    check(error_of("[console]\nlanguage = 10\n").find("language is 1 (English)") != std::string::npos, "a language not on the disc");
    {
        rp::Settings l;
        std::string e;
        check(rp::parse_settings("[console]\nlanguage = 0\n", l, e) && l.language == 0 && rp::parse_settings("[console]\nlanguage = 9\n", l, e) &&
                  l.language == 9 && rp::parse_settings("[console]\nlanguage = 6\n", l, e) && l.language == 6,
              "Japanese, Dutch and Korean (a Japanese, European or Korean disc's) can be asked for");
    }
    {
        rp::Settings t;
        std::string e;
        check(rp::Settings{}.eurgb60 && rp::settings_text(rp::Settings{}).find("\neurgb60 = true\n") != std::string::npos,
              "a European console is EuRGB60 (60 Hz) by default");
        check(rp::parse_settings("[console]\neurgb60 = false\n", t, e) && !t.eurgb60 &&
                  rp::settings_text(t).find("\neurgb60 = false\n") != std::string::npos,
              "eurgb60 off (50 Hz) reads and is written back");
        check(error_of("[console]\neurgb60 = 50\n").find("eurgb60 is true or false") != std::string::npos, "eurgb60 is a boolean");
    }
    check(error_of("[controls]\nrumble = maybe\n").find("rumble is true or false") != std::string::npos, "a boolean that isn't");
    {
        // The sticks' style: each by its name, a wrong one refused, and the control that steps through them.
        rp::Settings t;
        std::string e;
        check(d.sticks == rp::Sticks::game && rp::parse_settings("[controls]\nsticks = cross pad\n", t, e) && t.sticks == rp::Sticks::pad &&
                  rp::parse_settings("[controls]\nsticks = angle and strokes\n", t, e) && t.sticks == rp::Sticks::angle_strokes &&
                  error_of("[controls]\nsticks = both\n").find("sticks is game") != std::string::npos,
              "sticks: game, cross pad, angle, strokes or angle and strokes");
        check(rp::parse_settings("[controls]\nstick_style = key:N\n", t, e) && t.controls[rp::kCtlSticks].size() == 1 &&
                  t.controls[rp::kCtlSticks][0].key == "N" && !d.controls[rp::kCtlSticks].empty(),
              "the stick_style control is bound like any other, with a key of its own by default");
    }
    check(error_of("[controls]\nsecond_player = third controller\n").find("second_player is off") != std::string::npos, "a second player that isn't");
    {
        rp::Settings t;
        std::string e;
        check(rp::parse_settings("[controls]\nsecond_player = first controller\n", t, e) && t.second_player == 2 && d.second_player == 0,
              "a second player on the first controller; none by default");
    }
    check(error_of("scale = 2\n").rfind("line 1: 'scale' comes before any [section]", 0) == 0, "a setting outside a section");
    check(error_of("[audio]\n").rfind("line 1: there's no section [audio]", 0) == 0, "an unknown section");
    {
        // The data folder's file: written with the defaults, from v0.17.0's when that's there.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / "wiiplay_settings_test";
        dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        {
            std::ofstream old(dir / "settings.ini");
            old << "[video]\nscale = 2\n[controls]\nhome = key:Escape\n";
        }
        const rp::Settings s = rp::load_settings(dir);
        check(s.scale == 2 && std::filesystem::exists(dir / "wiiplay.ini") && std::filesystem::exists(dir / "settings.ini.old") &&
                  !std::filesystem::exists(dir / "settings.ini"),
              "v0.17.0's settings.ini becomes wiiplay.ini");
        rp::Settings changed = s;
        changed.look = qilin::host::Look::crt;
        check(rp::save_settings(dir, changed) && rp::load_settings(dir).look == qilin::host::Look::crt,
              "saving, then loading, keeps a change");
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    {
        // A data folder named outside the system's code page, as a Japanese or
        // accented user name makes %LOCALAPPDATA%: the file is written and read there.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / u8"wiiplay_settings_test_設定_Ærø";
        dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        rp::Settings changed = rp::load_settings(dir);
        check(std::filesystem::exists(dir / "wiiplay.ini"), "the defaults are written in a Unicode-named folder");
        changed.look = qilin::host::Look::crt;
        check(rp::save_settings(dir, changed) && rp::load_settings(dir).look == qilin::host::Look::crt &&
                  !std::filesystem::exists(dir / "wiiplay.ini.tmp"),
              "saving, then loading, in a Unicode-named folder");
        {
            const auto old_temporary = dir / "wiiplay.ini.tmp";
            std::filesystem::create_directory(old_temporary);
            check(rp::save_settings(dir, changed) && std::filesystem::is_directory(old_temporary),
                  "saving uses a fresh temporary without consuming an existing .tmp path");
            std::filesystem::remove(old_temporary);
        }
        {
            // wiiplay.ini held for a moment while it's replaced (a virus scanner or the search indexer reading
            // it, as they do a file just written; the C runtime's open doesn't share deletion, as theirs
            // don't): the save waits for it. (It failed at once.)
            auto held = std::make_unique<std::ifstream>(dir / "wiiplay.ini", std::ios::binary);
            check(held->is_open(), "wiiplay.ini is opened as a scanner would");
            std::thread release([&held] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                held.reset();
            });
            rp::Settings held_change = changed;
            held_change.volume = 37;
            const bool saved = rp::save_settings(dir, held_change);
            release.join();
            check(saved && rp::load_settings(dir).volume == 37 && !std::filesystem::exists(dir / "wiiplay.ini.tmp"),
                  "a save over wiiplay.ini held for a moment waits for it and is written");
        }
        {
            // Not written when nothing changed; an edit made while the game runs is kept beside the file.
            const auto file = dir / "wiiplay.ini", edited = dir / "wiiplay.ini.edited";
            const rp::Settings now = rp::load_settings(dir);
            const auto old_time = std::filesystem::last_write_time(file) - std::chrono::hours(5);
            std::filesystem::last_write_time(file, old_time);
            const auto set_time = std::filesystem::last_write_time(file);
            check(rp::save_settings(dir, now) && std::filesystem::last_write_time(file) == set_time, "unchanged settings aren't written again");
            rp::Settings next = now;
            next.volume = 41;
            check(rp::save_settings(dir, next) && !std::filesystem::exists(edited), "a change of the game's own leaves no .edited copy");
            { std::ofstream(file, std::ios::binary | std::ios::app) << "\n# a player's note\n"; }
            next.volume = 42;
            std::string kept;
            {
                const bool ok = rp::save_settings(dir, next);
                std::ifstream in(edited, std::ios::binary);
                kept.assign(std::istreambuf_iterator<char>(in), {});
                check(ok && kept.find("a player's note") != std::string::npos && rp::load_settings(dir).volume == 42,
                      "an edit made while the game ran is kept as .edited");
            }
        }
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    check(error_of("[controls]\na = pad:A\na = pad:B\n").rfind("line 3: 'a' is set twice", 0) == 0, "a control set twice");
    check(error_of("[controls]\r\na = pad:A\r\n").empty(), "Windows line endings");
    {
        // A file saved as UTF-16 (Notepad's "Unicode", either byte order) or with CR-only line ends reads.
        const std::string plain = "[display]\r\nlook = crt\r\n[controls]\r\nvolume = 40\r\n";
        std::string le = "\xFF\xFE", be = "\xFE\xFF";
        for (char ch : plain) le += ch, le += '\0', be += '\0', be += ch;
        rp::Settings u;
        std::string e;
        check(rp::parse_settings(le, u, e) && u.look == qilin::host::Look::crt && u.volume == 40, "a UTF-16 (little-endian) settings file reads");
        u = rp::Settings{};
        check(rp::parse_settings(be, u, e) && u.look == qilin::host::Look::crt && u.volume == 40, "a UTF-16 (big-endian) settings file reads");
        u = rp::Settings{};
        check(rp::parse_settings("[display]\rlook = crt\r[controls]\rvolume = 40\r", u, e) && u.look == qilin::host::Look::crt && u.volume == 40,
              "a settings file with CR-only line ends reads");
        check(!error_of(le + "x").empty(),
              "a UTF-16 file cut in the middle of a character is refused, not read as something else");
    }

    check(error_of("[controls]\nsecond_player = second controller\ncontroller1 = same\ncontroller2 = same\n").find("same explicit controller") !=
              std::string::npos,
          "one device cannot be assigned to both players");
    check(error_of("[controls]\ncontroller1 = same\ncontroller2 = same\n").empty() &&
              error_of("[controls]\nsecond_player = first controller\ncontroller1 = same\ncontroller2 = same\n").empty() &&
              !error_of("[controls]\nsecond_player = first controller\ncontroller2 = same\ncontroller4 = same\n").empty(),
          "a place the second-player mode doesn't play may name a used place's controller (the file isn't refused for it)");
    check(error_of("[controls]\nstick_threshold = 0\n").find("from 5 to 95") != std::string::npos, "stick threshold range");
    check(error_of("[controls]\nvolume = 101\n").find("from 0 to 100") != std::string::npos, "volume range");
    {
        rp::Settings s;
        std::string e;
        check(d.sound_latency_ms == 40 && rp::parse_settings("[controls]\nsound_latency = 12\n", s, e) && s.sound_latency_ms == 12,
              "sound latency: 40 ms by default (as before the setting), any from 10");
    }
    check(error_of("[controls]\nsound_latency = 9\n").find("from 10 to 200") != std::string::npos &&
              error_of("[controls]\nsound_latency = 201\n").find("from 10 to 200") != std::string::npos,
          "sound latency's range");
    check(error_of("[display]\nvsync = true\nVSYNC = false\n").find("set twice") != std::string::npos, "duplicate scalar settings rejected");
    {
        // Low latency (Billy Hatcher's): on by default, a switch, and the display is told.
        rp::Settings s;
        std::string e;
        check(s.low_latency && rp::parse_settings("[display]\nlow_latency = false\n", s, e) && !s.low_latency, "low latency: on by default, off when set");
        check(error_of("[display]\nlow_latency = 1\n").find("low_latency is true or false") != std::string::npos, "low latency is a switch");
        check(!rp::picture_of(s).low_latency, "and the display is told");
    }
    {
        // The texture LOD bias (Billy Hatcher's): none by default, in quarters, read back as written.
        rp::Settings s, back;
        std::string e;
        check(rp::Settings{}.lod_bias == 0 && rp::settings_text(rp::Settings{}).find("\ntexture_lod_bias = 0\n") != std::string::npos,
              "no LOD bias by default");
        check(rp::parse_settings("[display]\ntexture_lod_bias = -0.75\n", s, e) && s.lod_bias == -3 &&
                  rp::parse_settings(rp::settings_text(s), back, e) && back.lod_bias == -3 &&
                  rp::settings_text(s).find("\ntexture_lod_bias = -0.75\n") != std::string::npos,
              "texture_lod_bias reads in quarters, and reads back as written");
        check(rp::parse_settings("[display]\ntexture_lod_bias = 2\n", s, e) && s.lod_bias == 8, "a whole number of levels");
        for (const char* bad : {"0.3", "2.25", "-3", "x", "nan", ""})
            check(error_of(std::string("[display]\ntexture_lod_bias = ") + bad + "\n").find("in quarters") != std::string::npos,
                  "a LOD bias out of range or between quarters");
    }
    check(error_of("\xEF\xBB\xBF[display]\ninternal_scale = AUTO\n").empty(), "BOM and case-insensitive auto");
    {
        // A name with a # in it is a comment's start unless the value is in quotes; "" is a quote there.
        rp::Settings s;
        std::string e;
        check(rp::parse_settings("[display]\ngpu = Radeon (#2)\n", s, e) && s.gpu == "Radeon (", "a # outside quotes starts a comment");
        check(rp::parse_settings("[display]\ngpu = \"Radeon (#2)\"   # the second one\nmonitor = \"  LG \"\"27\"\" #1 \"\n", s, e) &&
                  s.gpu == "Radeon (#2)" && s.monitor == "  LG \"27\" #1 ",
              "a quoted value keeps its #, its quotes and its outer spaces");
        check(error_of("[display]\ngpu = \"Radeon #2\n").rfind("line 2: a value that opens with a quote needs its closing quote", 0) == 0,
              "a quote left open");
        check(error_of("[display]\ngpu = \"Radeon\" 2\n").find("unexpected text after the closing quote") != std::string::npos,
              "text after a closing quote");
        // Names from drivers can hold a #, or end in a tab: quoted, so reading doesn't cut or trim them.
        rp::Settings named = d, back;
        named.gpu = "AMD Radeon #2", named.monitor = "Dell\v", named.controller1 = "\tUSB pad\t", named.controller2 = "say \"pad\"";
        check(rp::parse_settings(rp::settings_text(named), back, e) && same(back, named),
              "names with a #, quotes or white space at their ends read back as written");
    }
    {
        // A mistake leaves nothing behind: the lines before and after it read, and it keeps its default.
        std::vector<std::string> errors;
        const rp::Settings kept = rp::parse_settings_keeping_going(
            "[display]\nlook = crt\nvsync = maybe\nanisotropy = 3\n[nonsense]\nvolume = 3\n[controls]\nvolume = 40\n"
            "a = key:Q, pad:Nope\none = key:W\nsecond_player = second controller\ncontroller1 = same\ncontroller2 = same\n", errors);
        check(kept.look == qilin::host::Look::crt && kept.vsync == d.vsync && kept.anisotropy == d.anisotropy && kept.volume == 40 &&
                  kept.controls[rp::kCtlA].size() == d.controls[rp::kCtlA].size() &&
                  kept.controls[rp::kCtlOne].size() == 1 && kept.controls[rp::kCtlOne][0].key == "W" &&
                  kept.controller1 == "same" && kept.controller2.empty(),
              "past its mistakes, every line that reads is kept; the others (and a whole unknown section) are the defaults");
        check(errors.size() == 5 && errors[0].rfind("line 3: vsync is true or false", 0) == 0, "and each mistake is told with its line: five of them");
        check(error_of("[console]\nlanguage = 12\n").rfind("line 2: language is 1 (English)", 0) == 0, "one sentence for one mistake");
    }
    {
        // The last good copy, for a file a power cut emptied; a file the player removed is still the defaults.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / u8"rp_settings_test_設定_good";
        dir += "-" + std::to_string(std::random_device{}());
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        rp::Settings changed = d;
        changed.look = qilin::host::Look::crt;
        changed.volume = 40;
        check(rp::save_settings(dir, changed) && same(rp::load_settings(dir), changed) && qilin::rt::wait_for_files() &&
                  std::filesystem::exists(dir / "wiiplay.ini.good"),
              "a file that read whole is kept as the last good one");
        const std::string whole = rp::settings_text(changed);
        const size_t split = whole.size() / 2;
        const std::string holed = whole.substr(0, split) + std::string(whole.size() - split, '\0'), cut = whole.substr(0, whole.find("[controls]") + 5);
        for (const std::string& left : {std::string(), std::string(4096, '\0'), std::string("\r\n"), holed, cut}) {
            { std::ofstream(dir / "wiiplay.ini", std::ios::binary) << left; }
            std::vector<std::string> told;
            check(same(rp::load_settings(dir, &told), changed) && told.size() == 1 && same(rp::load_settings(dir), changed) &&
                      qilin::rt::wait_for_files(),
                  "an emptied or cut wiiplay.ini is read from its last good copy, and written back");
        }
        { std::ofstream(dir / "wiiplay.ini", std::ios::binary) << "[controls]\nvolume = 70"; }
        check(rp::load_settings(dir).volume == 70 && qilin::rt::wait_for_files(), "a short file of the player's own is no torn one");
        std::filesystem::remove(dir / "wiiplay.ini");
        check(same(rp::load_settings(dir), d), "a file the player removed: the defaults");
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    {
        // The file with mistakes: the game starts, the file as it was is kept beside it, and a clean one written.
        std::filesystem::path dir = std::filesystem::temp_directory_path() / u8"wiiplay_settings_test_設定_bad";
        dir += "-" + std::to_string(std::random_device{}());  // this run's own: runs at once can't share it
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const std::string broken = "[display]\nlook = crt\nvsync = maybe\n[controls]\nvolume = 40\nplus = key:F1\n";
        { std::ofstream(dir / "wiiplay.ini", std::ios::binary) << broken; }
        std::vector<std::string> problems;
        const rp::Settings kept = rp::load_settings(dir, &problems);
        check(kept.look == qilin::host::Look::crt && kept.vsync == d.vsync && kept.volume == 40 &&
                  kept.controls[rp::kCtlPlus].size() == d.controls[rp::kCtlPlus].size(),
              "a file with mistakes doesn't stop the start: its good lines are kept");
        check(!problems.empty() && problems[0].find("2 lines") != std::string::npos && problems[0].find("wiiplay.ini.bad") != std::string::npos,
              "and the problems are told: two of them");
        check(std::filesystem::exists(dir / "wiiplay.ini.bad") && [&] {
                  std::ifstream in(dir / "wiiplay.ini.bad", std::ios::binary);
                  return std::string(std::istreambuf_iterator<char>(in), {}) == broken;
              }(),
              "the file as it was is kept as wiiplay.ini.bad");
        std::string e;
        rp::Settings reread;
        check([&] {
                  std::ifstream in(dir / "wiiplay.ini", std::ios::binary);
                  return rp::parse_settings(std::string(std::istreambuf_iterator<char>(in), {}), reread, e) && same(reread, kept);
              }(),
              "and wiiplay.ini is written back clean");
        // A folder nothing can be written in (here: "inside" a file): the defaults, and the game goes on.
        { std::ofstream(dir / "not-a-folder") << "x"; }
        problems.clear();
        const rp::Settings unwritable = rp::load_settings(dir / "not-a-folder", &problems);
        check(same(unwritable, d) && !problems.empty(), "a folder that can't be written: the defaults, without stopping, and said");
        check(!rp::save_settings(dir / "not-a-folder", kept), "and saving there says it failed");
        // An earlier version's settings.ini that can't be read (here: a folder) doesn't stop every start.
        {
            const auto fresh = dir / "legacy";
            std::filesystem::create_directories(fresh / "settings.ini");
            problems.clear();
            const rp::Settings legacy = rp::load_settings(fresh, &problems);
            check(same(legacy, d) && !problems.empty() && std::filesystem::is_directory(fresh / "settings.ini") &&
                      std::filesystem::exists(rp::settings_file(fresh)),
                  "an unreadable old settings.ini: the defaults, said, and the old one left alone");
        }
        check(qilin::rt::wait_for_files(), "the settings backup worker finishes before cleanup");
        std::filesystem::remove_all(dir);
    }
    std::printf("%s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
catch (const std::filesystem::filesystem_error& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
