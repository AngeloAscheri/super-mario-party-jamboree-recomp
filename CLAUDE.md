# smp-recomp

Static recompilation of Super Mario Party Jamboree (Switch, 0100965017338000 v458752) to PC. Linux + AMD first.

- Game content, and anything generated from it, only under `private/` (gitignored). Never commit it.
- Build inside a container with Clang, CMake and Ninja: `JOBS=16 tools/build.sh [target]` (log it to
  `private/build.log`; the whole game takes many minutes, the runtime alone well under one).
- After changing `recomp/`: `tools/recompile.py` (35 s, rewrites only files that changed), then build (all, or `jamboree_game`:
  the target `jamboree` is only the program and the runtime), then
  `tests/difftest.py`.
- Run without a window: `NX_HEADLESS=1 NX_MUTE=1 NX_DATA_ROOT=private/jamboree NX_LOG=... build/jamboree --play`.
- Layout: `recomp/` recompiler, `runtime/` kernel, services and NVN on Vulkan, `games/jamboree/` hooks for this game,
  `tools/` offline tools. Code comes from SuperWonders 1567e71f: comments that mention Wonder describe where a behaviour
  was first seen, not this game.
- Modules: main 0x4000000000, sdk 0x4010000000, subsdk0 0x4018000000, NROs from 0x4040000000, one 16 MiB slot each in
  name order. `sdk+123456` in a log is an offset in that module.
- The port is offline (`net::online_enabled()` is constant false). Keep it so.
