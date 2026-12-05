// The console's settings (SYSCONF, revolution/sc) as this port's Wii holds
// them: a USA console set up for a modern television, the rest from the
// settings file (sc.cpp). The Wii Remote's library (wpad.cpp) reads the
// sensor bar, IR sensitivity, speaker volume and rumble from here.
#pragma once

#include <cstdint>

namespace wiiplay {

struct ConsoleSettings {
    bool widescreen = true;       // SCGetAspectRatio: 16:9 (the games widen their pictures) or 4:3
    uint8_t language = 1;         // SC_LANG_*: 1 English (the USA discs also carry 3 French, 4 Spanish)
    uint8_t sound = 1;            // SC_SOUND_MODE_*: 0 mono, 1 stereo, 2 surround
    bool sensor_bar_top = false;  // SCGetWpadSensorBarPosition: 0 below the screen, 1 above
    uint8_t ir_sensitivity = 3;   // SCGetBtDpdSensibility: 1-5, the Wii Menu's default 3
    uint8_t speaker_volume = 88;  // SCGetWpadSpeakerVolume: 0-127, the Wii Menu's default 0x58
    bool rumble = true;           // SCGetWpadMotorMode
};

// Before the game starts (and the menu may change them while it runs).
void set_console_settings(const ConsoleSettings& settings);
const ConsoleSettings& console_settings();

// SYSCONF's MPLS.MOVIE (Wii Sports Resort): whether the MotionPlus
// introduction movie has been shown on this console. The movie's program sets
// it; here OSExecl does (os.cpp), and it is kept in the data folder.
bool mpls_movie_seen();
void set_mpls_movie_seen();

// Fixed, as the console reports them: a USA console (SC_PRODUCT_AREA_USA),
// 60 Hz with progressive scan on and a component cable connected, so the
// games pick their 480p mode without asking.
inline constexpr uint32_t kProductAreaUsa = 1;
inline constexpr uint32_t kProgressive = 1;
inline constexpr uint32_t kEuRgb60 = 0;  // a PAL console's setting: none on an NTSC one

}  // namespace wiiplay
