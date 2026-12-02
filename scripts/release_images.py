#!/usr/bin/env python3
"""Builds one or more PlatformIO envs and makes their flashable images.

For each env it writes to OUT_DIR:
  firmware/<env>/aethernode-<env>.bin       merged full image (bootloader, partitions, boot_app0
                                            and app) to flash at 0x0: the web installer and
                                            scripts/flash.py use it
  firmware/<env>/aethernode-<env>-ota.bin   the app alone: the Wi-Fi update file (/api/update)
  firmware/<env>/manifest.json              ESP Web Tools manifest for the full image
  release/aethernode-<version>-<env>.bin    the same two files with the version in the name,
  release/aethernode-<version>-<env>-ota.bin  for the GitHub release

The offsets come from the PlatformIO build itself (`pio project metadata`: the flash images it
would upload and the app offset), cross-checked against the build's partition table, so a change
to the partition scheme can't produce an image that won't boot. The metadata is read before
building, because `pio project metadata` empties the build folder.

A build made on a PC that has config/lights.local.json carries that rig's mesh key: this refuses to
make images of one unless --local is given, and then names every file "-local". They must never be
published or handed to anyone else (CI builds have no local config, so no key).

Run from the repo root:  python scripts/release_images.py --out site esp32dev wt32-eth01
Needs PlatformIO and esptool (pip install -r firmware/requirements.txt: the versions CI uses).
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
FIRMWARE = os.path.join(ROOT, "firmware")
VERSION_H = os.path.join(FIRMWARE, "lib", "aether_core", "src", "aether", "version.h")
LOCAL_HEADER = os.path.join(FIRMWARE, "include", "aether_local_config.gen.h")


def built_with_mesh_key():
    """True if the build put this PC's mesh key in the images (read here, never printed)."""
    try:
        with open(LOCAL_HEADER, encoding="utf-8") as f:
            return re.search(r"#define AETHER_HAS_MESH_KEY 1\b", f.read()) is not None
    except OSError:
        return False

BOARD_NAMES = {
    "esp32dev": "ESP32 DevKit (USB)",
    "wt32-eth01": "WT32-ETH01 (Ethernet)",
}


def fail(msg):
    sys.exit("release_images: " + msg)


def firmware_version():
    with open(VERSION_H, encoding="utf-8") as f:
        text = f.read()
    v = re.search(r'#define AETHER_FW_VERSION "([^"]+)"', text)
    s = re.search(r'#define AETHER_FW_STAGE "([^"]*)"', text)
    if not v:
        fail("no AETHER_FW_VERSION in " + VERSION_H)
    return v.group(1), (s.group(1) if s else "")


def build_metadata(envs):
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "metadata.json")
        cmd = [sys.executable, "-m", "platformio", "project", "metadata", "-d", FIRMWARE,
               "--json-output-path", path]
        for e in envs:
            cmd += ["-e", e]
        subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL)
        with open(path, encoding="utf-8") as f:
            return json.load(f)


def first_app_offset(partitions_bin):
    """Offset of the partition the bootloader starts first: factory if there is one, else ota_0."""
    with open(partitions_bin, "rb") as f:
        data = f.read()
    apps = {}
    for i in range(0, len(data) - 31, 32):
        magic, ptype, subtype, offset, _size = struct.unpack_from("<HBBII", data, i)
        if magic != 0x50AA:  # 0xAA 0x50 on disk; 0xEBEB is the MD5 entry, 0xFFFF the end
            break
        if ptype == 0x00:  # app
            apps[subtype] = offset
    if 0x00 in apps:
        return apps[0x00]
    if 0x10 in apps:
        return apps[0x10]
    fail("no app partition in " + partitions_bin)


def esptool_merge(out, parts):
    cmd = [sys.executable, "-m", "esptool", "--chip", "esp32", "merge_bin", "-o", out,
           "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep"]
    for offset, path in sorted(parts):
        cmd += [hex(offset), path]
    print(" ".join(cmd))
    subprocess.run(cmd, check=True)


