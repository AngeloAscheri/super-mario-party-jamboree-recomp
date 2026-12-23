# Linux (x86-64)

The platform this port is developed on: `runtime/src/platform_linux.cpp` (SDL3 window, input, audio and Vulkan surface,
on Wayland or X11). Tested on Bazzite (Fedora 45, building in a distrobox) with a Radeon and Mesa RADV.

## What it needs

- To build: Clang, lld, CMake, Ninja, SDL3 and Vulkan's loader and headers (development packages), glslang, Python 3 with
  `capstone`, `lz4`, `zstandard` and `fonttools`.
- To run: a CPU with AVX2 (x86-64-v3) for the game's code and a Vulkan 1.3 driver. A session uses about 3 GB of RAM.

The README has the two commands. `tools/setup_game.py --help` lists the steps, each of which is skipped when it is done.
Use at most (RAM in GB) / 2 for `--jobs` and `JOBS`.

## Run

```sh
NX_DATA_ROOT=private/jamboree NX_LOG=private/nx.log private/jamboree/build/jamboree --play
```

Without `--play` the launcher opens first. Settings are `NX_<KEY>` environment variables (`NX_FULLSCREEN=1`, `NX_MUTE=1`,
`NX_HEADLESS=1`...; [nvn/SWITCHES.md](nvn/SWITCHES.md) has the ones for debugging) or the menu: F1, or Minus + Plus on a
controller. F11 toggles fullscreen. Keyboard: WASD or arrows, Space A, Shift B, J X, K Y, Q/E L/R, Z/C ZL/ZR, Enter +,
Esc -; the first SDL gamepad is player 1.

## Notes

- **Memory guard** reads `RssAnon + VmSwap` from `/proc/self/status`; it leaves out the GPU driver's mappings.
- **Address space.** The guest's ranges (modules at 0x40_0000_0000, heap 0x50, alias 0x58, stacks 0x68) are reserved with
  `MAP_FIXED_NOREPLACE`. The executable is linked `-no-pie`, so it loads at 0x40_0000.
- 128-bit compare and exchange needs CMPXCHG16B, hence `-march=x86-64-v3`: without it the recompiled code calls
  libatomic.
- `plat::profile` is not implemented: use `perf`.
