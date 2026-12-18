#include "gwenesis_audio_timing.h"
#include "shared.h"

sms_t sms;
smsplus_t smsplus;
vdp_t vdp;
int gwenesis_runtime_mode_pal;

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

static int test_sms(int pal, int rate)
{
    const int fps = pal ? 50 : 60;
    sms.display = pal ? DISPLAY_PAL : DISPLAY_NTSC;
    sms.console = CONSOLE_SMS;
    vdp.lpf = pal ? 313 : 262;
    option.sndrate = rate;
    CHECK(sound_init());
    CHECK(snd.fps == fps);

    const int capacity = snd.buffer_size / sizeof(int16);
    for (int i = 0; i < STREAM_MAX; ++i) {
        int16 *guarded = realloc(snd.stream[i], snd.buffer_size + sizeof(int16));
        CHECK(guarded);
        snd.stream[i] = guarded;
        guarded[capacity] = INT16_MAX;
    }

    // Play tone 0 on the left only, then mute it halfway through each frame.
    psg_write(0x80);
    psg_write(0x10);
    psg_stereo_w(0x10);
    int total = 0;
    for (int frame = 0; frame < fps; ++frame) {
        psg_write(0x90);
        int muted_at = 0;
        for (int line = 0; line < vdp.lpf; ++line) {
            if (line == vdp.lpf / 2) {
                muted_at = snd.done_so_far;
                psg_write(0x9F);
            }
            sound_update(line);
            CHECK(snd.sample_count <= capacity);
            CHECK(abs(snd.done_so_far * vdp.lpf - (line + 1) * snd.sample_count) < vdp.lpf);
        }
        CHECK(snd.done_so_far == snd.sample_count);
        if (rate == 44100) CHECK(snd.sample_count == (pal ? 882 : 735));
        int audible = 0;
        for (int i = 0; i < snd.sample_count; ++i) {
            if (i < muted_at) audible |= snd.stream[0][i] != 0;
            else CHECK(snd.stream[0][i] == 0);
            CHECK(snd.stream[1][i] == 0);
        }
        CHECK(audible);
        CHECK(snd.stream[0][capacity] == INT16_MAX && snd.stream[1][capacity] == INT16_MAX);
        total += snd.sample_count;
    }
    CHECK(total == rate);
    sound_shutdown();
    CHECK(!snd.enabled);
    return 0;
}

static int test_genesis(int pal)
{
    gwenesis_runtime_mode_pal = pal;
    const int cycles = (pal ? 313 : 262) * VDP_CYCLES_PER_LINE;
    const int samples = pal ? 1056 : 888;
    CHECK(gwenesis_audio_sample_index(INT_MIN) == 0);
    CHECK(gwenesis_audio_sample_index(0) == 0);
    int previous = 0;
    for (int cycle = 1; cycle <= cycles; ++cycle) {
        const int index = gwenesis_audio_sample_index(cycle);
        CHECK(index == previous || index == previous + 1);
        CHECK(index <= samples);
        previous = index;
    }
    CHECK(gwenesis_audio_sample_index(cycles - 1) == samples - 1);
    CHECK(previous == samples);
    CHECK(gwenesis_audio_sample_index(cycles + 128) == samples);
    CHECK(gwenesis_audio_sample_index(INT_MAX) == samples);
    return 0;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    const int pal = strcmp(argv[2], "pal") == 0;
    if (strcmp(argv[1], "genesis") == 0) return test_genesis(pal);
    CHECK(test_sms(pal, 44100) == 0);
    return test_sms(pal, 22051); // fractional samples per frame in both regions
}
