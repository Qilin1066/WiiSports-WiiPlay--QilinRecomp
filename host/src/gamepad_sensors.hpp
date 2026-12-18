#pragma once

#include <SDL3/SDL_gamepad.h>

namespace qilin::host {

struct GamepadSensors {
    SDL_SensorType accel = SDL_SENSOR_ACCEL;
    SDL_SensorType gyro = SDL_SENSOR_GYRO;
};

inline GamepadSensors gamepad_sensors(SDL_Gamepad* pad, bool native_wii) {
    const auto has_pair = [pad](GamepadSensors sensors) {
        return SDL_GamepadHasSensor(pad, sensors.accel) && SDL_GamepadHasSensor(pad, sensors.gyro);
    };
    // A Wii Remote reserves the left accelerometer for its Nunchuk.
    if (native_wii || has_pair({})) return {};
    constexpr GamepadSensors sides[] = {{SDL_SENSOR_ACCEL_R, SDL_SENSOR_GYRO_R},
                                        {SDL_SENSOR_ACCEL_L, SDL_SENSOR_GYRO_L}};
    for (GamepadSensors side : sides) {
        if (has_pair(side)) return side;
    }
    return {};
}

}  // namespace qilin::host
