#!/usr/bin/env python3
"""Builds the game code library on the player's own PC, with what a release carries in game-build/: their copy of the
game is recompiled (tools/recompile.py) and compiled into libjamboree_game.so, which the program loads (nx/gamelib.h).
Nothing of the game ships: this is how the player's files become the game's code. In a checkout, CMake does it
(tools/build.sh). After SuperWonders' tools/gamebuild.py (MIT).

    gamebuild.py build --dump DIR --data-root DIR [--jobs N]    DIR of --dump holds exefs/ and romfs/
    gamebuild.py id [--tier 2|3]                                the id of this build kit

The library goes to <data root>/game/, with build-id.txt beside it: the kit's id (recompiler, hooks, headers, compiler
and flags), the game's version and the CPU it was built for (x86-64-v2 or v3). The generated C++ and the objects (about
2.5 GB) are made in <data root>/game/work and removed after a good build; after an interrupted one, what was compiled is
used again. Progress: "progress <0..1> <what>" lines.
"""
import argparse
import concurrent.futures
import glob
import hashlib
import os
import shutil
import subprocess
import sys
import time

GAME = "jamboree"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))  # game-build/, laid out like the repository
LIB = f"lib{GAME}_game.so"
INCLUDE = os.path.join(ROOT, "runtime", "include")
ENTRY = os.path.join(ROOT, "runtime", "src", "gamelib_entry.cpp")
TOOLCHAIN = os.path.join(ROOT, "toolchain")
# What CMakeLists.txt gives game_code and jamboree_game: keep them in step.
CXXFLAGS = ["-O2", "-DNDEBUG", "-std=gnu++20", "-w", "-fPIC", "-fvisibility=hidden", "-fno-semantic-interposition"]
LDFLAGS = ["-shared", "-Wl,-Bsymbolic", "-Wl,--no-undefined"]


def progress(fraction, what):
    print(f"progress {max(0.0, min(1.0, fraction)):.4f} {what}", flush=True)


def compiler():
    own = os.path.join(TOOLCHAIN, "bin", "clang++")
    return own if os.path.isfile(own) else shutil.which("clang++")


def cpu_tier():
    """2 or 3: x86-64-v2 or v3, as the program itself finds it (runtime/src/cpu_dispatch.c), so both agree."""
    code = subprocess.run([os.path.join(os.path.dirname(ROOT), GAME), "--nx-cpu-tier"], timeout=20).returncode
    if code not in (102, 103):
        raise SystemExit("error: this CPU lacks features the game needs (x86-64-v2: SSE4.2 and POPCNT)")
    return code - 100


def flags(tier):
    return CXXFLAGS + [f"-march=x86-64-v{tier}", f"-DNX_CPU_TIER={tier}"]


def sysroot():
    """The kit's own glibc and libstdc++ headers and link files, so that the player needs no compiler installed."""
    root = os.path.join(TOOLCHAIN, "sysroot")
    return [f"--sysroot={root}", f"--gcc-toolchain={root}/usr"] if os.path.isdir(root) else []


def kit_id(tier):
    files = sorted(glob.glob(os.path.join(glob.escape(ROOT), "recomp", "*.py")))
    files += [os.path.join(INCLUDE, "nx", h) for h in ("cpu.h", "gamelib.h", "hook.h", "module.h")]
    files += [ENTRY, os.path.join(ROOT, "tools", "recompile.py"), os.path.join(ROOT, "games", GAME, "hooks.txt"),
              os.path.abspath(__file__)]
    h = hashlib.sha256()
    for path in files:
        with open(path, "rb") as f:
            h.update(os.path.basename(path).encode() + b"\0" + f.read().replace(b"\r\n", b"\n"))
    version = subprocess.run([compiler(), "--version"], capture_output=True, text=True, check=True).stdout
    h.update("\0".join(flags(tier) + LDFLAGS + version.splitlines()[:1]).encode())
    return h.hexdigest()[:32]


