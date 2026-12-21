// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
#include <string.h>

// The ESP32-P4 stores little-endian PCM. memcpy permits unaligned frames.
static inline int32_t audio_load_pcm(const uint8_t *src, unsigned bits)
{
    if (bits == 16) {
        int16_t sample;
        memcpy(&sample, src, sizeof(sample));
        return sample;
    }
    if (bits == 24) {
        return src[0] + ((int32_t)src[1] << 8) + (int32_t)(int8_t)src[2] * 65536;
    }
    int32_t sample;
    memcpy(&sample, src, sizeof(sample));
    return sample;
}

static inline void audio_store_pcm(uint8_t *dst, unsigned bits, int32_t sample)
{
    memcpy(dst, &sample, bits / 8);
}

// Q15 amplitude gains. The largest alert profile peaks at 0.38, leaving
// room for a full-scale track and alert together (0.86 + 0.35 * 0.38).
static inline int32_t audio_slider_gain(int slider, int32_t peak)
{
    if (slider <= 0) return 0;
    if (slider >= 100) return peak;
    return (peak * slider * slider + 5000) / 10000;
}

static inline int32_t audio_media_gain(int slider)
{
    return audio_slider_gain(slider, 28180); // 0.86
}

static inline int32_t audio_system_gain(int slider)
{
    return audio_slider_gain(slider, 11469); // 0.35
}

static inline int32_t audio_scale_pcm(int32_t sample, int32_t gain)
{
    const int64_t product = (int64_t)sample * gain;
    return (int32_t)((product + (product < 0 ? -16384 : 16384)) / 32768);
}

// Signed little-endian PCM. Scale each source separately so the media
// contribution is bit-identical with and without a notification.
static inline int32_t audio_mix_sample(int32_t media, int32_t tone16, unsigned bits,
                                       int32_t media_gain, int32_t system_gain)
{
    const int32_t song = audio_scale_pcm(media, media_gain);
    if (!tone16 || !system_gain) return song;
    const int32_t tone = audio_scale_pcm(tone16 * (1 << (bits - 16)), system_gain);
    const int64_t sum = (int64_t)song + tone;
    const int64_t limit = INT64_C(1) << (bits - 1);
    return (int32_t)(sum < -limit ? -limit : sum >= limit ? limit - 1 : sum);
}
