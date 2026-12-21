#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio_mix.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// The loudest system sound has a peak amplitude of 0.38 times full scale.
enum { tone_peak = 12452 };

static void volume(void)
{
    CHECK(audio_media_gain(0) == 0 && audio_system_gain(0) == 0);
    CHECK(audio_media_gain(-1) == 0 && audio_system_gain(-1) == 0);
    CHECK(audio_media_gain(101) == audio_media_gain(100));
    CHECK(audio_system_gain(101) == audio_system_gain(100));
    for (int v = 1; v <= 100; ++v) {
        double square = (v / 100.0) * (v / 100.0);
        CHECK(audio_media_gain(v) > audio_media_gain(v - 1));
        CHECK(audio_system_gain(v) > audio_system_gain(v - 1));
        CHECK(fabs(audio_media_gain(v) - 0.86 * 32768 * square) <= 1);
        CHECK(fabs(audio_system_gain(v) - 0.35 * 32768 * square) <= 1);
    }
}

static void rounding(void)
{
    const int32_t gains[] = {0, 1, 8192, 16384, audio_media_gain(59), audio_media_gain(100)};
    const int32_t samples[] = {INT32_MIN, -8388608, -32768, -3, -2, -1, 0, 1, 2, 3, 32767, 8388607, INT32_MAX};
    for (size_t g = 0; g < COUNT(gains); ++g) {
        for (size_t i = 0; i < COUNT(samples); ++i) {
            int64_t expected = llround((double)samples[i] * gains[g] / 32768);
            CHECK(audio_scale_pcm(samples[i], gains[g]) == expected);
        }
    }
}

static void packed(unsigned bits)
{
    const int32_t hi = (int32_t)((INT64_C(1) << (bits - 1)) - 1);
    const int32_t values[] = {-hi - 1, -hi, -1, 0, 1, hi};
    for (size_t i = 0; i < COUNT(values); ++i) {
        uint8_t bytes[6];
        memset(bytes, 0x55, sizeof(bytes));
        audio_store_pcm(bytes + 1, bits, values[i]);
        CHECK(bytes[0] == 0x55 && bytes[1 + bits / 8] == 0x55);
        CHECK(audio_load_pcm(bytes + 1, bits) == values[i]);
    }
}

static void independence(unsigned bits)
{
    const int32_t unit = 1 << (bits - 16);
    const int32_t tone[] = {0, 1, -4232, tone_peak, -tone_peak, 0};
    const int volume_steps[] = {0, 1, 10, 50, 59, 80, 100};
    for (size_t m = 0; m < COUNT(volume_steps); ++m) {
        int32_t mg = audio_media_gain(volume_steps[m]);
        int32_t music = -21973 * unit;
        int32_t before = audio_scale_pcm(music, mg);
        for (size_t s = 0; s < COUNT(volume_steps); ++s) {
            int32_t sg = audio_system_gain(volume_steps[s]);
            for (size_t i = 0; i < COUNT(tone); ++i) {
                int32_t idle = audio_mix_sample(0, tone[i], bits, 0, sg);
                int32_t mixed = audio_mix_sample(music, tone[i], bits, mg, sg);
                // Subtract the standalone click. The underlying music must be
                // bit-identical before, during and after it, even at 59/100.
                CHECK((int64_t)mixed - idle == before);
                CHECK(audio_mix_sample(0, tone[i], bits, mg, sg) == idle);
                CHECK(audio_mix_sample(music, tone[i], bits, 0, sg) == idle);
                CHECK(audio_mix_sample(music, tone[i], bits, mg, 0) == before);
                CHECK(audio_mix_sample(music, tone[i], bits, 0, 0) == 0);
                CHECK(idle == llround((double)tone[i] * unit * sg / 32768));
            }
        }
    }
}

static void headroom(unsigned bits)
{
    int64_t limit = INT64_C(1) << (bits - 1);
    int32_t mg = audio_media_gain(100);
    int32_t sg = audio_system_gain(100);
    for (int sign = -1; sign <= 1; sign += 2) {
        int32_t music = (int32_t)(sign < 0 ? -limit : limit - 1);
        int32_t mixed = audio_mix_sample(music, sign * tone_peak, bits, mg, sg);
        int64_t peak = (int64_t)sign * mixed;
        CHECK(peak > limit * 99 / 100);
        CHECK(peak < limit - 1);
        // A future overdriven tone must saturate without wrapping around.
        CHECK(audio_mix_sample(music, sign * 32767, bits, mg, sg) == music);
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    if (!strcmp(argv[1], "volume")) volume();
    else if (!strcmp(argv[1], "rounding")) rounding();
    else {
        for (unsigned bits = 16; bits <= 32; bits += 8) {
            if (!strcmp(argv[1], "independence")) independence(bits);
            else if (!strcmp(argv[1], "headroom")) headroom(bits);
            else if (!strcmp(argv[1], "packed")) packed(bits);
            else CHECK(0);
        }
    }
    return 0;
}
