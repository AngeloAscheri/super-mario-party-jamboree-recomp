#!/usr/bin/env python3
"""The Linux package's folder (an AppDir), for tools/linux/package.sh: the program, ready made, and game-build/, what the
player's PC needs to set the game up from their own files (tools/setup_game.py). Nothing of the game goes in, and
`check` refuses the package if anything of it, or of the machine that packed it, did.

    pack_release.py pack --build DIR --out APPDIR --toolchain DIR --python DIR --translator DIR --ffmpeg DIR --font FILE
    pack_release.py check APPDIR

usr/bin/jamboree{,-launcher}, jamboree_runtime_v{2,3}.so     the program (the launcher is the same file by another name)
usr/bin/lib/                                                FFmpeg (LGPL, tools/build_ffmpeg.sh): shared, replaceable
usr/bin/game-build/                                         laid out like the repository: tools/, recomp/, games/,
                                                            runtime/, with toolchain/, python/, translator/ and fonts/
usr/share/licenses/smp-recomp/                              the licences of all of it
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME = "jamboree"
KIT_FILES = ["tools/setup_game.py", "tools/gamebuild.py", "tools/recompile.py", "tools/nso2bin.py", "tools/bea.py",
             "tools/fonts/make_button_font.py", "tools/maxwell/*.py", "recomp/*.py", "games/jamboree/hooks.txt",
             "runtime/include/nx/cpu.h", "runtime/include/nx/gamelib.h", "runtime/include/nx/hook.h",
             "runtime/include/nx/module.h", "runtime/src/gamelib_entry.cpp"]
LICENSES = {"LICENSE": "smp-recomp", "THIRD_PARTY_NOTICES.md": "THIRD_PARTY_NOTICES.md",
            "third_party/imgui/LICENSE.txt": "imgui", "third_party/fsr1/LICENSE.txt": "fsr1",
            "third_party/fonts/Nunito/OFL.txt": "font-nunito", "third_party/fonts/NotoFallback/OFL-Sans.txt": "font-noto-sans",
            "third_party/fonts/NotoFallback/OFL-Arabic.txt": "font-noto-arabic",
            "third_party/fonts/NotoFallback/OFL-JP.txt": "font-noto-jp", "third_party/fonts/NotoFallback/OFL-KR.txt": "font-noto-kr",
            "third_party/fonts/NotoFallback/OFL-SC.txt": "font-noto-sc",
            "runtime/src/nvn/LICENSE-ultrawide.txt": "ultrawide"}


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def pack(a):
    bin_dir, licenses = os.path.join(a.out, "usr", "bin"), os.path.join(a.out, "usr", "share", "licenses", "smp-recomp")
    kit = os.path.join(bin_dir, "game-build")
    shutil.rmtree(a.out, ignore_errors=True)
    for name in (GAME, f"{GAME}_runtime_v2.so", f"{GAME}_runtime_v3.so"):
        copy(os.path.join(a.build, name), os.path.join(bin_dir, name))
    copy(os.path.join(a.build, GAME), os.path.join(bin_dir, f"{GAME}-launcher"))
    copy(os.path.join(ROOT, "VERSION"), os.path.join(bin_dir, "VERSION"))
    for lib in ("libavcodec", "libavutil", "libswscale"):
        soname = [f for f in glob.glob(os.path.join(a.ffmpeg, "lib", lib + ".so.*")) if re.search(r"\.so\.\d+$", f)]
        copy(os.path.realpath(soname[0]), os.path.join(bin_dir, "lib", os.path.basename(soname[0])))
    for pattern in KIT_FILES:
        found = glob.glob(os.path.join(ROOT, pattern))
        if not found:
            raise SystemExit(f"{pattern}: not found")
        for f in found:
            copy(f, os.path.join(kit, os.path.relpath(f, ROOT)))
    for src, name in ((a.toolchain, "toolchain"), (a.python, "python"), (a.translator, "translator")):
        shutil.copytree(src, os.path.join(kit, name), symlinks=True, ignore=shutil.ignore_patterns("*.pdb", "__pycache__"))
    copy(a.font, os.path.join(kit, "fonts", "DejaVuSans.ttf"))
    for src, name in LICENSES.items():
        copy(os.path.join(ROOT, src), os.path.join(licenses, name))
    copy(os.path.join(a.ffmpeg, "COPYING.LGPLv2.1"), os.path.join(licenses, "ffmpeg-LGPLv2.1"))
    for tier, name in ((2, "kit-id-v2.txt"), (3, "kit-id.txt")):
        made = subprocess.run([os.path.join(kit, "python", "bin", "python3"), "-I", "-B", os.path.join(kit, "tools", "gamebuild.py"),
                               "id", "--tier", str(tier)], capture_output=True, text=True, check=True).stdout
        with open(os.path.join(kit, name), "w") as f:
            f.write(made)
    return 0


# Game files and keys by name; the recompiler's output (as tools/check_content.py) by content.
GAME_FILE = re.compile(r"(^|/)(main|sdk|subsdk\d|main\.npdm|romfs|exefs)(/|$)|\.(nso|nro|nca|nsp|xci|npdm|keys|bea|bntx|bnsh|spv)$|"
                       r"lib\w+_game\.so$", re.I)
GENERATED = re.compile(rb"void \w+_[0-9a-f]{8}\(nx::CPU& NX_RESTRICT c\) \{\n|main_[0-9a-f]{8}\0")


def check(folder):
    """No game file, no code made from it, and no path of the machine that packed it."""
    home = os.environ.get("PACK_HOME", "")  # the packer's home folder (the container has another: package.sh passes it)
    homes = [h.rstrip("/") + "/" for h in {home, os.path.expanduser("~")} if len(h) > 1 and h != "/root"]
    needles = [h.encode(e) for h in homes for e in ("utf-8", "utf-16-le")]
    problems, count, size = [], 0, 0
    for base, _, files in os.walk(folder):
        for name in files:
            path = os.path.join(base, name)
            rel = os.path.relpath(path, folder)
            if os.path.islink(path):
                if os.path.isabs(os.readlink(path)):
                    problems.append(f"{rel}: a link to {os.readlink(path)}")
                continue
            with open(path, "rb") as f:
                data = f.read()
            count, size = count + 1, size + len(data)
            third_party = re.search(r"game-build/(toolchain|python)/", rel)
            if GAME_FILE.search(rel) and not third_party:
                problems.append(f"{rel}: looks like a game file")
            if GENERATED.search(data):
                problems.append(f"{rel}: holds code made from the game")
            problems += [f"{rel}: holds the path {n!r}" for n in needles if n in data]
    if problems:
        print("this package must not ship:\n  " + "\n  ".join(problems[:40]))
        return 1
    print(f"{folder}: {count} files, {size >> 20} MB, nothing of the game or of this machine")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pack")
    for name in ("build", "out", "toolchain", "python", "translator", "ffmpeg", "font"):
        p.add_argument("--" + name, required=True)
    sub.add_parser("check").add_argument("folder")
    a = ap.parse_args()
    return pack(a) if a.cmd == "pack" else check(a.folder)


if __name__ == "__main__":
    sys.exit(main())
