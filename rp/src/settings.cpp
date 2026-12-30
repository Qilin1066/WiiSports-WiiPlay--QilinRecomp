#include "settings.hpp"
#include "qilin/host/settings_storage.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <locale>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <system_error>

#include "game.hpp"
#include "qilin/host/pad.hpp"
#include "qilin/rt/system.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/path.hpp"
#include <set>

namespace rp {
namespace host = qilin::host;

namespace {

constexpr const char* kControlNames[kBindingCount] = {
    "up", "down", "left", "right", "one", "two", "a", "plus", "minus", "home",
    "b", "c", "z", "stick_up", "stick_down", "stick_left", "stick_right",
    "swing_left", "swing_right", "swing_up", "swing_down", "thrust", "nunchuk_thrust", "flick", "shake",
    "twist_left", "twist_right", "tilt_forward", "tilt_back", "sideways", "recentre", "stick_style", "mute"};
constexpr const char* kControlLabels[kBindingCount] = {
    "Up", "Down", "Left", "Right", "1", "2", "A", "+", "-", "Home",
    "B (trigger)", "Nunchuk C", "Nunchuk Z", "Nunchuk stick up", "Nunchuk stick down", "Nunchuk stick left", "Nunchuk stick right",
    "Swing left", "Swing right", "Swing up (bowl, underhand)", "Swing down (overhead)", "Thrust (punch, cue)",
    "Nunchuk thrust (left punch)", "Flick up (pull, jump)", "Shake", "Twist left", "Twist right",
    "Tilt forward (lean on)", "Tilt back (guard up)",
    "Hold sideways (switch)", "Point at the middle", "Next stick style", "Sound off and on"};
constexpr const char* kSticksNames[kSticksCount] = {"game", "cross pad", "angle", "strokes", "angle and strokes"};
constexpr const char* kSticksLabels[kSticksCount] = {
    "As the game has it", "Left: cross pad; right: turns the remote", "Left: angles the remote; right: turns it",
    "Left: cross pad; right: swings", "Left: angles the remote; right: swings"};
constexpr const char* kColourAids[] = {"none", "red-weak", "green-weak", "blue-weak"};  // (picture.hpp's ColourAid)
struct PadName {
    const char* name;   // in the file
    const char* label;  // in the menu
    uint32_t bit;
};
constexpr PadName kPadNames[] = {
    {"Up", "Pad Up", host::kPadUp},       {"Down", "Pad Down", host::kPadDown},  {"Left", "Pad Left", host::kPadLeft},
    {"Right", "Pad Right", host::kPadRight}, {"A", "Pad A", host::kPadA},           {"B", "Pad B", host::kPadB},
    {"X", "Pad X", host::kPadX},          {"Y", "Pad Y", host::kPadY},           {"Start", "Pad Start", host::kPadStart},
    {"Back", "Pad Back", host::kPadBack}, {"Guide", "Pad Guide", host::kPadGuide},
    {"LB", "Pad LB", host::kPadLB},       {"RB", "Pad RB", host::kPadRB},        {"LT", "Pad LT", host::kPadLT},
    {"RT", "Pad RT", host::kPadRT},       {"L3", "Pad L3", host::kPadL3},        {"R3", "Pad R3", host::kPadR3},
    {"Misc", "Pad Share", host::kPadMisc}, {"P1", "Pad paddle P1", host::kPadP1}, {"P2", "Pad paddle P2", host::kPadP2},
    {"P3", "Pad paddle P3", host::kPadP3}, {"P4", "Pad paddle P4", host::kPadP4}, {"Touchpad", "Pad touchpad", host::kPadTouchpad},
};

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
std::string lower(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

// A list of inputs split at its commas. The comma key is written key:, (the settings menu binds it
// by its SDL name): a "key:" that a comma ends, with nothing but spaces before the next comma or
// the end, takes that comma as its name. So does "key:Keypad" (the keypad's comma is "Keypad ,").
std::vector<std::string> input_items(const std::string& value) {
    std::vector<std::string> items;
    for (size_t at = 0;;) {
        size_t comma = value.find(',', at);
        std::string item = value.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        if (comma != std::string::npos && (lower(trim(item)) == "key:" || lower(trim(item)) == "key:keypad")) {
            const size_t next = value.find(',', comma + 1);
            if (trim(value.substr(comma + 1, next == std::string::npos ? std::string::npos : next - comma - 1)).empty())
                item += ',', comma = next;
        }
        items.push_back(std::move(item));
        if (comma == std::string::npos) return items;
        at = comma + 1;
    }
}

bool parse_binding(const std::string& text, Binding& b, std::string& why) {
    const std::string t = trim(text);
    const std::string l = lower(t);
    if (l == "mouse" || l == "mouse:left" || l == "mouse:right" || l == "mouse:middle") {
        b = {Binding::kMouse, l == "mouse:right" ? host::kPadMouseRight : l == "mouse:middle" ? host::kPadMouseMiddle : 0u, {}};
        return true;
    }
    const size_t colon = t.find(':');
    if (colon == std::string::npos) {
        why = "'" + t + "' isn't an input: write pad:<button>, key:<key> or mouse";
        return false;
    }
    const std::string kind = lower(trim(t.substr(0, colon))), name = trim(t.substr(colon + 1));
    if (kind == "pad") {
        for (const PadName& p : kPadNames)
            if (lower(name) == lower(p.name)) {
                b = {Binding::kPad, p.bit, {}};
                return true;
            }
        why = "'" + name + "' isn't a pad button (Up Down Left Right A B X Y Start Back Guide LB RB LT RT L3 R3)";
        return false;
    }
    if (kind == "key") {
        if (name.empty()) {
            why = "key: needs a key's name";
            return false;
        }
        if (key_reserved(name)) {
            why = "key:" + name + " is kept for the program (Escape and F1 open the settings menu, F3 the frame times, F9 a capture for a report, F11 is full screen)";
            return false;
        }
        b = {Binding::kKey, 0, name};
        return true;
    }
    why = "'" + kind + "' isn't a kind of input (pad, key, mouse)";
    return false;
}

Binding pad(uint32_t bit) { return {Binding::kPad, bit, {}}; }
Binding key(const char* name) { return {Binding::kKey, 0, name}; }

const char* scaling_name(host::Scaling s) {
    switch (s) {
        case host::Scaling::integer: return "integer";
        case host::Scaling::stretch: return "stretch";
        case host::Scaling::fit: break;
    }
    return "fit";
}

const char* fsr3_name(Fsr3 f) {
    switch (f) {
        case Fsr3::native: return "native";
        case Fsr3::quality: return "quality";
        case Fsr3::balanced: return "balanced";
        case Fsr3::performance: return "performance";
        case Fsr3::off: break;
    }
    return "off";
}

}  // namespace

const char* sticks_name(Sticks s) { return kSticksNames[unsigned(s) < kSticksCount ? unsigned(s) : 0]; }
const char* sticks_label(Sticks s) { return kSticksLabels[unsigned(s) < kSticksCount ? unsigned(s) : 0]; }

const char* control_name(Control c) { return kControlNames[c]; }
const char* control_label(Control c) { return kControlLabels[c]; }

const char* pad_button_name(uint32_t bit) {
    for (const PadName& p : kPadNames)
        if (p.bit == bit) return p.name;
    return nullptr;
}

bool key_reserved(const std::string& name) {
    const std::string l = lower(trim(name));
    return l == "escape" || l == "f1" || l == "f3" || l == "f9" || l == "f11";
}

std::string binding_text(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return b.pad == host::kPadMouseRight ? "mouse:right" : b.pad == host::kPadMouseMiddle ? "mouse:middle" : "mouse";
        case Binding::kKey: return "key:" + b.key;
        case Binding::kPad:
            if (const char* n = pad_button_name(b.pad)) return std::string("pad:") + n;
    }
    return "?";
}

std::string binding_label(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return b.pad == host::kPadMouseRight ? "Mouse right" : b.pad == host::kPadMouseMiddle ? "Mouse middle" : "Mouse";
        case Binding::kKey: return b.key;
        case Binding::kPad:
            for (const PadName& p : kPadNames)
                if (p.bit == b.pad) return p.label;
    }
    return "?";
}

