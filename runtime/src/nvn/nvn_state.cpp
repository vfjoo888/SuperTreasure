// NVN command buffers (docs/NVN.md, N6): binds, state objects and draws, recorded for nvn_draw.cpp to replay.
//
// State objects are plain structs of the SDK driver; they are decoded here, while recording, through its getters
// (the game reuses its structs right after binding them). Signatures from the game's call sites (nvn_trace.txt):
//   BindProgram(cmd, program, stageBits)            BindUniformBuffer(cmd, stage, index, address, size)
//   BindStorageBuffer(cmd, stage, index, address, size)   BindTexture(cmd, stage, index, handle)
//   BindVertexBuffer(cmd, index, address, size)     BindVertexAttribState(cmd, count, const state*)  (4 bytes each)
//   BindVertexStreamState(cmd, count, const state*) (8 bytes each)   Bind{Blend,Color,...}State(cmd, const state*)
//   UpdateUniformBuffer(cmd, address, size, offset, dataSize, const void* data)
//   DrawArrays(cmd, mode, first, count)             DrawElements(cmd, mode, indexType, count, indexAddress)
//   DrawElementsBaseVertex(..., baseVertex)         DrawElementsInstanced(..., baseVertex, baseInstance, instances)
//   DrawArraysInstanced(cmd, mode, first, count, baseInstance, instances)
// Shader stages are numbered 0 vertex, 1 fragment (the pairs the game binds), 5 compute.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "nvn.h"
#include "kernel.h"
#include "nvn_shaders.h"
#include "platform.h"

namespace nx::nvn {

namespace {

// NX_NVN_STATES=1: log each distinct decoded state once (to check the NVN enum values against what the game uses).
template <typename T>
void log_state(const char* what, const T& s) {
    static const bool on = std::getenv("NX_NVN_STATES") != nullptr;
    if (!on) return;
    static std::mutex lock;
    static std::set<std::string> seen;
    std::string key(reinterpret_cast<const char*>(&s), sizeof s);
    std::lock_guard lk(lock);
    if (!seen.insert(key).second || seen.size() > 200) return;
    std::string words;
    for (size_t k = 0; k + 4 <= sizeof s; k += 4) {
        uint32_t w;
        std::memcpy(&w, reinterpret_cast<const uint8_t*>(&s) + k, 4);
        char b[16];
        std::snprintf(b, sizeof b, " %x", w);
        words += b;
    }
    log("nvn state %s:%s", what, words.c_str());
}

// ---- shaders and resources --------------------------------------------------------------------------------------

void BindProgram(CPU& c) {
    Cmd cmd{Cmd::BindProgram};
    cmd.a[0] = c.x[1];
    cmd.mask = uint32_t(c.x[2]);
    record(c.x[0], cmd);
    static const bool trace = std::getenv("NX_TRACE_PROGRAMS") != nullptr;  // binds of skinned programs (input 6)
    static int logged = 0;
    if (const auto* sh = trace && logged < 40 ? program_shaders(c.x[1]) : nullptr)
        for (const ShaderInfo* s : *sh)
            for (const ShaderIo& in : s->refl.inputs)
                if (s->stage == ShaderStage::Vertex && in.location == 6 && logged++ < 40)
                    log("nvn: skinned program %llx (vs %s) bound into cmd %llx", (unsigned long long)c.x[1],
                        s->hash.c_str(), (unsigned long long)c.x[0]);
}

void BindUniformBuffer(CPU& c) {
    Cmd cmd{Cmd::BindUniformBuffer};
    cmd.i[0] = int32_t(c.x[1]), cmd.i[1] = int32_t(c.x[2]);
    cmd.a[0] = c.x[3], cmd.a[1] = c.x[4];
    static const char* terrain_trigger = std::getenv("NX_TERRAIN_BIND_TRACE");
    if (terrain_trigger) {
        static int terrain_logs = 0;
        FILE* terrain_file = terrain_logs < 8 && cmd.i[0] == 0 && cmd.i[1] == 4 && cmd.a[1] == 57408 ? std::fopen(terrain_trigger, "rb") : nullptr;
        if (terrain_file) {
            std::fclose(terrain_file);
            ++terrain_logs;
            log("terrain bind single: address=%llx size=%llu lr=%s", (unsigned long long)cmd.a[0], (unsigned long long)cmd.a[1], describe(c.x[30]).c_str());
            backtrace(c);
        }
    }
    record(c.x[0], cmd);
}

void BindStorageBuffer(CPU& c) {
    Cmd cmd{Cmd::BindStorageBuffer};
    cmd.i[0] = int32_t(c.x[1]), cmd.i[1] = int32_t(c.x[2]);
    cmd.a[0] = c.x[3], cmd.a[1] = c.x[4];
    record(c.x[0], cmd);
}

void BindTexture(CPU& c) {
    Cmd cmd{Cmd::BindTexture};
    cmd.i[0] = int32_t(c.x[1]), cmd.i[1] = int32_t(c.x[2]);
    cmd.a[0] = c.x[3];
    record(c.x[0], cmd);
}

void BindVertexBuffer(CPU& c) {
    Cmd cmd{Cmd::BindVertexBuffer};
    cmd.i[0] = int32_t(c.x[1]);
    cmd.a[0] = c.x[2], cmd.a[1] = c.x[3];
    record(c.x[0], cmd);
}

void SetTexturePool(CPU& c) {
    Cmd cmd{Cmd::SetTexturePool};
    cmd.a[0] = c.x[1];
    record(c.x[0], cmd);
}

void SetSamplerPool(CPU& c) {
    Cmd cmd{Cmd::SetSamplerPool};
    cmd.a[0] = c.x[1];
    record(c.x[0], cmd);
}

void UpdateUniformBuffer(CPU& c) {  // the data is copied now: the game's buffer is on its stack
    Cmd cmd{Cmd::UpdateUniformBuffer};
    cmd.a[0] = c.x[1], cmd.a[1] = c.x[2], cmd.a[2] = c.x[3];
    size_t n = size_t(c.x[4]);
    record(c.x[0], cmd, reinterpret_cast<const void*>(c.x[5]), n);
}

// ---- state objects ------------------------------------------------------------------------------------------------

template <typename Key, typename Val, size_t N = 256>
struct StateCache {
    struct Entry {
        bool valid = false;
        Key key{};
        Val val{};
    };
    Entry entries[N]{};