def make_env(env, meta, out_dir, version, stage, sfx=""):
    if env not in meta:
        fail("PlatformIO gave no metadata for " + env)
    m = meta[env]
    extra = m.get("extra", {})
    images = [(int(i["offset"], 0), i["path"]) for i in extra.get("flash_images", [])]
    if not images:
        fail(env + ": the build lists no bootloader/partition images (flash_images)")
    prog = m.get("prog_path", "")
    app = os.path.splitext(prog)[0] + ".bin"
    for _, path in images + [(0, app)]:
        if not os.path.isfile(path):
            fail("%s: the build made no %s" % (env, path))

    parts_bin = next((p for o, p in images if os.path.basename(p) == "partitions.bin"), None)
    if not parts_bin:
        fail(env + ": no partitions.bin among the flash images")
    app_offset = first_app_offset(parts_bin)
    if extra.get("application_offset"):
        stated = int(extra["application_offset"], 0)
        if stated != app_offset:
            fail("%s: PlatformIO says the app goes at %s but the partition table says %s"
                 % (env, hex(stated), hex(app_offset)))
    print("%s: %s, app at %s" % (env, ", ".join("%s at %s" % (os.path.basename(p), hex(o))
                                                for o, p in sorted(images)), hex(app_offset)))

    site = os.path.join(out_dir, "firmware", env)
    rel = os.path.join(out_dir, "release")
    os.makedirs(site, exist_ok=True)
    os.makedirs(rel, exist_ok=True)

    full = os.path.join(site, "aethernode-%s%s.bin" % (env, sfx))
    ota = os.path.join(site, "aethernode-%s%s-ota.bin" % (env, sfx))
    esptool_merge(full, images + [(app_offset, app)])
    shutil.copyfile(app, ota)

    with open(full, "rb") as f:
        head = f.read(0x1001)
    if len(head) <= 0x1000 or head[0x1000] != 0xE9:
        fail(full + " doesn't have a bootloader at 0x1000")

    label = version + (" " + stage if stage else "")
    manifest = {
        "name": "AetherNode for " + BOARD_NAMES.get(env, env),
        "version": label,
        # The full image overwrites the settings anyway (NVS sits between the partition table
        # and boot_app0); erasing as well also clears the show storage at the end of the flash.
        "new_install_prompt_erase": True,
        "builds": [{"chipFamily": "ESP32", "parts": [{"path": os.path.basename(full), "offset": 0}]}],
    }
    with open(os.path.join(site, "manifest.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")

    shutil.copyfile(full, os.path.join(rel, "aethernode-%s-%s%s.bin" % (version, env, sfx)))
    shutil.copyfile(ota, os.path.join(rel, "aethernode-%s-%s%s-ota.bin" % (version, env, sfx)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", required=True, help="output folder (the Pages site)")
    ap.add_argument("--tag", help="the git tag being released; must be v<version.h version>")
    ap.add_argument("--local", action="store_true", help="allow a build carrying this PC's mesh key (files named -local)")
    ap.add_argument("envs", nargs="+")
    a = ap.parse_args()
    if a.local and a.tag:
        fail("--local images are never released: leave out --tag")

    version, stage = firmware_version()
    if a.tag and a.tag != "v" + version:
        fail("tag %s doesn't match version.h (%s): expected v%s" % (a.tag, version, version))

    meta = build_metadata(a.envs)  # first: it empties .pio/build/<env>
    cmd = [sys.executable, "-m", "platformio", "run", "-d", FIRMWARE]
    for env in a.envs:
        cmd += ["-e", env]
    subprocess.run(cmd, check=True)
    keyed = built_with_mesh_key()
    if keyed and not a.local:
        fail("the build carries this PC's mesh key (config/lights.local.json): its images must not be published. "
             "Build where there is no local config (CI), or pass --local for images that stay on this PC")
    for env in a.envs:
        make_env(env, meta, a.out, version, stage, "-local" if keyed else "")

    with open(os.path.join(a.out, "version.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump({"version": version, "stage": stage, "boards": a.envs}, f, indent=2)
        f.write("\n")
    print("Images for %s %s written to %s" % (version, stage, a.out))


if __name__ == "__main__":
    main()
