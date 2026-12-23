// NVN copies between textures (docs/NVN.md, N6). nvnCommandBufferCopyTextureToTexture(cmd, const NVNtexture* src,
// const NVNtextureView* srcView, const NVNcopyRegion* srcRegion, const NVNtexture* dst, const NVNtextureView* dstView,
// const NVNcopyRegion* dstRegion, int copyFlags) (Wonder's call sites). NVNcopyRegion {int x, y, z, width, height,
// depth}; for array textures z/depth are layers. Flags: 1 linear filter, 4/8/16 mirror x/y/z (2 selects the 2D
// engine: no difference here). Replayed as a vkCmdCopyImage when formats and sizes match, else a vkCmdBlitImage.
// Wonder copies its frame into a texture for screen transitions (the opening's cloud wipe).
// Copies within one image (another level or layer, or another rectangle of the same one: blur chains, mips, atlases;
// textures over one storage share an image since #36) are replayed with the image in GENERAL, as Vulkan allows when
// the regions do not overlap; overlapping ones are dropped (G10). NX_COPY_NO_SAME_IMAGE=1: all dropped, the old way.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#include "nvn_draw_state.h"
#include "nvn_pipeline.h"
#include "nvn_vk.h"
#include "nvn_ultrawide.h"

namespace nx::nvn {

using namespace vk;

namespace {

struct CopyInfo {
    ViewInfo src_view, dst_view;
    int32_t src[6] = {}, dst[6] = {};
    uint32_t flags = 0;
};

void CopyTextureToTexture(CPU& c) {
    CopyInfo info;
    info.src_view = read_view(c, c.x[2]);
    info.dst_view = read_view(c, c.x[5]);
    for (int k = 0; k < 6; k++) {
        info.src[k] = c.x[3] ? ld<int32_t>(c.x[3] + 4ull * k) : 0;
        info.dst[k] = c.x[6] ? ld<int32_t>(c.x[6] + 4ull * k) : 0;
    }
    info.flags = uint32_t(c.x[7]);
    Cmd cmd{Cmd::CopyTextureToTexture};
    cmd.a[0] = c.x[1], cmd.a[1] = c.x[4];
    record(c.x[0], cmd, &info, sizeof info);
}

bool compressed(VkFormat f) {
    return (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK);
}

// A copy within one image keeps it GENERAL, where transition() records nothing: the writes before it (a pass,
// another copy) and the reads after it need a barrier of their own.
void image_barrier(VkCommandBuffer cb, const GpuImage& img) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = b.newLayout = img.layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.image;
    b.subresourceRange = {img.aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &b);
}

// Half-open ranges [a0, a0 + an) and [b0, b0 + bn) intersect.
bool ranges_meet(int64_t a0, int64_t an, int64_t b0, int64_t bn) { return a0 < b0 + bn && b0 < a0 + an; }

uint64_t g_same_image = 0, g_same_overlap = 0;

}  // namespace

