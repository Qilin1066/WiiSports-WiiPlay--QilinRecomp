// The console settings (revolution/sc) this port's Wii reports (sc.hpp): what
// a USA console's SYSCONF holds, with the aspect ratio, language, sound and
// the Wii Remote's settings from the settings file. Nothing is read from a
// SYSCONF file; SCInit's load of it finishes at once.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "boot.hpp"
#include "game.hpp"
#include "os.hpp"
#include "sc.hpp"
#include "sdk.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/file_worker.hpp"
#include "qilin/rt/system.hpp"

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

ConsoleSettings g_settings;
bool g_remote_loaded = false;

}  // namespace

uint32_t product_area() {
    switch (area_of(game().id)) {
    case Area::japan: return 0;
    case Area::europe: return 2;
    case Area::korea: return 7;
    case Area::usa: break;
    }
    return kProductAreaUsa;
}
uint32_t eu_rgb60() { return area_of(game().id) == Area::europe && g_settings.eurgb60 ? 1 : 0; }
bool pal50() { return area_of(game().id) == Area::europe && !g_settings.eurgb60; }
uint32_t retrace_hz() { return pal50() ? 50 : 60; }

namespace {

// The language asked for if the disc has it (its description's, else its region's: game.hpp),
// else the disc's first (English on all three USA discs): a game given one it has no text for
// shows none.
uint32_t language() {
    const auto have = game().languages;
    for (uint8_t l : have)
        if (l == g_settings.language) return l;
    return have.empty() ? 1 : have[0];
}

void SCInit(Cpu&) {}
void SCCheckStatus(Cpu& c) { c.r[3] = 0; }  // SC_STATUS_READY
void SCGetAspectRatio(Cpu& c) { c.r[3] = g_settings.widescreen ? 1 : 0; }  // SC_ASPECT_RATIO_16x9 or 4x3
void SCGetEuRgb60Mode(Cpu& c) { c.r[3] = eu_rgb60(); }
void SCGetLanguage(Cpu& c) { c.r[3] = language(); }
void SCGetProgressiveMode(Cpu& c) { c.r[3] = pal50() ? 0 : kProgressive; }  // (no 576p: a 50 Hz Wii is interlaced)
void SCGetSoundMode(Cpu& c) { c.r[3] = g_settings.sound; }
void SCGetProductArea(Cpu& c) { c.r[3] = product_area(); }
void SCGetDisplayOffsetH(Cpu& c) { c.r[3] = 0; }  // the picture's sideways shift: none
// () -> u32: the seconds the console's clock is set off its counter, here none. It takes no
// argument and returns the bias itself: it was taken as (u32* bias) -> TRUE, so it wrote a zero
// wherever r3 happened to point and returned a bias of 1 second.
void SCGetCounterBias(Cpu& c) { c.r[3] = 0; }
void SCGetBtDpdSensibility(Cpu& c) { c.r[3] = g_settings.ir_sensitivity; }
void SCGetWpadSensorBarPosition(Cpu& c) { c.r[3] = g_settings.sensor_bar_top ? 1 : 0; }
void SCGetWpadSpeakerVolume(Cpu& c) { c.r[3] = g_settings.speaker_volume; }
void keep_wii_remote_settings();
// (volume) -> TRUE: the HOME Button Menu's, kept in wii-remote.txt (it was forgotten when the game
// closed, where a console keeps it). The SDK's SCSet* answer whether the item was set: r3 was left
// holding the argument, so a volume of 0, or rumble turned off, read as a failure.
void SCSetWpadSpeakerVolume(Cpu& c) {
    const uint8_t volume = static_cast<uint8_t>(c.r[3] > 127 ? 127 : c.r[3]);
    const bool changed = volume != g_settings.speaker_volume;
    g_settings.speaker_volume = volume;
    if (changed) keep_wii_remote_settings();
    c.r[3] = 1;
}
void SCGetWpadMotorMode(Cpu& c) { c.r[3] = g_settings.rumble ? 1 : 0; }
void SCSetWpadMotorMode(Cpu& c) {  // (mode) -> TRUE
    const bool rumble = c.r[3] != 0;
    const bool changed = rumble != g_settings.rumble;
    g_settings.rumble = rumble;
    if (changed) keep_wii_remote_settings();
    c.r[3] = 1;
}
// MPLS.MOVIE (Wii Sports Resort): whether the MotionPlus introduction movie has been shown. Not yet,
// the game hands over to the movie (OSExecl, exec.cpp), a program of its own that isn't part of this
// port: all it would do is mark the setting and start the game again. That start again closed and
// reopened the game at its first start (on iPad and Android it closed the app, to be opened again by
// hand), for nothing to see. So it reads as seen from the first asking, marked as the movie marks it.
void SCGetMplsMoviePlay(Cpu& c) {
    if (!mpls_movie_seen()) {
        rt::log("MotionPlus movie: not part of this port; the game starts as after it");
        set_mpls_movie_seen();
    }
    c.r[3] = 1;
}
// The WiiConnect24 terms (EULA): not agreed to, as on a console that has never
// been online. The simple address (the console's region for online services):
// none set, so the call says it found nothing (FALSE).
void SCGetEULA(Cpu& c) { c.r[3] = 0; }
void SCGetSimpleAddressRegionIdHi(Cpu& c) { c.r[3] = 0; }  // (u8* id) -> BOOL

// (SCIdleMode*: WiiConnect24 on in standby, the slot's light) -> TRUE: both off, as on a console never set up for them.
void SCGetIdleMode(Cpu& c) {
    if (!guest_range_ok(c.r[3], 2)) {  // (written through into the host's memory)
        c.r[3] = 0;
        return;
    }
    rt::poke8(cached_view(c.r[3]), 0);
    rt::poke8(cached_view(c.r[3]) + 1, 0);
    c.r[3] = 1;
}
void SCGetScreenSaverMode(Cpu& c) { c.r[3] = 1; }  // the console's dimming: on, as it comes

const Hle kReplacements[] = {
    {"SCInit", SCInit},
    {"SCGetIdleMode", SCGetIdleMode},
    {"SCGetScreenSaverMode", SCGetScreenSaverMode},
    {"SCCheckStatus", SCCheckStatus},
    {"SCGetAspectRatio", SCGetAspectRatio},
    {"SCGetEuRgb60Mode", SCGetEuRgb60Mode},
    {"SCGetLanguage", SCGetLanguage},
    {"SCGetProgressiveMode", SCGetProgressiveMode},
    {"SCGetSoundMode", SCGetSoundMode},
    {"SCGetProductArea", SCGetProductArea},
    {"SCGetDisplayOffsetH", SCGetDisplayOffsetH},
    {"SCGetCounterBias", SCGetCounterBias},
    {"SCGetBtDpdSensibility", SCGetBtDpdSensibility},
    {"SCGetWpadSensorBarPosition", SCGetWpadSensorBarPosition},
    {"SCGetWpadSpeakerVolume", SCGetWpadSpeakerVolume},
    {"SCSetWpadSpeakerVolume", SCSetWpadSpeakerVolume},
    {"SCGetWpadMotorMode", SCGetWpadMotorMode},
    {"SCSetWpadMotorMode", SCSetWpadMotorMode},
    {"SCGetMplsMoviePlay", SCGetMplsMoviePlay},
    {"SCGetEULA", SCGetEULA},
    {"SCGetSimpleAddressRegionIdHi", SCGetSimpleAddressRegionIdHi},
};

}  // namespace

