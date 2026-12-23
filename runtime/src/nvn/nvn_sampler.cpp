// NVN sampler states as Vulkan samplers (split from nvn_pipeline.cpp).
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <unordered_map>

// Only the digest uses AES instructions. Keep the dispatcher on the baseline ISA.
#if defined(__x86_64__) && ((defined(_WIN32) && defined(__clang__)) || \
    (defined(__linux__) && !defined(__ANDROID__) && (defined(__clang__) || defined(__GNUC__))))
#define NX_TEXTURE_AESNI 1
#include <immintrin.h>
#endif

#include "nvn_pipeline.h"

namespace nx::nvn {

using namespace nx::vk;

namespace {

VkSamplerAddressMode vk_wrap(uint32_t w) {  // NVN: 0 clamp, 1 repeat, 2 mirror clamp, 3 mirror clamp to edge,
    switch (w) {                            // 4 mirror clamp to border, 5 clamp to border, 6 mirrored repeat, 7 edge
        case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case 2:
        case 3:
        case 4: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
        case 5: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        case 6: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

std::atomic<int> g_anisotropy{0};  // the player's setting: 0 the game's own, else 2, 4, 8 or 16

// Anisotropic filtering raised to the player's level (NX_ANISOTROPY=<0|2|4|8|16> overrides the setting). Latched at
// the first sampler: samplers are cached per texture slot for the session, so a change applies after a restart.
float anisotropy_floor() {
    static const float level = [] {
        int a = g_anisotropy.load();
        if (const char* e = std::getenv("NX_ANISOTROPY")) a = std::atoi(e);
        a = a >= 16 ? 16 : a >= 8 ? 8 : a >= 4 ? 4 : a >= 2 ? 2 : 0;
        if (a && !vk_features().samplerAnisotropy) {
            log("nvn/vk: anisotropic filtering %dx asked, the GPU has none", a);
            return 0.0f;
        }
        if (a) log("nvn/vk: anisotropic filtering at least %dx on mipmapped linear samplers", a);
        return float(a);
    }();
    return level;
}

}  // namespace

void set_anisotropy(int level) { g_anisotropy = level; }

// ---- samplers -------------------------------------------------------------------------------------------------------

bool anisotropy_raised(const SamplerInfo& s) {
    uint32_t m = s.min_filter;
    bool linear = (m == 3 || m == 5) && s.mag_filter == 1;  // mipmapped, linear min and mag
    return linear && anisotropy_floor() > s.max_anisotropy;
}

VkSampler sampler_for(const SamplerInfo& s, bool shadow, bool game_anisotropy) {
    // Asked per texture binding of every draw: the key is the state's bytes and the flags (what the std::string key
    // of before held, compared the same way), hashed; no allocation on a hit.
    using Key = ByteKey<sizeof(SamplerInfo) + 2>;
    static std::unordered_map<Key, VkSampler, ByteKeyHash> cache;
    Key key;
    std::memcpy(key.b, &s, sizeof s);
    key.b[sizeof s] = shadow ? '1' : '0';
    key.b[sizeof s + 1] = game_anisotropy ? '1' : '0';
    auto& v = cache[key];
    if (v) return v;
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    // NVN min filter: 0 nearest, 1 linear, 2 nearest mip nearest, 3 linear mip nearest, 4 nearest mip linear,
    // 5 linear mip linear; mag: 0 nearest, 1 linear.
    uint32_t m = s.min_filter;
    ci.minFilter = (m == 1 || m == 3 || m == 5) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.magFilter = s.mag_filter == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    ci.mipmapMode = (m == 4 || m == 5) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = vk_wrap(s.wrap[0]);
    ci.addressModeV = vk_wrap(s.wrap[1]);
    ci.addressModeW = vk_wrap(s.wrap[2]);
    ci.mipLodBias = s.lod_bias;
    // Games pass lod_min -1000 ("no limit"); Metal wants lodMinClamp >= 0, and a negative one made the glyph
    // sampler return 0 (all text invisible).
    ci.minLod = m <= 1 ? 0.0f : std::max(0.0f, s.lod_min);
    ci.maxLod = m <= 1 ? 0.25f : std::max(ci.minLod, s.lod_max);  // no mipmapping: level 0 only
    // The game's anisotropy, raised to the player's level for mipmapped linear sampling (never for nearest
    // filtering: pixel-art and lookup textures stay exact). `game_anisotropy`: the game's alone, for what the GPU
    // rendered (anisotropic taps along a post-process pass's derivatives smeared the depth and colour targets across
    // silhouettes: bright outlines around characters, vfjoo888/SuperWonders#120).
    float aniso = s.max_anisotropy;
    if (!game_anisotropy && anisotropy_raised(s)) aniso = std::max(aniso, anisotropy_floor());
    if (aniso > 1.0f && !vk_features().samplerAnisotropy) aniso = 1.0f;
    ci.anisotropyEnable = aniso > 1.0f;
    ci.maxAnisotropy = std::min(aniso, 16.0f);
    ci.compareEnable = shadow;
    ci.compareOp = shadow ? vk_compare(s.compare_func) : VK_COMPARE_OP_ALWAYS;
    static const bool all_shadow = std::getenv("NX_SHADOW_TEST") && !std::strcmp(std::getenv("NX_SHADOW_TEST"), "all");
    if (shadow && all_shadow) ci.compareOp = VK_COMPARE_OP_NEVER;  // everything that reads a shadow map is in shadow
    bool white = s.border[3] > 0.5f && s.border[0] > 0.5f;
    ci.borderColor = white ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                     : s.border[3] > 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                          : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    p_vkCreateSampler(vk_device(), &ci, nullptr, &v);
    return v;
}

// ---- pitch-linear texture contents (moved from nvn_pipeline.cpp) ------------------------------------------------

// Four independent lanes: one multiply chain ran at ~1 byte per cycle (Wonder's 16 MB glyph cache: ~5 ms).
uint64_t hash_memory(const uint8_t* p, uint64_t size) {
    uint64_t h[4] = {0x9E3779B97F4A7C15ull, 1, 2, 3}, n = size / 32;
    const uint64_t* w = reinterpret_cast<const uint64_t*>(p);
    for (uint64_t k = 0; k < n; k++)
        for (int l = 0; l < 4; l++) h[l] = (h[l] ^ w[4 * k + l]) * 0x100000001B3ull + (h[l] >> 29);
    uint64_t r = h[0] ^ h[1] * 3 ^ h[2] * 5 ^ h[3] * 7;
    for (uint64_t k = n * 4; k < size / 8; k++) r = (r ^ w[k]) * 0x100000001B3ull + (r >> 29);
    return r;
}

// Local change detector only. Four independent AES rounds keep the long scan pipelined.
#if defined(NX_TEXTURE_AESNI)
__attribute__((target("aes"))) static uint64_t texture_digest(const uint8_t* p, uint64_t size) {
    auto load = [](const uint8_t* q) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(q)); };
    __m128i a = _mm_set_epi64x(size, 1), b = _mm_set_epi64x(size, 2);
    __m128i c = _mm_set_epi64x(size, 3), d = _mm_set_epi64x(size, 4);
    while (size >= 64) {
        a = _mm_aesenc_si128(a, load(p));
        b = _mm_aesenc_si128(b, load(p + 16));
        c = _mm_aesenc_si128(c, load(p + 32));
        d = _mm_aesenc_si128(d, load(p + 48));
        p += 64;
        size -= 64;
    }
    a = _mm_aesenc_si128(_mm_aesenc_si128(a, b), _mm_aesenc_si128(c, d));
    while (size >= 16) {
        a = _mm_aesenc_si128(a, load(p));
        p += 16;
        size -= 16;
    }
    uint8_t tail[16] = {};
    if (size) std::memcpy(tail, p, size);
    a = _mm_aesenc_si128(a, load(tail));
    for (int i = 0; i < 4; ++i) a = _mm_aesenc_si128(a, _mm_setzero_si128());
    const uint64_t result = _mm_cvtsi128_si64(a);
    return result ? result : 1;
}
#endif

static uint64_t texture_hash(const uint8_t* p, uint64_t size) {
#if defined(NX_TEXTURE_AESNI)
    if (size >= 4096 && __builtin_cpu_supports("aes")) return texture_digest(p, size);
#endif
    return hash_memory(p, size);
}

// A pitch-linear texture the GPU does not write: did the CPU change it since the last upload?
void check_linear_content(Texture& t) {
    // Every 4th presented frame at most (every 4th submit was about every frame, ~1 ms); a new glyph shows 3 frames late.
    uint64_t frame = g_frame.load(std::memory_order_relaxed) + 1;
    static const uint64_t hash_small = [] {
        const char* e = std::getenv("NX_HASH_SMALL");
        return e ? std::strtoull(e, nullptr, 10) : 0;
    }();
    bool small = hash_small && t.storage_size <= hash_small;
    if ((!t.stride && !small) || !t.memory || !t.image || t.image->rendered ||
        (t.hashed_submit && t.hashed_submit + (t.watched ? 1 : 4) > frame))
        return;
    t.hashed_submit = frame;
    // 1 MB and more (the glyph cache): page protection says whether the CPU wrote it, every frame, at no cost.
    if (t.stride && t.storage_size >= (1u << 20)) {
        if (!t.watched && !t.content_hash) t.watched = plat::write_watch_add(t.memory, t.storage_size);
        if (t.watched) {
            if (plat::write_watch_take(t.memory) && t.content_hash) {
                t.dirty = true;
                static uint64_t n = 0;
                if (++n == 1 || n % 100 == 0) log("nvn: watched texture written by the CPU (%llu times)", (unsigned long long)n);
            }
            t.content_hash = 1;  // the first take only arms the watch (the image was just uploaded)
            return;
        }
    }
    uint64_t h = texture_hash(reinterpret_cast<const uint8_t*>(t.memory), t.storage_size);
    if (t.content_hash && h != t.content_hash) {
        t.dirty = true;
        static int logged = 0;
        if (!t.stride && logged++ < 100)
            log("nvn: block-linear texture %llux%u f%x (%llu bytes) changed by the CPU", (unsigned long long)t.width,
                t.height, t.format, (unsigned long long)t.storage_size);
    }
    t.content_hash = h;
}

}  // namespace nx::nvn
