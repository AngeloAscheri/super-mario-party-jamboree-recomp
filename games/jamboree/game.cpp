// Super Mario Party Jamboree (0100965017338000): what the shared runtime needs to know about the game.
#include <nx/game.h>
#include <nx/runtime.h>

namespace nx {

const game::Info game::kInfo = {
    "jamboree", "Super Mario Party Jamboree", 0x0100965017338000ull, "io.github.jamboreerecomp", "private/jamboree",
    0x1000000,  // main.npdm
};

void game::after_init() {}
void game::renderer_start() {}
void game::first_frame() {}
void game::frame_presented(uint64_t, int) {}
void game::file_opened(const char*) {}

}  // namespace nx