def run_jobs(asked):
    """No more compilers at once than the free memory holds: the largest take about 0.5 GB."""
    try:
        with open("/proc/meminfo") as f:
            free = next(int(line.split()[1]) for line in f if line.startswith("MemAvailable:")) // 1024
    except (OSError, StopIteration):
        return asked
    return max(1, min(asked, free // 700))


def build(a):
    start, tier, cxx = time.time(), cpu_tier(), compiler()
    if not cxx:
        raise SystemExit("error: no C++ compiler: this package lacks game-build/toolchain")
    game = os.path.join(os.path.abspath(a.data_root), "game")
    work = os.path.join(game, "work")
    gen, obj, stamp = os.path.join(work, "gen"), os.path.join(work, "obj"), os.path.join(work, "kit-id.txt")
    os.makedirs(work, exist_ok=True)
    kid = kit_id(tier)
    if not os.path.isfile(stamp) or open(stamp).read() != kid:  # another kit's objects cannot be used again
        shutil.rmtree(obj, ignore_errors=True)
        with open(stamp, "w") as f:
            f.write(kid)
    jobs = run_jobs(a.jobs)

    progress(0.0, "Recompiling the game")
    r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "recompile.py"), "--dump", a.dump, "--out", gen,
                        "--jobs", str(jobs)], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        sys.stderr.write(r.stdout[-4000:])
        raise SystemExit("error: recompiling the game failed")

    units = [(ENTRY, os.path.join(obj, "gamelib_entry.o"), [f'-DNX_GAME_NAME="{GAME}"']),
             (os.path.join(gen, "modules.cpp"), os.path.join(obj, "modules.o"), [])]
    for src in sorted(glob.glob(os.path.join(glob.escape(gen), "*", "*.cpp"))):
        module, name = src.split(os.sep)[-2:]
        units.append((src, os.path.join(obj, module, name[:-4] + ".o"), []))
    for _, out, _ in units:
        os.makedirs(os.path.dirname(out), exist_ok=True)
    todo = [u for u in units if not os.path.isfile(u[1]) or os.path.getmtime(u[1]) < os.path.getmtime(u[0])]
    todo.sort(key=lambda u: -os.path.getsize(u[0]))  # the longest first, so that none is left alone at the end
    command = [cxx, *flags(tier), *sysroot(), f"-I{INCLUDE}"]

    def compile_one(unit):
        src, out, extra = unit
        r = subprocess.run([*command, *extra, "-c", src, "-o", out + ".tmp"], capture_output=True, text=True)
        if r.returncode:
            return f"{os.path.basename(src)} (exit {r.returncode})\n{r.stderr[-3000:]}"
        os.replace(out + ".tmp", out)
        return None

    total, done, last = max(1, sum(os.path.getsize(u[0]) for u in todo)), 0, 0.0
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        running = {pool.submit(compile_one, u): os.path.getsize(u[0]) for u in todo}
        for n, job in enumerate(concurrent.futures.as_completed(running), 1):
            if job.result():
                pool.shutdown(cancel_futures=True)
                sys.stderr.write(job.result())
                raise SystemExit("error: compiling the game failed")
            done += running[job]
            if time.time() - last > 0.25:
                last = time.time()
                progress(0.06 + 0.90 * done / total, f"Compiling the game ({n} of {len(todo)})")

    progress(0.97, "Linking the game")
    listing, made = os.path.join(work, "objects.rsp"), os.path.join(work, LIB)
    with open(listing, "w") as f:
        f.writelines('"' + out.replace("\\", "\\\\").replace('"', '\\"') + '"\n' for _, out, _ in units)
    link = [cxx, *LDFLAGS, *sysroot(), "-fuse-ld=lld", "-o", made, "@" + listing]
    r = subprocess.run(link, capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(r.stderr[-4000:])
        raise SystemExit("error: linking the game failed")
    os.replace(made, os.path.join(game, LIB))
    with open(os.path.join(game, "build-id.txt"), "w") as f:
        f.write(f"kit {kid}\nversion {a.version}\ncpu v{tier}\n")
    shutil.rmtree(work, ignore_errors=True)
    progress(1.0, f"The game's code is built ({time.time() - start:.0f} s)")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("build")
    p.add_argument("--dump", required=True)
    p.add_argument("--data-root", required=True)
    p.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 1))
    p.add_argument("--version", default="2.3.0")
    sub.add_parser("id").add_argument("--tier", type=int, choices=(2, 3))
    a = ap.parse_args()
    if a.cmd == "build":
        return build(a)
    print(kit_id(a.tier or cpu_tier()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
