// Hooks on functions inside the game's modules.
//
// Calls between recompiled functions are direct, so the program can't step in between by itself. The functions listed
// in games/<game>/hooks.txt are generated with a check: if the program registered a hook with that name, it is called
// instead, with the function's own code as `original` (arguments and results in the registers, as in any guest call).
//
//     void window_size(CPU& c, Fn original) { original(c); c.x[0] = ...; }
//     NX_GAME_HOOK("swap_chain_size", window_size);
//
// Only the generated files that hold a hooked function include this header.
#pragma once

#include <nx/cpu.h>

namespace nx {

using HookFn = void (*)(CPU& c, Fn original);

HookFn find_hook(const char* name);  // null when the program has none with that name

struct HookRegistrar {
    HookRegistrar(const char* name, HookFn fn);
};
#define NX_GAME_HOOK_CAT2(a, b) a##b
#define NX_GAME_HOOK_CAT(a, b) NX_GAME_HOOK_CAT2(a, b)
#define NX_GAME_HOOK(name, fn) static ::nx::HookRegistrar NX_GAME_HOOK_CAT(hook_reg_, __LINE__)(name, fn)

}  // namespace nx