void set_console_settings(const ConsoleSettings& settings) { g_settings = settings; }
const ConsoleSettings& console_settings() { return g_settings; }

// The settings file's [console] (main.cpp): language, widescreen, sound, EuRGB60.
void set_console(unsigned language, bool widescreen, unsigned sound, bool eurgb60) {
    g_settings.eurgb60 = eurgb60;
    g_settings.language = static_cast<uint8_t>(language);
    g_settings.widescreen = widescreen;
    g_settings.sound = static_cast<uint8_t>(sound);
    load_wii_remote_settings();
    // The file takes 0-9, but a disc has only some: said, as the game is otherwise in another language
    // than the one asked for without a word why.
    if (const uint32_t used = rp::language(); used != g_settings.language) {
        static constexpr const char* kNames[] = {"Japanese", "English", "German", "French", "Spanish", "Italian", "Dutch",
                                                 "Simplified Chinese", "Traditional Chinese", "Korean"};
        const auto name = [](uint32_t l) { return l < std::size(kNames) ? kNames[l] : "?"; };
        rt::log("console: language %u (%s) isn't on this disc: the game is in %s", language, name(language), name(used));
    }
}

std::span<const rt::Provided> sc_replacements() {
    static const auto list = resolve(kReplacements);
    return list;
}

