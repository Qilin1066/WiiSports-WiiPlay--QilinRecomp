// The console settings (revolution/sc) this port's Wii reports (sc.hpp): what
// a USA console's SYSCONF holds, with the aspect ratio, language, sound and
// the Wii Remote's settings from the settings file. Nothing is read from a
// SYSCONF file; SCInit's load of it finishes at once.
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <system_error>

#include "boot.hpp"
#include "game.hpp"
#include "sc.hpp"
#include "sdk.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/system.hpp"

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

ConsoleSettings g_settings;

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
void SCGetCounterBias(Cpu& c) {                   // (u32* bias) -> TRUE: the clock's offset, here none
    rt::poke32(c.r[3], 0);
    c.r[3] = 1;
}
void SCGetBtDpdSensibility(Cpu& c) { c.r[3] = g_settings.ir_sensitivity; }
void SCGetWpadSensorBarPosition(Cpu& c) { c.r[3] = g_settings.sensor_bar_top ? 1 : 0; }
void SCGetWpadSpeakerVolume(Cpu& c) { c.r[3] = g_settings.speaker_volume; }
void SCSetWpadSpeakerVolume(Cpu& c) {  // (volume): kept until the program ends (the HOME Button Menu sets it)
    g_settings.speaker_volume = static_cast<uint8_t>(c.r[3] > 127 ? 127 : c.r[3]);
}
void SCGetWpadMotorMode(Cpu& c) { c.r[3] = g_settings.rumble ? 1 : 0; }
void SCSetWpadMotorMode(Cpu& c) { g_settings.rumble = c.r[3] != 0; }
// MPLS.MOVIE (Wii Sports Resort): whether the MotionPlus introduction movie has
// been shown. Not yet, the game hands over to the movie (OSExecl, exec.cpp),
// which here marks it shown and starts the game again.
void SCGetMplsMoviePlay(Cpu& c) { c.r[3] = mpls_movie_seen() ? 1 : 0; }
// The WiiConnect24 terms (EULA): not agreed to, as on a console that has never
// been online. The simple address (the console's region for online services):
// none set, so the call says it found nothing (FALSE).
void SCGetEULA(Cpu& c) { c.r[3] = 0; }
void SCGetSimpleAddressRegionIdHi(Cpu& c) { c.r[3] = 0; }  // (u8* id) -> BOOL

// (SCIdleMode*: WiiConnect24 on in standby, the slot's light) -> TRUE: both off, as on a console never set up for them.
void SCGetIdleMode(Cpu& c) {
    if (c.r[3]) rt::poke8(c.r[3], 0), rt::poke8(c.r[3] + 1, 0);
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
    // The file takes 1-5 (German and Italian too), but a USA disc has only some: said, as the game is
    // otherwise in another language than the one asked for without a word why.
    if (const uint32_t used = rp::language(); used != g_settings.language) {
        static constexpr const char* kNames[] = {"Japanese", "English", "German", "French", "Spanish", "Italian", "Dutch"};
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
