"""Check both LoRa directions on two running boards. Does not reset or configure them."""
import argparse
import contextlib
import re
import time

import serial


class Radio:
    def __init__(self, label, port, stack, log):
        self.label = label
        self.log = log
        usb = serial.Serial(baudrate=115200, timeout=0.05, write_timeout=2)
        usb.port = port
        usb.dtr = usb.rts = False
        self.usb = stack.enter_context(usb)

    def query(self, command, marker, timeout=10):
        self.usb.write(command + b"\n")
        deadline = time.monotonic() + timeout
        data = bytearray()
        while time.monotonic() < deadline:
            chunk = self.usb.read(self.usb.in_waiting or 1)
            if not chunk:
                continue
            if self.log:
                self.log.write(chunk)
                self.log.flush()
            data.extend(chunk)
            if b"Guru Meditation" in data or b"Rebooting..." in data or b"abort() was called" in data:
                raise RuntimeError(f"{self.label} reboot or panic")
            # Ignore any stale prompt before this reply. A log can span many USB reads.
            start = data.find(marker)
            if start >= 0 and data.find(b"\n> ", start) >= 0:
                return data[start:]
        raise RuntimeError(f"{self.label} console timeout")

    def identify(self):
        reply = self.query(b"lora.status", b"[lora] view=")
        match = re.search(rb"\blocal_id=([0-9a-fA-F]{8})\b", reply)
        if not match or b"radio_ready=yes" not in reply or b"rx_task=set" not in reply:
            raise RuntimeError(f"{self.label} LoRa receiver is not ready")
        self.identity = match[1].upper()

    def send(self, peer, size, seen):
        reply = self.query(b"lora.test " + peer.identity + b" " + size, b"[lora] test ")
        match = re.search(rb"\[lora\] test sent token=([0-9a-fA-F]{16})\b", reply)
        if not match:
            raise RuntimeError(f"{self.label} send failed")
        token = match[1].lower()
        if token in seen:
            raise RuntimeError(f"{self.label} repeated a test token")
        seen.add(token)
        receipt = re.compile(rb"\[lora\] +Link test received token=" + token + rb" size=" + size + rb"\b", re.I)
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            time.sleep(0.4)
            remaining = deadline - time.monotonic()
            if remaining < 0.25:
                time.sleep(max(remaining, 0))
                break
            if receipt.search(peer.query(b"lora.log 60", b"[lora] log_count=", remaining)):
                return
        raise RuntimeError(f"{peer.label} did not receive the expected packet within 12s")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port_a")
    parser.add_argument("port_b")
    parser.add_argument("--log", help="Create a private raw log outside the repository")
    args = parser.parse_args()
    if args.port_a.casefold() == args.port_b.casefold():
        parser.error("Two distinct ports are required")
    try:
        with contextlib.ExitStack() as stack:
            log = stack.enter_context(open(args.log, "xb")) if args.log else None
            a = Radio("A", args.port_a, stack, log)
            b = Radio("B", args.port_b, stack, log)
            time.sleep(0.3)
            a.identify()
            b.identify()
            if a.identity == b.identity:
                raise RuntimeError("Both boards have the same local ID")
            seen = set()
            for sender, receiver in ((a, b), (b, a)):
                # Let startup announcements or the preceding direction clear the air.
                time.sleep(3)
                for index, size in enumerate((b"short", b"short", b"long"), 1):
                    sender.send(receiver, size, seen)
                    print(f"PASS {sender.label} -> {receiver.label} {index}/3 {size.decode()}", flush=True)
                    time.sleep(1.5)
    except OSError:
        raise SystemExit("FAIL serial or private log I/O error") from None
    except RuntimeError as exc:
        raise SystemExit(f"FAIL {exc}") from None


if __name__ == "__main__":
    main()
