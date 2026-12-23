// Arrays of textures whose handles sit in a uniform block, one per element of an array of structs (Bezel's lights: a
// shadow map or a cube map each). The shader computes the handle's address, base + i * stride, and the translator turns
// that into an array indexed by address / 8 with a guessed length of 32: past the first 256 bytes of the block every
// index clamps to the last element. Here the index becomes i, and the binding says where the handles are, so the draw
// can write one texture per element (gather_textures).
#include <map>
#include <set>

#include "nvn_shaders.h"

namespace nx::nvn {
namespace {

enum : uint32_t {
    OpExtInst = 12, OpTypeInt = 21, OpConstant = 43, OpFunction = 54, OpVariable = 59, OpLoad = 61, OpStore = 62,
    OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpBitcast = 124, OpIAdd = 128, OpISub = 130,
    OpIMul = 132, OpUDiv = 134, OpShiftRightLogical = 194, OpShiftLeftLogical = 196, OpBitwiseAnd = 199,
    GlslUMin = 38,
};

struct Linear {  // base + stride * (one variable)
    uint32_t base = 0, stride = 0, variable = 0;
    bool valid = true;
};

struct Module {
    std::map<uint32_t, const uint32_t*> defs;  // id -> its instruction (the first word: length and opcode)
    std::map<uint32_t, uint32_t> constants;
    std::map<uint32_t, uint32_t> stored;  // variable -> the value of its only store, 0 when there are more

    uint32_t op(uint32_t id) const {
        auto it = defs.find(id);
        return it == defs.end() ? 0 : it->second[0] & 0xffff;
    }
    uint32_t arg(uint32_t id, uint32_t k) const { return defs.at(id)[3 + k]; }
    // The value behind bitcasts and variables written once.
    uint32_t source(uint32_t id) const {
        for (int guard = 0; guard < 64; guard++) {
            if (op(id) == OpBitcast) {
                id = arg(id, 0);
            } else if (op(id) == OpLoad) {
                auto s = stored.find(arg(id, 0));
                if (s == stored.end() || !s->second) return id;
                id = s->second;
            } else {
                return id;
            }
        }
        return id;
    }
    bool constant(uint32_t id, uint32_t& value) const {
        auto it = constants.find(source(id));
        if (it == constants.end()) return false;
        value = it->second;
        return true;
    }
    // a op constant, in either order for the commutative ones.
    bool with_constant(uint32_t id, uint32_t want, uint32_t& a, uint32_t& value) const {
        if (op(id) != want) return false;
        a = arg(id, 0);
        if (constant(arg(id, 1), value)) return true;
        if (want == OpShiftRightLogical || want == OpShiftLeftLogical) return false;
        a = arg(id, 1);
        return constant(arg(id, 0), value);
    }
    Linear linear(uint32_t id, int depth = 0) const {
        id = source(id);
        uint32_t value, a;
        if (constant(id, value)) return {value, 0, 0};
        const Linear opaque{0, 1, op(id) == OpLoad ? arg(id, 0) : id};
        if (depth > 32) return opaque;
        if (op(id) == OpIAdd) {
            Linear x = linear(arg(id, 0), depth + 1), y = linear(arg(id, 1), depth + 1);
            if (!x.stride) std::swap(x, y);
            x.valid = x.valid && y.valid && (!y.stride || y.variable == x.variable);
            x.base += y.base, x.stride += y.stride;
            return x;
        }
        if (with_constant(id, OpIMul, a, value) || with_constant(id, OpShiftLeftLogical, a, value)) {
            const uint32_t by = op(id) == OpIMul ? value : 1u << (value & 31);
            Linear x = linear(a, depth + 1);
            x.base *= by, x.stride *= by;
            return x;
        }
        if (with_constant(id, OpShiftRightLogical, a, value)) {
            const uint32_t by = 1u << (value & 31);
            Linear x = linear(a, depth + 1);
            if (!x.valid || x.base % by || x.stride % by) return opaque;
            x.base /= by, x.stride /= by;
            return x;
        }
        return opaque;
    }
    // The translator's index: ((word >> 2) << 1) + ((word & 3) >> 1), half the handle's word in the block. 0: another.
    uint32_t handle_word(uint32_t id) const {
        id = source(id);
        if (op(id) != OpIAdd) return 0;
        uint32_t high, low, word, word2, n;
        if (!with_constant(source(arg(id, 0)), OpShiftLeftLogical, high, n) || n != 1) return 0;
        if (!with_constant(source(high), OpShiftRightLogical, word, n) || n != 2) return 0;
        if (!with_constant(source(arg(id, 1)), OpShiftRightLogical, low, n) || n != 1) return 0;
        if (!with_constant(source(low), OpBitwiseAnd, word2, n) || n != 3) return 0;
        return source(word) == source(word2) ? word : 0;
    }
};

}  // namespace

bool index_texture_arrays(std::vector<uint32_t>& code, ShaderReflection& refl) {
    std::map<uint32_t, DescriptorBinding*> arrays;  // by binding number
    for (DescriptorBinding& b : refl.bindings)
        if (b.set == 2 && b.count > 1) arrays[b.binding] = &b;
    if (arrays.empty() || code.size() < 5) return false;

    Module m;
    std::map<uint32_t, uint32_t> set, binding;
    std::vector<std::pair<uint32_t, uint32_t>> uses;  // binding, index id
    uint32_t type_uint = 0;
    size_t first_function = 0;
    for (size_t i = 5; i < code.size();) {
        const uint32_t* w = &code[i];
        const uint32_t len = w[0] >> 16, op = w[0] & 0xffff;
        if (!len || i + len > code.size()) return false;
        if (op == OpFunction && !first_function) first_function = i;
        if (op == OpTypeInt && w[2] == 32 && w[3] == 0) type_uint = w[1];
        if (op == OpDecorate && len == 4 && w[2] == 34) set[w[1]] = w[3];
        if (op == OpDecorate && len == 4 && w[2] == 33) binding[w[1]] = w[3];
        if (op == OpConstant && len == 4) m.constants[w[2]] = w[3];
        if (op == OpStore) {
            auto [it, fresh] = m.stored.try_emplace(w[1], w[2]);
            if (!fresh) it->second = 0;
        }
        const bool value = (op == OpExtInst && len == 7) || op == OpLoad || op == OpBitcast || op == OpIAdd ||
                           op == OpIMul || op == OpShiftRightLogical || op == OpShiftLeftLogical || op == OpBitwiseAnd;
        if (value) m.defs[w[2]] = w;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5)
            if (auto b = binding.find(w[3]); b != binding.end() && set[w[3]] == 2 && arrays.count(b->second))
                uses.push_back({b->second, w[4]});
        i += len;
    }
    if (!type_uint || !first_function) return false;

