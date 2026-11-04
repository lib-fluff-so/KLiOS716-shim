#!/usr/bin/env python3
"""Build the F1 install blob consumed by bsd/dev/sweet_f1_install.c.

The blob is a segment of the SWEETXNU payload; mkpayload_xnu.py --blob appends
it and puts sweetf1=<phys>,<size> on the command line.  Format (little endian):

  "SMF1" | u32 version=1 | u32 count | count * {
      u32 path_len, u32 mode, u32 data_len, path bytes, data bytes,
      zero padding to a 4-byte boundary }

Usage:
  mkf1blob.py OUT [--test f1_test] [--plist com.sweet.f1.plist]
                  [--dylib libdrm.2.dylib]
                  [--file /var/root/libOSMesa.8.dylib=libOSMesa.8.dylib:755 ...]

--test, --plist and --dylib install at their fixed F1 paths (/var/root/f1_test,
/System/Library/LaunchDaemons/com.sweet.f1.plist, /var/root/libdrm.2.dylib).
--file installs any file at an absolute path with an optional octal mode
(default 0644); the kernel installer has written arbitrary absolute paths
since F1.  A payload can carry up to 8 files and 32 MiB (patches 0123/0129).
"""
import argparse
import struct
from pathlib import Path

MAGIC = b"SMF1"
VERSION = 1
TEST_PATH = "/var/root/f1_test"
PLIST_PATH = "/System/Library/LaunchDaemons/com.sweet.f1.plist"
DYLIB_PATH = "/var/root/libdrm.2.dylib"


def entry(path: str, mode: int, data: bytes) -> bytes:
    p = path.encode("utf-8")
    if not p or len(p) >= 128:
        raise ValueError(f"path length {len(p)} out of range: {path}")
    out = struct.pack("<III", len(p), mode, len(data)) + p + data
    return out + b"\0" * (-len(out) & 3)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("output", type=Path)
    ap.add_argument("--test", type=Path)
    ap.add_argument("--plist", type=Path)
    ap.add_argument("--dylib", type=Path)
    ap.add_argument("--file", action="append", default=[], metavar="DEST=LOCAL[:MODE]",
                    help="install LOCAL at absolute DEST (mode defaults to 0644)")
    a = ap.parse_args()

    files = []
    if a.test:
        files.append((TEST_PATH, 0o755, a.test.read_bytes()))
    if a.plist:
        files.append((PLIST_PATH, 0o644, a.plist.read_bytes()))
    if a.dylib:
        files.append((DYLIB_PATH, 0o755, a.dylib.read_bytes()))

    for spec in a.file:
        dest, _, rest = spec.partition("=")
        if not dest.startswith("/"):
            raise SystemExit(f"--file needs an absolute DEST: {spec}")
        src, _, mode_s = rest.partition(":")
        mode = int(mode_s, 8) if mode_s else 0o644
        files.append((dest, mode, Path(src).read_bytes()))

    body = b"".join(entry(p, m, d) for p, m, d in files)
    blob = MAGIC + struct.pack("<II", VERSION, len(files)) + body
    a.output.write_bytes(blob)
    print(f"{a.output}: {len(blob)} bytes, {len(files)} files")


if __name__ == "__main__":
    main()
