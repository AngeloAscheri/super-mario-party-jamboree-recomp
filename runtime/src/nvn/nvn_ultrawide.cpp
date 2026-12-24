#include "nvn_ultrawide.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "nvn.h"
#include <nx/runtime.h>

#include "platform.h"
#include "svc_am.h"

namespace nx::nvn {

namespace {

constexpr double k169 = 16.0 / 9.0;

float init_factor() {
    const char* e = std::getenv("NX_ULTRAWIDE");
    if (!e || !*e || e[0] == '0') return 1.0f;
    double aspect = 0;
    unsigned w = 0, h = 0;
    if (std::sscanf(e, "%ux%u", &w, &h) == 2 && h) {
        aspect = double(w) / h;
    } else if (std::sscanf(e, "%u:%u", &w, &h) == 2 && h) {
        aspect = double(w) / h;
    } else {  // "1" / "auto": the window's shape
        uint32_t ww = 0, wh = 0;
        plat::window_size(ww, wh);
        if (wh) aspect = double(ww) / wh;
    }
    float k = float(aspect / k169);
    if (k >= 0.98f && k <= 1.02f) k = 1.0f;  // ~16:9: nothing to do
    if (k < 0.5f) k = 0.5f;
    if (k > 3.0f) k = 3.0f;
    log("nvn: ultrawide: display aspect %.4f, render targets widened by %.4f", aspect, double(k));
    return k;
}

}  // namespace

float uw_factor() {
    static const float k = init_factor();
    return k;
}

namespace {
std::vector<const char*>& kept_modules() {
    static std::vector<const char*> v;
    return v;
}
std::atomic<int> g_kept_loaded{0};
}  // namespace

void uw_keep_169(std::vector<const char*> modules) { kept_modules() = std::move(modules); }

void uw_module(const char* name, bool loaded) {
    if (!uw_on()) return;
    for (const char* m : kept_modules())
        if (!std::strcmp(m, name)) {
            g_kept_loaded += loaded ? 1 : -1;
            log("nvn: ultrawide: %s %s", name, loaded ? "is shown in 16:9" : "is over");
        }
}

float uw_shown_factor() { return g_kept_loaded.load(std::memory_order_relaxed) > 0 ? 1.0f : uw_factor(); }

uint32_t uw_shown_width(uint32_t w) {
    return std::max(1u, uint32_t(std::lround(double(w) * uw_shown_factor() / uw_factor())));
}

uint32_t uw_widen(uint32_t w) {
    uint32_t v = uint32_t(std::lround(double(w) * uw_factor()));
    return v & ~1u;
}

bool uw_is_target(const Texture& t) {
    if (!uw_on() || t.target != 1 || !(t.flags & 8) || t.width < 16 || t.height < 9) return false;
    return std::fabs(double(t.width) / double(t.height) - k169) / k169 <= 0.03;
}

uint32_t uw_host_width(const Texture& t, float render_scale) {
    if (!uw_is_target(t)) return std::max(1u, uint32_t(std::lround(double(t.width) * double(render_scale))));
    uint32_t w = std::max(2u, uint32_t(std::lround(double(t.width) * double(render_scale) * double(uw_factor()))));
    w &= ~1u;
    if (internal_resolution_preset() == 6 && t.width >= 1360) {
        uint32_t dw = 0, dh = 0;
        native_display_size(dw, dh);
        if (dw >= 640 && std::abs(int64_t(dw) - int64_t(w)) <= 2) w = dw;
    }
    return w;
}

bool g_uw_wide = false;

bool uw_fragcoord_x_on() {
    if (!uw_on()) return false;
    static const bool off = std::getenv("NX_UW_FRAGCOORD_X") && std::getenv("NX_UW_FRAGCOORD_X")[0] == '0';
    return !off;
}

namespace {
enum : uint32_t {
    OpEntryPoint = 15, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeStruct = 30, OpTypePointer = 32,
    OpConstant = 43, OpFunction = 54, OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpDecorate = 71, OpFDiv = 136,
    DecorationBuiltIn = 11, DecorationBinding = 33, DecorationDescriptorSet = 34, BuiltInFragCoord = 15,
    StorageUniform = 2, ModelFragment = 4,
};
}  // namespace

bool patch_fragcoord_x_scale(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    if (in.size() < 5) return false;
    struct Inst { size_t at; uint32_t op, len; };
    std::vector<Inst> insts;
    insts.reserve(in.size() / 3);
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        i += len;
    }

