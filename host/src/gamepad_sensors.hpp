#pragma once

#include <SDL3/SDL_gamepad.h>

namespace qilin::host {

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