Settings default_settings() {
    Settings s;
    s.controls[kCtlUp] = {pad(host::kPadUp), key("Up")};
    s.controls[kCtlDown] = {pad(host::kPadDown), key("Down")};
    s.controls[kCtlLeft] = {pad(host::kPadLeft), key("Left")};
    s.controls[kCtlRight] = {pad(host::kPadRight), key("Right")};
    s.controls[kCtlOne] = {pad(host::kPadX), key("1")};
    s.controls[kCtlTwo] = {pad(host::kPadY), key("2")};
    s.controls[kCtlA] = {pad(host::kPadA), {Binding::kMouse, 0, {}}, key("Space")};
    s.controls[kCtlPlus] = {pad(host::kPadStart), key("Return")};
    s.controls[kCtlMinus] = {pad(host::kPadBack), key("Backspace")};
    s.controls[kCtlHome] = {pad(host::kPadGuide), key("H")};
    s.controls[kCtlB] = {pad(host::kPadB), {Binding::kMouse, host::kPadMouseRight, {}}, key("Left Shift")};
    s.controls[kCtlC] = {pad(host::kPadLB), key("C")};
    s.controls[kCtlZ] = {pad(host::kPadRB), key("Z")};
    s.controls[kCtlStickUp] = {key("W")};
    s.controls[kCtlStickDown] = {key("S")};
    s.controls[kCtlStickLeft] = {key("A")};
    s.controls[kCtlStickRight] = {key("D")};
    s.controls[kCtlSwingLeft] = {key("J")};
    s.controls[kCtlSwingRight] = {key("L")};
    s.controls[kCtlSwingUp] = {key("I")};
    s.controls[kCtlSwingDown] = {key("K")};
    s.controls[kCtlThrust] = {pad(host::kPadR3), key("U")};
    s.controls[kCtlNunchukThrust] = {pad(host::kPadL3), key("O")};
    s.controls[kCtlFlick] = {key("Y")};
    s.controls[kCtlShake] = {key("G")};
    s.controls[kCtlTwistLeft] = {pad(host::kPadLT), key("Q")};
    s.controls[kCtlTwistRight] = {pad(host::kPadRT), key("E")};
    s.controls[kCtlTiltForward] = {key("F")};
    s.controls[kCtlTiltBack] = {key("V")};
    s.controls[kCtlSideways] = {key("Tab")};
    s.controls[kCtlRecentre] = {{Binding::kMouse, host::kPadMouseMiddle, {}}, key("R")};
    s.controls[kCtlSticks] = {key("M")};
    return s;
}

void picture_defaults(Settings& s) {
    const Settings d = default_settings();
    s.aspect_w = d.aspect_w, s.aspect_h = d.aspect_h, s.aspect_auto = d.aspect_auto;
    s.hud = d.hud, s.hud_placement = d.hud_placement, s.hud_inset_x = d.hud_inset_x, s.hud_inset_y = d.hud_inset_y;
    s.scaling = d.scaling, s.smooth = d.smooth, s.smaa = d.smaa, s.fsr = d.fsr, s.sharpness = d.sharpness;
    s.look = d.look, s.scanlines = d.scanlines, s.mask = d.mask;
    plain_colours(s);
    s.scale = d.scale, s.anisotropy = d.anisotropy, s.msaa = d.msaa, s.fsr3 = d.fsr3, s.fsr3_frame_generation = d.fsr3_frame_generation;
    s.draw_distance = d.draw_distance, s.lod_bias = d.lod_bias, s.true_color = d.true_color;
    s.vsync = d.vsync, s.low_latency = d.low_latency, s.frame_rate = d.frame_rate, s.frame_rate_hz = d.frame_rate_hz;
    s.variable_refresh = d.variable_refresh;
}

void least_delay(Settings& s) {
    s.vsync = false;
    s.low_latency = true;  // (for when vsync is put back)
    s.frame_rate = FrameRate::original;
    s.fsr3_frame_generation = false;
}

void plain_colours(Settings& s) {
    const Settings d;
    s.brightness = d.brightness, s.contrast = d.contrast, s.gamma = d.gamma, s.saturation = d.saturation;
    s.colour_aid = d.colour_aid, s.colour_aid_strength = d.colour_aid_strength;
}
bool own_colours(const Settings& s) {
    return s.brightness != 100 || s.contrast != 100 || s.gamma != 100 || s.saturation != 100 || s.colour_aid != host::ColourAid::none;
}

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        if (s.scaling == host::Scaling::stretch) s.scaling = host::Scaling::fit;
        s.anisotropy = 1;
        s.smaa = false;
        s.fsr = false;
        s.smooth = false;
        const auto aid = s.colour_aid;  // (kept: who needs it can't compare without)
        const auto strength = s.colour_aid_strength;
        plain_colours(s);
        s.colour_aid = aid, s.colour_aid_strength = strength;
        s.look = qilin::host::Look::plain;
        s.scale = 1;
        s.msaa = 1;
        s.fsr3 = Fsr3::off;
        s.fsr3_frame_generation = false;
        s.true_color = false;
        s.lod_bias = 0;
        s.frame_rate = FrameRate::original;
        s.texture_load = false;
        s.aspect_w = 0;
        s.aspect_h = 0;
        s.aspect_auto = false;
        s.hud_placement = Settings{}.hud_placement;
        s.draw_distance = 1;  // (the console's far plane too)
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.scaling = enhanced->scaling;
    s.anisotropy = enhanced->anisotropy;
    s.smaa = enhanced->smaa;
    s.fsr = enhanced->fsr;
    s.smooth = enhanced->smooth;
    s.brightness = enhanced->brightness, s.contrast = enhanced->contrast, s.gamma = enhanced->gamma, s.saturation = enhanced->saturation;
    s.look = enhanced->look;
    s.scale = enhanced->scale;
    s.msaa = enhanced->msaa;
    s.fsr3 = enhanced->fsr3;
    s.fsr3_frame_generation = enhanced->fsr3_frame_generation;
    s.true_color = enhanced->true_color;
    s.lod_bias = enhanced->lod_bias;
    s.frame_rate = enhanced->frame_rate;
    s.texture_load = enhanced->texture_load;
    s.aspect_w = enhanced->aspect_w;
    s.aspect_h = enhanced->aspect_h;
    s.aspect_auto = enhanced->aspect_auto;
    s.hud_placement = enhanced->hud_placement;
    s.draw_distance = enhanced->draw_distance;
}

namespace {
uint32_t g_guest_hz = 60;  // set_guest_rate: the running game's frame rate
}  // namespace

void set_guest_rate(uint32_t hz) { g_guest_hz = hz == 50 ? 50u : 60u; }

// The roadmap's presets (docs/roadmap-and-design-targets.md, "Settings, not platform branches"):
// every enhancement's value set, so a preset gives the same picture whatever was chosen before.
// They left the shape, the frame rate, FSR 3 and the draw distance as they were (a "low-end" file
// kept a 32:9 picture with pictures between frames and FSR 3), and the menu had none.
bool apply_preset(Settings& s, const std::string& name) {
    if (name == "original" || name == "low-end") {  // the console's picture: 1x, its filtering (a Pi 4 does exactly this)
        // No SMAA (a full-screen pass of three, each reading the picture again) and no FSR (two more).
        s.scale = 1, s.anisotropy = 1, s.msaa = 1, s.smaa = false, s.fsr = false;
        s.true_color = name == "low-end";  // original: the console's 18-bit colour and its dither; low-end: 24 bits (no cost)
        // The console's shape and frame rate, as the roadmap's low-end has them; nothing over frames.
        s.aspect_w = s.aspect_h = 0, s.aspect_auto = false;
        s.frame_rate = FrameRate::original;
        s.fsr3 = Fsr3::off, s.fsr3_frame_generation = false;
        s.draw_distance = 1, s.lod_bias = 0;
    } else if (name == "desktop") {  // a desktop GPU: 3x (1920x1584 frame buffer), 16x anisotropic, 4x MSAA
        s.scale = 0, s.anisotropy = 16, s.msaa = 4;  // scale: auto (the screen's height); vsync stays as the player has it
        s.true_color = true;
        // Widescreen, at the screen's own shape, and a picture for each refresh of a faster display.
        s.widescreen = true, s.aspect_w = s.aspect_h = 0, s.aspect_auto = true;
        s.frame_rate = FrameRate::display;
        s.fsr3 = Fsr3::off, s.fsr3_frame_generation = false;
    } else {
        return false;
    }
    return true;
}

host::Picture picture_of(const Settings& s) {
    host::Picture p;
    p.scaling = s.scaling;
    p.smooth = s.smooth;
    p.smaa = s.smaa;
    p.fsr = s.fsr;
    p.sharpness = float(s.sharpness) / 100.0f;
    p.look = s.look;
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.brightness = uint8_t(s.brightness), p.contrast = uint8_t(s.contrast), p.gamma = uint8_t(s.gamma), p.saturation = uint8_t(s.saturation);
    p.colour_aid = s.colour_aid, p.colour_aid_strength = uint8_t(s.colour_aid_strength);
    p.vsync = s.vsync;
    p.low_latency = s.low_latency;
    p.match_refresh = false;  // the game's fullscreen setting uses the desktop mode
    p.guest_hz = g_guest_hz;
    p.variable_refresh = s.variable_refresh;
    return p;
}