    uint32_t bound = in[3], fc_var = 0, f32 = 0, i32 = 0, u32 = 0, v4f = 0, ptr_uniform_f32 = 0;
    bool is_fragment = false;
    std::unordered_map<uint32_t, uint32_t> dec_set, dec_bind, int_const, i32_const;
    std::unordered_map<uint32_t, std::vector<uint32_t>> struct_members;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_pointee;
    size_t first_function = in.size();

    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPoint && n.len >= 3 && w[1] == ModelFragment) {
            is_fragment = true;
        } else if (n.op == OpDecorate && n.len >= 4) {
            if (w[2] == DecorationBuiltIn && w[3] == BuiltInFragCoord) fc_var = w[1];
            else if (w[2] == DecorationDescriptorSet) dec_set[w[1]] = w[3];
            else if (w[2] == DecorationBinding) dec_bind[w[1]] = w[3];
        } else if (n.op == OpTypeFloat && n.len == 3 && w[2] == 32) {
            f32 = w[1];
        } else if (n.op == OpTypeInt && n.len == 4 && w[2] == 32) {
            if (w[3] == 1) i32 = w[1];
            else if (w[3] == 0) u32 = w[1];
        } else if (n.op == OpTypeVector && n.len == 4 && f32 && w[2] == f32 && w[3] == 4) {
            v4f = w[1];
        } else if (n.op == OpTypeStruct && n.len >= 2) {
            struct_members.emplace(w[1], std::vector<uint32_t>(w + 2, w + n.len));
        } else if (n.op == OpTypePointer && n.len == 4) {
            ptr_pointee[w[1]] = {w[2], w[3]};
            if (w[2] == StorageUniform && f32 && w[3] == f32) ptr_uniform_f32 = w[1];
        } else if (n.op == OpConstant && n.len == 4 && ((i32 && w[1] == i32) || (u32 && w[1] == u32))) {
            int_const[w[2]] = w[3];
            if (i32 && w[1] == i32) i32_const[w[3]] = w[2];
        } else if (n.op == OpFunction && first_function == in.size()) {
            first_function = n.at;
        }
    }
    if (!is_fragment || !fc_var || !f32 || !v4f || first_function == in.size()) return false;

    uint32_t sb_var = 0;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op != OpVariable || n.len < 4 || w[3] != StorageUniform) continue;
        auto b = dec_bind.find(w[2]);
        if (b == dec_bind.end() || b->second != 0) continue;
        auto s = dec_set.find(w[2]);
        if (s != dec_set.end() && s->second != 0) continue;
        auto pt = ptr_pointee.find(w[1]);
        if (pt == ptr_pointee.end() || pt->second.first != StorageUniform) continue;
        auto sm = struct_members.find(pt->second.second);
        if (sm != struct_members.end() && sm->second.size() > 3 && sm->second[3] == v4f) {
            sb_var = w[2];
            break;
        }
    }
    if (!sb_var) return false;

    struct AccessChain {
        uint32_t base = 0;
        uint32_t count = 0;
        uint32_t idx[2] = {};
    };
    std::unordered_map<uint32_t, AccessChain> ac;
    std::unordered_map<uint32_t, uint32_t> ld;
    std::unordered_set<uint32_t> fc_x_vals;
    std::unordered_set<size_t> target_fdivs;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpAccessChain && (n.len == 5 || n.len == 6)) {
            auto i0 = int_const.find(w[4]);
            if (i0 == int_const.end()) continue;
            AccessChain chain{w[3], n.len - 4, {i0->second, 0}};
            if (n.len == 6) {
                auto i1 = int_const.find(w[5]);
                if (i1 == int_const.end()) continue;
                chain.idx[1] = i1->second;
            }
            ac[w[2]] = chain;
        } else if (n.op == OpLoad && n.len >= 4) {
            ld[w[2]] = w[3];
            auto a = ac.find(w[3]);
            if (a != ac.end() && a->second.base == fc_var && a->second.count == 1 && a->second.idx[0] == 0)
                fc_x_vals.insert(w[2]);
        } else if (n.op == OpFDiv && n.len == 5 && w[1] == f32 && fc_x_vals.count(w[3])) {
            auto l = ld.find(w[4]);
            if (l == ld.end()) continue;
            auto a = ac.find(l->second);
            if (a != ac.end() && a->second.base == sb_var && a->second.count == 2 && a->second.idx[0] == 5 &&
                a->second.idx[1] == 0) {
                target_fdivs.insert(n.at);
            }
        }
    }
    if (target_fdivs.empty()) return false;

    std::vector<uint32_t> globals;
    if (!i32) {
        i32 = bound++;
        globals.insert(globals.end(), {(4u << 16) | OpTypeInt, i32, 32, 1});
    }
    if (!ptr_uniform_f32) {
        ptr_uniform_f32 = bound++;
        globals.insert(globals.end(), {(4u << 16) | OpTypePointer, ptr_uniform_f32, StorageUniform, f32});
    }
    auto find_or_add_i32 = [&](uint32_t val) {
        if (auto it = i32_const.find(val); it != i32_const.end()) return it->second;
        const uint32_t id = bound++;
        globals.insert(globals.end(), {(4u << 16) | OpConstant, i32, id, val});
        return id;
    };
    const uint32_t c3 = find_or_add_i32(3);
    const uint32_t c2 = find_or_add_i32(2);

    out.clear();
    out.reserve(in.size() + globals.size() + target_fdivs.size() * 10);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (const Inst& n : insts) {
        if (n.at == first_function && !globals.empty()) out.insert(out.end(), globals.begin(), globals.end());
        const uint32_t* w = &in[n.at];
        if (target_fdivs.count(n.at)) {
            const uint32_t ptr_id = bound++;
            const uint32_t scale_id = bound++;
            out.insert(out.end(), {(6u << 16) | OpAccessChain, ptr_uniform_f32, ptr_id, sb_var, c3, c2,
                                   (4u << 16) | OpLoad, f32, scale_id, ptr_id,
                                   w[0], w[1], w[2], w[3], scale_id});
        } else {
            out.insert(out.end(), w, w + n.len);
        }
    }
    out[3] = bound;
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed))
        log("nvn: ultrawide: fragment gl_FragCoord.x scaling enabled (NX_UW_FRAGCOORD_X=0 to disable)");
    return true;
}

}  // namespace nx::nvn