namespace {
std::filesystem::path mpls_movie_mark() { return qilin::host::user_folder() / "mpls_movie_seen"; }

std::filesystem::path wii_remote_file() { return qilin::host::user_folder() / "wii-remote.txt"; }

// SYSCONF (a 16 KiB file, shared2/sys/SYSCONF on a Wii's flash): "SCv0", the item count (big-endian
// u16), each item's offset, and the items: a byte (type << 5 | the name's length - 1), the name, then
// the value (3: a byte, 4: a u16, 5: a u32, 6: a u64, 7: a bool; 1 and 2: arrays with their length).
// The value of a number item, if `d` holds one called `name`.
bool sysconf_number(const std::vector<uint8_t>& d, std::string_view name, uint32_t& value) {
    if (d.size() < 8 || std::memcmp(d.data(), "SCv0", 4) != 0) return false;
    const unsigned count = unsigned(d[4]) << 8 | d[5];
    for (unsigned i = 0; i < count && 6 + 2 * size_t{i} + 1 < d.size(); ++i) {
        const size_t at = size_t{d[6 + 2 * i]} << 8 | d[7 + 2 * i];
        if (at >= d.size()) continue;
        const unsigned type = d[at] >> 5, length = (d[at] & 0x1Fu) + 1;
        const size_t data = at + 1 + length;
        if (length != name.size() || data > d.size() || std::memcmp(d.data() + at + 1, name.data(), length) != 0) continue;
        const size_t size = type == 3 || type == 7 ? 1 : type == 4 ? 2 : type == 5 ? 4 : 0;
        if (!size || data + size > d.size()) return false;
        value = 0;
        for (size_t k = 0; k < size; ++k) value = value << 8 | d[data + k];
        return true;
    }
    return false;
}

std::string trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return std::string(s);
}

std::string wii_remote_text() {
    const ConsoleSettings& s = g_settings;
    return
        "# The Wii Remote settings a Wii keeps in its system settings (the Wii Menu's \"Sensor Bar\" and\n"
        "# \"Wii Remote Settings\" pages). Edit them here while the game is closed; the HOME Button Menu's\n"
        "# volume and rumble are written back here.\n"
        "#   sensor_bar: below or above (where the sensor bar sits: the pointer is aimed accordingly)\n"
        "#   ir_sensitivity: 1 to 5 (the Wii Menu's default is 3)\n"
        "#   rumble: on or off\n"
        "#   speaker_volume: 0 to 127 (the Wii Menu's default is 88)\n"
        "sensor_bar = " + std::string(s.sensor_bar_top ? "above" : "below") + "\n"
        "ir_sensitivity = " + std::to_string(s.ir_sensitivity) + "\n"
        "rumble = " + std::string(s.rumble ? "on" : "off") + "\n"
        "speaker_volume = " + std::to_string(s.speaker_volume) + "\n";
}

bool write_wii_remote_file() { return qilin::rt::write_file_atomically(wii_remote_file(), wii_remote_text()); }
}  // namespace