float console_aspect(const Settings& s) { return s.widescreen ? 16.0f / 9.0f : 4.0f / 3.0f; }

float aspect_ratio(const Settings& s, float screen) { return aspect_ratio(s, screen, console_aspect(s)); }

float aspect_ratio(const Settings& s, float screen, float console) {
    const float wanted = s.aspect_auto ? screen : s.aspect_w && s.aspect_h ? float(s.aspect_w) / float(s.aspect_h) : console;
    return wanted > console ? (wanted < 4.0f ? wanted : 4.0f) : console;
}

namespace {

// The HUD's places, in Hud's order.
constexpr const char* kHuds[] = {"edges", "middle", "stretched"};
// A LOD bias in quarters as the file writes it: "0", "-0.5", "1.25".
std::string lod_text(int quarters) {
    char text[16];
    std::snprintf(text, sizeof text, "%g", quarters / 4.0);
    return text;
}
// The frame rates, in FrameRate's order.
constexpr const char* kFrameRates[] = {"original", "display", "unlimited", "own"};

// A file saved as UTF-16 with its byte-order mark (Notepad's "Unicode" and "Unicode big endian",
// PowerShell 5's Out-File) as UTF-8, and one whose lines end in a carriage return alone (an old
// Mac editor's) with line feeds; anything else as it is. Read as bytes, every line of a UTF-16 file
// had a NUL in it and the whole file went back to the defaults; a CR-only file was one long line.
// An odd byte at the end, or half of a surrogate pair alone, is U+FFFD, which the line's check names.
std::string as_utf8_lines(const std::string& text) {
    std::string out;
    const auto b0 = text.size() >= 2 ? static_cast<unsigned char>(text[0]) : 0, b1 = text.size() >= 2 ? static_cast<unsigned char>(text[1]) : 0;
    const bool le = b0 == 0xFF && b1 == 0xFE, be = b0 == 0xFE && b1 == 0xFF;
    if (le || be) {
        out.reserve(text.size());
        const auto put = [&](uint32_t cp) {
            if (cp < 0x80) {
                out += static_cast<char>(cp);
            } else if (cp < 0x800) {
                out += static_cast<char>(0xC0 | cp >> 6), out += static_cast<char>(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                out += static_cast<char>(0xE0 | cp >> 12), out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)), out += static_cast<char>(0x80 | (cp & 0x3F));
            } else {
                out += static_cast<char>(0xF0 | cp >> 18), out += static_cast<char>(0x80 | (cp >> 12 & 0x3F));
                out += static_cast<char>(0x80 | (cp >> 6 & 0x3F)), out += static_cast<char>(0x80 | (cp & 0x3F));
            }
        };
        const auto unit = [&](size_t at) {
            const auto lo = static_cast<unsigned char>(text[at + (le ? 0 : 1)]), hi = static_cast<unsigned char>(text[at + (le ? 1 : 0)]);
            return static_cast<uint32_t>(hi << 8 | lo);
        };
        size_t at = 2;
        for (; at + 1 < text.size(); at += 2) {
            const uint32_t u = unit(at);
            if (u >= 0xD800 && u < 0xDC00 && at + 3 < text.size()) {
                if (const uint32_t next = unit(at + 2); next >= 0xDC00 && next < 0xE000) {
                    put(0x10000 + ((u - 0xD800) << 10) + (next - 0xDC00));
                    at += 2;
                    continue;
                }
            }
            put(u >= 0xD800 && u < 0xE000 ? 0xFFFD : u);
        }
        if (at < text.size()) put(0xFFFD);
    } else {
        out = text;
    }
    if (out.find('\r') != std::string::npos && out.find('\n') == std::string::npos) std::replace(out.begin(), out.end(), '\r', '\n');
    return out;
}