    struct Site {
        uint32_t word, base, stride;  // in 32-bit words
    };
    std::map<uint32_t, Site> sites;                 // the UMin that clamps the index -> what replaces its operand
    std::map<uint32_t, std::set<uint32_t>> by_binding;
    std::set<uint32_t> bad;
    for (auto [b, index] : uses) {
        const uint32_t clamp = m.source(index);
        Site s{};
        if (m.op(clamp) == OpExtInst && m.arg(clamp, 1) == GlslUMin && m.defs[clamp][1] == type_uint)
            s.word = m.handle_word(m.arg(clamp, 2));
        const Linear l = s.word ? m.linear(s.word) : Linear{};
        DescriptorBinding& d = *arrays[b];
        if (!s.word || !l.valid || !l.stride || (d.array_stride && (d.array_base != l.base * 4 || d.array_stride != l.stride * 4))) {
            bad.insert(b);
            continue;
        }
        s.base = l.base, s.stride = l.stride;
        d.array_base = l.base * 4, d.array_stride = l.stride * 4;
        sites[clamp] = s, by_binding[b].insert(clamp);
    }
    for (uint32_t b : bad) {  // an access of another form: the array stays as the translator left it
        arrays[b]->array_base = arrays[b]->array_stride = 0;
        for (uint32_t clamp : by_binding[b]) sites.erase(clamp);
    }
    for (auto& [b, clamps] : by_binding)  // (a clamp shared with such an array is left alone for both)
        for (uint32_t clamp : clamps)
            if (!sites.count(clamp)) arrays[b]->array_base = arrays[b]->array_stride = 0;
    if (sites.empty()) return false;

    uint32_t bound = code[3];
    std::map<uint32_t, uint32_t> made;  // value -> constant id
    std::vector<uint32_t> out(code.begin(), code.begin() + long(first_function));
    for (auto& [clamp, s] : sites)
        for (uint32_t v : {s.base, s.stride})
            if (made.try_emplace(v, bound).second) out.insert(out.end(), {(4u << 16) | OpConstant, type_uint, bound++, v});
    for (size_t i = first_function; i < code.size();) {
        const uint32_t* w = &code[i];
        const uint32_t len = w[0] >> 16, op = w[0] & 0xffff;
        auto it = op == OpExtInst && len == 7 ? sites.find(w[2]) : sites.end();
        if (it != sites.end()) {
            const Site& s = it->second;
            uint32_t word = s.word;
            if (m.defs[word][1] != type_uint) {
                out.insert(out.end(), {(4u << 16) | OpBitcast, type_uint, bound, word});
                word = bound++;
            }
            out.insert(out.end(), {(5u << 16) | OpISub, type_uint, bound, word, made[s.base],  //
                                   (5u << 16) | OpUDiv, type_uint, bound + 1, bound, made[s.stride],
                                   w[0], w[1], w[2], w[3], w[4], bound + 1, w[6]});
            bound += 2;
        } else {
            out.insert(out.end(), w, w + len);
        }
        i += len;
    }
    out[3] = bound;
    code.swap(out);
    return true;
}

}  // namespace nx::nvn
