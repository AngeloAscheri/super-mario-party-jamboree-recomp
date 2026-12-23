#pragma once

namespace nx::nvn {

// Prepare the full catalog once and rebuild live compute handles on subsequent desktop launches.
void prepare_shader_catalog();

}  // namespace nx::nvn