// Every line; a bad one stops it, or with keep_going is said and skipped (the rest still read).
bool parse_lines(const std::string& text, Settings& out, std::vector<std::string>& errors, bool legacy, bool keep_going) {
    Settings s = default_settings();
    const std::string lines = as_utf8_lines(text);
    std::string line, section;
    std::set<std::string> seen;
    int n = 0;
    for (size_t start = 0; start < lines.size();) {
        const size_t end = lines.find('\n', start);
        line.assign(lines, start, end == std::string::npos ? end : end - start);
        start = end == std::string::npos ? lines.size() : end + 1;
        ++n;
        if (section == "?" && !trim(line).starts_with('[')) continue;
        auto new_key = seen.end();
      const auto one = [&]() -> bool {
        const auto fail = [&](const std::string& why) {
            errors.push_back("line " + std::to_string(n) + ": " + why);
            return false;
        };
        if (line.find('\0') != std::string::npos) return fail("a setting contains a NUL character");
        if (n == 1 && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
        // A # starts a comment, except inside a value written in double quotes (a display or a
        // graphics device can be called "Monitor #2"); there, "" is a quote.
        std::string value;
        if (const size_t hash = line.find('#'), eq = line.find('='); eq != std::string::npos && (hash == std::string::npos || eq < hash)) {
            const std::string rest = trim(line.substr(eq + 1));
            if (!rest.empty() && rest.front() == '"') {
                size_t at = 1;
                for (;; ++at) {
                    if (at >= rest.size()) return fail("a value that opens with a quote needs its closing quote");
                    if (rest[at] != '"') value += rest[at];
                    else if (at + 1 < rest.size() && rest[at + 1] == '"') value += '"', ++at;
                    else break;
                }
                const std::string after = trim(rest.substr(at + 1));
                if (!after.empty() && after.front() != '#') return fail("unexpected text after the closing quote");
            } else {
                value = trim(rest.substr(0, rest.find('#')));
            }
            line.erase(eq + 1);
        } else if (hash != std::string::npos) {
            line.erase(hash);
        }
        line = trim(line);
        if (line.empty()) return true;
        if (line.front() == '[') {
            if (line.back() != ']') return fail("a section is written [name]");
            section = lower(trim(line.substr(1, line.size() - 2)));
            if (section != "display" && section != "controls" && section != "console" && !(legacy && section == "video"))
                return fail("there's no section [" + section + "] (display, controls, console)");
            return true;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return fail("expected name = value");
        const std::string name = lower(trim(line.substr(0, eq)));
        if (section.empty()) return fail("'" + name + "' comes before any [section]");
        const auto [key, inserted] = seen.insert(section + "." + name);
        if (!inserted) return fail("'" + name + "' is set twice");
        new_key = key;
        const std::string v = lower(value);
        bool ok = true;
        const auto boolean = [&](bool& to) {
            if (v == "true") to = true;
            else if (v == "false") to = false;
            else ok = false;
            return ok ? true : fail(name + " is true or false");
        };
        const auto number = [&](unsigned& to, unsigned lo, unsigned hi) {
            unsigned x = 0;
            ok = !v.empty() && v.size() <= 4;
            for (char ch : v) ok = ok && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
            if (!ok || x < lo || x > hi) return fail(name + " is a whole number from " + std::to_string(lo) + " to " + std::to_string(hi));
            to = x;
            return true;
        };
        if (section == "video") {  // v0.17.0's
            if (name != "scale") return fail("[video] has no '" + name + "' (scale)");
            if (!number(s.scale, 1, 8)) return false;
            return true;
        }
        if (section == "display") {
            if (name == "preset") {
                if (!apply_preset(s, v)) return fail("the presets are original, low-end and desktop");
            } else if (name == "fullscreen") {
                if (!boolean(s.fullscreen)) return false;
            } else if (name == "monitor") {
                s.monitor = value;
            } else if (name == "aspect") {
                if (v == "console") {
                    s.aspect_w = s.aspect_h = 0, s.aspect_auto = false;
                } else if (v == "auto") {
                    s.aspect_w = s.aspect_h = 0, s.aspect_auto = true;
                } else {
                    // W:H, whole numbers of up to four digits; from 4:3 to 4:1 (as Mario Kart's).
                    const size_t colon = v.find(':');
                    unsigned w = 0, h = 0;
                    bool good = colon != std::string::npos && colon >= 1 && colon <= 4 && v.size() >= colon + 2 && v.size() <= colon + 5;
                    for (size_t i = 0; good && i < v.size(); ++i) {
                        if (i == colon) continue;
                        good = std::isdigit(static_cast<unsigned char>(v[i])) != 0;
                        unsigned& part = i < colon ? w : h;
                        if (good) part = part * 10 + unsigned(v[i] - '0');
                    }
                    if (!good || w == 0 || h == 0 || w * 3 < h * 4 || w > h * 4)
                        return fail("aspect is console, auto or width:height, from 4:3 to 4:1 (16:9, 21:9, 32:9)");
                    s.aspect_w = w, s.aspect_h = h, s.aspect_auto = false;
                }
            } else if (name == "hud_placement") {
                if (v == "original") s.hud_placement = HudPlacement::original;
                else if (v == "custom") s.hud_placement = HudPlacement::custom;
                else return fail("hud_placement is original or custom");
            } else if (name == "hud_inset_x") {
                if (!number(s.hud_inset_x, 0, 25)) return false;
            } else if (name == "hud_inset_y") {
                if (!number(s.hud_inset_y, 0, 25)) return false;
            } else if (name == "hud") {
                unsigned pick = 0;
                while (pick < 3 && v != kHuds[pick]) ++pick;
                if (pick == 3) return fail("hud is edges, middle or stretched");
                s.hud = Hud(pick);
            } else if (name == "scaling") {
                if (v == "integer") s.scaling = host::Scaling::integer;
                else if (v == "fit") s.scaling = host::Scaling::fit;
                else if (v == "stretch") s.scaling = host::Scaling::stretch;
                else return fail("scaling is integer, fit or stretch");
            } else if (name == "smooth") {
                if (!boolean(s.smooth)) return false;
            } else if (name == "smaa") {
                if (!boolean(s.smaa)) return false;
            } else if (name == "fsr") {
                if (!boolean(s.fsr)) return false;
            } else if (name == "sharpness") {
                if (!number(s.sharpness, 0, 100)) return false;
            } else if (name == "look") {
                if (v == "plain") s.look = host::Look::plain;
                else if (v == "crt") s.look = host::Look::crt;
                else return fail("look is plain or crt");
            } else if (name == "scanlines") {
                if (!number(s.scanlines, 0, 100)) return false;
            } else if (name == "mask") {
                if (!number(s.mask, 0, 100)) return false;
            } else if (name == "brightness") {
                if (!number(s.brightness, 50, 150)) return false;
            } else if (name == "contrast") {
                if (!number(s.contrast, 50, 150)) return false;
            } else if (name == "gamma") {
                if (!number(s.gamma, 50, 200)) return false;
            } else if (name == "saturation") {
                if (!number(s.saturation, 0, 200)) return false;
            } else if (name == "colour_aid") {
                size_t i = 0;
                while (i < std::size(kColourAids) && v != kColourAids[i]) ++i;
                if (i == std::size(kColourAids)) return fail("colour_aid is none, red-weak, green-weak or blue-weak");
                s.colour_aid = host::ColourAid(i);
            } else if (name == "colour_aid_strength") {
                if (!number(s.colour_aid_strength, 0, 100)) return false;
            } else if (name == "internal_scale") {
                if (v == "auto" || v == "0") s.scale = 0;  // auto
                else if (!number(s.scale, 1, 8)) return false;
            } else if (name == "anisotropy") {
                unsigned level = 0;  // (stored only once it is a power of two: a rejected value leaves nothing behind)
                if (!number(level, 1, 16)) return false;
                if (level & (level - 1)) return fail("anisotropy is 1, 2, 4, 8 or 16");
                s.anisotropy = level;
            } else if (name == "msaa") {
                unsigned m = 1;  // (kept only once it has passed, as anisotropy)
                if (v != "off") {
                    const size_t said = errors.size();
                    const bool whole = number(m, 1, 8);
                    errors.resize(said);  // (number's own words: this setting has its own)
                    if (!whole || (m & (m - 1))) return fail("msaa is off, 2, 4 or 8");
                }
                s.msaa = m;
            } else if (name == "fsr3") {
                if (v == "off") s.fsr3 = Fsr3::off;
                else if (v == "native") s.fsr3 = Fsr3::native;
                else if (v == "quality") s.fsr3 = Fsr3::quality;
                else if (v == "balanced") s.fsr3 = Fsr3::balanced;
                else if (v == "performance") s.fsr3 = Fsr3::performance;
                else return fail("fsr3 is off, native, quality, balanced or performance");
            } else if (name == "fsr3_frame_generation") {
                if (!boolean(s.fsr3_frame_generation)) return false;
            } else if (name == "draw_distance") {
                if (!number(s.draw_distance, 1, 16)) return false;
                if (s.draw_distance & (s.draw_distance - 1)) return fail("draw_distance is 1, 2, 4, 8 or 16");
            } else if (name == "texture_lod_bias") {
                // A decimal in quarters, -2 to +2: "-0.5", "1", "0.25" (as Billy Hatcher's).
                std::istringstream input(v);
                input.imbue(std::locale::classic());
                double bias = 0;
                const bool parsed = static_cast<bool>(input >> bias) && input.peek() == std::char_traits<char>::eof();
                const double q = bias * 4.0;
                if (!parsed || !(q >= -8.0 && q <= 8.0) || q != std::floor(q))
                    return fail("texture_lod_bias is -2 to 2, in quarters (-0.5, 0, 0.25, 1)");
                s.lod_bias = int(q);
            } else if (name == "true_color") {
                if (!boolean(s.true_color)) return false;
            } else if (name == "vsync") {
                if (!boolean(s.vsync)) return false;
            } else if (name == "low_latency") {
                if (!boolean(s.low_latency)) return false;
            } else if (name == "frame_rate") {
                unsigned pick = 0;
                while (pick < 4 && v != kFrameRates[pick]) ++pick;
                if (pick == 4) return fail("frame_rate is original, display, unlimited or own");
                s.frame_rate = FrameRate(pick);
            } else if (name == "frame_rate_hz") {
                if (!number(s.frame_rate_hz, kFrameRateLeast, kFrameRateMost)) return false;
            } else if (name == "menu_language") {
                bool known = v == "system";
                if (known) s.menu_language = 0;
                for (unsigned i = 0; i < std::size(kMenuLanguages); ++i)
                    if (v == kMenuLanguages[i]) s.menu_language = i + 1, known = true;
                if (!known) return fail("menu_language is system, english, german, french, spanish or italian");
            } else if (name == "menu_scale") {
                if (!number(s.menu_scale, kMenuScaleLeast, kMenuScaleMost)) return false;
            } else if (name == "gpu") {
                s.gpu = value;
            } else if (name == "performance_overlay") {
                if (!boolean(s.performance_overlay)) return false;
            } else if (name == "match_refresh") {
                // Accept this key in existing settings files.
                bool legacy_mode;
                if (!boolean(legacy_mode)) return false;
            } else if (name == "variable_refresh") {
                if (!boolean(s.variable_refresh)) return false;
            } else if (name == "texture_dump") {
                if (!boolean(s.texture_dump)) return false;
            } else if (name == "texture_load") {
                if (!boolean(s.texture_load)) return false;
            } else if (name == "window_width" || name == "window_height") {
                unsigned& to = name == "window_width" ? s.window_width : s.window_height;
                unsigned x = 0;
                if (v != "0" && !number(x, 240, 9999)) return false;
                to = x;
            } else if (name == "window_x" || name == "window_y") {
                int& to = name == "window_x" ? s.window_x : s.window_y;
                if (v == "center") {
                    to = kWindowCentered;
                } else {
                    // A whole number, maybe negative (a display left of or above the main one).
                    const bool negative = !v.empty() && v.front() == '-';
                    const std::string digits = negative ? v.substr(1) : v;
                    bool good = !digits.empty() && digits.size() <= 5;
                    int x = 0;
                    for (char ch : digits) good = good && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + (ch - '0');
                    if (!good || x > 32767) return fail(name + " is center or a whole number from -32767 to 32767");
                    to = negative ? -x : x;
                }
            } else if (name == "window_maximized") {
                if (!boolean(s.window_maximized)) return false;
            } else if (name == "pause_unfocused") {
                if (!boolean(s.pause_unfocused)) return false;
            } else {
                return fail("[display] has no '" + name +
                            "' (fullscreen monitor aspect hud hud_placement hud_inset_x hud_inset_y scaling smooth smaa fsr sharpness look scanlines mask brightness contrast gamma saturation colour_aid colour_aid_strength internal_scale anisotropy msaa fsr3 fsr3_frame_generation draw_distance texture_lod_bias true_color vsync low_latency frame_rate frame_rate_hz gpu "
                            "performance_overlay menu_scale menu_language variable_refresh texture_dump texture_load window_width window_height window_x window_y window_maximized pause_unfocused)");
            }
            return true;
        }
        if (section == "console") {
            if (name == "language") {
                if (!number(s.language, 0, 9)) {
                    errors.pop_back();  // (number's own sentence: this one says what the numbers are)
                    return fail("language is 1 (English), 2 (German), 3 (French), 4 (Spanish), 5 (Italian), 6 (Dutch), 0 (Japanese) or 9 (Korean), as the disc has them");
                }
            } else if (name == "widescreen") {
                if (!boolean(s.widescreen)) return false;
            } else if (name == "sound") {
                if (v == "mono") s.sound = 0;
                else if (v == "stereo") s.sound = 1;
                else return fail("sound is mono or stereo");
            } else if (name == "eurgb60") {
                if (!boolean(s.eurgb60)) return false;
            } else {
                return fail("[console] has no '" + name + "' (language widescreen sound eurgb60)");
            }
            return true;
        }
        // [controls]
        if (name == "controller1") { s.controller1 = value; return true; }
        if (name == "controller2") { s.controller2 = value; return true; }
        if (name == "controller3") { s.controller3 = value; return true; }
        if (name == "controller4") { s.controller4 = value; return true; }
        if (name == "motion_controls") { if (!boolean(s.motion_controls)) return false; return true; }
        if (name == "nunchuk") {
            if (v == "game") s.nunchuk = 0;
            else if (v == "always") s.nunchuk = 1;
            else if (v == "never") s.nunchuk = 2;
            else return fail("nunchuk is game, always or never");
            return true;
        }
        if (name == "stick_threshold") { if (!number(s.stick_threshold, 5, 95)) return false; return true; }
        if (name == "trigger_threshold") { if (!number(s.trigger_threshold, 5, 95)) return false; return true; }
        if (name == "pointer_deadzone") { if (!number(s.pointer_deadzone, 0, 95)) return false; return true; }
        if (name == "rumble_strength") { if (!number(s.rumble_strength, 0, 100)) return false; return true; }
        if (name == "volume") { if (!number(s.volume, 0, 100)) return false; return true; }
        if (name == "phone_rumble") return boolean(s.phone_rumble);
        if (name == "muted") return boolean(s.muted);
        if (name == "mono") return boolean(s.mono);
        if (name == "night_mode") return boolean(s.night_mode);
        if (name == "balance") {
            const bool left = v.starts_with('-');
            const std::string size = left ? v.substr(1) : v;
            unsigned x = 0;
            ok = !size.empty() && size.size() <= 3;
            for (char ch : size) ok = ok && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
            if (!ok || x > 100) return fail("balance is a whole number from -100 (left only) to 100 (right only)");
            s.balance = left ? 100 - x : 100 + x;
            return true;
        }
        if (name == "mute_unfocused") { if (!boolean(s.mute_unfocused)) return false; return true; }
        if (name == "pause_on_disconnect") { if (!boolean(s.pause_on_disconnect)) return false; return true; }
        if (name == "pause_asleep") { if (!boolean(s.pause_asleep)) return false; return true; }
        if (name == "sound_device") { s.sound_device = value; return true; }
        if (name == "sound_latency") {
            if (!number(s.sound_latency_ms, qilin::host::AudioOut::kLeastLatencyMs, qilin::host::AudioOut::kMostLatencyMs)) return false;
            return true;
        }
        if (name == "rumble") {
            if (!boolean(s.rumble)) return false;
            return true;
        }
        if (name == "speaker") {
            if (!boolean(s.speaker)) return false;
            return true;
        }
        if (name == "speaker_spread") {
            if (!boolean(s.speaker_spread)) return false;
            return true;
        }
        if (name == "sticks") {
            unsigned pick = 0;
            while (pick < kSticksCount && v != kSticksNames[pick]) ++pick;
            if (pick == kSticksCount) return fail("sticks is game, cross pad, angle, strokes or angle and strokes");
            s.sticks = Sticks(pick);
            return true;
        }
        if (name == "second_player") {
            if (v == "off") s.second_player = 0;
            else if (v == "second controller") s.second_player = 1;
            else if (v == "first controller") s.second_player = 2;
            else return fail("second_player is off, second controller or first controller");
            return true;
        }
        unsigned c = 0;
        while (c < kBindingCount && name != kControlNames[c]) ++c;
        if (c == kBindingCount)
            return fail("'" + name + "' isn't a Wii Remote button or stroke (up down left right one two a b plus minus home, c z, stick_..., swing_..., thrust, flick, shake, twist_..., tilt_..., sideways, recentre, stick_style), mute (the sound off and on) or a setting of [controls]");
        std::vector<Binding> list;  // (built aside and moved in whole: a bad item leaves the control as it was)
        for (std::string item : input_items(value)) {
            if (trim(item).empty()) continue;
            if (legacy && lower(trim(item)) == "key:escape") item = "key:H";  // Escape opens the menu now
            Binding b;
            std::string why;
            if (!parse_binding(item, b, why)) return fail(why);
            list.push_back(b);
        }
        s.controls[c] = std::move(list);
        return true;
      };
        if (!one()) {
            if (!keep_going) return false;
            if (new_key != seen.end()) seen.erase(new_key);  // a failed value does not block a valid later line
            // (A section that isn't one: what follows it belongs to none, until the next.)
            if (trim(line).starts_with('[')) section = "?";
        }
    }
    {
        std::string* chosen[4] = {&s.controller1, &s.controller2, &s.controller3, &s.controller4};
        // Only the places the second-player mode reads (controls.cpp): off, player one's alone; with player
        // one on the keyboard (first controller), players two to four's. An unused place may name the same
        // controller as a used one (it did after the mode changed, and the file was refused for it).
        const auto used = [&](int player) { return s.second_player == 1 || (s.second_player == 2 ? player > 0 : player == 0); };
        for (int i = 1; i < 4; ++i)
            for (int j = 0; j < i; ++j)
                if (used(i) && used(j) && !chosen[i]->empty() && *chosen[i] == *chosen[j]) {
                    errors.push_back(i == 1 ? "player one and player two cannot use the same explicit controller"
                                            : "two players cannot use the same explicit controller");
                    if (!keep_going) return false;
                    chosen[i]->clear();  // (that one: automatic)
                }
    }
    out = std::move(s);
    return errors.empty();
}

}  // namespace

bool parse_settings(const std::string& text, Settings& out, std::string& error, bool legacy) {
    std::vector<std::string> errors;
    Settings s;
    if (!parse_lines(text, s, errors, legacy, false)) {
        error = errors.empty() ? std::string("unreadable") : errors.front();
        return false;
    }
    error.clear();
    out = std::move(s);
    return true;
}

Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors, bool legacy) {
    errors.clear();
    Settings s;
    parse_lines(text, s, errors, legacy, true);
    return s;
}


