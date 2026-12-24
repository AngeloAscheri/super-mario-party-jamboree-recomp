// More than 60 frames per second.
//
// The game is ready for it: nn::bezel measures each frame and nearly everything moves by that time, so a higher cap in the
// settings (nvn::frame_cap) gives more frames at the same speed. What stays at 60 per second is the engine's fixed update
// (the physics), and what it moves would stand still in every other frame at 120. With frames shorter than its step, it
// takes the frame's own time instead, once per frame.
//
// Twenty minigames (mg14xx, mg18xx) ask the engine for a fixed step: every frame counts as 1/60 s, so at 120 they ran
// twice as fast.
// They get the frame rate they count on, whatever the cap; with a cap below it, the step lasts as long as the frame.
#include <nx/hook.h>
#include <nx/runtime.h>

#include <cstdlib>

#include "nvn/nvn.h"
#include "platform.h"

namespace nx {

namespace {

constexpr uint64_t kMain = 0x4000000000;
constexpr uint64_t kEngine = kMain + 0x1c46478;    // the engine's state, a pointer
constexpr uint64_t kDebt = 0x1684;                 // float in it: minus the time the fixed updates have yet to take
constexpr uint64_t kSubDelta = kMain + 0x1bc6d24;  // float nn::bezel::CoreSystem::g_SubDeltaSec, set again every frame

struct Settings {  // bex::MainModule sets them (main+1957d0)
    uint8_t unknown[0x10];
    int32_t mode;  // 0: a fixed step, (interval + 1) / 60 s; 1: the time the frame took
    float target;
    float scale;
    int32_t interval;
};

struct Step {  // what the function returns
    uint8_t fixed;
    float seconds;
    int64_t ns, target_ns;
};

uint64_t u64(uint64_t p) { return *reinterpret_cast<uint64_t*>(p); }
float& real(uint64_t p) { return *reinterpret_cast<float*>(p); }

// NX_LOG_SPEED=1: every five seconds, how fast the game goes (another number: that many seconds).
void log_speed(float seconds) {
    static const double every = [] { const char* e = std::getenv("NX_LOG_SPEED"); return e ? std::atof(e) : 0; }();
    if (every <= 0) return;
    static uint64_t from = plat::monotonic_ns(), frames = 0;
    static double game = 0;
    frames++, game += seconds;
    const double passed = double(plat::monotonic_ns() - from) * 1e-9;
    if (passed < (every == 1 ? 5 : every)) return;
    log("speed: %.1f fps, game time %.3f of the real time", double(frames) / passed, game / passed);
    from = plat::monotonic_ns(), frames = 0, game = 0;
}

void time_step(CPU& c, Fn original) {  // (const settings*, int64_t elapsed) -> Step in x8
    auto* step = reinterpret_cast<Step*>(c.x[8]);
    const auto* settings = reinterpret_cast<const Settings*>(c.x[0]);
    const bool scene_fixed = settings->mode == 0 && c.x[1] != 0;  // no time measured yet: the start, before the setting
    original(c);
    static int held = 0;
    if (const int hold = scene_fixed ? 60 / (settings->interval + 1) : 0; hold != held) {
        held = hold, nvn::hold_scene_frame_cap(hold);
        if (hold) log("frame rate: the scene has a fixed step, at most %d frames per second", hold);
        else log("frame rate: the scene's fixed step is over");
    }
    if (held > nvn::frame_cap()) step->seconds *= float(held) / float(nvn::frame_cap());
    // NX_TEST_STEP=120: every frame lasts 1/120 s for the game, however long it took (comparing consecutive frames).
    static const float forced = [] { const char* e = std::getenv("NX_TEST_STEP"); return e ? 1 / float(std::atof(e)) : 0; }();
    if (forced > 0 && !plat::fast_forward()) step->seconds = forced;
    static const bool off = [] { const char* e = std::getenv("NX_FIXED_UPDATE"); return e && e[0] == '0'; }();  // comparing
    if (!off && !plat::fast_forward() && nvn::frame_cap() > 60 && step->seconds > 0 && step->seconds < real(kSubDelta) * 0.99f) {
        real(kSubDelta) = step->seconds;
        real(u64(kEngine) + kDebt) = 0;
    }
    log_speed(step->seconds);
}

}  // namespace

NX_GAME_HOOK("time_step", time_step);

}  // namespace nx