void load_wii_remote_settings() {
    if (std::exchange(g_remote_loaded, true)) return;
    // A console's own settings, if one was brought (or Dolphin's: its Wii/shared2/sys/SYSCONF).
    std::string bytes;
    const std::filesystem::path sysconf = qilin::host::user_folder() / "nand" / "shared2" / "sys" / "SYSCONF";
    if (qilin::rt::read_file(sysconf, bytes)) {
        const std::vector<uint8_t> d(bytes.begin(), bytes.end());
        uint32_t v = 0;
        unsigned taken = 0;
        // A console's own has its language. One without it was written by a game of an earlier version of
        // this port, from settings that were never loaded: its empty values muted the Wii Remote.
        const bool consoles = sysconf_number(d, "IPL.LNG", v);
        if (consoles && sysconf_number(d, "BT.BAR", v)) g_settings.sensor_bar_top = v != 0, ++taken;
        if (consoles && sysconf_number(d, "BT.SENS", v) && v >= 1 && v <= 5) g_settings.ir_sensitivity = static_cast<uint8_t>(v), ++taken;
        if (consoles && sysconf_number(d, "BT.MOT", v)) g_settings.rumble = v != 0, ++taken;
        if (consoles && sysconf_number(d, "BT.SPKV", v) && v <= 127) g_settings.speaker_volume = static_cast<uint8_t>(v), ++taken;
        rt::log("console: %u Wii Remote settings taken from %s", taken, qilin::utf8_path(sysconf).c_str());
    }
    // The player's own, over those.
    const std::filesystem::path file = wii_remote_file();
    if (!qilin::rt::read_file(file, bytes)) {
        if (!write_wii_remote_file()) rt::log("console: %s can't be written", qilin::utf8_path(file).c_str());
        return;
    }
    size_t line_start = 0;
    unsigned line_number = 0;
    while (line_start < bytes.size()) {
        size_t line_end = bytes.find('\n', line_start);
        if (line_end == std::string::npos) line_end = bytes.size();
        const std::string line = trimmed(std::string_view(bytes).substr(line_start, line_end - line_start));
        line_start = line_end + 1;
        ++line_number;
        if (line.empty() || line[0] == '#') continue;
        const size_t equals = line.find('=');
        const std::string key = equals == std::string::npos ? line : trimmed(std::string_view(line).substr(0, equals));
        const std::string value = equals == std::string::npos ? std::string() : trimmed(std::string_view(line).substr(equals + 1));
        char* end = nullptr;
        const long number = std::strtol(value.c_str(), &end, 10);
        const bool is_number = !value.empty() && end && *end == 0;
        bool ok = true;
        if (key == "sensor_bar") {
            ok = value == "above" || value == "below" || value == "top" || value == "bottom";
            if (ok) g_settings.sensor_bar_top = value == "above" || value == "top";
        } else if (key == "ir_sensitivity") {
            ok = is_number && number >= 1 && number <= 5;
            if (ok) g_settings.ir_sensitivity = static_cast<uint8_t>(number);
        } else if (key == "rumble") {
            ok = value == "on" || value == "off";
            if (ok) g_settings.rumble = value == "on";
        } else if (key == "speaker_volume") {
            ok = is_number && number >= 0 && number <= 127;
            if (ok) g_settings.speaker_volume = static_cast<uint8_t>(number);
        } else {
            ok = false;
        }
        if (!ok) rt::log("console: %s line %u (\"%s\") isn't understood: left as it was", qilin::utf8_path(file).c_str(), line_number, line.c_str());
    }
}

void save_wii_remote_settings() { keep_wii_remote_settings(); }

namespace {
// Written by the file worker (file_worker.hpp), as they are now: the game's thread asks (the HOME Button
// Menu's volume and rumble), and the write's sync held the game up.
void keep_wii_remote_settings() {
    qilin::rt::file_worker().post([file = wii_remote_file(), text = wii_remote_text()] {
        if (!qilin::rt::write_file_atomically(file, text))
            rt::log("console: the Wii Remote settings can't be written to %s: the change lasts until the game closes",
                    qilin::utf8_path(file).c_str());
    });
}
}  // namespace
// Also marked for the program the game's restart starts (its environment): with the mark not written
// (a read-only folder, a full disk), the restarted game asked for the movie again, and restarted
// again, for ever.
constexpr const char* kMovieSeenVariable = "RP_MPLS_MOVIE_SEEN";
bool mpls_movie_seen() {
    if (const char* v = std::getenv(kMovieSeenVariable); v && *v == '1') return true;
    std::error_code ec;
    return std::filesystem::exists(mpls_movie_mark(), ec);
}
void set_mpls_movie_seen() {
#if defined(_WIN32)
    _putenv_s(kMovieSeenVariable, "1");
#else
    setenv(kMovieSeenVariable, "1", 1);
#endif
    // Not kept: the movie plays again at every start. Said, with why.
    FILE* f = rt::open_file(mpls_movie_mark(), "wb");
    if (!f || std::fclose(f) != 0)
        rt::log("MotionPlus movie: can't mark it seen (%s): it plays again at the next start",
                qilin::utf8_path(mpls_movie_mark()).c_str());
}

}  // namespace rp
