#pragma once

#include <cstddef>
#include <random>

// Deterministic host-only fixture. Never include this directory in firmware.
inline void esp_fill_random(void *buffer, std::size_t length)
{
    static std::mt19937 generator(4880);
    auto *out = static_cast<unsigned char *>(buffer);
    for (std::size_t i = 0; i < length; ++i) {
        out[i] = static_cast<unsigned char>(generator());
    }
}
