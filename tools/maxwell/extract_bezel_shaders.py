#!/usr/bin/env python3
"""Extract every distinct Maxwell shader of the game from its Bezel Engine archives, for the SPIR-V translator.

    extract_bezel_shaders.py ROMFS OUT [--jobs N]        (OUT inside the repository must be under private/)

The shaders are BNSH files (nn::gfx, tools/maxwell/containers.py) inside the archives' assets: shader packs
(.bnbshpk "BEZSHAPK", .bfsha), effects (.bnsh, VFXB) and layouts (.bgsh, a SARC). A BNSH is found by its magic at its
own alignment and checked by the parser, so the packs around it need no parser of their own.

Writes OUT/bezel/{code,ctrl}_<hash>.bin and manifest.tsv, as containers.py --extract --unique does, and
OUT/shader_programs.bin: which stages go together, for the runtime to prepare pipelines from (nvn_shader_prepare.cpp).
"""
import argparse
import collections
import concurrent.futures
import glob
import hashlib
import os
import re
import struct
import sys

REPO = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path[:0] = [os.path.join(REPO, "tools"), REPO]
import bea  # noqa: E402
from tools.maxwell import containers  # noqa: E402

TYPES = (".bnbshpk", ".bfsha", ".bnsh", ".bgsh", ".xml")  # the asset kinds that hold shaders
CATALOG_MAGIC = b"WONSHD01"  # the format's name in the runtime
STAGE_ID = {"vertex": 1, "pixel": 2, "compute": 3}


def scan(job):
    """The shaders of one archive: {code hash: (kind, code, ctrl, row)}, program signatures, counts, problems."""
    path, _ = job
    found, programs, stats, bad = {}, set(), collections.Counter(), []
    with open(path, "rb") as f:
        data = f.read()
    for name, _, _, read in bea.assets(data):
        if not name.endswith(TYPES):
            continue
        blob = read()
        for m in re.finditer(rb"BNSH\0\0\0\0", blob):
            where = f"{os.path.basename(path)}/{name}@{m.start():#x}"
            try:
                shaders = containers.parse_bnsh(blob, m.start(), where)
            except (ValueError, struct.error, IndexError) as e:
                bad.append(f"{where}: {e}")
                continue
            stats["files"] += 1
            for _, stages in shaders.programs:
                refs = []
                for s in stages:
                    stats[s.kind] += 1
                    if s.problems:
                        bad.append(f"{s.id}: {', '.join(s.problems)}")
                        continue
                    ctrl = bytes(blob[s.ctrl_off:s.ctrl_off + s.ctrl_size])
                    if s.hash not in found:
                        found[s.hash] = (bytes(blob[s.code_off:s.code_off + s.code_size]), ctrl, "\t".join(
                            [s.id, s.kind] + [hex(v) for v in (s.code_off, s.code_size, s.ctrl_off, s.ctrl_size, s.start,
                                                              s.length, s.const_off, s.const_size)] + [s.hash]))
                    if s.kind in STAGE_ID:
                        shared = struct.unpack_from("<I", ctrl, 0x754)[0] if len(ctrl) >= 0x758 else 0
                        local = struct.unpack_from("<3I", ctrl, 0x748) if s.kind == "compute" and len(ctrl) >= 0x754 \
                            else (1, 1, 1)
                        refs.append((s.hash, STAGE_ID[s.kind], shared, *local))
                if refs and len(refs) == len(stages):  # (the catalog knows no hull, domain or geometry stages)
                    programs.add(tuple(refs))
    return found, programs, stats, bad


def write_catalog(path, programs):
    stages, index, rows = [], {}, set()
    for program in sorted(programs):
        refs = []
        for signature in program:
            if signature not in index:
                index[signature] = len(stages)
                stages.append(signature)
            refs.append(index[signature])
        rows.add(tuple(refs))
    with open(path, "wb") as f:
        f.write(CATALOG_MAGIC + struct.pack("<II", len(rows), len(stages)))
        for digest, stage, shared, x, y, z in stages:
            f.write(bytes.fromhex(digest) + struct.pack("<B5xIIII", stage, shared, x, y, z))
        for refs in sorted(rows):
            f.write(struct.pack(f"<I{len(refs)}I", len(refs), *refs))
    return len(rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("romfs")
    ap.add_argument("out")
    ap.add_argument("--jobs", type=int, default=6)
    args = ap.parse_args()
    out = os.path.realpath(args.out)
    if out.startswith(REPO + os.sep) and not out.startswith(os.path.join(REPO, "private") + os.sep):
        raise SystemExit("the output is the game's code: inside the repository it must be under private/")
    archives = sorted(glob.glob(os.path.join(glob.escape(args.romfs), "Archive", "*.bea")))
    if not archives:
        raise SystemExit(f"no Archive/*.bea in {args.romfs}")
    folder = os.path.join(out, "bezel")
    os.makedirs(folder, exist_ok=True)
    written, programs, stats, bad = set(), set(), collections.Counter(), []
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool, \
            open(os.path.join(folder, "manifest.tsv"), "w", newline="\n") as manifest:
        manifest.write("id\tstage\tcode_off\tcode_size\tctrl_off\tctrl_size\tprogram_start\tprogram_bytes\tconst_off\t"
                       "const_size\tcode_sha1_16\tcode_file\tctrl_file\n")
        for found, progs, st, problems in pool.map(scan, [(a, 0) for a in archives], chunksize=4):
            programs |= progs
            stats += st
            bad += problems
            for digest, (code, ctrl, row) in found.items():
                if digest in written:
                    continue
                written.add(digest)
                names = f"code_{digest}.bin", f"ctrl_{hashlib.sha1(ctrl).hexdigest()[:16]}.bin"
                for n, b in zip(names, (code, ctrl)):
                    with open(os.path.join(folder, n), "wb") as f:
                        f.write(b)
                manifest.write(row + "\t" + "\t".join(names) + "\n")
    n = write_catalog(os.path.join(out, "shader_programs.bin"), programs)
    kinds = ", ".join(f"{stats[k]:,} {k}" for k in containers.STAGES if stats[k])
    print(f"{len(archives)} archives, {stats['files']:,} shader files, stages: {kinds}")
    print(f"{len(written):,} distinct code blocks, {n:,} programs, {len(bad)} problems")
    for b in bad[:10]:
        print("  " + b)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
