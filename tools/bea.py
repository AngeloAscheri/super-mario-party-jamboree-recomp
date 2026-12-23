#!/usr/bin/env python3
"""Bezel Engine archives (.bea): list or extract the assets inside.

    bea.py list FILE...              one line per asset: size, type, name
    bea.py extract FILE... --out DIR [--match TEXT]   (DIR must be under private/: assets are never committed)

Layout, worked out from the game's own archives (little endian, offsets from the start of the file):
  +0x00 "SCNE"    +0x20 u64 asset count    +0x28 u64 first ASST (one after the other, 0x48 bytes each)
  ASST: +0x00 "ASST"   +0x10 u16 compression (2: zstd)   +0x12 u16 log2 alignment   +0x14 u32 stored size
        +0x18 u32 size   +0x1c char[8] type (reversed tag, "_G3DMDL")   +0x28 hash   +0x38 u64 data   +0x40 u64 name
  name: u16 length, then the characters.
"""
import argparse
import os
import struct
import sys

import zstandard

ENTRY = 0x48


def assets(data):
    """Yields (name, type, size, read) for each asset; read() returns its bytes."""
    if data[:4] != b"SCNE":
        raise ValueError("not a Bezel Engine archive")
    count, first = struct.unpack_from("<QQ", data, 0x20)
    for k in range(count):
        o = first + k * ENTRY
        if data[o:o + 4] != b"ASST":
            raise ValueError(f"asset {k}: no ASST at {o:#x}")
        method, _, stored, size = struct.unpack_from("<HHII", data, o + 0x10)
        kind = bytes(data[o + 0x1C:o + 0x24]).rstrip(b"\0").decode("ascii", "replace")
        where, name_at = struct.unpack_from("<QQ", data, o + 0x38)
        n = struct.unpack_from("<H", data, name_at)[0]
        name = bytes(data[name_at + 2:name_at + 2 + n]).decode("utf-8", "replace")

        def read(where=where, stored=stored, size=size, method=method, name=name):
            blob = bytes(data[where:where + stored])
            if blob[:4] == b"\x28\xb5\x2f\xfd":
                blob = zstandard.ZstdDecompressor().decompress(blob, max_output_size=size)
            elif stored != size:
                raise ValueError(f"{name}: unknown compression {method}")
            if len(blob) != size:
                raise ValueError(f"{name}: {len(blob)} bytes, expected {size}")
            return blob
        yield name, kind, size, read


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("list", "extract"))
    ap.add_argument("files", nargs="+")
    ap.add_argument("--out")
    ap.add_argument("--match", default="", help="only assets whose name contains this")
    args = ap.parse_args()
    private = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "private")
    if args.command == "extract":
        if not args.out or os.path.commonpath([private, os.path.abspath(args.out)]) != private:
            ap.error("--out must be a folder under private/")
    for path in args.files:
        with open(path, "rb") as f:
            data = f.read()
        for name, kind, size, read in assets(data):
            if args.match not in name:
                continue
            if args.command == "list":
                print(f"{size:10} {kind:8} {name}")
                continue
            to = os.path.abspath(os.path.join(args.out, name))
            if os.path.commonpath([os.path.abspath(args.out), to]) != os.path.abspath(args.out):
                raise ValueError(f"unsafe asset name {name!r}")
            os.makedirs(os.path.dirname(to), exist_ok=True)
            with open(to, "wb") as f:
                f.write(read())


if __name__ == "__main__":
    sys.exit(main())
