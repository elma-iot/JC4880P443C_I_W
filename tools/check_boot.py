"""Check every frame as it is stored in the firmware and optionally preview it."""
import argparse
import struct
import zlib
from pathlib import Path


def frames(blob):
    offset = 0
    for index in range(66):
        size, *palette = struct.unpack_from("<H32H", blob, offset)
        offset += 66
        stream = zlib.decompressobj(-15)
        indices = stream.decompress(blob[offset:offset + size], 336 * 304 + 1)
        if not stream.eof or stream.unused_data or len(indices) != 336 * 304 or max(indices) >= 32:
            raise ValueError(f"Bad DEFLATE record at frame {index}")
        if palette[indices[0]] != 0x10C4:
            raise ValueError(f"Incorrect RGB565 background at frame {index}")
        offset += size
        yield indices, palette
    if offset != len(blob):
        raise ValueError("Unexpected data after the last frame")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--preview", type=Path, help="Optional GIF path (requires Pillow)")
    args = parser.parse_args()
    data = (Path(__file__).resolve().parents[1] / "main" / "elma_boot.bin").read_bytes()
    images = []
    for pixels, colors in frames(data):
        if args.preview:
            from PIL import Image
            image = Image.frombytes("P", (336, 304), pixels)
            image.putpalette(bytes(channel for c in colors for channel in (
                (c >> 11) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31)))
            images.append(image)
    if images:
        # GIF delays are centiseconds. Pause on the finished logo between loops.
        times = [round(i * 217.5 / 65) * 10 for i in range(66)]
        delays = [b - a for a, b in zip(times, times[1:])] + [1600]
        images[0].save(args.preview, save_all=True, append_images=images[1:],
                       duration=delays, optimize=False, loop=0, disposal=2)
    print(f"66 valid frames, {len(data):,} bytes")


if __name__ == "__main__":
    main()
