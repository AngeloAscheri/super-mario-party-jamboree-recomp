// NX_PASS_DUMP=<frame>: that frame pass by pass. Logs every draw (shaders, textures, blending, depth and culling), and
// writes each colour target as it is when a pass ends, to frames/00000_<pass><target>.ppm (hexadecimal).
// NX_PASS_DUMP_DRAWS=<pass, hex>: colour target 0 after each draw of that pass too, 00000_<pass><draw, 4 digits>.ppm.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "nvn_draw_state.h"

namespace nx::nvn::replay {

using namespace nx::vk;

namespace {
uint32_t g_pass_number = 0, g_pass_draws = 0;
}

bool pass_dump_on() {
    static const char* env = std::getenv("NX_PASS_DUMP");
    static const uint64_t frame = env ? std::strtoull(env, nullptr, 10) : 0;
    return env && g_frame.load(std::memory_order_relaxed) == frame;
}

void pass_dump_draw(const Targets& t, uint32_t mode, int count, int instances, const ShaderInfo* vs, const ShaderInfo* fs,
                    const ShaderInfo* gs) {
    if (g_pass_draws++ == 0) {
        std::string line;
        for (uint32_t k = 0; k <= t.color_count; k++) {
            const uint64_t id = k < t.color_count ? t.colors[k] : t.depth;
            const GpuImage* img = id ? image_of(id) : nullptr;
            char b[96];
            std::snprintf(b, sizeof b, " %s%llx %ux%u f%d", k < t.color_count ? "" : "depth ", (unsigned long long)id,
                          img ? img->width : 0, img ? img->height : 0, img ? int(img->format) : 0);
            line += b;
        }
        log("pass %02x:%s viewport %d %d %d %d", g_pass_number, line.c_str(), g_state.viewport[0], g_state.viewport[1],
            g_state.viewport[2], g_state.viewport[3]);
    }
    std::string tex;
    for (const ResolvedTexture& r : g_textures.resolved) {
        const GpuImage* img = r.image ? r.image : r.texture ? image_of(r.texture) : nullptr;
        char b[96];
        std::snprintf(b, sizeof b, " %llx(%ux%u f%d%s)", (unsigned long long)r.texture, img ? img->width : 0,
                      img ? img->height : 0, img ? int(img->format) : 0, img && img->rendered ? " rt" : "");
        tex += b;
    }
    const State& s = g_state;
    std::string in;
    for (const ShaderIo& i : vs->refl.inputs) {
        if (i.location >= s.attribs.size()) continue;
        const VertexAttrib& a = s.attribs[i.location];
        char b[64];
        std::snprintf(b, sizeof b, " %u:%x/s%u+%u/%u", i.location, a.format, a.stream, a.offset,
                      a.stream < s.streams.size() ? s.streams[a.stream].stride : 0);
        in += b;
    }
    log("pass %02x draw %u: inputs (location:format/stream+offset/stride)%s", g_pass_number, g_pass_draws, in.c_str());
    for (const ShaderIo& i : vs->refl.inputs) {  // float positions: their extent over the buffer
        if (i.location >= s.attribs.size() || s.attribs[i.location].format != 0x22) continue;
        const VertexAttrib& a = s.attribs[i.location];
        const Range& r = s.vertex_buffers[a.stream];
        const uint32_t stride = s.streams[a.stream].stride;
        const uint8_t* p = r.address ? guest_bytes(r.address) : nullptr;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        uint64_t n = 0;
        for (uint64_t at = a.offset; p && stride && at + 12 <= r.size; at += stride, n++)
            for (int k = 0; k < 3; k++) {
                float f;
                std::memcpy(&f, p + at + 4 * k, 4);
                lo[k] = std::min(lo[k], f), hi[k] = std::max(hi[k], f);
            }
        if (n && (hi[0] > 1e6f || lo[0] < -1e6f || hi[2] > 1e6f)) {  // nonsense: its first vertices as they are
            std::string words;
            for (uint32_t k = 0; k < 24 && k * 4 + 4 <= r.size; k++) {
                uint32_t w;
                std::memcpy(&w, p + 4 * k, 4);
                char t[16];
                std::snprintf(t, sizeof t, "%s%08x", k % 3 ? " " : " | ", w);
                words += t;
            }
            log("pass %02x draw %u:  s%u%s", g_pass_number, g_pass_draws, a.stream, words.c_str());
        }
        log("pass %02x draw %u:  position s%u %llx+%llx: %llu vertices, %.4g %.4g %.4g to %.4g %.4g %.4g", g_pass_number,
            g_pass_draws, a.stream, (unsigned long long)r.address, (unsigned long long)r.size, (unsigned long long)n, lo[0],
            lo[1], lo[2], hi[0], hi[1], hi[2]);
    }
    for (const DescriptorBinding& b : vs->refl.bindings) {
        const bool uniform = b.nvn.source == NvnSource::UniformBlock, storage = b.nvn.source == NvnSource::StorageBuffer;
        if ((!uniform && !storage) || b.nvn.index < 0 || b.nvn.index >= 16) continue;
        const Range& r = uniform ? s.uniforms[0][b.nvn.index] : s.storage[0][b.nvn.index];
        const float* f = r.address ? reinterpret_cast<const float*>(guest_bytes(r.address)) : nullptr;
        std::string rows;
        for (uint32_t k = 0; f && k < 12 && k * 4 + 4 <= r.size; k++) {
            char t[24];
            std::snprintf(t, sizeof t, "%s%.4g", k % 4 ? " " : " | ", f[k]);
            rows += t;
        }
        log("pass %02x draw %u:  %s %d: %llx+%llx%s", g_pass_number, g_pass_draws, uniform ? "uniform" : "storage",
            b.nvn.index, (unsigned long long)r.address, (unsigned long long)r.size, rows.c_str());
    }
    log("pass %02x draw %u: vs %s%s%s fs %s mode %u n %d x%d blend %u(%u %u) mask %x depth %u%u f%u stencil %u bounds %u cull %u"
        " offset %x tex%s",
        g_pass_number, g_pass_draws, vs->hash.c_str(), gs ? " gs " : "", gs ? gs->hash.c_str() : "",
        fs ? fs->hash.c_str() : "-", mode, count, instances, s.color.blend_enable[0], s.blend[0].src_rgb, s.blend[0].dst_rgb,
        s.mask.mask[0], s.depth.depth_test, s.depth.depth_write, s.depth.depth_func, s.depth.stencil_test, s.depth_bounds,
        s.polygon.cull, s.polygon.offset_enables, tex.c_str());
}

uint64_t pass_dump_draw_id() {
    static const char* env = std::getenv("NX_PASS_DUMP_DRAWS");
    static const uint32_t pass = env ? uint32_t(std::strtoul(env, nullptr, 16)) : 0;
    return env && pass == g_pass_number ? uint64_t(g_pass_number) << 16 | g_pass_draws : 0;
}

void pass_dump(VkCommandBuffer cb, const Targets& t) {
    for (uint32_t k = 0; k < t.color_count; k++)
        if (GpuImage* img = t.colors[k] ? image_of(t.colors[k]) : nullptr) debug_snapshot(cb, *img, g_pass_number * 16 + k);
    g_pass_number++, g_pass_draws = 0;
}

}  // namespace nx::nvn::replay
