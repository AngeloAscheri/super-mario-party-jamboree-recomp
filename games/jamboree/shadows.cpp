// The shadow resolution setting (render_scale_for, runtime/src/nvn/nvn_image.cpp) for this game: its materials filter the
// cascades of the moving shadows with the size of the map, which they read from the scene block (c4, row 57), next to the
// handles of the two maps (0xF4 the scene's, 0xF8 the characters').
#include "nvn/nvn_vk.h"

namespace nx {

[[maybe_unused]] static const bool g_shadow_row = [] {
    nvn::set_shadow_map_row({4, 57, {"cb4_F4", "cb4_F8"}});
    return true;
}();

}  // namespace nx
