// The internal resolution setting (runtime/src/svc_am.h) for this game.
//
// On a television the console draws the 3D scene at 1600x900 or less (dynamic resolution) into 1920x1080 buffers, and
// scales it to the 1920x1080 window textures, where the menus are drawn on top (handheld: 1152x648 to 1280x720). With a
// resolution chosen, the scene is drawn at exactly that size, without the dynamic scaling, and the buffers and the
// window grow to hold it when it is more than the game's. The setting takes effect at the next start.
#include <algorithm>

#include <nx/hook.h>
#include <nx/runtime.h>

#include "svc_am.h"

namespace nx {

namespace {

struct Size {
    uint32_t width, height;
};

Size chosen() {  // {0, 0}: the game's own
    static const Size size = [] {
        const uint32_t w = internal_resolution_target_width();
        if (w) log("resolution: the scene is drawn at %ux%u", w, w * 9 / 16);
        return Size{w, w * 9 / 16};
    }();
    return size;
}

uint64_t pack(Size s) { return s.width | uint64_t(s.height) << 32; }  // IntSize in a register

void grow(uint64_t at) {  // an IntSize in memory
    st<uint32_t>(at, std::max(ld<uint32_t>(at), chosen().width));
    st<uint32_t>(at + 4, std::max(ld<uint32_t>(at + 4), chosen().height));
}

// RendererDesc: {format; IntSize handheld, docked; IntSize; IntSize smallest buffer; ...}, a copy on the
// caller's stack. The largest of them is the size of the buffers.
void renderer_init(CPU& c, Fn original) {
    if (chosen().width)
        for (uint64_t at : {4, 12, 28}) grow(c.x[1] + at);
    original(c);
}

void set_rendering_resolution(CPU& c, Fn original) {  // (this, PerformanceMode, IntSize, SceneType)
    if (chosen().width) c.x[2] = pack(chosen());
    original(c);
}

void set_dynamic_resolution(CPU& c, Fn original) {  // (this, bool)
    if (chosen().width) c.x[1] = 0;
    original(c);
}

void swap_chain_size(CPU& c, Fn original) {  // IntSize (PerformanceMode)
    original(c);
    const Size own{uint32_t(c.x[0]), uint32_t(c.x[0] >> 32)};
    c.x[0] = pack({std::max(own.width, chosen().width), std::max(own.height, chosen().height)});
}

}  // namespace

NX_GAME_HOOK("renderer_init", renderer_init);
NX_GAME_HOOK("set_rendering_resolution", set_rendering_resolution);
NX_GAME_HOOK("set_dynamic_resolution", set_dynamic_resolution);
NX_GAME_HOOK("swap_chain_size", swap_chain_size);

}  // namespace nx
