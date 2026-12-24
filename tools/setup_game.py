#!/usr/bin/env python3
"""Everything the port needs from your own copy of the game, in one go.

    setup_game.py setup --exefs DIR --romfs DIR [--data-root DIR] [--romfs-mode link|copy] [--jobs N] [--skip-code]
    setup_game.py check --exefs DIR --romfs DIR [--data-root DIR]      exit 0: ready, 10: needs setup (says why)

DIR of --exefs holds main, sdk, subsdk0 and main.npdm; --romfs is the game's RomFS with the update applied. What it
makes goes in the data root (private/jamboree). Each step is skipped while its inputs and tools stay the same
(<data root>/setup-state.txt):

    analysis   main, sdk and subsdk0 as flat images                        -> analysis/
    romfs      the RomFS, linked, or copied with --romfs-mode copy         -> extract/romfs
    shaders    the game's shaders, found and translated to SPIR-V          -> spirv/, shader_programs.bin
    font       the controller-button font, drawn over a system font        -> fonts/
    ffmpeg     a small FFmpeg for the movies (tools/build_ffmpeg.sh; it downloads the source)
    code       the game's code recompiled and compiled                     -> private/jamboree/{gen,build}

In a checkout, run it inside the development container (tools/build.sh says how); the shader translator is
NX_SPIRV_HARNESS, or a build of tools/maxwell/spirv_harness (docs/nvn/TRANSLATOR.md). A release (tools/pack_release.py)
carries this file and all it needs in game-build/, laid out like the repository, with a translator, a compiler, a Python
and a font: there FFmpeg is already beside the program, and the game's code goes to <data root>/game/ (tools/gamebuild.py).
Progress: "progress <0..1> <what>" lines, which the launcher reads.
"""
import argparse
import glob
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(ROOT, "tools")
MAXWELL = os.path.join(TOOLS, "maxwell")
EXIT_NEEDS_SETUP = 10
PROGRAM_ID = 0x0100965017338000
MAIN_ID = "D70CE1726C979E45ED4200E9C2B23B2A258FDC18"  # update v458752 (runtime/src/launcher/game_version.cpp too)
ROMFS_MODULE, ROMFS_MODULE_ID = "mgInst.nro", "A4CC4D6F7DEE6F839B3FBE2BE1E430959A914239"
MODULES = ("main", "sdk", "subsdk0")
KIT = os.path.isdir(os.path.join(ROOT, "toolchain"))  # a release's game-build/, not a checkout
STEPS = (("analysis", 0.01), ("romfs", 0.04), ("shaders", 0.20), ("font", 0.01), ("ffmpeg", 0.04), ("code", 0.70))
if KIT:
    STEPS = (("analysis", 0.01), ("romfs", 0.05), ("shaders", 0.20), ("font", 0.01), ("code", 0.73))
# Free space each step takes, in MB, with some to spare. The RomFS counts when it is copied.
SPACE = {"analysis": 100, "romfs": 5700, "shaders": 1200, "font": 10, "code": 3500}


def say(fraction, what):
    print(f"progress {min(1.0, max(0.0, fraction)):.4f} {what}", flush=True)


def digest(paths, *extra):
    h = hashlib.sha256("\0".join(extra).encode())
    for p in paths:
        h.update(os.path.basename(p).encode() + b"\0")
        with open(p, "rb") as f:
            h.update(f.read())
    return h.hexdigest()[:32]


def build_id(path, magic, at):
    """The build id of an NSO (magic at 0) or an NRO (magic at 0x10)."""
    try:
        with open(path, "rb") as f:
            head = f.read(0x60)
    except OSError:
        return None
    return head[0x40:0x54].hex().upper() if len(head) == 0x60 and head[at:at + 4] == magic else None


def system_font():
    own = os.path.join(ROOT, "fonts", "DejaVuSans.ttf")  # a release's
    if os.path.isfile(own):
        return own
    found = []
    if shutil.which("fc-match"):
        r = subprocess.run(["fc-match", "--sort", "--format=%{file}\n", "DejaVu Sans"], capture_output=True, text=True)
        found = r.stdout.splitlines()
    found += ["/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
              "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf"]
    for p in found:
        if p.lower().endswith(".ttf") and os.path.isfile(p):
            with open(p, "rb") as f:
                if f.read(4) in (b"\0\1\0\0", b"true"):
                    return p
    return None


