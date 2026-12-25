#!/usr/bin/env python3
"""Copies pairing, lamp positions and settings of the desktop version to the ESP32 over USB."""
import argparse
import hashlib
import json
import ssl
import sys
import time
from pathlib import Path

import serial  # comes with PlatformIO

SAVED = Path.home() / ".hue_ambilight.json"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("port", help="serial port, for example /dev/cu.usbserial-130 or COM3")
    args = p.parse_args()
    data = json.loads(SAVED.read_text(encoding="utf-8"))
    data["fingerprint"] = hashlib.sha256(ssl.PEM_cert_to_DER_cert(data.pop("cert"))).hexdigest()
    line = b"IMPORT " + json.dumps(data).encode() + b"\n"
    port = serial.Serial(baudrate=115200, timeout=1)
    port.port = args.port
    port.dtr = port.rts = False  # otherwise some boards stay in reset while the port is open
    with port:
        time.sleep(3)  # opening the port may restart the board
        port.reset_input_buffer()
        for i in range(0, len(line), 256):
            port.write(line[i:i + 256])
            time.sleep(0.05)
        end = time.monotonic() + 45  # the board answers once its Wi-Fi attempt is over
        while time.monotonic() < end:
            answer = port.readline().decode(errors="replace").strip()
            if answer.startswith("IMPORT "):
                print(answer)
                return
    sys.exit("The ESP32 did not answer.")


if __name__ == "__main__":
    main()
