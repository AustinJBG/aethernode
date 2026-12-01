#!/usr/bin/env python3
"""Writes the pull-update feed: latest.json plus one firmware bin per board.

Run after `pio run -e esp32dev -e wt32-eth01` (from the repo root):

    python scripts/ota_feed.py --out site/ota --tag v0.17.0 esp32dev wt32-eth01

Each bin is the app image (firmware/.pio/build/<env>/firmware.bin), the same file the setup page
uploads, copied as aethernode-<version>-<env>-ota.bin (the release's Wi-Fi update file).
latest.json lists it with its size and sha256 (the page checks both before it sends it to a node) and
the changelog.json entries as the notes: the newest release's, or with --since every release after
that version (a node on the last published version is told everything it would get). The release
workflow puts it all on the Pages site.

The feed is checked the way the page reads it (web/ota.js, otaFeed.parse) before this exits: at most 16 KB,
notes of at most 300 bytes and 40 of them, every board with a url, a size and a sha256 that match
the file. A feed a node refuses used to publish cleanly, and every node's check then failed until
the next release.

A build made on a PC that has config/lights.local.json carries that rig's mesh key. This refuses to
package one unless --local is given, and then names the files "-local": they must never be
published or handed to anyone else.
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
MAX_FEED = 16384             # ota_feed::kMaxFeedBytes
MAX_NOTES = 40               # ota_feed::kMaxNotes
MAX_NOTE = 300               # bytes: what a node keeps of each
LOCAL_HEADER = os.path.join(ROOT, "firmware", "include", "aether_local_config.gen.h")


def built_with_mesh_key():
    """True if the last build put this PC's mesh key in the images (read here, never printed)."""
    try:
        with open(LOCAL_HEADER, encoding="utf-8") as f:
            return re.search(r"#define AETHER_HAS_MESH_KEY 1\b", f.read()) is not None
    except OSError:
        return False


def vtuple(v):
    return tuple(int(x) for x in re.match(r"(\d+)\.(\d+)\.(\d+)", v).groups())


def cut(text, limit=MAX_NOTE):
    """At most `limit` bytes of UTF-8, not ending in half a character."""
    return text.encode("utf-8")[:limit].decode("utf-8", "ignore")


def notes_for(releases, since):
    """One line per entry, newest release first. From several releases, each line says its version."""
    picked = releases[:1] if since is None else [r for r in releases if vtuple(r["version"]) > vtuple(since)] or releases[:1]
    many = len(picked) > 1
    lines = []
    for r in picked:
        for e in r.get("entries", []):
            head = ("%s · " % r["version"]) if many else ""
            lines.append(cut(head + "%s: %s" % (LABEL.get(e["type"], e["type"]), e["title"])))
    if len(lines) > MAX_NOTES:
        more = len(lines) - (MAX_NOTES - 1)
        lines = lines[:MAX_NOTES - 1] + ["... and %d more: see the changelog" % more]
    return lines


def check_feed(path, out_dir):
    """The written feed, read back by the page's rules (firmware/web/ota.js, otaFeed.parse)."""
    with open(path, "rb") as f:
        raw = f.read()
    if len(raw) > MAX_FEED:
        sys.exit("latest.json is %d bytes: nodes refuse a feed over %d" % (len(raw), MAX_FEED))
    feed = json.loads(raw.decode("utf-8"))
    if feed.get("aethernode") != 1:
        sys.exit("latest.json: aethernode must be 1")
    if not re.match(r"^\d+\.\d+\.\d+$", feed.get("version", "")):
        sys.exit("latest.json: the version isn't valid")
    if not feed.get("boards"):
        sys.exit("latest.json lists no boards")
    for board, b in feed["boards"].items():
        if not board or len(board) > 24:
            sys.exit("latest.json: bad board name %r" % board)
        if not b.get("url") or len(b["url"]) > 255:
            sys.exit("latest.json: %s has no url" % board)
        if not isinstance(b.get("size"), int) or not 0 < b["size"] <= MAX_IMAGE:
            sys.exit("latest.json: %s's size is out of range" % board)
        if not re.match(r"^[0-9a-fA-F]{64}$", b.get("sha256", "")):
            sys.exit("latest.json: %s's sha256 must be 64 hex characters" % board)
        if "://" not in b["url"]:  # next to latest.json: check it is the file listed
            with open(os.path.join(out_dir, b["url"]), "rb") as f:
                data = f.read()
            if len(data) != b["size"] or hashlib.sha256(data).hexdigest() != b["sha256"].lower():
                sys.exit("latest.json: %s's size or sha256 doesn't match %s" % (board, b["url"]))
    notes = feed.get("notes", [])
    if len(notes) > MAX_NOTES or any(len(n.encode("utf-8")) > MAX_NOTE for n in notes):
        sys.exit("latest.json: more notes, or longer ones, than a node keeps")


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
    ap.add_argument("--since", help="the last published version: the notes cover every release after it")
    ap.add_argument("--local", action="store_true", help="allow a build carrying this PC's mesh key (files named -local)")
    ap.add_argument("envs", nargs="+", help="PlatformIO envs (board names), e.g. esp32dev wt32-eth01")
    a = ap.parse_args()

    version, stage = firmware_version()
    if a.tag and a.tag != "v" + version:
        sys.exit("tag %s doesn't match version.h (v%s)" % (a.tag, version))
    keyed = built_with_mesh_key()
    if keyed and not a.local:
        sys.exit("the build carries this PC's mesh key (config/lights.local.json): it must not be published. "
                 "Build where there is no local config (CI), or pass --local for files that stay on this PC")
    if a.local and a.tag:
        sys.exit("--local files are never released: leave out --tag")
    if a.base_url and not a.base_url.startswith("https://"):
        sys.exit("--base-url must be https:// (the page only downloads over https)")
    base = a.base_url and (a.base_url if a.base_url.endswith("/") else a.base_url + "/")

    with open(os.path.join(ROOT, "changelog.json"), encoding="utf-8") as f:
        releases = json.load(f)["releases"]
    top = releases[0]
    if top["version"] != version:
        sys.exit("changelog.json's newest release is %s, version.h says %s" % (top["version"], version))
    notes = notes_for(releases, a.since)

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
        name = "aethernode-%s-%s%s-ota.bin" % (version, env, "-local" if keyed else "")
        shutil.copyfile(src, os.path.join(a.out, name))
        boards[env] = {"url": base + name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        print("%s: %d bytes, sha256 %s" % (name, len(data), boards[env]["sha256"]))

    feed = {"aethernode": 1, "version": version, "stage": stage, "date": top.get("date", ""), "notes": notes,
            "boards": boards}
    with open(os.path.join(a.out, "latest.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(feed, f, indent=2, ensure_ascii=False)
        f.write("\n")
    check_feed(os.path.join(a.out, "latest.json"), a.out)
    print("latest.json: %s%s, %d board(s), %d note(s), checked as the page reads it%s" % (
        version, " " + stage if stage else "", len(boards), len(notes), " (LOCAL: carries the mesh key)" if keyed else ""))


if __name__ == "__main__":
    main()
