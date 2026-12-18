// Shadow filtering for enlarged shadow maps (the shadow resolution setting, render_scale_for in nvn_image.cpp).
// The game softens a shadow's edge with a few depth-compare samples a fixed distance apart, in fractions of its own
// map: each is a bilinear sample, as wide as a texel of that map, so together they cover the edge without gaps. In a map
// with 4 x 4 texels for each of the game's, a sample is only a quarter as wide: the gaps show, and the edge turns into
// several hard, stepped copies of itself (Captain Toad's Super Bell Hill, under the wooden rail).
// Here each of those samples becomes the average of N x N samples (N: the setting) spread over the texel it stood for.
// The scale of the bound map is read from the support buffer, so a map left at its own size is sampled as before.
#include <cstdlib>
#include <cstring>
#include <map>

#include "nvn_pipeline.h"
#include "nvn_vk.h"

namespace nx::nvn {

namespace {

enum : uint32_t {
    OpEntryPoint = 15, OpCapability = 17, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
    OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeStruct = 30, OpTypePointer = 32, OpConstant = 43,
    OpFunction = 54, OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpDecorate = 71,
    OpCompositeConstruct = 80, OpCompositeExtract = 81, OpImageSampleDrefImplicitLod = 89, OpImage = 100,
    OpImageQuerySizeLod = 103, OpConvertSToF = 111, OpFAdd = 129, OpFMul = 133, OpFDiv = 136, OpSelect = 169,
    OpFOrdGreaterThan = 186,
    CapabilityImageQuery = 50, DecorationBinding = 33, DecorationDescriptorSet = 34, StorageUniform = 2,
    ModelFragment = 4, Dim2D = 1, kTextureSet = 2, kRenderScaleMember = 5,  // (SupportBuffer::render_scale)
};

struct Inst {
    size_t at;
    uint32_t op, len;
};

}  // namespace

int shadow_filter_taps() {
    static const bool off = [] {
        const char* e = std::getenv("NX_SHADOW_FILTER");
        return e && e[0] == '0';
    }();
    return off ? 1 : shadow_scale_multiplier();
}

bool patch_shadow_filter(const std::vector<uint32_t>& in, uint32_t taps, std::vector<uint32_t>& out) {
    if (in.size() < 5 || taps < 2) return false;
    std::vector<Inst> insts;
    insts.reserve(in.size() / 3);
    bool any = false;
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || i + len > in.size()) return false;
        insts.push_back({i, in[i] & 0xffff, len});
        any |= insts.back().op == OpImageSampleDrefImplicitLod;
        i += len;
    }
    if (!any) return false;

    struct Image {
        uint32_t type = 0;
        bool usable = false, arrayed = false;
    };
    uint32_t bound = in[3], f32 = 0, i32 = 0, boolean = 0, ptr_f32 = 0, support = 0;
    uint32_t vf[4] = {}, vi[4] = {};  // float and int vectors, by their size
    bool fragment = false, query = false;
    std::map<uint32_t, uint32_t> set, binding, arrays, support_struct;  // id -> value; array -> element; struct -> member
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> pointers;         // pointer type -> storage class, pointee
    std::map<uint32_t, Image> images, sampled;                          // by type id
    std::map<uint32_t, uint32_t> loaded;                                // sampled image value -> variable
    std::map<uint32_t, uint32_t> value_type;
    size_t first_function = in.size();
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPoint && n.len >= 3) fragment = w[1] == ModelFragment;
        else if (n.op == OpCapability) query |= w[1] == CapabilityImageQuery;
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationDescriptorSet) set[w[1]] = w[3];
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationBinding) binding[w[1]] = w[3];
        else if (n.op == OpTypeBool) boolean = w[1];
        else if (n.op == OpTypeFloat && n.len == 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeInt && n.len == 4 && w[2] == 32 && w[3] == 1) i32 = w[1];
        else if (n.op == OpTypeVector && n.len == 4 && w[3] <= 3) {
            if (f32 && w[2] == f32) vf[w[3]] = w[1];
            if (i32 && w[2] == i32) vi[w[3]] = w[1];
        } else if (n.op == OpTypeImage && n.len >= 9) {
            images[w[1]] = {w[1], w[3] == Dim2D && w[6] == 0 && w[7] == 1, w[5] == 1};  // 2D, one sample, sampled
        } else if (n.op == OpTypeSampledImage) {
            sampled[w[1]] = images[w[2]];
        } else if (n.op == OpTypeArray) {
            arrays[w[1]] = w[2];
        } else if (n.op == OpTypeStruct && n.len > 2 + kRenderScaleMember) {
            support_struct[w[1]] = w[2 + kRenderScaleMember];
        } else if (n.op == OpTypePointer && n.len == 4) {
            pointers[w[1]] = {w[2], w[3]};
            if (w[2] == StorageUniform && f32 && w[3] == f32) ptr_f32 = w[1];
        } else if (n.op == OpVariable && w[3] == StorageUniform && binding.count(w[2]) && !binding[w[2]] && !set[w[2]]) {
            const uint32_t member = support_struct[pointers[w[1]].second];
            if (f32 && member && arrays[member] == f32) support = w[2];
        } else if (n.op == OpLoad && sampled.count(w[1])) {
            loaded[w[2]] = w[3], value_type[w[2]] = w[1];
        } else if (n.op == OpFunction && first_function == in.size()) {
            first_function = n.at;
        }
    }
    if (!fragment || !f32 || !support || first_function == in.size()) return false;

    // The samples to replace, and the render_scale entry of each one's texture (make_support in nvn_sets.cpp).
    std::map<size_t, uint32_t> sites;
    bool flat = false, arrayed = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op != OpImageSampleDrefImplicitLod || (n.len != 6 && !(n.len == 7 && w[6] == 0)) || w[1] != f32) continue;
        auto v = loaded.find(w[3]);
        if (v == loaded.end() || !binding.count(v->second) || set[v->second] != kTextureSet) continue;
        const Image& image = sampled[value_type[w[3]]];
        const uint32_t index = 1 + binding[v->second] % 128;
        if (!image.usable || index > 64) continue;
        sites[n.at] = index;
        (image.arrayed ? arrayed : flat) = true;
    }
    if (sites.empty()) return false;

    std::vector<uint32_t> globals;
    auto global = [&](std::initializer_list<uint32_t> words) { globals.insert(globals.end(), words); };
    auto constant = [&](uint32_t type, uint32_t bits) {
        const uint32_t id = bound++;
        global({(4u << 16) | OpConstant, type, id, bits});
        return id;
    };
    auto float_constant = [&](float value) {
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof bits);
        return constant(f32, bits);
    };
    if (!i32) i32 = bound++, global({(4u << 16) | OpTypeInt, i32, 32, 1});
    if (!boolean) boolean = bound++, global({(2u << 16) | OpTypeBool, boolean});
    for (uint32_t size : {2u, 3u}) {
        if (size == 3 && !arrayed) continue;
        if (!vf[size]) vf[size] = bound++, global({(4u << 16) | OpTypeVector, vf[size], f32, size});
        if ((size == 3 ? arrayed : flat) && !vi[size])
            vi[size] = bound++, global({(4u << 16) | OpTypeVector, vi[size], i32, size});
    }
    if (!ptr_f32) ptr_f32 = bound++, global({(4u << 16) | OpTypePointer, ptr_f32, StorageUniform, f32});
    const uint32_t member = constant(i32, kRenderScaleMember), level = constant(i32, 0);
    const uint32_t zero = float_constant(0.0f), one = float_constant(1.0f);
    const uint32_t weight = float_constant(1.0f / float(taps * taps));
    std::vector<uint32_t> steps;  // the samples' places across one of the game's texels, from its middle
    for (uint32_t i = 0; i < taps; i++) steps.push_back(float_constant((float(i) + 0.5f) / float(taps) - 0.5f));
    std::map<uint32_t, uint32_t> entries;
    for (const auto& [at, index] : sites)
        if (!entries.count(index)) entries[index] = constant(i32, index);

    out.assign(in.begin(), in.begin() + 5);
    if (!query) out.insert(out.end(), {(2u << 16) | OpCapability, CapabilityImageQuery});
    auto emit = [&](std::initializer_list<uint32_t> words) { out.insert(out.end(), words); };
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.at == first_function) out.insert(out.end(), globals.begin(), globals.end());
        auto site = sites.find(n.at);
        if (site == sites.end()) {
            out.insert(out.end(), w, w + n.len);
            continue;
        }
        const Image& image = sampled[value_type[w[3]]];
        const uint32_t size = image.arrayed ? 3 : 2;
        // texel = (scale > 1 ? scale : 0) / textureSize: one of the game's texels, or nothing in a map of its own size
        const uint32_t pointer = bound++, scale = bound++, larger = bound++, spread = bound++;
        emit({(6u << 16) | OpAccessChain, ptr_f32, pointer, support, member, entries[site->second],
              (4u << 16) | OpLoad, f32, scale, pointer,
              (5u << 16) | OpFOrdGreaterThan, boolean, larger, scale, one,
              (6u << 16) | OpSelect, f32, spread, larger, scale, zero});
        const uint32_t picture = bound++, pixels = bound++, pixels_f = bound++;
        emit({(4u << 16) | OpImage, image.type, picture, w[3],
              (5u << 16) | OpImageQuerySizeLod, vi[size], pixels, picture, level,
              (4u << 16) | OpConvertSToF, vf[size], pixels_f, pixels});
        uint32_t texel[2], at[2];
        for (uint32_t axis = 0; axis < 2; axis++) {
            const uint32_t side = bound++;
            texel[axis] = bound++, at[axis] = bound++;
            emit({(5u << 16) | OpCompositeExtract, f32, side, pixels_f, axis,
                  (5u << 16) | OpFDiv, f32, texel[axis], spread, side,
                  (5u << 16) | OpCompositeExtract, f32, at[axis], w[4], axis});
        }
        uint32_t layer = 0;
        if (image.arrayed) layer = bound++, emit({(5u << 16) | OpCompositeExtract, f32, layer, w[4], 2});
        std::vector<uint32_t> places[2];
        for (uint32_t axis = 0; axis < 2; axis++)
            for (uint32_t step : steps) {
                const uint32_t offset = bound++, place = bound++;
                emit({(5u << 16) | OpFMul, f32, offset, texel[axis], step,
                      (5u << 16) | OpFAdd, f32, place, at[axis], offset});
                places[axis].push_back(place);
            }
        uint32_t sum = 0;
        for (uint32_t y : places[1])
            for (uint32_t x : places[0]) {
                const uint32_t coord = bound++, lit = bound++;
                if (image.arrayed) emit({(6u << 16) | OpCompositeConstruct, vf[3], coord, x, y, layer});
                else emit({(5u << 16) | OpCompositeConstruct, vf[2], coord, x, y});
                emit({(6u << 16) | OpImageSampleDrefImplicitLod, f32, lit, w[3], coord, w[5]});
                if (!sum) {
                    sum = lit;
                    continue;
                }
                const uint32_t total = bound++;
                emit({(5u << 16) | OpFAdd, f32, total, sum, lit});
                sum = total;
            }
        emit({(5u << 16) | OpFMul, f32, w[2], sum, weight});
    }
    out[3] = bound;
    return true;
}

}  // namespace nx::nvn
