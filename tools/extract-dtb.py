#!/usr/bin/env python3
"""Extract the base device tree from a Samsung/Qualcomm dtb.img dump.

The b4q dtb partition is a plain concatenation of FDT blobs: the first one is
the SoC base tree (memory, GIC, timer, CPUs), followed by board variants that
the bootloader selects and patches with the matched DTBO overlays.  The shim
only needs the base tree (mkadt.py synthesises the ADT XNU reads), so this
writes blob 1 to OUT.

  extract-dtb.py DTB.IMG OUT.dtb [--index N] [--list]
"""
import argparse
import struct
import sys


def blobs(data):
    """Yield (offset, size) for each FDT in the image."""
    off = 0
    while off + 8 <= len(data):
        magic, size = struct.unpack_from(">II", data, off)
        if magic != 0xD00DFEED:
            break
        if size < 0x30 or off + size > len(data):
            break
        yield off, size
        off += size


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--index", type=int, default=0, help="FDT index (default 0, the base tree)")
    ap.add_argument("--list", action="store_true", help="list the blobs and exit")
    a = ap.parse_args()

    data = open(a.image, "rb").read()
    found = list(blobs(data))
    if not found:
        sys.exit(f"{a.image}: no FDT blobs found")
    if a.list:
        for i, (off, size) in enumerate(found):
            print(f"{i}: offset {off:#x} size {size:#x}")
        return
    if a.out is None:
        ap.error("OUT is required unless --list is used")
    if not 0 <= a.index < len(found):
        sys.exit(f"index {a.index} out of range (0..{len(found) - 1})")
    off, size = found[a.index]
    open(a.out, "wb").write(data[off:off + size])
    print(f"{a.out}: FDT {a.index} ({size} bytes) from {a.image}")


if __name__ == "__main__":
    main()