std::string settings_text(const Settings& s) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return settings_text(saved);
    }
    {
        // Controller places the second-player mode uses never name the same controller (the menu
        // greys out only those the current mode uses, so a change of mode could leave two; the file
        // would then be refused at the next start): the later one is written automatic.
        Settings fixed = s;
        std::string* chosen[4] = {&fixed.controller1, &fixed.controller2, &fixed.controller3, &fixed.controller4};
        const auto used = [&](int player) { return fixed.second_player == 1 || (fixed.second_player == 2 ? player > 0 : player == 0); };
        bool changed = false;
        for (int i = 1; i < 4; ++i)
            for (int j = 0; j < i; ++j)
                if (used(i) && used(j) && !chosen[i]->empty() && *chosen[i] == *chosen[j]) chosen[i]->clear(), changed = true;
        if (changed) return settings_text(fixed);
    }
    const auto b = [](bool v) { return v ? "true" : "false"; };
    // A value as the file holds it: in quotes where it has a # (else a comment), opens with a
    // quote, or begins or ends with white space (a tab too), which reading would trim. A line
    // break can't be kept in a line: a name with one (from a driver) is written with spaces.
    const auto q = [](std::string v) {
        std::replace_if(v.begin(), v.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
        const auto space = [](char ch) { return std::isspace(static_cast<unsigned char>(ch)) != 0; };
        if (v.find('#') == std::string::npos && (v.empty() || (v.front() != '"' && !space(v.front()) && !space(v.back())))) return v;
        std::string out = "\"";
        for (char ch : v) out += ch == '"' ? std::string("\"\"") : std::string(1, ch);
        return out + "\"";
    };
    std::string t = std::string("# ") + game().title + " QilinRecomp settings."
        " The settings menu (F1 or Esc in the game) changes these and saves\n"
        "# them here; any text editor works too. Delete the file to get the defaults back.\n"
        "# Each line is name = value; # starts a comment. A value with a # in it is written in double\n"
        "# quotes (monitor = \"Monitor #2\"), and a quote inside those twice.\n"
        "\n"
        "[display]\n"
        "# Borderless full screen (F11 or Alt+Enter switch it), and on which display (its name; empty: the main one).\n"
        "fullscreen = " + std::string(b(s.fullscreen)) + "\n"
        "monitor = " + q(s.monitor) + "\n"
        "# The window's size and place on the desktop as last left (0 and center: the usual ones), and whether it\n"
        "# was maximized.\n"
        "window_width = " + std::to_string(s.window_width) + "\n"
        "window_height = " + std::to_string(s.window_height) + "\n"
        "window_x = " + (s.window_x == kWindowCentered ? std::string("center") : std::to_string(s.window_x)) + "\n"
        "window_y = " + (s.window_y == kWindowCentered ? std::string("center") : std::to_string(s.window_y)) + "\n"
        "window_maximized = " + b(s.window_maximized) + "\n"
        "# The game paused while another window has the focus.\n"
        "pause_unfocused = " + b(s.pause_unfocused) + "\n"
        "# The picture's shape: console (the Wii's own: 16:9, or 4:3 with [console] widescreen off), auto\n"
        "# (the screen's), or width:height from 4:3 to 4:1 (21:9, 32:9). Wider than the console's shows more\n"
        "# at the sides in a 3D scene (menus and movies keep the console's shape); the game still decides what\n"
        "# it draws by the console's, so something at the far sides may be missing. hud: where the game's HUD\n"
        "# goes on a wider picture: edges, middle (where the console's picture would be) or stretched.\n"
        "aspect = " + (s.aspect_auto ? std::string("auto") : s.aspect_w && s.aspect_h ? std::to_string(s.aspect_w) + ":" + std::to_string(s.aspect_h) : std::string("console")) + "\n"
        "hud = " + kHuds[unsigned(s.hud)] + "\n"
        "# hud_placement: original (where the game puts it) or custom: the HUD's corners moved in from the\n"
        "# screen's edges by hud_inset_x and hud_inset_y, percent of its width and height (0 to 25). Parts at\n"
        "# the sides move in, those also at the top or bottom down or up; the middle stays.\n"
        "hud_placement = " + (s.hud_placement == HudPlacement::custom ? "custom" : "original") + "\n"
        "hud_inset_x = " + std::to_string(s.hud_inset_x) + "\n"
        "hud_inset_y = " + std::to_string(s.hud_inset_y) + "\n"
        "# The picture's size: integer (whole multiples of the console's, the sharpest), fit (the largest that\n"
        "# keeps its shape) or stretch (the whole window). smooth: filtered; false: nearest pixel.\n"
        "scaling = " + scaling_name(s.scaling) + "\n"
        "smooth = " + b(s.smooth) + "\n"
        "# smaa: SMAA anti-aliasing (smooths jagged edges). fsr: AMD FSR 1 upscaling where the picture is shown\n"
        "# larger than it's drawn (not at whole multiples), with its sharpening, 0 to 100.\n"
        "smaa = " + b(s.smaa) + "\n"
        "fsr = " + b(s.fsr) + "\n"
        "sharpness = " + std::to_string(s.sharpness) + "\n"
        "# Its look: plain, or crt (a CRT television: raster lines and phosphor stripes). For crt, how dark the\n"
        "# gaps between lines are and how strong the stripes, 0 to 100.\n"
        "look = " + (s.look == host::Look::crt ? "crt" : "plain") + "\n"
        "scanlines = " + std::to_string(s.scanlines) + "\n"
        "mask = " + std::to_string(s.mask) + "\n"
        "# The picture's colours in percent, 100 as the game draws them: brightness and contrast 50-150, gamma\n"
        "# 50-200 (above 100: lighter dark parts), saturation 0-200.\n"
        "brightness = " + std::to_string(s.brightness) + "\n"
        "contrast = " + std::to_string(s.contrast) + "\n"
        "gamma = " + std::to_string(s.gamma) + "\n"
        "saturation = " + std::to_string(s.saturation) + "\n"
        "# Colours that are hard to tell apart moved further apart: none, red-weak, green-weak or blue-weak, and\n"
        "# how strongly (0-100).\n"
        "colour_aid = " + std::string(kColourAids[size_t(s.colour_aid)]) + "\n"
        "colour_aid_strength = " + std::to_string(s.colour_aid_strength) + "\n"
        "# The game's resolution, as a multiple of the Wii's 640x528: 1 to 8, or auto (the smallest that fills\n"
        "# the screen line for line). Higher is sharper and needs a faster GPU: the GPU's work grows with the\n"
        "# square (8x is 64 times 1x's pixels). RP_SCALE in the environment overrides it.\n"
        "internal_scale = " + (s.scale ? std::to_string(s.scale) : std::string("auto")) + "\n"
        "# Texture filtering at an angle: 1 (the console's), 2, 4, 8 or 16.\n"
        "anisotropy = " + std::to_string(s.anisotropy) + "\n"
        "# Multisample anti-aliasing: off (the console's), 2, 4 or 8 samples a pixel, at most what the GPU has.\n"
        "# It smooths polygons' edges, for GPU time and memory (more at a high internal_scale).\n"
        "msaa = " + (s.msaa > 1 ? std::to_string(s.msaa) : std::string("off")) + "\n"
        "# AMD FSR 3 in its place: off; native (the 3D scene smoothed over frames); or quality, balanced or\n"
        "# performance (the scene drawn 1.5, 1.7 or 2 times smaller and made whole). Only where internal_scale\n"
        "# is at least 2 (native), 3 (quality) or 4 (balanced, performance); below that msaa is used.\n"
        "# fsr3_frame_generation: with frame_rate not original, FSR 3's frames made halfway between\n"
        "# the game's are the pictures between them.\n"
        "fsr3 = " + fsr3_name(s.fsr3) + "\n"
        "fsr3_frame_generation = " + b(s.fsr3_frame_generation) + "\n"
        "# Draw distance: 1 (original), 2, 4, 8 or 16.\n"
        "draw_distance = " + std::to_string(s.draw_distance) + "\n"
        "# Texture LOD bias, added to each mipmapped texture's own: -2 to 2 in quarters (0, the game's; below 0,\n"
        "# sharper in the distance and maybe shimmering; above, blurrier).\n"
        "texture_lod_bias = " + lod_text(s.lod_bias) + "\n"
        "# Colour depth: true, 24-bit colour (smooth gradients); false, the console's 18 bits with its dither\n"
        "# pattern, as on a Wii.\n"
        "true_color = " + b(s.true_color) + "\n"
        "# vsync: true, no tearing; false, the lowest latency. low_latency: with vsync, at most one frame\n"
        "# waiting for the display.\n"
        "vsync = " + b(s.vsync) + "\n"
        "low_latency = " + b(s.low_latency) + "\n"
        "# Pictures a second: original (the game's own 60, each shown as it comes), display (pictures drawn\n"
        "# between the game's frames, one for each refresh of a faster display), unlimited (as fast as they\n"
        "# draw, without vsync) or own (frame_rate_hz of them, 61 to 500). The last three show the game one frame (17 ms) later, and moving things\n"
        "# between its frames may not all be placed right: see docs/enhancements.md.\n"
        "frame_rate = " + kFrameRates[unsigned(s.frame_rate)] + "\n"
        "frame_rate_hz = " + std::to_string(s.frame_rate_hz) + "\n"
        "# The graphics device, by name (empty: the best one).\n"
        "gpu = " + q(s.gpu) + "\n"
        "# Frame rate, 1% and 0.1% lows and recent frame times in a corner (F3 switches it).\n"
        "performance_overlay = " + b(s.performance_overlay) + "\n"
        "# The settings menu's and the overlay's size, in percent (75 to 200).\n"
        "menu_scale = " + std::to_string(s.menu_scale) + "\n"
        "# The menu's own language: system, english, german, french, spanish or italian.\n"
        "menu_language = " + std::string(s.menu_language >= 1 && s.menu_language <= std::size(kMenuLanguages) ? kMenuLanguages[s.menu_language - 1] : "system") + "\n"
        "# A G-Sync, FreeSync or VRR display with it on in its driver: no switch and no locking to the\n"
        "# refresh; the display follows the game's cadence.\n"
        "variable_refresh = " + b(s.variable_refresh) + "\n"
        "# Texture packs. texture_dump: save each texture the game draws, once, as a PNG file in textures/dump\n"
        "# in this folder (named <hash>_<format>_<width>x<height>.png). texture_load: draw each PNG file so\n"
        "# named in textures/load (or a folder inside it) in that texture's place, at any size. An empty\n"
        "# textures/load costs nothing.\n"
        "texture_dump = " + b(s.texture_dump) + "\n"
        "texture_load = " + b(s.texture_load) + "\n"
        "\n"
        "[controls]\n"
        "# Preferred device identities selected in the menu; empty: automatic.\n"
        "controller1 = " + q(s.controller1) + "\n"
        "controller2 = " + q(s.controller2) + "\n"
        "controller3 = " + q(s.controller3) + "\n"
        "controller4 = " + q(s.controller4) + "\n"
        "# Press thresholds, 5-95 percent. Release is 5 points lower to resist jitter.\n"
        "stick_threshold = " + std::to_string(s.stick_threshold) + "\n"
        "trigger_threshold = " + std::to_string(s.trigger_threshold) + "\n"
        "# Pointer dead zone, 0-95 percent.\n"
        "pointer_deadzone = " + std::to_string(s.pointer_deadzone) + "\n"
        "rumble_strength = " + std::to_string(s.rumble_strength) + "\n"
        "# Playback volume and optional muting while another window has focus.\n"
        "volume = " + std::to_string(s.volume) + "\n"
        "muted = " + b(s.muted) + "\n"
        "mute_unfocused = " + b(s.mute_unfocused) + "\n"
        "# mono: the same sound in both ears. balance: -100 (left only) to 100 (right only). night_mode: loud\n"
        "# moments quieter and quiet ones louder.\n"
        "mono = " + b(s.mono) + "\n"
        "balance = " + std::to_string(int(s.balance) - 100) + "\n"
        "night_mode = " + b(s.night_mode) + "\n"
        "# The settings menu opens, pausing the game, when a controller that was playing is disconnected (its\n"
        "# battery, a cable), and when the computer has slept or its screen went dark.\n"
        "pause_on_disconnect = " + b(s.pause_on_disconnect) + "\n"
        "pause_asleep = " + b(s.pause_asleep) + "\n"
        "# The sound device by its name, from the next start; empty: the system's default (and one that\n"
        "# isn't connected, or won't open, plays on the default).\n"
        "sound_device = " + q(s.sound_device) + "\n"
        "# The sound queued ahead of the device, in milliseconds, 10 to 200 (from the next start). Less:\n"
        "# sound closer to the picture; too little for the PC: gaps (the log's 5-second report counts them\n"
        "# as \"ran dry\"). A device that can't be kept fed with that little gets what it needs.\n"
        "sound_latency = " + std::to_string(s.sound_latency_ms) + "\n"
        "# The Wii Remote's rumble, on the controller.\n"
        "rumble = " + b(s.rumble) + "\n"
        "# phone_rumble (Android): the phone itself rumbles while you play by touch.\n"
        "phone_rumble = " + b(s.phone_rumble) + "\n"
        "# The sounds the game plays on the Wii Remote's own speaker, from the PC's speakers.\n"
        "speaker = " + b(s.speaker) + "\n"
        "# Each remote's speaker heard from its own place, left to right by player (remote 1 at the left), so\n"
        "# sounds the game puts on one remote can be told apart; false: all of them from the middle.\n"
        "speaker_spread = " + b(s.speaker_spread) + "\n"
        "# A second player (Head-to-Head), with a controller as a second Wii Remote, by the same pad buttons:\n"
        "#   off                every controller plays the first Wii Remote\n"
        "#   second controller  the first controller to have a button pressed plays the first Wii Remote (with\n"
        "#                      the keyboard and mouse), the next one the second\n"
        "#   first controller   player one has the keyboard and mouse, the controller is the second Wii Remote\n"
        "second_player = " + std::string(s.second_player == 1 ? "second controller" : s.second_player == 2 ? "first controller" : "off") + "\n"
        "#                      (players three and four: the next controllers to have a button pressed)\n"
        "# A Nunchuk in each Wii Remote: game (Wii Sports: for Boxing; Wii Sports Resort: for Archery, Cycling and\n"
        "# Power Cruising; Wii Play: never), always, never.\n"
        "nunchuk = " + std::string(s.nunchuk == 1 ? "always" : s.nunchuk == 2 ? "never" : "game") + "\n"
        "# What a pad's sticks do without a Nunchuk: game (as each scene has it: Swordplay's left stick angles the\n"
        "# blade and its right stick swings; Tennis's right stick swings), cross pad (left: the cross pad, right:\n"
        "# turns the remote), angle (left: twists and tilts the remote as far as pushed), strokes (right: held out\n"
        "# draws the remote back that way, let go it swings the other way) or angle and strokes. stick_style\n"
        "# below steps through them while playing.\n"
        "sticks = " + sticks_name(s.sticks) + "\n"
        "# A controller with motion sensors (DualSense, DualShock 4, Switch Pro, Joy-Con) is the Wii Remote's\n"
        "# accelerometer and MotionPlus, and points by turning it.\n"
        "motion_controls = " + b(s.motion_controls) + "\n"
        "# The Wii Remote. Each of its controls takes a list of inputs, separated by commas; an empty list leaves\n"
        "# it unused. The settings menu's Controls page sets them by pressing them.\n"
        "#   pad:<button>  a gamepad's button by an Xbox pad's names: Up Down Left Right A B X Y Start Back Guide\n"
        "#                 LB RB LT RT L3 R3 (A B X Y are the buttons printed with those letters, wherever they sit:\n"
        "#                 a Switch pad's A is A; on a PlayStation pad, A is the bottom one, B right, X left, Y top;\n"
        "#                 the left stick counts as Up/Down/Left/Right past half way, unless\n"
        "#                 there's a Nunchuk: then it is the Nunchuk's stick; held sideways, it tilts and turns\n"
        "#                 the remote)\n"
        "#   key:<name>    a key, as SDL names it: A-Z, 0-9, Up, Down, Left, Right, Space, Return, Backspace,\n"
        "#                 Tab, Left Shift, Right Ctrl, F2 ... (not Escape, F1, F3, F9 or F11: they're the program's)\n"
        "#   mouse         the mouse's left button; mouse:right, mouse:middle the others\n"
        "# The right stick turns the virtual Wii Remote and its MotionPlus gyro; the left is the Nunchuk's stick.\n"
        "# Recentre resets its direction. The mouse aims directly. Swings, thrusts and flick draw back and strike when\n"
        "# let go; the mouse wheel and the triggers twist it. tilt_back raises its nose (and the Nunchuk's: Boxing's\n"
        "# guard), tilt_forward lowers it; held sideways they lean it back and forward (Charge!'s brake and speed).\n"
        "# up/down/left/right are the cross pad as the player sees it: held sideways (Charge!, Resort's\n"
        "# Wakeboarding), up is the remote's right. Wii Play's Charge! turns it sideways by itself, and back\n"
        "# after; 'sideways' switches it at any time.\n";
    for (unsigned c = 0; c < kBindingCount; ++c) {
        std::string list;
        for (size_t i = 0; i < s.controls[c].size(); ++i) list += (i ? ", " : "") + binding_text(s.controls[c][i]);
        t += kControlNames[c];
        t += list.empty() ? " =" : " = " + q(list);  // (a key can be called #: SDL's "Keypad #")
        t += "\n";
    }
    t += "\n"
         "[console]\n"
         "# What the game reads as the Wii's own settings, from the next start.\n"
         "# language: 1 English, 2 German, 3 French, 4 Spanish, 5 Italian (a USA disc has 1, 3 and 4; a European one all five).\n"
         "language = " + std::to_string(s.language) + "\n"
         "# widescreen: 16:9; false, 4:3.\n"
         "widescreen = " + b(s.widescreen) + "\n"
         "# sound: mono or stereo.\n"
         "sound = " + (s.sound == 0 ? "mono" : "stereo") + "\n"
         "# eurgb60: a European disc's console is set to EuRGB60 (60 Hz); false, 50 Hz, as a PAL television's\n"
         "# (the game's own 50 Hz picture, interlaced). Other regions' discs are 60 Hz either way.\n"
         "eurgb60 = " + b(s.eurgb60) + "\n";
    return t;
}

