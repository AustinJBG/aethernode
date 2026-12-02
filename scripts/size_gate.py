#!/usr/bin/env python3
"""Size gate (T-20, T-23): fails when a board's build outgrows its budget.

For each env (default: esp32dev wt32-eth01) it reads the existing build in firmware/.pio/build/<env>/
and checks:
  flash   firmware.bin against the 1,966,080-byte app slot (min_spiffs.csv): at most 90%, so a build
          fails here long before one too big to install at all (O-04)
  RAM     static RAM, .dram0.data + .dram0.bss from firmware.elf: what is gone before setup() runs.
          The heap is what is left of the ~180 KB the IDF gives the app, and Wi-Fi, Bluetooth and the
          web server live on that heap.
  page    the gzipped control page (kPageGzLen in firmware/include/web_page.gen.h, written by
          firmware/scripts/web_page.py on every build): it is held whole in flash and sent in one go
The gzipped changelog (kChangelogGzLen) is shown too, without a budget.

The budgets sit a little above the numbers of 0.27.0 (flash 1,623,264 bytes on wt32-eth01, RAM
77,912 bytes, page 58,232 bytes). When a change needs more, raise the budget here in the same commit
and say why: the point is that growth is a choice, not something noticed when a node runs out.

It builds nothing: run it after `pio run -e <env>` (CI runs it after scripts/release_images.py).
With GITHUB_STEP_SUMMARY set it also writes a table there.

Run from anywhere:  python scripts/size_gate.py [env ...]
"""
import os
import re
import struct
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
FIRMWARE = os.path.join(ROOT, "firmware")
PAGE_HEADER = os.path.join(FIRMWARE, "include", "web_page.gen.h")

SLOT = 1966080                 # app slot in min_spiffs.csv (both ota_0 and ota_1)
FLASH_MAX = SLOT * 90 // 100   # 1,769,472 bytes
RAM_MAX = 80 * 1024            # 81,920 bytes: .dram0.data + .dram0.bss
PAGE_MAX = 60 * 1024           # 61,440 bytes: the gzipped control page

DEFAULT_ENVS = ["esp32dev", "wt32-eth01"]


def elf_sections(path):
    """{name: size} of an ELF's sections, read straight from the file (no toolchain needed)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF":
        raise ValueError("%s is not an ELF file" % path)
    is64 = data[4] == 2
    end = "<" if data[5] == 1 else ">"
    if is64:
        shoff, = struct.unpack_from(end + "Q", data, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from(end + "HHH", data, 0x3A)
    else:
        shoff, = struct.unpack_from(end + "I", data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from(end + "HHH", data, 0x2E)

    def header(i):
        base = shoff + i * shentsize
        if is64:
            name, _type, _flags, _addr, offset, size = struct.unpack_from(end + "IIQQQQ", data, base)
        else:
            name, _type, _flags, _addr, offset, size = struct.unpack_from(end + "IIIIII", data, base)
        return name, offset, size

    _, str_off, str_size = header(shstrndx)
    names = data[str_off:str_off + str_size]
    out = {}
    for i in range(shnum):
        name_off, _, size = header(i)
        name = names[name_off:names.index(b"\0", name_off)].decode("ascii", "replace")
        out[name] = size
    return out


def page_sizes():
    """(page, changelog) gzipped byte counts from web_page.gen.h, None where it can't be read."""
    try:
        with open(PAGE_HEADER, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return None, None

    def length(name):
        m = re.search(r"static const size_t %sLen = (\d+);" % name, text)
        return int(m.group(1)) if m else None

    return length("kPageGz"), length("kChangelogGz")


def main(argv):
    envs = argv or DEFAULT_ENVS
    rows, faults = [], []

    def check(env, what, value, limit, unit_of=None):
        pct = "%.1f%%" % (value * 100.0 / (unit_of or limit))
        ok = value <= limit
        rows.append((env, what, value, limit, pct, ok))
        print("%-11s %-6s %9d bytes  budget %9d  (%s of %s)%s" % (
            env, what, value, limit, pct, "slot" if unit_of else "budget", "" if ok else "  OVER"))
        if not ok:
            faults.append("%s %s is %d bytes, over its budget of %d" % (env, what, value, limit))

    for env in envs:
        build = os.path.join(FIRMWARE, ".pio", "build", env)
        bin_path = os.path.join(build, "firmware.bin")
        elf_path = os.path.join(build, "firmware.elf")
        if not os.path.exists(bin_path) or not os.path.exists(elf_path):
            faults.append("%s: no firmware.bin/firmware.elf in %s (build it first)" % (env, build))
            continue
        check(env, "flash", os.path.getsize(bin_path), FLASH_MAX, unit_of=SLOT)
        sections = elf_sections(elf_path)
        missing = [s for s in (".dram0.data", ".dram0.bss") if s not in sections]
        if missing:
            faults.append("%s: firmware.elf has no %s section" % (env, " or ".join(missing)))
        else:
            check(env, "RAM", sections[".dram0.data"] + sections[".dram0.bss"], RAM_MAX)

    page, changelog = page_sizes()
    if page is None:
        faults.append("no kPageGzLen in %s (the build writes it)" % PAGE_HEADER)
    else:
        check("(all)", "page", page, PAGE_MAX)
    if changelog is not None:
        print("%-11s %-6s %9d bytes  (gzipped changelog, no budget)" % ("(all)", "log", changelog))

    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        what_is = {"flash": "firmware.bin (90% of the app slot)", "RAM": "static RAM (.dram0.data + .bss)",
                   "page": "control page, gzipped"}
        lines = ["### Firmware size", "", "| Board | What | Bytes | Budget | Used | |",
                 "|---|---|---:|---:|---:|---|"]
        for env, what, value, limit, pct, ok in rows:
            lines.append("| %s | %s | %s | %s | %s | %s |" % (
                env, what_is.get(what, what), format(value, ","), format(limit, ","), pct,
                "ok" if ok else "**over**"))
        if changelog is not None:
            lines.append("| (all) | changelog, gzipped | %s | | | |" % format(changelog, ","))
        with open(summary, "a", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n\n")

    for fault in faults:
        print("::error::size gate: " + fault)
    return 1 if faults else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