void replay_copy(VkCommandBuffer cb, const Cmd& c, const CmdList& list) {
    static const bool off = std::getenv("NX_NO_COPY") != nullptr;  // debug: skip texture copies
    if (off) return;
    if (c.blob >= list.blobs.size() || list.blobs[c.blob].size() != sizeof(CopyInfo)) return;
    CopyInfo info;
    std::memcpy(&info, list.blobs[c.blob].data(), sizeof info);
    GpuImage* src = ensure_contents(cb, c.a[0]);
    GpuImage* dst = ensure_contents(cb, c.a[1]);
    if (!src || !dst) return;
    bool same = src == dst;
    static const bool no_same = std::getenv("NX_COPY_NO_SAME_IMAGE") != nullptr;  // bisecting: the old way
    if (same && no_same) return;
    uint32_t sl = std::min(info.src_view.base_level, src->levels - 1), dl = std::min(info.dst_view.base_level, dst->levels - 1);
    bool s3d = src->view_type == VK_IMAGE_VIEW_TYPE_3D, d3d = dst->view_type == VK_IMAGE_VIEW_TYPE_3D;
    auto sub = [](const GpuImage& img, uint32_t level, int32_t z, int32_t depth, uint32_t view_layer, bool is3d) {
        VkImageAspectFlags aspect = img.aspect;
        uint32_t layer = is3d ? 0 : std::min<uint32_t>(uint32_t(std::max(z, 0)) + view_layer, img.layers - 1);
        uint32_t count = is3d ? 1 : std::clamp<uint32_t>(uint32_t(std::max(depth, 1)), 1, img.layers - layer);
        return VkImageSubresourceLayers{aspect, level, layer, count};
    };
    VkImageSubresourceLayers ss = sub(*src, sl, info.src[2], info.src[5], info.src_view.min_layer, s3d);
    VkImageSubresourceLayers ds = sub(*dst, dl, info.dst[2], info.dst[5], info.dst_view.min_layer, d3d);
    auto scaled_origin = [](int32_t value, float scale) { return int32_t(std::lround(value * scale)); };
    auto scaled_extent = [&](int32_t origin, int32_t extent, float scale) {
        int32_t a = scaled_origin(origin, scale);
        int32_t b = scaled_origin(origin + extent, scale);
        return std::max(1, b - a);
    };
    const float sx_scale = src->render_scale * (src->uw ? uw_factor() : 1.0f);
    const float dx_scale = dst->render_scale * (dst->uw ? uw_factor() : 1.0f);
    int32_t sx = scaled_origin(info.src[0], sx_scale), sy = scaled_origin(info.src[1], src->render_scale);
    int32_t dx = scaled_origin(info.dst[0], dx_scale), dy = scaled_origin(info.dst[1], dst->render_scale);
    int32_t sw = scaled_extent(info.src[0], std::max(info.src[3], 1), sx_scale);
    int32_t sh = scaled_extent(info.src[1], std::max(info.src[4], 1), src->render_scale);
    int32_t dw = scaled_extent(info.dst[0], std::max(info.dst[3], 1), dx_scale);
    int32_t dh = scaled_extent(info.dst[1], std::max(info.dst[4], 1), dst->render_scale);
    if (same) {
        // One subresource and layer range, and the rectangles (and 3D slices) meet: Vulkan forbids it, dropped.
        bool overlap = ss.mipLevel == ds.mipLevel &&
                       ranges_meet(ss.baseArrayLayer, ss.layerCount, ds.baseArrayLayer, ds.layerCount) &&
                       ranges_meet(sx, sw, dx, dw) && ranges_meet(sy, sh, dy, dh) &&
                       (!s3d || ranges_meet(info.src[2], std::max(info.src[5], 1), info.dst[2],
                                            std::max(info.dst[5], 1)));
        g_same_image++, g_same_overlap += overlap;
        if (g_same_image == 1 || g_same_image % 1000 == 0 || (overlap && g_same_overlap <= 5))
            log("nvn: %llu copies within one image (%llu overlapping, dropped); this one %llx level %u -> %u, "
                "layer %u -> %u%s",
                (unsigned long long)g_same_image, (unsigned long long)g_same_overlap, (unsigned long long)c.a[0],
                ss.mipLevel, ds.mipLevel, ss.baseArrayLayer, ds.baseArrayLayer, overlap ? " (overlapping)" : "");
        if (overlap) return;
    }
    static const bool trace_cubes = std::getenv("NX_TRACE_CUBES") != nullptr;
    static int cube_logs = 0;
    if (trace_cubes && (dst->view_type == VK_IMAGE_VIEW_TYPE_CUBE || dst->view_type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY) &&
        cube_logs++ < 400)
        log("cubes: copy %llx -> %llx level %u layer %u+%u (z %d depth %d view layer %u) %dx%d", (unsigned long long)c.a[0],
            (unsigned long long)c.a[1], ds.mipLevel, ds.baseArrayLayer, ds.layerCount, info.dst[2], info.dst[5],
            info.dst_view.min_layer, info.dst[3], info.dst[4]);
    VkImageLayout sly = same ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkImageLayout dly = same ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    transition(cb, *src, sly);
    transition(cb, *dst, dly);
    if (same) image_barrier(cb, *src);
    bool mirror = info.flags & (4 | 8 | 16);
    if (src->format == dst->format && sw == dw && sh == dh && !mirror && ss.layerCount == ds.layerCount) {
        VkImageCopy r{};
        r.srcSubresource = ss, r.dstSubresource = ds;
        r.srcOffset = {sx, sy, s3d ? info.src[2] : 0};
        r.dstOffset = {dx, dy, d3d ? info.dst[2] : 0};
        r.extent = {uint32_t(sw), uint32_t(sh), s3d ? uint32_t(std::max(info.src[5], 1)) : 1u};
        p_vkCmdCopyImage(cb, src->image, sly, dst->image, dly, 1, &r);
    } else if (!compressed(src->format) && !compressed(dst->format) && src->aspect == dst->aspect) {
        VkImageBlit b{};
        b.srcSubresource = ss, b.dstSubresource = ds;
        ds.layerCount = ss.layerCount = std::min(ss.layerCount, ds.layerCount);
        b.srcSubresource.layerCount = b.dstSubresource.layerCount = ss.layerCount;
        b.srcOffsets[0] = {sx, sy, 0};
        b.srcOffsets[1] = {sx + sw, sy + sh, 1};
        b.dstOffsets[0] = {dx, dy, 0};
        b.dstOffsets[1] = {dx + dw, dy + dh, 1};
        if (info.flags & 4) std::swap(b.dstOffsets[0].x, b.dstOffsets[1].x);
        if (info.flags & 8) std::swap(b.dstOffsets[0].y, b.dstOffsets[1].y);
        bool linear = (info.flags & 1) && src->aspect == VK_IMAGE_ASPECT_COLOR_BIT;
        p_vkCmdBlitImage(cb, src->image, sly, dst->image, dly, 1, &b, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    } else {
        static int logged = 0;
        if (logged++ < 5)
            log("nvn: copy %llx -> %llx not replayed (formats %d -> %d, %dx%d -> %dx%d)", (unsigned long long)c.a[0],
                (unsigned long long)c.a[1], int(src->format), int(dst->format), sw, sh, dw, dh);
        return;
    }
    if (same) image_barrier(cb, *dst);
    dst->rendered = true;  // GPU-written from now on
}

namespace {

struct RegionInfo {
    ViewInfo view;
    int32_t region[6] = {};     // NVNcopyRegion
    float color[4] = {};        // ClearTexture
    int64_t row = 0, image = 0; // CopyBufferToTexture: strides, 0: tight
};

RegionInfo region_info(CPU& c, uint64_t view, uint64_t region) {
    RegionInfo info;
    info.view = read_view(c, view);
    for (int k = 0; k < 6; k++) info.region[k] = region ? ld<int32_t>(region + 4ull * k) : 0;
    return info;
}

// (cmd, const NVNtexture*, const NVNtextureView*, const NVNcopyRegion*, const float* color, int mask)
void ClearTexture(CPU& c) {
    RegionInfo info = region_info(c, c.x[2], c.x[3]);
    for (int k = 0; k < 4; k++) info.color[k] = c.x[4] ? ld<float>(c.x[4] + 4ull * k) : 0;
    Cmd cmd{Cmd::ClearTexture};
    cmd.a[0] = c.x[1], cmd.mask = uint32_t(c.x[5]);
    record(c.x[0], cmd, &info, sizeof info);
}

// (cmd, NVNbufferAddress, size_t size, uint32_t value)
void ClearBuffer(CPU& c) {
    Cmd cmd{Cmd::ClearBuffer};
    cmd.a[0] = c.x[1], cmd.a[1] = c.x[2], cmd.n = uint32_t(c.x[3]);
    record(c.x[0], cmd);
}

// SetCopyRowStride / SetCopyImageStride(cmd, ptrdiff_t): state of the command buffer, used by its buffer copies.
std::mutex g_stride_lock;
std::map<uint64_t, std::array<int64_t, 2>> g_strides;
void set_stride(uint64_t cmdbuf, int which, int64_t v) {
    std::lock_guard lk(g_stride_lock);
    if (v) g_strides[cmdbuf][which] = v;
    else if (auto it = g_strides.find(cmdbuf); it != g_strides.end()) it->second[which] = 0;
}
void SetCopyRowStride(CPU& c) { set_stride(c.x[0], 0, int64_t(c.x[1])); }
void SetCopyImageStride(CPU& c) { set_stride(c.x[0], 1, int64_t(c.x[1])); }

// (cmd, NVNbufferAddress src, const NVNtexture* dst, const NVNtextureView*, const NVNcopyRegion*, int flags)
void CopyBufferToTexture(CPU& c) {
    RegionInfo info = region_info(c, c.x[3], c.x[4]);
    {
        std::lock_guard lk(g_stride_lock);
        if (auto it = g_strides.find(c.x[0]); it != g_strides.end()) info.row = it->second[0], info.image = it->second[1];
    }
    Cmd cmd{Cmd::CopyBufferToTexture};
    cmd.a[0] = c.x[1], cmd.a[1] = c.x[2], cmd.n = uint32_t(c.x[5]);
    record(c.x[0], cmd, &info, sizeof info);
}

bool read_info(const Cmd& c, const CmdList& list, RegionInfo& info) {
    if (c.blob >= list.blobs.size() || list.blobs[c.blob].size() != sizeof info) return false;
    std::memcpy(&info, list.blobs[c.blob].data(), sizeof info);
    return true;
}

// Guest bytes of [gpu, gpu + size), cut at the end of their pool.
uint8_t* guest_range(uint64_t gpu, uint64_t& size) {
    PoolSlice slice;
    uint8_t* p = const_cast<uint8_t*>(replay::guest_bytes_pool(gpu, &slice));
    uint64_t off = 0;
    MemoryPool* pool = pool_at_gpu(gpu, &off);
    if (!p || !pool || off >= pool->size) return nullptr;
    size = std::min(size, pool->size - off);
    if (slice.size) size = std::min(size, slice.base + slice.size - reinterpret_cast<uint64_t>(p));  // a virtual pool's
    return p;
}

void replay_clear_texture(VkCommandBuffer cb, const Cmd& c, const CmdList& list) {
    RegionInfo info;
    if (!read_info(c, list, info) || !(c.mask & 0xF)) return;
    GpuImage* img = ensure_contents(cb, c.a[0]);
    if (!img) return;
    const bool is3d = img->view_type == VK_IMAGE_VIEW_TYPE_3D;
    const uint32_t level = std::min(info.view.base_level, img->levels - 1);
    const int32_t* r = info.region;
    const uint32_t w = std::max(1u, (img->logical_width ? img->logical_width : img->width) >> level);
    const uint32_t h = std::max(1u, (img->logical_height ? img->logical_height : img->height) >> level);
    const bool whole = r[0] <= 0 && r[1] <= 0 && uint32_t(r[3]) >= w && uint32_t(r[4]) >= h &&
                       (!is3d || (r[2] <= 0 && uint32_t(r[5]) >= std::max(1u, img->depth >> level)));
    static int logged = 0;
    if (logged < 8)
        logged++, log("nvn: ClearTexture %llx (%ux%u format %#x) level %u: %dx%dx%d at %d,%d,%d mask %x colour %g %g %g %g",
                      (unsigned long long)c.a[0], img->width, img->height, img->nvn_format, level, r[3], r[4], r[5], r[0],
                      r[1], r[2], c.mask, info.color[0], info.color[1], info.color[2], info.color[3]);
    if (!whole || (c.mask & 0xF) != 0xF || img->aspect != VK_IMAGE_ASPECT_COLOR_BIT || compressed(img->format)) {
        static int skipped = 0;
        if (skipped++ < 5) log("nvn: ClearTexture of a part of a texture, of some channels or of depth: not replayed");
        return;
    }
    VkImageSubresourceRange range{img->aspect, level, 1, 0, 1};
    if (!is3d) {
        range.baseArrayLayer = std::min(uint32_t(std::max(r[2], 0)) + info.view.min_layer, img->layers - 1);
        range.layerCount = std::clamp(uint32_t(std::max(r[5], 1)), 1u, img->layers - range.baseArrayLayer);
    }
    VkClearColorValue v{};
    std::memcpy(v.float32, info.color, sizeof info.color);
    if (img->alpha_from_r) v = {{1.0f, 1.0f, 1.0f, info.color[0]}};
    transition(cb, *img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    image_barrier(cb, *img);  // transition() records nothing when the layout stays: an upload just before, GENERAL
    p_vkCmdClearColorImage(cb, img->image, img->layout, &v, 1, &range);
    image_barrier(cb, *img);
    img->rendered = true;
}

// Like UpdateUniformBuffer: the guest bytes, and the submit's GPU copy of them when a shader wrote it.
void replay_clear_buffer(VkCommandBuffer cb, const Cmd& c) {
    uint64_t size = c.a[1] & ~3ull;
    uint8_t* p = size ? guest_range(c.a[0], size) : nullptr;
    if (!p) return;
    uint32_t* words = reinterpret_cast<uint32_t*>(p);
    std::fill(words, words + size / 4, c.n);
    replay::dedup_invalidate(p, size);
    replay::written_cpu_write(cb, p, size);
}

void replay_copy_buffer_to_texture(VkCommandBuffer cb, const Cmd& c, const CmdList& list) {
    RegionInfo info;
    auto* t = get<Texture>(c.a[1]);
    if (!t || !read_info(c, list, info)) return;
    const int32_t* r = info.region;
    Texture::TexelWrite w;
    w.level = info.view.base_level;
    w.x = uint32_t(r[0]), w.y = uint32_t(r[1]), w.z = uint32_t(r[2]) + info.view.min_layer;
    w.w = uint32_t(r[3]), w.h = uint32_t(r[4]), w.d = uint32_t(std::max(1, r[5]));
    uint32_t bw = 1, bh = 1, bytes = 4;
    format_block(t->format, bw, bh, bytes);
    const uint64_t row = uint64_t((w.w + bw - 1) / bw) * bytes, rows = (w.h + bh - 1) / bh;
    const uint64_t stride = info.row > 0 ? uint64_t(info.row) : row;
    const uint64_t slice = info.image > 0 ? uint64_t(info.image) : stride * rows;
    if (!row || !rows || row * rows * w.d > (256ull << 20)) return;
    const uint64_t need = slice * (w.d - 1) + stride * (rows - 1) + row;
    uint64_t have = need;
    const uint8_t* p = guest_range(c.a[0], have);
    static int logged = 0;
    if (logged < 8)
        logged++, log("nvn: CopyBufferToTexture into %llx (%ux%u format %#x) level %u: %ux%ux%u at %u,%u,%u flags %x%s",
                      (unsigned long long)c.a[1], t->width, t->height, t->format, w.level, w.w, w.h, w.d, w.x, w.y, w.z, c.n,
                      p && replay::written_overlaps(p, have) ? " (a shader wrote the source: guest bytes used)" : "");
    if (!p || have < need) return;
    w.data.resize(row * rows * w.d);
    for (uint32_t z = 0; z < w.d; z++)
        for (uint64_t y = 0; y < rows; y++) std::memcpy(w.data.data() + (z * rows + y) * row, p + z * slice + y * stride, row);
    {
        std::lock_guard lk(objects_lock());
        t->writes.push_back(std::move(w));
        t->has_writes.store(true, std::memory_order_release);
    }
    ensure_contents(cb, c.a[1]);  // now, in command order
}

}  // namespace

void replay_transfer(VkCommandBuffer cb, const Cmd& c, const CmdList& list) {
    if (c.op == Cmd::ClearTexture) replay_clear_texture(cb, c, list);
    if (c.op == Cmd::ClearBuffer) replay_clear_buffer(cb, c);
    if (c.op == Cmd::CopyBufferToTexture) replay_copy_buffer_to_texture(cb, c, list);
}

NX_HLE("nvnCommandBufferCopyTextureToTexture", CopyTextureToTexture);
NX_HLE("nvnCommandBufferClearTexture", ClearTexture);
NX_HLE("nvnCommandBufferClearBuffer", ClearBuffer);
NX_HLE("nvnCommandBufferCopyBufferToTexture", CopyBufferToTexture);
NX_HLE("nvnCommandBufferSetCopyRowStride", SetCopyRowStride);
NX_HLE("nvnCommandBufferSetCopyImageStride", SetCopyImageStride);

}  // namespace nx::nvn
