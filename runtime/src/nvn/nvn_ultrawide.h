// Ultrawide (NX_ULTRAWIDE, set from the aspect ratio setting): the game renders a 16:9 picture. With the switch on, the
// runtime makes every 16:9 colour and depth render target k = (display aspect) / (16:9) times as wide, and viewports,
// scissors, clears and copies with them; the game keeps seeing its own sizes. What the cameras and the interface do with
// the room is up to the game's hooks (games/jamboree/widescreen.cpp). Off (the default): none of this runs.
#pragma once

#include <cstdint>
#include <vector>

namespace nx::nvn {

struct ShaderInfo;
struct Texture;

float uw_factor();                        // k, below 1 for a screen narrower than 16:9; 1 when off (decided once)
inline bool uw_on() { return uw_factor() != 1.0f; }
// Scenes that only work in 16:9: while one of these modules is loaded (uw_module, hle_ro.cpp) the game's hooks draw for
// 16:9, across the whole of the widened targets, and the present shows that in its shape, with bars around it.
void uw_keep_169(std::vector<const char*> modules);
void uw_module(const char* name, bool loaded);
float uw_shown_factor();  // uw_factor(), or 1 during such a scene
uint32_t uw_shown_width(uint32_t w);  // how wide w pixels of a widened picture are to be shown
uint32_t uw_widen(uint32_t w);            // the widened width of a 16:9-chain size
bool uw_is_target(const Texture& t);      // classify without changing guest texture dimensions
uint32_t uw_host_width(const Texture& t, float render_scale);
// Set by the draw replay before it builds descriptor sets and state: the draw's colour/depth target is a widened one.
extern bool g_uw_wide;
bool uw_fragcoord_x_on();  // ultrawide horizontal gl_FragCoord.x scaling (on when uw_on(); NX_UW_FRAGCOORD_X=0 disables)
// Rewrites OpFDiv(gl_FragCoord.x, support_buffer.render_scale[0]) in fragment shaders to divide by
// support_buffer.viewport_size.z (target_scale * uw_factor() on widened targets, target_scale otherwise).
bool patch_fragcoord_x_scale(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

}  // namespace nx::nvn
