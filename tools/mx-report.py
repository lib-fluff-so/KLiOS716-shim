#!/usr/bin/env python3
"""Pull the shim log from the phone and print the triangle-matrix lines.

Usage: tools/mx-report.sh  (or)  python3 tools/mx-report.py [logfile]
Without a logfile it reads /sys/fs/pstore/console-ramoops-0 over adb.
"""
import re
import subprocess
import sys

SERIAL = "13016374AF000229"


def read_log():
    if len(sys.argv) > 1:
        return open(sys.argv[1], encoding="utf-8", errors="replace").read()
    out = subprocess.run(
        ["adb", "-s", SERIAL, "shell", "su -c cat /sys/fs/pstore/console-ramoops-0"],
        capture_output=True, text=True, errors="replace")
    return out.stdout


def main():
    log = read_log()
    lines = log.splitlines()

    # Keep the tail of the log: the shim's own block.
    start = None
    for i, ln in enumerate(lines):
        if "GPU: bring-up start" in ln:
            start = i
    block = lines[start:] if start is not None else lines

    for ln in block:
        if any(k in ln for k in ("GPU: M ", "GPU: MX", "GPU: TRI ", "GPU: FBCLEAR",
                                 "GPU: MMU", "GPU: test summary", "GPU: power",
                                 "GPU: DT ", "GPU: gpu", "GPU: model")):
            print(ln)

    # Compact table of matrix cases.
    rows = [ln for ln in block if "GPU: M " in ln and " v=" in ln]
    if rows:
        print("\n--- matrix table ---")
        print(f"{'case':12} {'vjob':>6} {'frag':>6} {'head':>10} {'tail':>10} "
              f"{'centre':>10} {'apex':>10} {'corner':>10}")
        for ln in rows:
            m = re.search(r"GPU: M (\S+) v=(\S+) f=(\S+) h=(\S+) t=(\S+) "
                          r"px=(\S+)", ln)
            if not m:
                continue
            px = m.group(6).split("/")
            px += ["-"] * (3 - len(px))
            print(f"{m.group(1):12} {m.group(2):>6} {m.group(3):>6} "
                  f"{m.group(4):>10} {m.group(5):>10} {px[0]:>10} {px[1]:>10} "
                  f"{px[2]:>10}")


if __name__ == "__main__":
    main()