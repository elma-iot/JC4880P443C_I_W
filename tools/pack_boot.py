"""Pack MIE startup PNG renders as independent, indexed RGB565 frames.

Use Python 3.10+ and Pillow. Input is 66 square 384px frames named frame000.png
through frame065.png, sampled at equal intervals from 0 to 2175 ms inclusive.
The firmware embeds the generated file, so normal builds need no MIE assets.
"""
import argparse
import struct
import zlib
from pathlib import Path

from PIL import Image

CROP = (24, 40, 360, 344)
COLORS = 32
BACKGROUND = (16, 24, 32)


def pack_frame(path):
    with Image.open(path) as source:
        if source.size != (384, 384):
            raise ValueError(f"Unexpected render dimensions in {path}")
        rgb = source.convert("RGB").crop(CROP)
    if rgb.getpixel((0, 0)) != BACKGROUND:
        raise ValueError(f"Unexpected background in {path}")
    indexed = rgb.quantize(COLORS, method=Image.Quantize.MEDIANCUT)
    palette = indexed.getpalette()
    bg = indexed.getpixel((0, 0))
    palette[bg * 3:bg * 3 + 3] = BACKGROUND
    packed = bytearray(COLORS * 2)
    for i in range(len(palette) // 3):
        r, g, b = palette[i * 3:i * 3 + 3]
        color = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        struct.pack_into("<H", packed, i * 2, color)
    pixels = indexed.tobytes()
    assert max(pixels) < COLORS
    compressed = zlib.compress(pixels, 9)[2:-4]  # raw DEFLATE for the P4 ROM
    assert zlib.decompress(compressed, -15) == pixels
    return struct.pack("<H", len(compressed)) + packed + compressed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("renders", type=Path)
    args = parser.parse_args()
    output = Path(__file__).resolve().parents[1] / "main" / "elma_boot.bin"
    data = b"".join(pack_frame(args.renders / f"frame{i:03d}.png") for i in range(66))
    output.write_bytes(data)
    print(f"{output}: {len(data):,} bytes")


if __name__ == "__main__":
    main()
