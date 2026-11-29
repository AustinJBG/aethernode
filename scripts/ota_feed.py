#!/usr/bin/env python3
"""Writes the pull-update feed: latest.json plus one firmware bin per board.

Run after `pio run -e esp32dev -e wt32-eth01` (from the repo root):

    python scripts/ota_feed.py --out ota esp32dev wt32-eth01
    python scripts/ota_feed.py --out ota --tag v0.17.0 --base-url https://github.com/o/r/releases/download/v0.17.0/ esp32dev

Each bin is the app image (firmware/.pio/build/<env>/firmware.bin), the same file the setup page
uploads, copied as aethernode-<version>-<env>.bin. latest.json lists it with its size and sha256
(the node checks both before it switches to it) and the newest changelog.json entry as the notes.
Without --base-url the bins are named relative to latest.json, so they must sit next to it.
The format is read by firmware/lib/aether_core/src/aether/ota_feed.h.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LABEL = {"added": "Added", "changed": "Changed", "fixed": "Fixed", "removed": "Removed"}
MAX_IMAGE = 4 * 1024 * 1024  # ota_feed::kMaxImageBytes


def firmware_version():
    with open(os.path.join(ROOT, "firmware", "lib", "aether_core", "src", "aether", "version.h"), encoding="utf-8") as f:
        text = f.read()
    version = re.search(r'#define AETHER_FW_VERSION "([^"]+)"', text).group(1)
    stage = re.search(r'#define AETHER_FW_STAGE "([^"]*)"', text).group(1)
    return version, stage


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True, help="directory to write latest.json and the bins into")
    ap.add_argument("--tag", help="fail unless this is v<version.h>")
    ap.add_argument("--base-url", default="", help="https:// prefix for the bins (default: next to latest.json)")
    ap.add_argument("envs", nargs="+", help="PlatformIO envs (board names), e.g. esp32dev wt32-eth01")
    a = ap.parse_args()

    version, stage = firmware_version()
    if a.tag and a.tag != "v" + version:
        sys.exit("tag %s doesn't match version.h (v%s)" % (a.tag, version))
    if a.base_url and not a.base_url.startswith("https://"):
        sys.exit("--base-url must be https:// (nodes only download over https)")
    base = a.base_url and (a.base_url if a.base_url.endswith("/") else a.base_url + "/")

    with open(os.path.join(ROOT, "changelog.json"), encoding="utf-8") as f:
        top = json.load(f)["releases"][0]
    if top["version"] != version:
        sys.exit("changelog.json's newest release is %s, version.h says %s" % (top["version"], version))
    notes = ["%s: %s" % (LABEL.get(e["type"], e["type"]), e["title"]) for e in top.get("entries", [])][:40]

    os.makedirs(a.out, exist_ok=True)
    boards = {}
    for env in a.envs:
        src = os.path.join(ROOT, "firmware", ".pio", "build", env, "firmware.bin")
        if not os.path.exists(src):
            sys.exit("%s is missing: build it first (pio run -e %s)" % (src, env))
        with open(src, "rb") as f:
            data = f.read()
        if not data or data[0] != 0xE9 or len(data) > MAX_IMAGE:
            sys.exit("%s doesn't look like an ESP32 app image" % src)
        name = "aethernode-%s-%s.bin" % (version, env)
        shutil.copyfile(src, os.path.join(a.out, name))
        boards[env] = {"url": base + name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        print("%s: %d bytes, sha256 %s" % (name, len(data), boards[env]["sha256"]))

    feed = {"aethernode": 1, "version": version, "stage": stage, "date": top.get("date", ""), "notes": notes,
            "boards": boards}
    with open(os.path.join(a.out, "latest.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(feed, f, indent=2)
        f.write("\n")
    print("latest.json: %s%s, %d board(s)" % (version, " " + stage if stage else "", len(boards)))


if __name__ == "__main__":
    main()
