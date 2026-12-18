#pragma once

#include "gwenesis_bus.h"

// Both chips share a frame clock. Map the absolute cycle count so register
// writes and the final flush cover the whole frame without rounding each
// interval separately. A CPU instruction can finish past the frame boundary.
static inline int gwenesis_audio_sample_index(int cycles)
{
    if (cycles <= 0) {
        return 0;
    }
    if (gwenesis_runtime_mode_pal) {
        const int total = LINES_PER_FRAME_PAL * VDP_CYCLES_PER_LINE;
        return cycles >= total ? GWENESIS_AUDIO_BUFFER_LENGTH_PAL
                               : cycles * GWENESIS_AUDIO_BUFFER_LENGTH_PAL / total;
    }
    const int total = LINES_PER_FRAME_NTSC * VDP_CYCLES_PER_LINE;
    return cycles >= total ? GWENESIS_AUDIO_BUFFER_LENGTH_NTSC
                           : cycles * GWENESIS_AUDIO_BUFFER_LENGTH_NTSC / total;
}