    template <typename Fn>
    const Val& get_or_decode(const Key& k, Fn&& decode) {
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&k);
        uint64_t h = 0xCBF29CE484222325ull;
        for (size_t i = 0; i < sizeof(Key); ++i) {
            h ^= bytes[i];
            h *= 0x100000001B3ull;
        }
        Entry& e = entries[(h ^ (h >> 16)) & (N - 1)];
        if (e.valid && std::memcmp(&e.key, &k, sizeof(Key)) == 0) return e.val;
        e.val = decode();
        e.key = k;
        e.valid = true;
        return e.val;
    }
};

void BindVertexAttribState(CPU& c) {
    uint32_t n = std::min<uint32_t>(uint32_t(c.x[1]), 32);
    VertexAttrib v[32]{};
    thread_local StateCache<uint32_t, VertexAttrib> cache;
    for (uint32_t k = 0; k < n; k++) {
        uint64_t state = c.x[2] + 4 * k;
        uint32_t raw = ld<uint32_t>(state);
        v[k] = cache.get_or_decode(raw, [&] {
            uint64_t tmp = scratch(c, 16);
            VertexAttrib a{};
            driver(c, "nvnVertexAttribStateGetFormat", {state, tmp, tmp + 8});
            a.format = ld<uint32_t>(tmp);
            a.offset = uint32_t(ld<uint64_t>(tmp + 8));
            a.stream = uint32_t(driver(c, "nvnVertexAttribStateGetStreamIndex", {state}));
            log_state("attrib", a);
            return a;
        });
    }
    Cmd cmd{Cmd::BindVertexAttribs};
    cmd.n = n;
    record(c.x[0], cmd, v, n * sizeof(VertexAttrib));
}

void BindVertexStreamState(CPU& c) {
    uint32_t n = std::min<uint32_t>(uint32_t(c.x[1]), 32);
    VertexStream v[32]{};
    thread_local StateCache<uint64_t, VertexStream> cache;
    for (uint32_t k = 0; k < n; k++) {
        uint64_t state = c.x[2] + 8 * k;
        uint64_t raw = ld<uint64_t>(state);
        v[k] = cache.get_or_decode(raw, [&] {
            VertexStream s{};
            s.stride = uint32_t(driver(c, "nvnVertexStreamStateGetStride", {state}));
            s.divisor = uint32_t(driver(c, "nvnVertexStreamStateGetDivisor", {state}));
            return s;
        });
    }
    Cmd cmd{Cmd::BindVertexStreams};
    cmd.n = n;
    record(c.x[0], cmd, v, n * sizeof(VertexStream));
}

void BindBlendState(CPU& c) {
    uint64_t state = c.x[1];
    uint64_t raw = ld<uint64_t>(state);
    thread_local StateCache<uint64_t, BlendTarget> cache;
    const BlendTarget& b = cache.get_or_decode(raw, [&] {
        uint64_t tmp = scratch(c, 16);
        BlendTarget bt{};
        bt.target = uint32_t(driver(c, "nvnBlendStateGetBlendTarget", {state}));
        driver(c, "nvnBlendStateGetBlendFunc", {state, tmp, tmp + 4, tmp + 8, tmp + 12});
        bt.src_rgb = ld<uint32_t>(tmp), bt.dst_rgb = ld<uint32_t>(tmp + 4);
        bt.src_a = ld<uint32_t>(tmp + 8), bt.dst_a = ld<uint32_t>(tmp + 12);
        driver(c, "nvnBlendStateGetBlendEquation", {state, tmp, tmp + 4});
        bt.eq_rgb = ld<uint32_t>(tmp), bt.eq_a = ld<uint32_t>(tmp + 4);
        log_state("blend", bt);
        return bt;
    });
    Cmd cmd{Cmd::BindBlendState};
    record(c.x[0], cmd, &b, sizeof b);
}

void BindColorState(CPU& c) {
    uint64_t state = c.x[1];
    uint32_t raw = ld<uint32_t>(state);
    thread_local StateCache<uint32_t, ColorStateInfo> cache;
    const ColorStateInfo& s = cache.get_or_decode(raw, [&] {
        ColorStateInfo cs{};
        for (uint32_t k = 0; k < 8; k++) cs.blend_enable[k] = uint8_t(driver(c, "nvnColorStateGetBlendEnable", {state, k}) & 1);
        cs.alpha_test = uint32_t(driver(c, "nvnColorStateGetAlphaTest", {state}));
        cs.logic_op = uint32_t(driver(c, "nvnColorStateGetLogicOp", {state}));
        log_state("color", cs);
        return cs;
    });
    Cmd cmd{Cmd::BindColorState};
    record(c.x[0], cmd, &s, sizeof s);
}

void BindChannelMaskState(CPU& c) {
    uint64_t state = c.x[1];
    uint32_t raw = ld<uint32_t>(state);
    thread_local StateCache<uint32_t, ChannelMaskInfo> cache;
    const ChannelMaskInfo& s = cache.get_or_decode(raw, [&] {
        uint64_t tmp = scratch(c, 16);
        ChannelMaskInfo cm{};
        for (uint32_t k = 0; k < 8; k++) {
            for (int ch = 0; ch < 4; ch++) st<uint32_t>(tmp + 4 * ch, 0);
            driver(c, "nvnChannelMaskStateGetChannelMask", {state, k, tmp, tmp + 4, tmp + 8, tmp + 12});
            cm.mask[k] = uint8_t((ld<uint8_t>(tmp) & 1) | (ld<uint8_t>(tmp + 4) & 1) << 1 | (ld<uint8_t>(tmp + 8) & 1) << 2 |
                                  (ld<uint8_t>(tmp + 12) & 1) << 3);
        }
        return cm;
    });
    Cmd cmd{Cmd::BindChannelMaskState};
    record(c.x[0], cmd, &s, sizeof s);
}

void BindDepthStencilState(CPU& c) {
    uint64_t state = c.x[1];
    uint64_t raw = ld<uint64_t>(state);
    thread_local StateCache<uint64_t, DepthStencilInfo> cache;
    const DepthStencilInfo& s = cache.get_or_decode(raw, [&] {
        uint64_t tmp = scratch(c, 16);
        DepthStencilInfo ds{};
        ds.depth_test = uint8_t(driver(c, "nvnDepthStencilStateGetDepthTestEnable", {state}) & 1);
        ds.depth_write = uint8_t(driver(c, "nvnDepthStencilStateGetDepthWriteEnable", {state}) & 1);
        ds.depth_func = uint32_t(driver(c, "nvnDepthStencilStateGetDepthFunc", {state}));
        ds.stencil_test = uint8_t(driver(c, "nvnDepthStencilStateGetStencilTestEnable", {state}) & 1);
        for (uint32_t face = 0; face < 2; face++) {
            ds.stencil_func[face] = uint32_t(driver(c, "nvnDepthStencilStateGetStencilFunc", {state, face + 1}));
            driver(c, "nvnDepthStencilStateGetStencilOp", {state, face + 1, tmp, tmp + 4, tmp + 8});
            ds.stencil_fail[face] = ld<uint32_t>(tmp), ds.depth_fail[face] = ld<uint32_t>(tmp + 4);
            ds.depth_pass[face] = ld<uint32_t>(tmp + 8);
        }
        log_state("depth", ds);
        return ds;
    });
    Cmd cmd{Cmd::BindDepthStencilState};
    record(c.x[0], cmd, &s, sizeof s);
}

void BindPolygonState(CPU& c) {
    uint64_t state = c.x[1];
    uint32_t raw = ld<uint32_t>(state);
    thread_local StateCache<uint32_t, PolygonInfo> cache;
    const PolygonInfo& s = cache.get_or_decode(raw, [&] {
        PolygonInfo ps{};
        ps.cull = uint32_t(driver(c, "nvnPolygonStateGetCullFace", {state}));
        ps.front = uint32_t(driver(c, "nvnPolygonStateGetFrontFace", {state}));
        ps.mode = uint32_t(driver(c, "nvnPolygonStateGetPolygonMode", {state}));
        ps.offset_enables = uint32_t(driver(c, "nvnPolygonStateGetPolygonOffsetEnables", {state}));
        log_state("polygon", ps);
        return ps;
    });
    Cmd cmd{Cmd::BindPolygonState};
    record(c.x[0], cmd, &s, sizeof s);
}

// BindMultisampleState(cmd, const NVNmultisampleState*) (G7; it was a trace stub). Render targets here are single
// sampled, so only alpha to coverage is decoded (through the driver's getter, like the other state objects); sample
// counts, coverage modulation and the alpha-to-coverage dither are not.
void BindMultisampleState(CPU& c) {
    uint64_t state = c.x[1];
    Cmd cmd{Cmd::BindMultisampleState};
    if (state) {
        struct RawMs {
            uint64_t w[3];
        };
        RawMs raw{};
        std::memcpy(&raw, reinterpret_cast<const void*>(state), sizeof raw);
        thread_local StateCache<RawMs, uint32_t> cache;
        cmd.n = cache.get_or_decode(raw, [&] {
            uint32_t a2c = 0;
            if (uint64_t fn = real_proc(c, "nvnMultisampleStateGetAlphaToCoverageEnable"))
                a2c = uint32_t(guest_call(c, fn, {state}) & 1);
            log_state("multisample", a2c);
            return a2c;
        });
    }
    record(c.x[0], cmd);
}

void SetBlendColor(CPU& c) {
    Cmd cmd{Cmd::SetBlendColor};
    if (c.x[1]) std::memcpy(cmd.f, reinterpret_cast<const void*>(c.x[1]), 16);
    record(c.x[0], cmd);
}

void SetAlphaRef(CPU& c) {
    Cmd cmd{Cmd::SetAlphaRef};
    cmd.f[0] = c.v[0].f32[0];
    record(c.x[0], cmd);
}

void SetDepthRange(CPU& c) {  // (cmd, float near [s0], float far [s1])
    Cmd cmd{Cmd::SetDepthRange};
    cmd.f[0] = c.v[0].f32[0], cmd.f[1] = c.v[1].f32[0];
    record(c.x[0], cmd);
}

std::atomic<uint64_t> g_recorded_draws{0};

// ---- draws --------------------------------------------------------------------------------------------------------

void DrawArrays(CPU& c) {
    g_recorded_draws++;
    Cmd cmd{Cmd::DrawArrays};
    cmd.n = uint32_t(c.x[1]);                                    // mode
    cmd.i[0] = int32_t(c.x[2]), cmd.i[1] = int32_t(c.x[3]);      // first, count
    cmd.i[2] = 0, cmd.i[3] = 1;                                  // base instance, instances
    record(c.x[0], cmd);
}

void DrawArraysInstanced(CPU& c) {
    Cmd cmd{Cmd::DrawArrays};
    cmd.n = uint32_t(c.x[1]);
    cmd.i[0] = int32_t(c.x[2]), cmd.i[1] = int32_t(c.x[3]);
    cmd.i[2] = int32_t(c.x[4]), cmd.i[3] = int32_t(c.x[5]);
    record(c.x[0], cmd);
}

void draw_elements(CPU& c, int32_t base_vertex, int32_t base_instance, int32_t instances) {
    g_recorded_draws++;
    Cmd cmd{Cmd::DrawElements};
    cmd.n = uint32_t(c.x[1]);        // mode
    cmd.mask = uint32_t(c.x[2]);     // index type: 0 u8, 1 u16, 2 u32
    cmd.i[0] = int32_t(c.x[3]);      // count
    cmd.a[0] = c.x[4];               // index buffer address
    cmd.i[1] = base_vertex, cmd.i[2] = base_instance, cmd.i[3] = instances;
    record(c.x[0], cmd);
}

void DrawElements(CPU& c) { draw_elements(c, 0, 0, 1); }
void DrawElementsBaseVertex(CPU& c) { draw_elements(c, int32_t(c.x[5]), 0, 1); }
void DrawElementsInstanced(CPU& c) { draw_elements(c, int32_t(c.x[5]), int32_t(c.x[6]), int32_t(c.x[7])); }

void ignore(CPU&) {}

// ReportCounter(cmd, NVNcounterType, NVNbufferAddress): the GPU writes {u64 value, u64 timestamp} there when it gets
// to this point. Engines read these to know how far the GPU is (Wonder skips drawing the scene when they never
// arrive), so the replay writes them.
void ReportCounter(CPU& c) {
    Cmd cmd{Cmd::ReportCounter};
    cmd.n = uint32_t(c.x[1]);
    cmd.a[0] = c.x[2];
    record(c.x[0], cmd);
}

// Our GPU timestamps are host nanoseconds: the conversions are identities.
void GetTimestampInNanoseconds(CPU& c) { c.x[0] = c.x[1] ? ld<uint64_t>(c.x[1] + 8) : 0; }  // (device, counterData*)
void GetCurrentTimestampInNanoseconds(CPU& c) { c.x[0] = plat::monotonic_ns(); }


}  // namespace

