// The aspect ratio setting (uw_factor, runtime/src/nvn/nvn_ultrawide.h) for this game.
//
// The renderer makes the screen's targets wider; the cameras are the engine's business. A Bezel viewport can derive the
// camera it draws with from the one the game gave it, for a target of another shape: same height, more to the sides. The
// game leaves that off. Here it is on for every camera with the shape of its viewport on a 16:9 screen, in the world and
// in the interface alike, so the interface keeps its size, centred. The game's own cameras are not touched: what it works
// out with them is as on the console.
#include <nx/hook.h>
#include <nx/runtime.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>

#include "nvn/nvn_ultrawide.h"

namespace nx {

namespace {

constexpr float k169 = 16.0f / 9.0f;
constexpr uint64_t kPaneName = 0xb0;  // nn::ui2d::Pane: its name in the layout file
constexpr uint64_t kAdjustCamera = 0x862f90;  // viewport_adjust_camera, in hooks.txt
constexpr uint64_t kUpdateCamera = 0x862be0;  // nn::bezel::Viewport: makes the adjusted camera again, as SetViewport does

float& f32(uint64_t p) { return *reinterpret_cast<float*>(p); }
uint8_t u8(uint64_t p) { return *reinterpret_cast<uint8_t*>(p); }
uint32_t& u32(uint64_t p) { return *reinterpret_cast<uint32_t*>(p); }

// How much more of the world and of the interface's units there is to the sides, and above and below (a screen narrower
// than 16:9).
float more_x() { return std::max(nvn::uw_shown_factor(), 1.0f); }
float more_y() { return std::max(1.0f / nvn::uw_shown_factor(), 1.0f); }

// nn::bezel::Viewport: 0x168 how to adjust (0 keep the height, 1 the width, 2 show all, 3 fill), 0x16c the target's
// aspect, 0x1a8 and 0x1ac the size as a part of the target.
// nn::bezel::Camera: 0x1c0 left, right, bottom, top, 0x1d8 aspect, 0x1e0 projection (0 perspective, 1 from a frustum,
// 3 orthographic).
float camera_aspect(uint64_t camera) {
    const uint32_t projection = u32(camera + 0x1e0);
    if (projection == 1 || projection == 3)
        return (f32(camera + 0x1c4) - f32(camera + 0x1c0)) / (f32(camera + 0x1cc) - f32(camera + 0x1c8));
    return f32(camera + 0x1d8);
}

// The viewports the game itself wants adjusted: mg1404 shows a third of a 16:9 camera in each of its three.
struct Asked {
    std::mutex lock;
    std::set<uint64_t> viewports;
    void set(uint64_t viewport, bool on) {
        std::lock_guard lk(lock);
        if (on) viewports.insert(viewport);
        else viewports.erase(viewport);
    }
    bool has(uint64_t viewport) {
        std::lock_guard lk(lock);
        return viewports.count(viewport) != 0;
    }
} g_asked;

void viewport_adjust_camera(CPU& c, Fn original) {  // (Viewport*, bool)
    if (nvn::uw_on()) {
        g_asked.set(c.x[0], uint32_t(c.x[1]) == 1);  // viewport_set_camera, below, passes 2
        c.x[1] = 1;
    }
    original(c);
}

// Viewport::SetCamera(camera) and SetCamera(type, camera): some scenes, the interface's among them, never say whether to
// adjust or not. (Viewport + 0x148: the adjusted camera, when there is one.)
void viewport_set_camera(CPU& c, Fn original) {
    if (nvn::uw_on() && !*reinterpret_cast<uint64_t*>(c.x[0] + 0x148)) {
        const uint64_t viewport = c.x[0], x1 = c.x[1], x2 = c.x[2], lr = c.x[30];
        c.x[1] = 2;
        call(c, kModuleBase + kAdjustCamera);
        c.x[0] = viewport, c.x[1] = x1, c.x[2] = x2, c.x[30] = lr;
    }
    original(c);
}

void viewport_adjusted_camera(CPU& c, Fn original) {  // (Viewport*, HandlePtr<Camera>* result, HandlePtr<Camera>* game's)
    const uint64_t viewport = c.x[0], camera = *reinterpret_cast<uint64_t*>(c.x[2]);
    if (!nvn::uw_on() || !camera) return original(c);
    const float shape = f32(viewport + 0x1a8) / f32(viewport + 0x1ac), aspect = camera_aspect(camera);
    const bool screen = u32(camera + 0x1e0) <= 3 && std::fabs(aspect / (k169 * shape) - 1.0f) < 0.02f;
    const bool asked = !screen && g_asked.has(viewport);
    static const bool trace = std::getenv("NX_UW_TRACE") != nullptr;
    if (trace) {
        static std::mutex lock;
        static std::set<std::array<float, 5>> seen;
        std::lock_guard lk(lock);
        const float projection = float(u32(camera + 0x1e0));
        if (seen.insert({f32(viewport + 0x1a8), f32(viewport + 0x1ac), aspect, projection, float(screen + 2 * asked)}).second)
            log("widescreen: viewport %gx%g, camera with projection %g, aspect %g (how %u, for %g)%s", f32(viewport + 0x1a8),
                f32(viewport + 0x1ac), projection, aspect, u32(viewport + 0x168), f32(viewport + 0x16c),
                screen ? ": widened" : asked ? ": adjusted by the game" : "");
    }
    // Any other camera, a light's for its shadow map among them, has to come out as it is: for a target of its own shape.
    f32(viewport + 0x16c) = screen || asked ? k169 * nvn::uw_shown_factor() : aspect / shape;
    if (screen && u32(viewport + 0x168) == 0) u32(viewport + 0x168) = 2;  // narrower than 16:9: nothing is cut off
    original(c);
}

// Viewport::GetDrawCamera(). The interface's camera is set once and for all: when a scene that is shown in 16:9 begins or
// ends (uw_shown_factor), it is still the one for the other shape.
void viewport_draw_camera(CPU& c, Fn original) {
    const uint64_t viewport = c.x[0];
    if (nvn::uw_on() && *reinterpret_cast<uint64_t*>(viewport + 0x148)) {
        const float wide = k169 * nvn::uw_factor(), now = k169 * nvn::uw_shown_factor();
        if (f32(viewport + 0x16c) == (now == wide ? k169 : wide)) {
            const uint64_t x8 = c.x[8], lr = c.x[30];
            call(c, kModuleBase + kUpdateCamera);
            c.x[0] = viewport, c.x[8] = x8, c.x[30] = lr;
        }
    }
    original(c);
}

// Where the interface follows the world outside of the 16:9 middle: the last places given, in the interface's units.
struct Followed {
    std::mutex lock;
    std::array<std::array<float, 2>, 32> places{};
    uint32_t next = 0;
} g_followed;

void follow(float x, float y) {
    if (std::fabs(x) <= 900.0f && std::fabs(y) <= 480.0f) return;
    std::lock_guard lk(g_followed.lock);
    for (const auto& p : g_followed.places)
        if (std::fabs(p[0] - x) < 4.0f && std::fabs(p[1] - y) < 4.0f) return;
    g_followed.places[g_followed.next++ % g_followed.places.size()] = {x, y};
}

bool followed(float x, float y) {
    std::lock_guard lk(g_followed.lock);
    for (const auto& p : g_followed.places)
        if ((p[0] != 0 || p[1] != 0) && std::fabs(p[0] - x) < 500.0f && std::fabs(p[1] - y) < 400.0f) return true;
    return false;
}

// bex::util::LytPosFrom3DPos(Vector3f* out, ...): where the interface puts something that follows a point of the world.
// It takes the drawing camera's -1..1 for the 1920 units of the interface, which are now only the middle of the screen.
void layout_position(CPU& c, Fn original) {
    const uint64_t out = c.x[0];
    const uint32_t before = u32(out);
    constexpr uint32_t kUntouched = 0x7fc0beef;  // it writes nothing when the scene is gone
    if (nvn::uw_on()) u32(out) = kUntouched;
    original(c);
    if (!nvn::uw_on()) return;
    if (u32(out) == kUntouched) {
        u32(out) = before;
        return;
    }
    f32(out) *= more_x(), f32(out + 4) *= more_y();
    follow(f32(out), f32(out + 4));
}

// ca::util::ScreenPosFrom3DPos(...): the same in the pixels of a 1920x1080 screen, returned in v0.
void screen_position(CPU& c, Fn original) {
    original(c);
    if (!nvn::uw_on()) return;
    c.v[0].f32[0] = 960.0f + (c.v[0].f32[0] - 960.0f) * more_x();
    c.v[0].f32[1] = 540.0f + (c.v[0].f32[1] - 540.0f) * more_y();
    follow(c.v[0].f32[0] - 960.0f, 540.0f - c.v[0].f32[1]);
}

// The interface is drawn with nn::ui2d, 1920x1080 units with the origin in the middle. nn::ui2d::DrawInfo: 0x10 the
// projection. True when it is the widened one: a layout with a target of its own keeps its 1920x1080 units.
bool wide_interface(uint64_t draw_info) {
    return nvn::uw_on() && std::fabs(f32(draw_info + 0x10) * 960.0f * more_x() - 1.0f) < 0.01f &&
           std::fabs(std::fabs(f32(draw_info + 0x24)) * 540.0f * more_y() - 1.0f) < 0.01f;
}

// nn::ui2d::Pane: 0x50 the size, 0x5a the alpha with its parents', 0x70 its matrix on the screen, float[3][4].
bool as_wide_as_the_screen(uint64_t pane) {  // 1912, a big window's, is not
    return std::fabs(f32(pane + 0x70)) * f32(pane + 0x50) + std::fabs(f32(pane + 0x74)) * f32(pane + 0x54) >= 1919.0f;
}
bool as_high_as_the_screen(uint64_t pane) {
    return std::fabs(f32(pane + 0x80)) * f32(pane + 0x50) + std::fabs(f32(pane + 0x84)) * f32(pane + 0x54) >= 1079.0f;
}

// The picture that shows a film. It keeps its shape, with black around it.
bool is_movie(uint64_t pane) { return !std::strncmp(reinterpret_cast<const char*>(pane + kPaneName), "x_pict", 24); }

// What a full-screen picture (a fade, a wipe, a background) covers on a 16:9 screen, it has to cover here. Only its
// own drawing gets larger, not the panes below it: DrawInfo 0x80 is the matrix the pane being drawn uses.
void stretch_pane(uint64_t pane, uint64_t draw_info) {
    if (!wide_interface(draw_info) || is_movie(pane)) return;
    const bool wide = more_x() > 1.0f && as_wide_as_the_screen(pane);
    const bool high = more_y() > 1.0f && as_high_as_the_screen(pane);
    if (!wide && !high) return;
    for (int i = 0; i < 4 && wide; i++) f32(draw_info + 0x80 + 4 * i) *= more_x();
    for (int i = 0; i < 4 && high; i++) f32(draw_info + 0x90 + 4 * i) *= more_y();
    static const bool trace = std::getenv("NX_UW_TRACE") != nullptr;
    if (!trace) return;
    static std::mutex lock;
    static std::set<uint64_t> seen;
    std::lock_guard lk(lock);
    if (seen.insert(pane).second)
        log("widescreen: pane %.24s (%g x %g) stretched", reinterpret_cast<const char*>(pane + kPaneName),
            f32(pane + 0x50), f32(pane + 0x54));
}

// The game leaves things ready just outside of a 16:9 screen, to slide them in later: here they would be in sight. So a
// pane all of it out there is not drawn, unless it is at a place that follows the world. Pane 0x5b: where its origin is,
// two bits across (0 middle, 1 left, 2 right) and two down (0 middle, 1 top, 2 bottom).
bool put_away(uint64_t pane, uint64_t draw_info) {
    if (!wide_interface(draw_info)) return false;
    const float w = f32(pane + 0x50), h = f32(pane + 0x54);
    const uint8_t origin = u8(pane + 0x5b);
    const float x = (origin & 3) == 1 ? w / 2 : (origin & 3) == 2 ? -w / 2 : 0;
    const float y = (origin >> 2 & 3) == 1 ? -h / 2 : (origin >> 2 & 3) == 2 ? h / 2 : 0;
    const uint64_t m = pane + 0x70;
    const float mx = f32(m) * x + f32(m + 4) * y + f32(m + 12), my = f32(m + 16) * x + f32(m + 20) * y + f32(m + 28);
    const float ex = (std::fabs(f32(m)) * w + std::fabs(f32(m + 4)) * h) / 2;
    const float ey = (std::fabs(f32(m + 16)) * w + std::fabs(f32(m + 20)) * h) / 2;
    if (std::fabs(mx) - ex < 960.0f && std::fabs(my) - ey < 540.0f) return false;
    if (followed(mx, my)) return false;
    static const bool trace = std::getenv("NX_UW_TRACE") != nullptr;
    if (trace) {
        static std::mutex lock;
        static std::set<uint64_t> seen;
        std::lock_guard lk(lock);
        if (seen.insert(pane).second)
            log("widescreen: pane %.24s (%g x %g) at %g, %g put away", reinterpret_cast<const char*>(pane + kPaneName), w, h,
                mx, my);
    }
    return true;
}

// Window::DrawSelf and TextBox::DrawSelf(pane, DrawInfo*, CommandBuffer*)
void layout_draw(CPU& c, Fn original) {
    if (!put_away(c.x[0], c.x[1])) original(c);
}

// Picture::DrawSelf(pane, DrawInfo*, CommandBuffer*). The scene behind a film is not meant to be seen, and nothing clears it.
// The engine's command buffer: 0xb0 NVN's.
void layout_picture_draw(CPU& c, Fn original) {
    const uint64_t pane = c.x[0], draw_info = c.x[1], commands = c.x[2];
    if (put_away(pane, draw_info)) return;
    if (wide_interface(draw_info) && is_movie(pane) && u8(pane + 0x5a) == 255 && as_wide_as_the_screen(pane) &&
        as_high_as_the_screen(pane)) {
        static const float black[4] = {0, 0, 0, 1};
        static const uint64_t clear = hle_address("nvnCommandBufferClearColor");
        const uint64_t lr = c.x[30];
        c.x[0] = *reinterpret_cast<uint64_t*>(commands + 0xb0);
        c.x[1] = 0, c.x[2] = reinterpret_cast<uint64_t>(black), c.x[3] = 0xF;
        guest_call(c, clear);
        c.x[0] = pane, c.x[1] = draw_info, c.x[2] = commands, c.x[30] = lr;
    }
    original(c);
}

// Picture::LoadMtx(pane, DrawInfo*). Texts have another one: they keep their shape.
void layout_picture_matrix(CPU& c, Fn original) {
    const uint64_t pane = c.x[0], draw_info = c.x[1];
    original(c);
    stretch_pane(pane, draw_info);
}

// Windows share Pane::LoadMtx with the panes that draw nothing.
thread_local uint64_t t_window = 0;

void layout_window(CPU& c, Fn original) {  // Window::Calculate(pane, DrawInfo*, ...)
    const uint64_t before = t_window;
    t_window = c.x[0];
    original(c);
    t_window = before;
}

void layout_pane_matrix(CPU& c, Fn original) {
    const uint64_t pane = c.x[0], draw_info = c.x[1];
    original(c);
    if (pane == t_window) stretch_pane(pane, draw_info);
}

// (Material*, DrawInfo*, const float matrix[3][4], const float size[2], const ResProjectionTexGen*, int texture): the
// matrix that makes a texture's coordinates from the pane's place on the screen. The orthographic kind (3), when it says
// to fit the texture to the layout, takes 1920 units for the whole of it: the blurred world behind a dialog, for one.
// The screen is larger than the layout here. ResProjectionTexGen: float translation[2], scale[2], uint8 flags (1 fit to the layout).
void layout_texture_projection(CPU& c, Fn original) {
    const uint64_t material = c.x[0], resource = c.x[4], sp = c.x[31];
    if (!wide_interface(c.x[1])) return original(c);
    const uint32_t counts = u32(material + 0x10);  // textures, their matrices: the texture coordinates' sources follow
    const uint64_t source = *reinterpret_cast<uint64_t*>(material + 0x18) + 16 * (counts & 3) + 20 * (counts >> 2 & 3) +
                            16 * uint64_t(c.x[5] & 3);
    if (u8(source + 1) != 3 || !(u8(resource + 0x10) & 1)) return original(c);
    c.x[31] = c.x[4] = sp - 0x20;
    std::memcpy(reinterpret_cast<void*>(c.x[4]), reinterpret_cast<void*>(resource), 0x14);
    f32(c.x[4] + 8) *= more_x(), f32(c.x[4] + 12) *= more_y();
    original(c);
    c.x[31] = sp;
}

// Split screens whose interface is laid out over the views (sights, the lines between them, a frame around the player's):
// it would stay in the middle while the views get wider.
const bool g_kept = (nvn::uw_keep_169({"nro_mg0115", "nro_mg0122", "nro_mg1404", "nro_mg1408"}), true);

}  // namespace

NX_GAME_HOOK("layout_picture_draw", layout_picture_draw);
NX_GAME_HOOK("layout_window_draw", layout_draw);
NX_GAME_HOOK("layout_text_draw", layout_draw);
NX_GAME_HOOK("layout_picture_matrix", layout_picture_matrix);
NX_GAME_HOOK("layout_pane_matrix", layout_pane_matrix);
NX_GAME_HOOK("layout_window", layout_window);
NX_GAME_HOOK("layout_texture_projection", layout_texture_projection);
NX_GAME_HOOK("screen_position", screen_position);
NX_GAME_HOOK("layout_position", layout_position);
NX_GAME_HOOK("layout_position_of_layer", layout_position);
NX_GAME_HOOK("viewport_adjust_camera", viewport_adjust_camera);
NX_GAME_HOOK("viewport_set_camera", viewport_set_camera);
NX_GAME_HOOK("viewport_set_camera_of_type", viewport_set_camera);
NX_GAME_HOOK("viewport_adjusted_camera", viewport_adjusted_camera);
NX_GAME_HOOK("viewport_draw_camera", viewport_draw_camera);

}  // namespace nx
