"""Test the P4 camera from the launcher. No images are saved or transmitted."""

import argparse
import io
import re

import serial

from serial_apps import Console


def status(console):
    response = console.read(5, "camera.status")
    match = re.search(rb"\[camera\] live=yes captured=(\d+) presented=(\d+) changes=(\d+) rotation=(-?\d+)", response)
    if not match:
        raise RuntimeError("Camera preview is unavailable")
    return tuple(map(int, match.groups()))


def test(console):
    console.read(0.3)
    apps = console.apps()
    if "Camera" not in apps:
        raise RuntimeError("Camera is not installed")
    if any(active for running, active in apps.values()):
        raise RuntimeError("Return to the launcher first")
    print(console.status())
    for cycle in range(3):
        console.event("start", "Camera", 2.5)
        try:
            for turn in range(4 if cycle == 0 else 1):
                captured, presented, changed, angle = status(console)
                if cycle == 0:
                    start = console.log.tell()
                    result = console.read(5, "camera.check")
                    if b"check=queued" not in result:
                        raise RuntimeError("JPEG check was not accepted")
                    # The in-memory JPEG is checked on the device. Only
                    # status text is returned over the serial connection.
                    console.read(1.2)
                    console.log.seek(start)
                    report = console.log.read()
                    expected = b"Verified JPEG 720x1280" if angle % 180 else b"Verified JPEG 1280x720"
                    if expected not in report or b"Capture check: ESP_OK" not in report:
                        raise RuntimeError("JPEG encoding failed or timed out")
                else:
                    console.read(1)
                end = status(console)
                if end[0] <= captured or end[1] <= presented or end[2] <= changed:
                    raise RuntimeError("Preview did not change. Aim the lens at a lit scene.")
                print(f"Pass {cycle + 1}  rotation={angle}  captured={end[0]}  presented={end[1]}")
                if cycle == 0:
                    console.read(5, "camera.rotate")
                    console.read(0.6)
                    if status(console)[3] != (angle + 90) % 360:
                        raise RuntimeError("Preview rotation failed")
        finally:
            console.event("close", "Camera", 1.0)
        print(console.status())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="ESP32-P4 USB serial port")
    parser.add_argument("--log", help="Optional new private log file outside the repository")
    args = parser.parse_args()
    usb = serial.Serial(baudrate=115200, timeout=0.05, write_timeout=2)
    usb.port = args.port
    usb.dtr = usb.rts = False
    with (open(args.log, "x+b") if args.log else io.BytesIO()) as log, usb:
        test(Console(usb, log))
