# Super Mario Party Jamboree: PC recompilation

A static recompilation of *Super Mario Party Jamboree* (Nintendo Switch) to native PC code. The game's AArch64 code is
translated ahead of time to C++ and built with a normal compiler; a runtime written for this port stands in for the
console's kernel, services and graphics driver (NVN on Vulkan).

**Status: early.** The opening, the title screen, the Party Plaza, the island map and a first turn on Mega Wiggler's
Tree Party run at 60 fps on the development machine, up to the practice round of a minigame, and a party can be saved
and continued. Everything past that is untested: finishing a minigame, later turns, the other boards and modes. There
are no downloads.

## No game files here

This repository holds no code, data or keys from the game, and none will be accepted. You need your own copy: a dump of
the game you own with its update, already extracted to `exefs/` and `romfs/`. The project does not say how to get one,
and does not include tools that decrypt it.

- Title `0100965017338000`, update `v458752`. Other versions are not supported.
- Everything made from the game stays in `private/`, which git ignores.

The port is offline: it opens no connection to Nintendo or to anyone else.

## Platforms

Development is on Linux x86-64 with AMD graphics (Mesa RADV). The base this port started from also runs on Windows,
macOS and Android, and that code is still here, but nobody is testing it for this game. If you want to take one of
those platforms on, you are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md).

## Building

You need Clang, CMake, Ninja, Python 3 with `capstone`, `lz4` and `zstandard`, and the .NET 10 SDK for the shader
translator ([docs/nvn/TRANSLATOR.md](docs/nvn/TRANSLATOR.md)). Allow about 16 GB of RAM.

```sh
mkdir -p private/jamboree/extract && ln -s /path/to/dump private/jamboree/dump      # dump/exefs, dump/romfs
ln -s ../dump/exefs private/jamboree/exefs; ln -s ../../dump/romfs private/jamboree/extract/romfs

python3 tools/recompile.py --dump private/jamboree/dump --out private/jamboree/gen --jobs 16    # game code -> C++
python3 tools/maxwell/extract_bezel_shaders.py private/jamboree/extract/romfs private/jamboree/shaders_extracted
spirv_harness --batch private/jamboree/shaders_extracted --out private/jamboree/spirv --jobs 8 --no-val
tools/build_ffmpeg.sh                                                                # the movies' H.264 decoder
JOBS=16 tools/build.sh                                                               # program and game library
```

The movies need an FFmpeg with an H.264 decoder. `tools/build_ffmpeg.sh` downloads and builds a small LGPL one (it
checks the archives' hashes); without it the system's FFmpeg is used, which on some distributions has no H.264.

Not covered here yet: the button font and the table of shader programs. One setup script for all of it is planned.

## How it works

| Part | Where |
|---|---|
| Recompiler (AArch64 to C++) | `recomp/`, [docs/RECOMP.md](docs/RECOMP.md) |
| Runtime: kernel, services, audio, input | `runtime/src/`, [docs/RUNTIME.md](docs/RUNTIME.md) |
| Graphics: NVN on Vulkan | `runtime/src/nvn/`, [docs/NVN.md](docs/NVN.md) |
| Shaders (Maxwell to SPIR-V, offline) | `tools/maxwell/` |
| What is particular to this game | `games/jamboree/` |

The game is 142 modules: `main`, `sdk`, `subsdk0` and 139 NROs, one per board, minigame and menu, which it loads and
unloads as it goes. Each one is recompiled for an address of its own, so loading one is a matter of switching it on.

## Credits

The recompiler and the runtime come from [SuperWonders](https://github.com/vfjoo888/SuperWonders) (MIT), taken once at
commit `1567e71f`; this is an independent project and problems here are not theirs. Shader translation is done by
Ryujinx's translator (MIT). The rest is in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Not affiliated with or endorsed by Nintendo. Super Mario Party Jamboree is a trademark of Nintendo.
