# Super Mario Party Jamboree: PC recompilation

A static recompilation of *Super Mario Party Jamboree* (Nintendo Switch) to native PC code. The game's AArch64 code is
translated ahead of time to C++ and built with a normal compiler; a runtime written for this port stands in for the
console's kernel, services and graphics driver (NVN on Vulkan).

**Status: early.** The first Linux version is in [Releases](../../releases). A whole party on Mega Wiggler's Tree Party,
its ten turns with their minigames up to the results, was played by scripts (parts of it fast-forwarded), without a
crash. The other six boards start and play their first turn, and all 112 minigames run, also without a crash. The other
modes (Minigame Bay, Koopathlon, Bowser Kaboom Squad, Paratroopa flight, the workshop and the rhythm kitchen) start and
were run for about a minute each. Most of that was checked from still pictures: whole parties on the other boards, those
modes to their end, and playing with a real controller are untested.

Beyond the console's picture there are higher internal resolutions, sharper shadows, widescreen (21:9, 32:9, 16:10) and
more than 60 frames per second at the right speed (20 of the 112 minigames stay at 60).

## No game files here

This repository holds no code, data or keys from the game, and none will be accepted. You need your own copy: a dump of
the game you own with its update, already extracted to `exefs/` and `romfs/`. The project does not say how to get one,
and does not include tools that decrypt it.

- Title `0100965017338000`, update 2.3.0 (`v458752`). Other versions are not supported.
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
python3 tools/setup_game.py setup --exefs /path/to/exefs --romfs /path/to/romfs --jobs 16
NX_DATA_ROOT=private/jamboree private/jamboree/build/jamboree --play
```

`setup_game.py` does everything your copy needs: it reads the executable, links the RomFS, translates the shaders (tell
it where the translator is with `NX_SPIRV_HARNESS`), draws the button font, builds FFmpeg, recompiles the game and
compiles it. It skips what is already done, so run it again after updating. The first time takes a good while, nearly all of
it compiling. To build only the program afterwards: `JOBS=16 tools/build.sh`.

The movies need an FFmpeg with an H.264 decoder. `tools/build_ffmpeg.sh`, which the setup runs, downloads and builds a
small LGPL one (it checks the archives' hashes); without it the system's FFmpeg is used, which on some distributions has
no H.264.

The unit tests need no game files: configure with `-DNX_TESTS=ON`, build and run `ctest`.

## The Linux package

```sh
tools/linux/translator.sh   # the shader translator, with the .NET 10 SDK
tools/linux/appimage.sh     # build/dist/smp-recomp-<version>-x86_64.AppImage, with podman
```

The AppImage holds the program and everything the setup needs (recompiler, translator, compiler, Python), and nothing of
the game: the first start asks for your `exefs` and `romfs` folders and builds the game on your machine, in
`~/.local/share/smp-recomp`. It needs x86-64, glibc 2.35 or later, a Vulkan 1.3 GPU and about 11 GB free (6 GB if the
RomFS is used where it is). `tools/pack_release.py check` refuses a package with anything of the game in it.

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