uint64_t recorded_draws() { return g_recorded_draws; }

NX_HLE("nvnCommandBufferBindProgram", BindProgram);
NX_HLE("nvnCommandBufferBindUniformBuffer", BindUniformBuffer);
NX_HLE("nvnCommandBufferBindStorageBuffer", BindStorageBuffer);
NX_HLE("nvnCommandBufferBindTexture", BindTexture);
NX_HLE("nvnCommandBufferBindVertexBuffer", BindVertexBuffer);
NX_HLE("nvnCommandBufferSetTexturePool", SetTexturePool);
NX_HLE("nvnCommandBufferSetSamplerPool", SetSamplerPool);
NX_HLE("nvnCommandBufferUpdateUniformBuffer", UpdateUniformBuffer);
NX_HLE("nvnCommandBufferBindVertexAttribState", BindVertexAttribState);
NX_HLE("nvnCommandBufferBindVertexStreamState", BindVertexStreamState);
NX_HLE("nvnCommandBufferBindBlendState", BindBlendState);
NX_HLE("nvnCommandBufferBindColorState", BindColorState);
NX_HLE("nvnCommandBufferBindChannelMaskState", BindChannelMaskState);
NX_HLE("nvnCommandBufferBindDepthStencilState", BindDepthStencilState);
NX_HLE("nvnCommandBufferBindPolygonState", BindPolygonState);
NX_HLE("nvnCommandBufferBindMultisampleState", BindMultisampleState);
NX_HLE("nvnCommandBufferSetBlendColor", SetBlendColor);
NX_HLE("nvnCommandBufferSetAlphaRef", SetAlphaRef);
NX_HLE("nvnCommandBufferSetDepthRange", SetDepthRange);
NX_HLE("nvnCommandBufferDrawArrays", DrawArrays);
NX_HLE("nvnCommandBufferDrawArraysInstanced", DrawArraysInstanced);
NX_HLE("nvnCommandBufferDrawElements", DrawElements);
NX_HLE("nvnCommandBufferDrawElementsBaseVertex", DrawElementsBaseVertex);
NX_HLE("nvnCommandBufferDrawElementsInstanced", DrawElementsInstanced);
void Barrier(CPU& c) {
    Cmd cmd{Cmd::Barrier};
    cmd.mask = uint32_t(c.x[1]);
    record(c.x[0], cmd);
}

NX_HLE("nvnCommandBufferBarrier", Barrier);
NX_HLE("nvnCommandBufferReportCounter", ReportCounter);
NX_HLE("nvnDeviceGetTimestampInNanoseconds", GetTimestampInNanoseconds);
NX_HLE("nvnDeviceGetCurrentTimestampInNanoseconds", GetCurrentTimestampInNanoseconds);  // every replayed command is serialized for now

}  // namespace nx::nvn
