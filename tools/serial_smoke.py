"""Reset a P4 over USB Serial/JTAG and check boot without changing settings."""
import argparse
import re
import time

import serial


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="P4 USB serial port, e.g. COM3")
    parser.add_argument("--wifi", action="store_true", help="Require a station IP address")
    args = parser.parse_args()
    checks = {
        "display.status": b"[display] saved orientation=",
        "app.list": b"[app]   id=",
        "web.status": b"[web] running=",
        "radio.status": b"[radio] player_state=",
        "recorder.status": b"[recorder] recording=",
        "rs485.status": b"[rs485] screen=",
        "lora.status": b"[lora] view=",
    }
    log = bytearray()
    with serial.Serial(args.port, 115200, timeout=0.2, write_timeout=2) as usb:
        usb.dtr = False
        usb.rts = True
        time.sleep(0.12)
        usb.reset_input_buffer()
        usb.rts = False
        start = time.monotonic()
        sent = False
        while time.monotonic() - start < 25:
            log.extend(usb.read(4096))
            if not sent and b"ELMA-IoT USB console ready" in log:
                usb.write(("\n" + "\n".join(checks) + "\n").encode())
                sent = True
    # Only print the summary. Serial logs can contain private device information.
    frames = re.search(rb"MIE startup: (\d+)/66 frames in (\d+) ms", log)
    apps = log.count(b"[app]   id=")
    if frames:
        print(f"MIE startup: {int(frames[1])}/66 frames, {int(frames[2])} ms")
    print(f"Applications: {apps}")
    failed = [command for command, reply in checks.items() if reply not in log]
    if not frames or int(frames[1]) != 66 or not 2100 <= int(frames[2]) < 2500:
        failed.append("animation")
    if not apps or log.count(b"setup done, first screen=home") != 1 or b"ELMA_IoT_JC4880P443C_I_W" not in log:
        failed.append("launcher")
    if args.wifi and b"sta ip:" not in log.lower():
        failed.append("Wi-Fi")
    for error in (b"Guru Meditation", b"abort() was called", b"Incomplete startup",
                  b"App not found in installed app list", b"clear bus failed"):
        if error in log:
            failed.append(error.decode())
    if failed:
        raise SystemExit("Failed checks: " + ", ".join(failed))
    print("Boot and status checks passed.")


if __name__ == "__main__":
    main()