def translator():
    own = os.path.join(ROOT, "translator", "spirv_harness")
    if KIT and os.path.isfile(own):
        return [own]
    exe = os.environ.get("NX_SPIRV_HARNESS")
    if exe and os.path.isfile(exe):
        return ["dotnet", exe] if exe.endswith(".dll") else [exe]
    dll = os.path.join(ROOT, "private", "build", "spirv_harness", "bin", "Release", "net10.0", "spirv_harness.dll")
    return ["dotnet", dll] if os.path.isfile(dll) and shutil.which("dotnet") else None


class Setup:
    def __init__(self, a):
        self.exefs, self.romfs = os.path.abspath(a.exefs), os.path.abspath(a.romfs)
        self.data = os.path.abspath(a.data_root or os.path.join(ROOT, "private", "jamboree"))
        self.work = os.path.join(ROOT, "private", "jamboree")  # a checkout's generated code and its build: always here
        self.state_path = os.path.join(self.data, "setup-state.txt")
        self.mode, self.jobs = getattr(a, "romfs_mode", "link"), getattr(a, "jobs", 1)
        self.skip = {"code"} if getattr(a, "skip_code", False) else set()

    def path(self, *parts):
        return os.path.join(self.data, *parts)

    def check_inputs(self):
        npdm = os.path.join(self.exefs, "main.npdm")
        if os.path.isfile(npdm):
            with open(npdm, "rb") as f:
                d = f.read()
            at = d.find(b"ACI0")
            if at >= 0 and struct.unpack_from("<Q", d, at + 0x10)[0] != PROGRAM_ID:
                raise SystemExit("error: that ExeFS is of another game")
        for m in MODULES:
            if not build_id(os.path.join(self.exefs, m), b"NSO0", 0):
                raise SystemExit(f"error: {self.exefs} has no {m} (an ExeFS holds main, sdk and subsdk0)")
        if build_id(os.path.join(self.exefs, "main"), b"NSO0", 0) != MAIN_ID:
            raise SystemExit("error: that ExeFS is of another version; the supported one is the update 2.3.0 (v458752)")
        module = build_id(os.path.join(self.romfs, "nro", "NX_Release", ROMFS_MODULE), b"NRO0", 0x10)
        if not module:
            raise SystemExit(f"error: {self.romfs} is not this game's RomFS (no nro/NX_Release/{ROMFS_MODULE})")
        if module != ROMFS_MODULE_ID:
            raise SystemExit("error: that RomFS is of another version: it must be the base game's with the update "
                             "v458752 applied")

    def ids(self):
        """What each step depends on. The inputs are one known version, so its build ids stand for them."""
        game = MAIN_ID + ROMFS_MODULE_ID
        recomp = sorted(glob.glob(os.path.join(ROOT, "recomp", "*.py")))
        if KIT:
            sys.path.insert(0, TOOLS)  # (python -I leaves the script's folder out)
            import gamebuild
            code = gamebuild.kit_id(gamebuild.cpu_tier()) + MAIN_ID
        else:
            code = digest(recomp + [os.path.join(TOOLS, "recompile.py"),
                                    os.path.join(ROOT, "games", "jamboree", "hooks.txt")], game)
        ids = {
            "analysis": digest([os.path.join(TOOLS, "nso2bin.py")], game),
            "romfs": digest([], os.path.realpath(self.romfs) if self.mode == "link" else game, self.mode),
            "shaders": digest(sorted(glob.glob(os.path.join(MAXWELL, "*.py"))) + [os.path.join(TOOLS, "bea.py")], game),
            "font": digest([os.path.join(TOOLS, "fonts", "make_button_font.py")] + [f for f in [system_font()] if f]),
            "code": code,
        }
        if not KIT:
            ids["ffmpeg"] = digest([os.path.join(TOOLS, "build_ffmpeg.sh")])
        return ids

    def outputs(self, step):
        return {"analysis": [self.path("analysis", m + ".bin") for m in MODULES],
                "romfs": [self.path("extract", "romfs", "ac.nx.archiveconfig")],
                "shaders": [self.path("shader_programs.bin"), self.path("spirv", "results.tsv")],
                "font": [self.path("fonts", "shared.ttf"), self.path("fonts", "shared_5.ttf")],
                "ffmpeg": [os.path.join(ROOT, "private", "third_party", "ffmpeg", "lib", "libavcodec.so")],
                "code": [self.path("game", "libjamboree_game.so") if KIT else
                         os.path.join(self.work, "build", "jamboree")]}[step]

    def state(self):
        try:
            with open(self.state_path) as f:
                return dict(line.strip().split(" ", 1) for line in f if " " in line)
        except OSError:
            return {}

    def done(self, step, sid):
        s = {**self.state(), step: sid}
        with open(self.state_path + ".tmp", "w") as f:
            f.writelines(f"{k} {v}\n" for k, v in s.items())
        os.replace(self.state_path + ".tmp", self.state_path)

    def needed(self):
        s, ids, out = self.state(), self.ids(), {}
        for step, _ in STEPS:
            missing = [p for p in self.outputs(step) if not os.path.exists(p)]
            if step in self.skip:
                continue
            if missing:
                out[step] = f"no {os.path.relpath(missing[0], self.data)} yet"
            elif s.get(step) != ids[step]:
                out[step] = "not made by this version of the tools"
        return out

    def run(self, cmd, at, share, what, pattern=None):
        """A tool; `pattern` finds "12/345" in its output, for the progress."""
        say(at, what)
        env = dict(os.environ, PYTHONPATH=ROOT, PYTHONUNBUFFERED="1", JOBS=str(self.jobs))
        p = subprocess.Popen(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                             errors="replace")
        tail, last = [], 0.0
        for line in p.stdout:
            tail = (tail + [line])[-40:]
            m = re.search(pattern, line) if pattern else None
            if m and time.time() - last > 0.25:
                last = time.time()
                say(at + share * int(m.group(1)) / max(1, int(m.group(2))), what)
        if p.wait():
            sys.stderr.write("".join(tail))
            raise SystemExit(f"error: {what[0].lower() + what[1:]} failed (exit {p.returncode})")

    def relay(self, cmd, at, share):
        """A tool that writes progress lines of its own."""
        p = subprocess.Popen(cmd, cwd=ROOT, env=dict(os.environ, PYTHONPATH=ROOT, PYTHONUNBUFFERED="1"),
                             stdout=subprocess.PIPE, text=True, errors="replace")
        for line in p.stdout:
            m = re.match(r"progress ([\d.]+) (.*)", line)
            if m:
                say(at + share * float(m.group(1)), m.group(2))
            else:
                print(line, end="", flush=True)
        if p.wait():
            raise SystemExit(p.returncode)

    def check_space(self, todo):
        need = sum(mb for step, mb in SPACE.items() if step in todo and (step != "romfs" or self.mode == "copy"))
        free = shutil.disk_usage(self.data).free >> 20
        if free < need:
            raise SystemExit(f"error: {self.data} has {free / 1024:.1f} GB free and the setup needs {need / 1024:.1f} GB")

    # ---- the steps ----
    def step_analysis(self, at, share):
        os.makedirs(self.path("analysis"), exist_ok=True)
        for m in MODULES:
            self.run([sys.executable, os.path.join(TOOLS, "nso2bin.py"), os.path.join(self.exefs, m),
                      self.path("analysis", m + ".bin")], at, share, "Reading the game's executable")

    def step_romfs(self, at, share):
        dest = self.path("extract", "romfs")
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        if os.path.islink(dest):
            os.unlink(dest)
        elif os.path.isdir(dest) and self.mode == "link":
            raise SystemExit(f"error: {dest} is a folder of its own; remove it to link the RomFS instead")
        if self.mode == "link":
            os.symlink(self.romfs, dest)
            return
        files = [os.path.join(b, f) for b, _, names in os.walk(self.romfs) for f in names]
        total, copied, last = sum(map(os.path.getsize, files)), 0, 0.0
        for src in files:
            out, size = os.path.join(dest, os.path.relpath(src, self.romfs)), os.path.getsize(src)
            if not (os.path.isfile(out) and os.path.getsize(out) == size):
                os.makedirs(os.path.dirname(out), exist_ok=True)
                shutil.copyfile(src, out)
            copied += size
            if time.time() - last > 0.25:
                last = time.time()
                say(at + share * copied / total, f"Copying the game's files ({copied >> 20} of {total >> 20} MB)")

    def step_shaders(self, at, share):
        tool = translator()
        if not tool:
            raise SystemExit("error: no shader translator: set NX_SPIRV_HARNESS or build tools/maxwell/spirv_harness "
                             "(docs/nvn/TRANSLATOR.md)")
        work = self.path("shaders_extracted")
        shutil.rmtree(work, ignore_errors=True)
        self.run([sys.executable, os.path.join(MAXWELL, "extract_bezel_shaders.py"), self.romfs, work, "--jobs",
                  str(self.jobs)], at, share * 0.3, "Finding the game's shaders")
        self.run([sys.executable, os.path.join(MAXWELL, "exefs_shaders.py"), self.path("analysis", "main.bin"),
                  "--extract", os.path.join(work, "exefs")], at + share * 0.25, share * 0.05, "Finding the game's shaders")
        self.run(tool + ["--batch", work, "--out", self.path("spirv"), "--jobs", str(self.jobs), "--no-val"],
                 at + share * 0.3, share * 0.7, "Translating the shaders", r"^\s*(\d+)/(\d+)\s")
        shutil.copyfile(os.path.join(work, "shader_programs.bin"), self.path("shader_programs.bin"))
        if KIT:
            shutil.rmtree(work, ignore_errors=True)

    def step_font(self, at, share):
        base = system_font()
        if not base:
            raise SystemExit("error: no system font to draw the buttons over (install DejaVu Sans or Noto Sans)")
        os.makedirs(self.path("fonts"), exist_ok=True)
        shutil.copyfile(base, self.path("fonts", "shared.ttf"))
        self.run([sys.executable, os.path.join(TOOLS, "fonts", "make_button_font.py"), "--base", base, "--out",
                  self.path("fonts", "shared_5.ttf")], at, share, "Drawing the button font")

    def step_ffmpeg(self, at, share):
        self.run([os.path.join(TOOLS, "build_ffmpeg.sh")], at, share, "Building FFmpeg")

    def step_code(self, at, share):
        dump = self.path("game", "work", "dump") if KIT else os.path.join(self.work, "dump")  # one folder with both
        os.makedirs(dump, exist_ok=True)
        for name, src in (("exefs", self.exefs), ("romfs", self.romfs)):
            link = os.path.join(dump, name)
            if os.path.realpath(link) != os.path.realpath(src):
                if os.path.islink(link):
                    os.unlink(link)
                os.symlink(src, link)
        if KIT:
            self.relay([sys.executable, os.path.join(TOOLS, "gamebuild.py"), "build", "--dump", dump, "--data-root",
                        self.data, "--jobs", str(self.jobs)], at, share)
            return
        self.run([sys.executable, os.path.join(TOOLS, "recompile.py"), "--dump", dump, "--out",
                  os.path.join(self.work, "gen"), "--jobs", str(self.jobs)], at, share * 0.05, "Recompiling the game")
        self.run([os.path.join(TOOLS, "build.sh"), "all"], at + share * 0.05, share * 0.95, "Compiling the game",
                 r"^\[(\d+)/(\d+)\]")

    def setup(self):
        self.check_inputs()
        os.makedirs(self.data, exist_ok=True)
        start, todo, at = time.time(), self.needed(), 0.0
        self.check_space(todo)
        if KIT:
            os.nice(10)  # every core works for a good while: leave the desktop usable
        for step, share in STEPS:
            if step in todo:
                print(f"{step}: {todo[step]}", flush=True)
                getattr(self, "step_" + step)(at, share)
                self.done(step, self.ids()[step])
            at += share
        say(1.0, f"Your game is set up ({time.time() - start:.0f} s)")
        return 0

    def check(self):
        self.check_inputs()
        need = self.needed()
        print("\n".join(f"{s}: {why}" for s, why in need.items()) or "ready")
        return EXIT_NEEDS_SETUP if need else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("setup", "check"):
        p = sub.add_parser(name)
        p.add_argument("--exefs", required=True)
        p.add_argument("--romfs", required=True)
        p.add_argument("--data-root")
        p.add_argument("--romfs-mode", choices=("link", "copy"), default="link")
        if name == "setup":
            p.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) - 1 if KIT else (os.cpu_count() or 2) // 2))
            p.add_argument("--skip-code", action="store_true", help="everything but the game's code")
    a = ap.parse_args()
    s = Setup(a)
    return s.setup() if a.cmd == "setup" else s.check()


if __name__ == "__main__":
    sys.exit(main())