std::filesystem::path settings_file(const std::filesystem::path& folder) { return folder / (std::string(game().exe) + ".ini"); }

namespace {
// The text of each settings file as last read or written here: what is found there instead at a save
// was written by someone else. (From Road Rage QilinRecomp.)
std::map<std::filesystem::path, std::string>& last_seen() {
    static std::map<std::filesystem::path, std::string> texts;
    return texts;
}
std::mutex g_seen_mutex;  // (the file worker saves, the start loads)
void seen(const std::filesystem::path& path, const std::string& text) {
    const std::lock_guard lock(g_seen_mutex);
    last_seen()[path] = text;
}
}  // namespace

bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    if (!s.save_allowed) return false;
    const auto text = settings_text(s);
    if (text.size() > qilin::settings_io::max_settings_bytes) return false;
    const std::filesystem::path file = settings_file(folder);
    std::string there;
    bool missing = false;
    if (qilin::settings_io::read_text(file, there, missing)) {
        // Nothing changed: not written again each time the menu closes (a synced folder sent it anew,
        // and a read-only file was reported as unsaved with nothing to save).
        if (there == text) {
            seen(file, text);
            return true;
        }
        // Changed by someone else since it was read: a player editing the file with the game open lost
        // the edit, without a word, at the next F3 or visit to the menu. It is kept beside it.
        bool edited = false;
        {
            const std::lock_guard lock(g_seen_mutex);
            const auto at = last_seen().find(file);
            edited = at != last_seen().end() && at->second != there;
        }
        if (edited) {
            std::filesystem::path aside = file;
            aside += ".edited";
            if (qilin::rt::write_file_atomically(aside, there))
                qilin::rt::log("settings: %s was changed while the game ran; that copy is kept as %s", qilin::utf8_path(file).c_str(),
                               qilin::utf8_path(aside.filename()).c_str());
        }
    }
    if (!qilin::rt::write_file_atomically(file, text)) return false;
    seen(file, text);
    return true;
}

