// The internal resolution setting (runtime/src/svc_am.h) for this game.
//
// The renderer does the work: it makes the images of the game's screen sized targets larger (render_scale_for,
// runtime/src/nvn/nvn_image.cpp), and the game goes on drawing its 1600x900 scene (television) as on the console. What is
// left for here is the dynamic resolution, which draws fewer pixels when the console's GPU falls behind: off when the
// player chose a resolution.
//
// Asking the game itself for a larger scene (its RendererDesc, SetRenderingResolution3d and the window's size) looks as
// sharp, but its shadow maps follow the scene's height and the one of the moving shadows (853x853, 4 layers) was then
// never made.
#include <nx/hook.h>
#include <nx/runtime.h>

#include "svc_am.h"

namespace nx {

namespace {

void set_dynamic_resolution(CPU& c, Fn original) {  // (RendererModule*, bool)
    if (internal_resolution_preset()) c.x[1] = 0;
    original(c);
}

}  // namespace

NX_GAME_HOOK("set_dynamic_resolution", set_dynamic_resolution);

}  // namespace nx
