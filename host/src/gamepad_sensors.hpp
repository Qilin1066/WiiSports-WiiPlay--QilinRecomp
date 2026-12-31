#pragma once

#include <SDL3/SDL_gamepad.h>

#include <cstdint>

namespace qilin::host {

// Nintendo's Switch 2 controllers: Joy-Con 2 right and left, the pair in its grip, the Pro Controller 2 and the
// GameCube one. SDL reads them by USB cable through libusb alone (its Switch 2 driver), and then with their motion.
// The system may still list one it can't read so: by Bluetooth, on Windows, on a Mac. It sends nothing useful there.
constexpr bool switch2_controller(uint16_t vendor, uint16_t product) {
    return vendor == 0x057e && (product == 0x2066 || product == 0x2067 || product == 0x2068 || product == 0x2069 || product == 0x2073);
}
constexpr bool unread_switch2_controller(uint16_t vendor, uint16_t product, bool gyro) { return switch2_controller(vendor, product) && !gyro; }

struct GamepadSensors {
    SDL_SensorType accel = SDL_SENSOR_ACCEL;
    SDL_SensorType gyro = SDL_SENSOR_GYRO;
    bool confirmed_pair = false;
};

inline GamepadSensors gamepad_sensors(SDL_Gamepad* pad, bool native_wii) {
    // A Wii Remote reserves the left accelerometer for its Nunchuk.
    if (native_wii) return {};
    constexpr GamepadSensors choices[] = {{SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO, true},
                                           {SDL_SENSOR_ACCEL_R, SDL_SENSOR_GYRO_R, true},
                                           {SDL_SENSOR_ACCEL_L, SDL_SENSOR_GYRO_L, true}};
    for (GamepadSensors sensors : choices) {
        if (SDL_GamepadHasSensor(pad, sensors.accel) && SDL_GamepadHasSensor(pad, sensors.gyro))
            return sensors;
    }
    return {};
}

}  // namespace qilin::host
