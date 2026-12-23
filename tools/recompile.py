#!/usr/bin/env python3
"""Recompile every module of the game to C++: main, sdk, subsdk0 and the NROs the game loads while it runs
(romfs:/nro/NX_Release/*.nro: one per board, minigame and menu).

    recompile.py --dump DIR --out DIR [--jobs N] [--only NAME ...]

DIR of --dump holds exefs/ and romfs/. Each module goes to <out>/<name>/, and <out>/modules.cpp lists them all for
the runtime. An NRO is position independent on the console, where nn::ro picks a random address; here each one has an
address of its own (nro_base), so its code is compiled for it like main's.
"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXED = {"main": 0x4000000000, "sdk": 0x4010000000, "subsdk0": 0x4018000000}  # each fits before the next
HOOKS = os.path.join(ROOT, "games", "jamboree", "hooks.txt")
NRO_BASE, NRO_SLOT = 0x4040000000, 0x1000000  # 16 MiB each (runtime/include/nx/runtime.h kModuleSlot)


def modules(dump):
    """[(name, file, base)], the NROs in name order after the fixed ones."""
    out = [(n, os.path.join(dump, "exefs", n), b) for n, b in FIXED.items()]
    folder = os.path.join(dump, "romfs", "nro", "NX_Release")
    names = sorted(f[:-4] for f in os.listdir(folder) if f.endswith(".nro"))
    for k, n in enumerate(names):
        if not re.fullmatch(r"\w+", n):
            raise SystemExit(f"unexpected module name {n!r}")
        out.append(("nro_" + n, os.path.join(folder, n + ".nro"), NRO_BASE + k * NRO_SLOT))
    return out


def write_list(path, mods):
    names = [n for n, _, _ in mods]
    text = "// Written by tools/recompile.py: every recompiled module.\n#include <nx/module.h>\n\n"
    text += "".join(f"extern const nx::ModuleInfo nx_module_{n};\n" for n in names)
    text += "\nextern const nx::ModuleInfo* const nx_modules[] = {\n"
    text += "".join(f"    &nx_module_{n},\n" for n in names) + "};\n"
    text += f"extern const size_t nx_module_count = {len(names)};\n"
    if not os.path.exists(path) or open(path).read() != text:
        with open(path, "w") as f:
            f.write(text)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dump", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    ap.add_argument("--only", nargs="*")
    args = ap.parse_args()
    mods = modules(args.dump)
    os.makedirs(args.out, exist_ok=True)
    todo = [m for m in mods if not args.only or m[0] in args.only]
    todo.sort(key=lambda m: -os.path.getsize(m[1]))
    start, failed, unhandled = time.time(), [], 0

    def one(mod):
        name, path, base = mod
        jobs = {"main": 8, "sdk": 4, "subsdk0": 2}.get(name, 1)
        return name, subprocess.run([sys.executable, "-m", "recomp", path, os.path.join(args.out, name), "--name", name,
                                     "--base", hex(base), "--jobs", str(jobs), "--hooks", HOOKS], cwd=ROOT, capture_output=True, text=True)

    # main's workers count too, so fewer modules than jobs run at once.
    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs - 7)) as pool:
        for name, r in pool.map(one, todo):
            if r.returncode:
                failed.append(name)
                print(f"{name}: FAILED\n{r.stderr[-2000:]}")
                continue
            tail = r.stdout[r.stdout.index("done:"):].strip().splitlines()
            n = int(re.search(r"unhandled (\d+)", tail[0]).group(1))
            unhandled += n
            if n or args.only or not name.startswith("nro_"):
                print(f"{name}: {tail[0]}" + "".join(f"\n    {t.strip()}" for t in tail[1:]))
    if not args.only:
        write_list(os.path.join(args.out, "modules.cpp"), mods)
    print(f"{len(todo) - len(failed)} of {len(todo)} modules, {unhandled} unhandled instructions, {time.time() - start:.0f} s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
