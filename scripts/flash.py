#!/usr/bin/env python3
"""Flashes an AetherNode full image (aethernode-<version>-<board>.bin) to a board over USB.

Use it when the web installer can't (no Chrome or Edge, for example). It writes the image at 0x0
with esptool, which wipes the node's settings: Wi-Fi, passwords, lights and mesh key.

  pip install "esptool>=4.7,<5"
  python flash.py aethernode-0.14.0-esp32dev.bin COM5          (Windows)
  python flash.py aethernode-0.14.0-esp32dev.bin /dev/ttyUSB0  (Linux; macOS: /dev/cu.usbserial-*)

Add --erase to erase the whole flash first (also clears the stored looks and cues).
For a node that's already on the network, update over Wi-Fi instead: it keeps everything.
"""
import argparse
import os
import subprocess
import sys


def check_image(path):
    with open(path, "rb") as f:
        head = f.read(0x1001)
    if head[:1] == b"\xe9":
        sys.exit("%s is the Wi-Fi update file (the app alone). Over USB, flash the full image "
                 "(aethernode-<version>-<board>.bin, without -ota)." % path)
    if len(head) <= 0x1000 or head[0x1000] != 0xE9:
        sys.exit("%s doesn't look like an AetherNode full image (no bootloader at 0x1000)." % path)


def main():
    ap = argparse.ArgumentParser(description="Flash an AetherNode full image over USB.")
    ap.add_argument("image", help="the full image, aethernode-<version>-<board>.bin")
    ap.add_argument("port", help="serial port, e.g. COM5 or /dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=460800, help="default 460800; try 115200 if it fails")
    ap.add_argument("--erase", action="store_true", help="erase the whole flash first")
    a = ap.parse_args()

    if not os.path.isfile(a.image):
        sys.exit("No such file: " + a.image)
    check_image(a.image)
    try:
        import esptool  # noqa: F401
    except ImportError:
        sys.exit('esptool isn\'t installed. Run: %s -m pip install "esptool>=4.7,<5"' % sys.executable)

    base = [sys.executable, "-m", "esptool", "--chip", "esp32", "--port", a.port, "--baud", str(a.baud)]
    if a.erase:
        subprocess.run(base + ["erase_flash"], check=True)
    r = subprocess.run(base + ["write_flash", "0x0", a.image])
    if r.returncode:
        sys.exit("Flashing failed. Check the port, hold BOOT while it connects, or try --baud 115200. "
                 "A WT32-ETH01 needs IO0 to GND at power-up.")
    print("\nDone. Power the board up again (WT32-ETH01: IO0 off GND first), join its Wi-Fi network "
          "aethernode-xxxx (password aethernode) and browse to http://192.168.4.1 to set it up.")


if __name__ == "__main__":
    main()