std::string changed_settings(const Settings& s) {
    const auto lines = [](const std::string& text) {
        std::map<std::string, std::string> out;
        std::istringstream in(text);
        std::string section, line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            if (line[0] == '[') {
                section = line.substr(1, line.find(']') - 1);
                continue;
            }
            const size_t eq = line.find(" = ");
            if (eq != std::string::npos) out[section + "." + line.substr(0, eq)] = line.substr(eq + 3);
        }
        return out;
    };
    const auto defaults = lines(settings_text(default_settings()));
    std::string changed;
    for (const auto& [key, value] : lines(settings_text(s))) {
        const auto at = defaults.find(key);
        if (at != defaults.end() && at->second == value) continue;
        // (A sound device, a monitor or a controller can carry a person's name or a serial number.)
        const bool device = key.find("device") != std::string::npos || key.find("monitor") != std::string::npos || key.find("controller") != std::string::npos;
        changed += (changed.empty() ? "" : ", ") + key + " = " + (device ? "(set)" : value);
    }
    return changed.empty() ? "none" : changed;
}

Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems) {
    const std::filesystem::path file = settings_file(folder), old = folder / "settings.ini";
    // A mistake in a file (an edit, a setting from another version) needn't stop the game: the
    // lines that read are kept, the others go back to their defaults, and the caller is told.
    const auto report_recovery = [&](const std::filesystem::path& from, Settings s,
                                     const std::vector<std::string>& errors, const std::filesystem::path& backup,
                                     bool repaired) {
        const std::string name = qilin::utf8_path(from.filename());
        for (const std::string& e : errors) qilin::rt::log("settings: %s, %s: left at its default", qilin::utf8_path(from).c_str(), e.c_str());
        qilin::rt::log("settings: %zu line%s of %s didn't read%s", errors.size(), errors.size() == 1 ? "" : "s", qilin::utf8_path(from).c_str(),
                       !backup.empty() ? " (the original is kept beside it)" : "");
        if (!repaired) qilin::rt::log("settings: could not repair %s on disk", qilin::utf8_path(from).c_str());
        if (problems) {
            problems->push_back(name + ": " + std::to_string(errors.size()) + (errors.size() == 1 ? " line" : " lines") +
                                " didn't read and went back to the default" + (!backup.empty() ? " (the old file is " + qilin::utf8_path(backup.filename()) + ")" : "") + ":");
            if (!repaired) problems->push_back("  The settings file could not be repaired on disk.");
            if (!s.save_allowed) problems->push_back("  Settings changes won't be saved this run.");
            for (size_t i = 0; i < errors.size() && i < 3; ++i) problems->push_back("  " + errors[i]);
            if (errors.size() > 3) problems->push_back("  ... (the log has the rest)");
        }
        return s;
    };
    std::string text;
    bool missing = false;
    if (qilin::settings_io::read_text(file, text, missing)) {
        seen(file, text);
        Settings s;
        std::string error;
        // Emptied or cut short by a power cut or a full disk: the copy of the last file that read whole is taken instead.
        if (std::string last; qilin::settings_io::emptied(text) || text.find('\0') != std::string::npos || !text.ends_with('\n')) {
            bool none = false;
            if (qilin::settings_io::read_text(qilin::settings_io::good_copy(file), last, none) && !qilin::settings_io::emptied(last) &&
                (qilin::settings_io::emptied(text) || qilin::settings_io::torn(text, last)) && parse_settings(last, s, error)) {
                const bool kept = save_settings(folder, s);
                qilin::rt::log("settings: %s was empty or cut short: the last good copy is used%s", qilin::utf8_path(file).c_str(), kept ? " and written back" : "");
                if (problems)
                    problems->push_back(qilin::utf8_path(file.filename()) +
                                        " was damaged (a power cut or a full disk): the settings are those of its last good copy.");
                return s;
            }
            s = Settings{};
            error.clear();
        }
        if (parse_settings(text, s, error)) {
            qilin::rt::log("settings: read %s", qilin::utf8_path(file).c_str());
            if (!qilin::settings_io::emptied(text))  // (on the file thread: the start doesn't wait for a disk's sync)
                qilin::rt::file_worker().post([copy = qilin::settings_io::good_copy(file), text] {
                    if (std::string there; !qilin::rt::read_file(copy, there) || there != text) (void)qilin::rt::write_file_atomically(copy, text);
                });
            return s;
        }
        // The file as it was is kept beside it as <exe>.ini.bad, and a clean one written.
        const auto bad = qilin::settings_io::keep_bad_copy(file, text);
        const bool backed_up = !bad.empty();
        std::vector<std::string> errors;
        s = parse_settings_keeping_going(text, errors, false);
        s.save_allowed = backed_up;
        const bool kept = save_settings(folder, s);
        return report_recovery(file, std::move(s), errors, bad, kept);
    }
    if (!missing) {
        Settings s = default_settings();
        s.save_allowed = false;
        qilin::rt::log("settings: cannot read %s; using defaults and preserving the file", qilin::utf8_path(file).c_str());
        if (problems)
            problems->push_back(qilin::utf8_path(file.filename()) + " can't be read: playing with defaults, and changes won't be saved");
        return s;
    }
    Settings s = default_settings();
    bool legacy_missing = false;
    if (qilin::settings_io::read_text(old, text, legacy_missing)) {  // v0.17.0's: its controls and scale carry over
        std::string error;
        if (!parse_settings(text, s, error, true)) {
            std::vector<std::string> errors;
            auto recovered = parse_settings_keeping_going(text, errors, true);
            s = report_recovery(old, std::move(recovered), errors, {}, true);
        }
    } else if (!legacy_missing) {
        // (Not a reason to stop every start, as it was: the defaults, and the old file left as it is.)
        qilin::rt::log("settings: cannot read the old settings %s: left as it is, and the defaults used", qilin::utf8_path(old).c_str());
        if (problems) problems->push_back("settings.ini (an earlier version's settings) can't be read: playing with the defaults");
        text.clear();
    }
    s.first_start = legacy_missing;
    // A folder that can't be written (read-only, full) needn't stop the game: the defaults, said so.
    if (!save_settings(folder, s)) {
        qilin::rt::log("settings: %s can't be written (a read-only or full folder?): playing with %s, and changes made in the menu "
                       "won't be kept", qilin::utf8_path(file).c_str(), text.empty() ? "the defaults" : "the old file's settings");
        if (problems) problems->push_back(std::string(game().exe) + ".ini can't be written: changes made in the menu won't be kept");
        return s;
    }
    if (!text.empty()) {
        std::error_code ec;
        std::filesystem::rename(old, folder / "settings.ini.old", ec);
        if (ec)
            qilin::rt::log("settings: carried %s over into %s (the old file stays where it is: %s)", qilin::utf8_path(old).c_str(),
                           qilin::utf8_path(file).c_str(), ec.message().c_str());
        else
            qilin::rt::log("settings: moved %s into %s (the old file is settings.ini.old)", qilin::utf8_path(old).c_str(), qilin::utf8_path(file).c_str());
    } else {
        qilin::rt::log("settings: wrote the defaults to %s", qilin::utf8_path(file).c_str());
    }
    return s;
}

}  // namespace rp
