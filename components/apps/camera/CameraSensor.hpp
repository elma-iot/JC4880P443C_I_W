#pragma once

#include <cstdint>
#include "esp_err.h"

namespace jc_camera {

// One camera worker owns the sensor, including its entire start/stop sequence.
class Sensor {
public:
    static constexpr int width = 1288;
    static constexpr int height = 728;

    Sensor() = default;
    ~Sensor();
    Sensor(const Sensor &) = delete;
    Sensor &operator=(const Sensor &) = delete;

    esp_err_t start();
    // RGB565 remains valid until release() or destruction, whichever comes first.
    esp_err_t acquire(const uint16_t **pixels, uint32_t timeoutMs);
    void release(const uint16_t *pixels);
    // Call before release(), roughly once per five frames.
    void meter(const uint16_t *pixels);

private:
    struct State;
    State *state_ = nullptr;
};

} // namespace jc_camera
