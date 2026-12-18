"""Exercise launcher apps on an unlocked, already running P4 without resetting it."""
import argparse
import contextlib
import re
import time

import serial


APP = re.compile(rb'\[app\]\s+id=\d+ name="([^"\r\n]+)" running=(yes|no) active=(yes|no)')
SD = re.compile(rb'\[sd\] mounted=(yes|no) slots=(\d+) sd_width=(\d+) c6_width=(\d+) uptime_ms=(\d+)')
FAULT = re.compile(
    rb"Guru Meditation|panic'ed|abort\(\) was called|assert failed|stack overflow|"
    rb"watchdog got triggered|Rebooting\.\.\.|ESP-ROM:|ELMA-IoT USB console ready|"
    rb"\[app\] event id=\d+ result=failed", re.I,
)


class Console:
    def __init__(self, usb, log):
        self.usb = usb
        self.log = log
        self.uptime = -1

    def read(self, seconds, command=None):
        if command:
            self.usb.write((command + "\n").encode())
        deadline = time.monotonic() + seconds
        data = bytearray()
        while time.monotonic() < deadline:
            chunk = self.usb.read(self.usb.in_waiting or 1)
            if not chunk:
                continue
            if self.log:
                self.log.write(chunk)
                self.log.flush()
            start = max(0, len(data) - 128)
            data.extend(chunk)
            if FAULT.search(data, start):
                raise RuntimeError("device reboot, panic or app event failure")
            if command and b"\n> " in data:
                return data
        if command:
            raise RuntimeError(f"{command.split()[0]} timed out")

    def apps(self):
        data = self.read(10, "app.list")
        rows = APP.findall(data)
        apps = {name.decode(): (running == b"yes", active == b"yes") for name, running, active in rows}
        if not apps or len(apps) != data.count(b"[app]   id="):
            raise RuntimeError("invalid or incomplete app list")
        return apps

    def event(self, action, name, delay):
        command = f"app.{action}"
        data = self.read(10, command + (" " + name if action == "start" else ""))
        if f'[app] {action} name="{name}"'.encode() not in data or b" queued" not in data:
            raise RuntimeError(f"{action} was not queued")
        self.read(delay)
        expected = action == "start"
        if self.apps().get(name) != (expected, expected):
            raise RuntimeError("app did not become active" if expected else "app did not stop")

    def status(self, card=None):
        row = SD.search(self.read(10, "sd.status"))
        if not row:
            raise RuntimeError("missing SD status")
        mounted = row[1] == b"yes"
        slots, sd, c6, uptime = map(int, row.groups()[1:])
        valid = ((2, 4), (2, 1)) if mounted else ((1, 0),)
        if c6 != 4 or (slots, sd) not in valid:
            raise RuntimeError(f"unexpected bus state (slots={slots}, SD={sd}, C6={c6})")
        if uptime <= self.uptime:
            raise RuntimeError("uptime did not increase")
        self.uptime = uptime
        if card and mounted != (card == "present"):
            raise RuntimeError(f"expected card {card}")
        return f"SD={'mounted' if mounted else 'absent'} C6={c6} uptime={uptime}ms"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="P4 USB serial port, e.g. COM3")
    parser.add_argument("--apps", nargs="+", help="Installed names to test, e.g. \"Music Player\" Image")
    parser.add_argument("--dwell", type=float, default=3, help="Seconds to keep each app open")
    parser.add_argument("--card", choices=["present", "absent"], help="Expected state after each app")
    parser.add_argument("--log", help="Create a private raw log outside the repository")
    args = parser.parse_args()
    if not 0 < args.dwell < float("inf"):
        parser.error("--dwell must be positive and finite")

    stage = "discovery"
    try:
        # Leaving RTS asserted on Windows resets the P4 when the port closes.
        usb = serial.Serial(baudrate=115200, timeout=0.05, write_timeout=2)
        usb.port = args.port
        usb.dtr = usb.rts = False
        with (open(args.log, "xb") if args.log else contextlib.nullcontext()) as log, usb:
            console = Console(usb, log)
            console.read(0.3)
            installed = console.apps()
            selected = args.apps or list(installed)
            if any(name not in installed for name in selected):
                raise RuntimeError("requested app is not installed")
            priority = {"Music Player": 0, "Image": 1}
            console.status()
            for name in sorted(selected, key=lambda key: priority.get(key, 2)):
                stage = name
                console.event("start", name, args.dwell)
                console.event("close", name, 1.0)
                summary = console.status(args.card)
                print(f"PASS {name}  {summary}", flush=True)
                console.read(0.5)
    except (OSError, RuntimeError, UnicodeError) as error:
        reason = str(error) if isinstance(error, RuntimeError) else "serial or log I/O error"
        raise SystemExit(f"FAIL {stage}  {reason}") from None
    print(f"Passed {len(selected)} app checks.", flush=True)


if __name__ == "__main__":
    main()
