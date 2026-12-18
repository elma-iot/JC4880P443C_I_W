#include <stdio.h>
#include <string.h>
#include "gwenesis_vdp.h"

static _Alignas(4) unsigned char memory[VRAM_MAX_SIZE];
static _Alignas(4) unsigned short pixels[240][320];
extern int screen_width, screen_height;
unsigned char *VRAM = memory, gwenesis_vdp_regs[REG_SIZE];
_Alignas(4) unsigned char SAT_CACHE[SAT_CACHE_MAX_SIZE];
unsigned short CRAM[CRAM_MAX_SIZE], CRAM565[256], VSRAM[VSRAM_MAX_SIZE], gwenesis_vdp_status;

static void put_word(int offset, unsigned short word)
{
    VRAM[offset] = word >> 8;
    VRAM[offset + 1] = word & 255;
}

int main(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "progressive") && strcmp(argv[1], "interlace2"))) return 2;
    const int interlace = !strcmp(argv[1], "interlace2");
    const int height = interlace ? 16 : 8;
    const int tile = interlace ? 0x402 : 2; // Bit 10 wraps only in interlace mode 2.
    const int colors[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 1};
    for (int i = 0; i < 256; i++) CRAM565[i] = i & 63;
    for (int y = 0; y < height; y++) {
        memset(VRAM + 4 * (2 * height + y), 0x11 * colors[y], 4);
        memset(VRAM + 4 * (3 * height + y), 0x11 * colors[y], 4);
        memset(VRAM + 4 * (4 * height + y), 0x11 * colors[height - 1 - y], 4);
    }

    gwenesis_vdp_regs[2] = 0x30; // Plane A at C000
    gwenesis_vdp_regs[3] = 0x28; // Window at A000, starting at x=32
    gwenesis_vdp_regs[4] = 7;    // Plane B at E000
    gwenesis_vdp_regs[5] = 0x78; // Sprite table at F000
    gwenesis_vdp_regs[17] = 0x82;
    put_word(0xc000, tile);
    put_word(0xe002, tile | 0x1000); // Vertical flip
    put_word(0xa008, tile | 0x2000); // Palette 1
    put_word(0xf000, interlace ? 256 : 128);
    VRAM[0xf002] = 1; // One column, two tiles high
    put_word(0xf004, (tile + 1) | 0x5000); // Vertical flip, palette 2
    put_word(0xf006, 128 + 16);
    memcpy(SAT_CACHE, VRAM + 0xf000, 8);

    screen_width = 320;
    screen_height = 224;
    gwenesis_vdp_set_buffer(&pixels[0][0]);
    for (int shadow = 0; shadow <= 1; shadow++) {
        gwenesis_vdp_regs[12] = (interlace ? 0x87 : 0x81) | (shadow << 3);
        gwenesis_vdp_render_config();
        for (int odd = 0; odd <= 1; odd++) {
            gwenesis_vdp_status = odd ? STATUS_ODDFRAME : 0;
            memset(pixels, 0xff, sizeof(pixels));
            for (int line = 0; line <= 16; line++) {
                gwenesis_vdp_render_line(line);
                const int row = interlace ? 2 * (line % 8) + odd : line % 8;
                const int normal = colors[row], flipped = colors[height - 1 - row];
                const int expected[] = {line < 8 ? normal : 0, line < 8 ? flipped : 0,
                    line < 16 ? 32 + (line < 8 ? normal : flipped) : 0, 0, line < 8 ? 16 + normal : 0};
                for (int x = 0; x < 40; x++) {
                    if (pixels[line][x] != expected[x / 8]) {
                        fprintf(stderr, "R12=%02x odd=%d (%d,%d): got %d, expected %d\n",
                                gwenesis_vdp_regs[12], odd, x, line, pixels[line][x], expected[x / 8]);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}
