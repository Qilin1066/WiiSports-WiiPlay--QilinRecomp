// The console's settings (SYSCONF, revolution/sc) as this port's Wii holds
// them: a USA console set up for a modern television, the rest from the
// settings file (sc.cpp). The Wii Remote's library (wpad.cpp) reads the
// sensor bar, IR sensitivity, speaker volume and rumble from here.
#pragma once

#include <cstdint>

namespace rp {

struct ConsoleSettings {
    bool widescreen = true;       // SCGetAspectRatio: 16:9 (the games widen their pictures) or 4:3
    uint8_t language = 1;         // SC_LANG_*: 1 English (the USA discs also carry 3 French, 4 Spanish)
    uint8_t sound = 1;            // SC_SOUND_MODE_*: 0 mono, 1 stereo, 2 surround
    bool sensor_bar_top = false;  // SCGetWpadSensorBarPosition: 0 below the screen, 1 above
    uint8_t ir_sensitivity = 3;   // SCGetBtDpdSensibility: 1-5, the Wii Menu's default 3
    uint8_t speaker_volume = 88;  // SCGetWpadSpeakerVolume: 0-127, the Wii Menu's default 0x58
    bool rumble = true;           // SCGetWpadMotorMode
    bool eurgb60 = true;          // a European console: EuRGB60 (60 Hz), else PAL at 50 Hz (SCGetEuRgb60Mode)
};

// Before the game starts (and the menu may change them while it runs).
void set_console_settings(const ConsoleSettings& settings);
const ConsoleSettings& console_settings();

// The Wii Remote's settings a Wii keeps in its SYSCONF (the sensor bar's place, the IR sensitivity,
// rumble, the speaker's volume): from <data folder>/wii-remote.txt, which the player may edit (made
// at the first start, with what each line means), else from a console's or Dolphin's SYSCONF copied
// to <data folder>/nand/shared2/sys/SYSCONF, else the Wii Menu's defaults. Read once, by set_console.
// What the game changes (the HOME Button Menu's volume and rumble) is written back to the file as it
// is set, as a console keeps it in its SYSCONF.
void load_wii_remote_settings();
// The Wii Remote settings as they are now (console_settings()) written to wii-remote.txt, said in the
// log if they can't be (WPADSaveConfig's, for the HOME Button Menu's volume and rumble).
void save_wii_remote_settings();

// SYSCONF's MPLS.MOVIE (Wii Sports Resort): whether the MotionPlus
// introduction movie has been shown on this console. The movie's program sets
// it; here OSExecl does (os.cpp), and it is kept in the data folder.
bool mpls_movie_seen();
void set_mpls_movie_seen();

// As the console reports them: a console of the disc's region (game.hpp's
// area_of: SC_PRODUCT_AREA_JPN 0, USA 1, EUR 2, KOR 7), 60 Hz with progressive
// scan on and a component cable connected, so the games pick their 480p mode
// without asking. A European console is set to 60 Hz (EuRGB60: its TV format
// VI_EURGB60, vi.cpp), as a modern television takes it, so a PAL disc runs at
// the same rate as the others; with [console] eurgb60 off it is the Wii's
// "50Hz" (VI_PAL, 50 retraces a second, no progressive scan: the PAL Wii has
// no 576p), as a European disc's game was made for first.
inline constexpr uint32_t kProductAreaUsa = 1;
inline constexpr uint32_t kProgressive = 1;
uint32_t product_area();  // SCGetProductArea's, for the game's region
uint32_t eu_rgb60();      // SCGetEuRgb60Mode's: 1 on a European console set to EuRGB60, else 0
bool pal50();             // a European console set to 50 Hz
uint32_t retrace_hz();    // the retraces a second the console's TV format gives: 50 (pal50), else 60

}  // namespace rp
