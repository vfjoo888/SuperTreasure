// Captain Toad: Treasure Tracker (01009BF0072D4000, 1.4.2): game-specific hooks for SuperTreasure.
//
// High-FPS support (72 / 80 / 90 / 120 / 144 / 240 FPS) without changing game speed or physics:
// Captain Toad's EAD Tokyo `al::` / `sead::` engine is fixed-timestep 60 Hz. Rather than speeding up the
// simulation, we decouple logic from rendering using a 60 Hz fixed-timestep accumulator:
//   - Game simulation (`GameSystem::movement`) and controller polling (`sead::ControllerMgr::calc`)
//     run at exact 60 Hz so movement, gravity, timers, enemies, and audio remain 100% original.
//   - At 30 FPS cap, `GameSystem::movement` runs 2 logic ticks per render frame to keep 100% game speed.
//   - At >60 FPS caps (72/80/90/120/144/240 Hz), rendering runs at the chosen cap while replaying
//     `al::LiveActorKit::preDrawGraphics` on draw-only frames.
//   - Camera (`sead::LookAtCamera`) and 3D model skeletons (`nn::g3d::SkeletonObj` world matrices)
//     are linearly interpolated between the previous and current 60 Hz logic ticks by `alpha`, and
//     restored immediately after rendering so game logic never observes interpolated values.
#include <nx/game.h>
#include <nx/gamelib.h>
#include <nx/module.h>
#include <nx/runtime.h>
#include "discord_rpc.h"
#include "overlay/overlay.h"
#include "platform.h"
#include "pad_pointer.h"
#include "mouse_rotation.h"
#include "title_quit.h"
#include "stereo/stereo.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace nx {

float uw_aspect_scale();

namespace nvn {
int frame_cap();
void wait_submits_so_far(int site);
void wait_submits_behind(uint64_t lag, int site);
void set_skip_sync_wait(bool skip);
void worker_finish();
}  // namespace nvn

namespace {

template <typename T>
inline T ld(uint64_t addr) {
    T v{};
    std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(T));
    return v;
}

template <typename T>
inline void st(uint64_t addr, const T& v) {
    std::memcpy(reinterpret_cast<void*>(addr), &v, sizeof(T));
}

inline bool valid_ptr(uint64_t p) { return p >= 0x100000000ull; }

// ---- Captain Toad: Treasure Tracker 1.4.2 (`main` NSO) Offsets -----------------------------------

constexpr uint64_t kOffProcFrame = 0x40cbb0;                 // al::GameFrameworkNx::procFrame_()
constexpr uint64_t kOffProcDraw = 0x40cd10;                  // al::GameFrameworkNx::procDraw_()
constexpr uint64_t kOffWaitForGpuDone = 0x40ce90;            // al::GameFrameworkNx::waitForGpuDone_()
constexpr uint64_t kOffPresent = 0x40cfe0;                   // al::GameFrameworkNx::present_()
constexpr uint64_t kOffWaitVsyncEvent = 0x53a6a0;            // sead::GameFrameworkNx::waitVsyncEvent_()
constexpr uint64_t kOffControllerMgrCalc = 0x56a310;         // sead::ControllerMgr::calc()
constexpr uint64_t kOffGameSystemMovement = 0x26abe0;        // GameSystem::movement()
constexpr uint64_t kOffLiveActorKitClearGfx = 0x3090c0;      // al::LiveActorKit::clearGraphicsRequest()
constexpr uint64_t kOffLiveActorKitUpdateGfx = 0x3090d0;     // al::LiveActorKit::updateGraphics()
constexpr uint64_t kOffLiveActorKitPreDrawGfx = 0x309120;    // al::LiveActorKit::preDrawGraphics()
constexpr uint64_t kOffCalculateSkeleton = 0x4b9930;         // nn::g3d::ModelObj::CalculateSkeleton(int)
constexpr uint64_t kOffCalculateShape = 0x4b9ae0;            // nn::g3d::ModelObj::CalculateShape(int)

constexpr uint64_t kModelDrawerDrawOffs[] = {
    0x356770,  // al::ModelDrawerCubeMap::draw() const
    0x3587b0,  // al::ModelDrawerDeferred::draw() const
    0x3589f0,  // al::ModelDrawerDeferredFootPrint::draw() const
    0x358c90,  // al::ModelDrawerDeferredSilhouette::draw() const
    0x358e30,  // al::ModelDrawerDeferredSky::draw() const
    0x3591b0,  // al::ModelDrawerDepthOnly::draw() const
    0x359480,  // al::ModelDrawerDepthShadow::draw() const
    0x359940,  // al::ModelDrawerForward::draw() const
    0x359c30,  // al::ModelDrawerInvincible::draw() const
};

constexpr uint64_t kTickNs = 16'666'667ull;  // 60 Hz logic tick
constexpr float kTeleportDistSq = 500.0f * 500.0f;
constexpr float kCameraCutMinDot = 0.8660254f;  // cos(30 deg)

Fn g_orig_proc_frame = nullptr;
Fn g_orig_proc_draw = nullptr;
Fn g_orig_wait_for_gpu_done = nullptr;
Fn g_orig_present = nullptr;
Fn g_orig_wait_vsync_event = nullptr;
Fn g_orig_controller_calc = nullptr;
Fn g_orig_game_system_movement = nullptr;
Fn g_orig_model_drawer_draws[std::size(kModelDrawerDrawOffs)]{};

Fn g_fn_clear_graphics = nullptr;
Fn g_fn_pre_draw_graphics = nullptr;
Fn g_fn_model_calc_skeleton = nullptr;
Fn g_fn_model_calc_shape = nullptr;

bool g_hooks_installed = false;
bool g_run_calc = true;
int g_ticks_this_frame = 1;
float g_alpha = 1.0f;
uint32_t g_logic_tick = 1;
uint32_t g_render_frame = 1;
uint64_t g_last_scene = 0;
uint64_t g_last_ticked_kit = 0;

uint64_t g_prev_ns = 0;
uint64_t g_accum_ns = 0;

uint64_t g_report_ns = 0;
uint64_t g_report_frames = 0;
uint64_t g_report_ticks = 0;
uint64_t g_prof_draw_ns = 0;
uint64_t g_prof_draw_call_ns = 0;
uint64_t g_prof_waitgpu_ns = 0;
uint64_t g_prof_wait_sub_ns = 0;
uint64_t g_prof_move_ns = 0;
uint64_t g_prof_predraw_ns = 0;
uint64_t g_prof_interp_ns = 0;
uint64_t g_prof_present_ns = 0;

// ---- Math & Camera Interpolation ----------------------------------------------------------------

struct Vec3 {
    float x, y, z;
};

static inline Vec3 vsub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline float vdot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline Vec3 vcross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static inline Vec3 vnorm(Vec3 v) {
    const float len = std::sqrt(vdot(v, v));
    return len > 1e-6f ? Vec3{v.x / len, v.y / len, v.z / len} : v;
}
static inline Vec3 vlerp(Vec3 a, Vec3 b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

// sead::LookAtCamera layout:
//   +0x00: vtable*
//   +0x08: float matrix[3][4] (row-major 3x4 view matrix)
//   +0x38: Vec3 pos
//   +0x44: Vec3 at
//   +0x50: Vec3 up
constexpr int kMaxCamSlots = 8;
struct CameraSlot {
    uint64_t cam_addr = 0;
    bool valid = false;
    bool applied = false;
    Vec3 prev_pos{}, prev_at{}, prev_up{};
    Vec3 curr_pos{}, curr_at{}, curr_up{};
    uint8_t saved_state[0x5c - 0x08]{};
};

CameraSlot g_cam_slots[kMaxCamSlots];

void write_lookat_matrix(uint64_t cam_addr, Vec3 pos, Vec3 at, Vec3 up) {
    const Vec3 z = vnorm(vsub(pos, at));
    const Vec3 x = vnorm(vcross(up, z));
    const Vec3 y = vcross(z, x);
    float m[3][4] = {
        {x.x, x.y, x.z, -vdot(x, pos)},
        {y.x, y.y, y.z, -vdot(y, pos)},
        {z.x, z.y, z.z, -vdot(z, pos)},
    };
    std::memcpy(reinterpret_cast<void*>(cam_addr + 0x08), m, sizeof m);
    std::memcpy(reinterpret_cast<void*>(cam_addr + 0x38), &pos, sizeof pos);
    std::memcpy(reinterpret_cast<void*>(cam_addr + 0x44), &at, sizeof at);
    std::memcpy(reinterpret_cast<void*>(cam_addr + 0x50), &up, sizeof up);
}

void camera_restore() {
    for (CameraSlot& s : g_cam_slots) {
        if (s.applied && valid_ptr(s.cam_addr)) {
            std::memcpy(reinterpret_cast<void*>(s.cam_addr + 0x08), s.saved_state, sizeof s.saved_state);
            s.applied = false;
        }
    }
}

void camera_reset() {
    camera_restore();
    for (CameraSlot& s : g_cam_slots) s = CameraSlot{};
}

// Captain Toad: LiveActorKit + 0x28 -> cam_dir; cam_dir + 0x00 -> SceneCameraInfo*
uint64_t get_scene_camera_info(uint64_t kit) {
    if (!valid_ptr(kit)) return 0;
    const uint64_t cam_dir = ld<uint64_t>(kit + 0x28);
    return valid_ptr(cam_dir) ? ld<uint64_t>(cam_dir + 0x00) : 0;
}

uint64_t get_view_lookat_cam(uint64_t info, int view) {
    if (!valid_ptr(info)) return 0;
    const int32_t view_num = std::clamp(ld<int32_t>(info + 0x00), 0, kMaxCamSlots);
    if (view < 0 || view >= view_num) return 0;
    const uint64_t view_arr = ld<uint64_t>(info + 0x08);
    if (!valid_ptr(view_arr)) return 0;
    const uint64_t view_info = ld<uint64_t>(view_arr + uint64_t(view) * 8);
    if (!valid_ptr(view_info) || ld<uint8_t>(view_info + 0x04) == 0) return 0;
    const uint64_t cam = ld<uint64_t>(view_info + 0x08);
    return valid_ptr(cam) ? cam : 0;
}

void camera_capture(uint64_t kit) {
    const uint64_t info = get_scene_camera_info(kit);
    if (!info) return;
    const int32_t view_num = std::clamp(ld<int32_t>(info + 0x00), 0, kMaxCamSlots);
    for (int i = 0; i < kMaxCamSlots; ++i) {
        const uint64_t cam = (i < view_num) ? get_view_lookat_cam(info, i) : 0;
        CameraSlot& s = g_cam_slots[i];
        if (!cam) {
            s = CameraSlot{};
            continue;
        }
        Vec3 pos, at, up;
        std::memcpy(&pos, reinterpret_cast<const void*>(cam + 0x38), sizeof pos);
        std::memcpy(&at, reinterpret_cast<const void*>(cam + 0x44), sizeof at);
        std::memcpy(&up, reinterpret_cast<const void*>(cam + 0x50), sizeof up);

        if (s.valid && s.cam_addr == cam) {
            s.prev_pos = s.curr_pos;
            s.prev_at = s.curr_at;
            s.prev_up = s.curr_up;
        } else {
            s.prev_pos = pos;
            s.prev_at = at;
            s.prev_up = up;
        }
        s.cam_addr = cam;
        s.curr_pos = pos;
        s.curr_at = at;
        s.curr_up = up;
        s.valid = true;
    }
}

void camera_apply(uint64_t kit, float alpha) {
    if (alpha >= 0.999f) return;
    const uint64_t info = get_scene_camera_info(kit);
    if (!info) return;
    const int32_t view_num = std::clamp(ld<int32_t>(info + 0x00), 0, kMaxCamSlots);
    for (int i = 0; i < view_num; ++i) {
        const uint64_t cam = get_view_lookat_cam(info, i);
        CameraSlot& s = g_cam_slots[i];
        if (!cam || !s.valid || s.cam_addr != cam) continue;

        const Vec3 dp = vsub(s.curr_pos, s.prev_pos);
        if (vdot(dp, dp) > kTeleportDistSq) continue;
        const Vec3 dir_prev = vnorm(vsub(s.prev_at, s.prev_pos));
        const Vec3 dir_curr = vnorm(vsub(s.curr_at, s.curr_pos));
        if (vdot(dir_prev, dir_curr) < kCameraCutMinDot) continue;

        if (!s.applied) {
            std::memcpy(s.saved_state, reinterpret_cast<const void*>(cam + 0x08), sizeof s.saved_state);
            s.applied = true;
        }
        const Vec3 pos = vlerp(s.prev_pos, s.curr_pos, alpha);
        const Vec3 at = vlerp(s.prev_at, s.curr_at, alpha);
        const Vec3 up = vnorm(vlerp(s.prev_up, s.curr_up, alpha));
        write_lookat_matrix(cam, pos, at, up);
    }
}

// ---- Stereoscopic 3D: one camera per eye ----------------------------------------------------------
//
// Each frame is drawn twice (hook_proc_frame): the first pass runs the game's logic and draws the left eye, the second
// is a draw-only pass (as the high-FPS draw-only frames) for the right eye. Before each pass draws, every view's
// sead::LookAtCamera is moved by half the eye separation along its right axis, and its sead::PerspectiveProjection is
// given an off-axis offset so the plane at the convergence distance has no parallax: both eyes are real cameras, so
// the deferred lighting, shadows, fog and effects are computed for each eye, and the 2D layouts (HUD, menus), drawn
// with their own orthographic cameras, stay at screen depth in both eyes. Both are restored before the game's logic
// runs again, so logic, collision and the pointer never see an eye camera.
//
// sead::PerspectiveProjection (1.4.2): +0x08 u8 matrix dirty, +0x09 u8 device matrix dirty, +0x98 near, +0x9c far,
// +0xac tan(fovy / 2), +0xb0 aspect, +0xb4 Vector2 offset (doUpdateMatrix: m[0][2] = 2 * offset.x, so the image moves
// by -2 * offset.x in NDC). al view info (SceneCameraInfo +0x08 [i]): +0x04 u8 enabled, +0x08 LookAtCamera*,
// +0x10 Projection*.

int g_stereo_pass = -1;  // -1 mono, 0 left eye (logic + draw), 1 right eye (draw only)
uint64_t g_stereo_kit = 0;
int g_right_eye_half = -1;  // draw_buffer_half of the last right eye

struct StereoSlot {
    uint64_t cam = 0, proj = 0;
    bool applied = false;
    uint8_t cam_saved[0x5c - 0x08]{};
    float offset_saved[2]{};
};
StereoSlot g_stereo_slots[kMaxCamSlots];

bool perspective_projection(uint64_t proj) {
    if (!valid_ptr(proj)) return false;
    const float n = ld<float>(proj + 0x98), f = ld<float>(proj + 0x9c);
    const float t = ld<float>(proj + 0xac), a = ld<float>(proj + 0xb0);
    return std::isfinite(n) && std::isfinite(f) && n > 0.0f && f > n && t > 0.01f && t < 20.0f && a > 0.2f &&
           a < 10.0f;
}

void stereo_restore() {
    for (StereoSlot& s : g_stereo_slots) {
        if (!s.applied) continue;
        if (valid_ptr(s.cam)) std::memcpy(reinterpret_cast<void*>(s.cam + 0x08), s.cam_saved, sizeof s.cam_saved);
        if (valid_ptr(s.proj)) {
            st<float>(s.proj + 0xb4, s.offset_saved[0]);
            st<float>(s.proj + 0xb8, s.offset_saved[1]);
            st<uint8_t>(s.proj + 0x08, 1);  // the matrix again from the restored offset
        }
        s.applied = false;
    }
}

void stereo_apply(uint64_t kit, int eye) {
    const uint64_t info = get_scene_camera_info(kit);
    if (!info) return;
    const int32_t view_num = std::clamp(ld<int32_t>(info + 0x00), 0, kMaxCamSlots);
    const uint64_t view_arr = ld<uint64_t>(info + 0x08);
    if (!valid_ptr(view_arr)) return;
    const float parallax = stereo::infinity_parallax();  // both eyes' parallax at infinity, fraction of the width
    const float sign = eye == 0 ? -1.0f : 1.0f;
    for (int i = 0; i < view_num; ++i) {
        const uint64_t view = ld<uint64_t>(view_arr + uint64_t(i) * 8);
        if (!valid_ptr(view) || ld<uint8_t>(view + 0x04) == 0) continue;
        const uint64_t cam = ld<uint64_t>(view + 0x08), proj = ld<uint64_t>(view + 0x10);
        if (!valid_ptr(cam) || !perspective_projection(proj)) continue;
        Vec3 pos, at, up;
        std::memcpy(&pos, reinterpret_cast<const void*>(cam + 0x38), sizeof pos);
        std::memcpy(&at, reinterpret_cast<const void*>(cam + 0x44), sizeof at);
        std::memcpy(&up, reinterpret_cast<const void*>(cam + 0x50), sizeof up);
        const Vec3 d = vsub(at, pos);
        const float dist = std::sqrt(vdot(d, d));
        if (!(dist > 1e-3f) || !std::isfinite(dist)) continue;
        const Vec3 z = vnorm(vsub(pos, at));
        const Vec3 right = vnorm(vcross(up, z));
        if (!std::isfinite(right.x) || vdot(right, right) < 0.5f) continue;

        // Convergence distance C; per-eye NDC shift o = parallax (each eye moves the picture by half the total, in
        // NDC that is the full fraction); world offset e = o * C / P00 with P00 = 1 / (tan(fovy/2) * aspect).
        const float tan_half = ld<float>(proj + 0xac), aspect = ld<float>(proj + 0xb0);
        const float p00 = 1.0f / (tan_half * aspect);
        const float conv = std::max(dist * stereo::convergence_scale(), ld<float>(proj + 0x98) * 2.0f);
        const float o = parallax;
        const float e = o * conv / p00;

        StereoSlot& s = g_stereo_slots[i];
        s.cam = cam, s.proj = proj;
        std::memcpy(s.cam_saved, reinterpret_cast<const void*>(cam + 0x08), sizeof s.cam_saved);
        s.offset_saved[0] = ld<float>(proj + 0xb4);
        s.offset_saved[1] = ld<float>(proj + 0xb8);
        s.applied = true;

        const Vec3 shift{right.x * e * sign, right.y * e * sign, right.z * e * sign};
        write_lookat_matrix(cam, {pos.x + shift.x, pos.y + shift.y, pos.z + shift.z},
                            {at.x + shift.x, at.y + shift.y, at.z + shift.z}, up);
        // The left camera (moved left) sees a point at distance C on the centre line at x = +e, NDC +o: its picture
        // must move by -o (the right one's by +o) for zero parallax at C. The offset field moves the picture by
        // -2 * offset.x, so offset.x = -sign * o / 2.
        st<float>(proj + 0xb4, s.offset_saved[0] - sign * o * 0.5f);
        st<uint8_t>(proj + 0x08, 1);
    }
}

// ---- 3D Skeleton / Model Interpolation ----------------------------------------------------------

struct SkelHistory {
    uint32_t tick = 0;
    uint32_t blended_frame = 0;
    uint32_t bones = 0;
    bool has_prev = false;
    bool moving = false;
    bool applied = false;
    uint64_t world_addr = 0;
    std::vector<float> prev;
    std::vector<float> curr;
    std::vector<float> saved;
};

std::unordered_map<uint64_t, SkelHistory> g_skel_history;
std::vector<SkelHistory*> g_blended_skels;

void models_restore() {
    for (SkelHistory* h : g_blended_skels) {
        if (h->applied && valid_ptr(h->world_addr)) {
            std::memcpy(reinterpret_cast<void*>(h->world_addr), h->saved.data(), h->saved.size() * sizeof(float));
            h->applied = false;
        }
    }
    g_blended_skels.clear();
}

void models_reset() {
    models_restore();
    g_skel_history.clear();
}

// Captain Toad:
//   alModelCafe + 0x18 -> SimpleModelG3D*
//   SimpleModelG3D + 0x08 -> nn::g3d::ModelObj*
//   SimpleModelG3D + 0x38 -> int32_t* draw_buf_idx
//   ModelObj + 0x38 -> nn::g3d::SkeletonObj*
//   SkeletonObj + 0x50 -> uint16_t bone_count (each bone world mtx is 64 bytes = 16 floats at SkeletonObj + 0x20)
void interpolate_model_cafe(CPU& c, uint64_t model_cafe) {
    if (!valid_ptr(model_cafe)) return;
    const uint64_t simple_g3d = ld<uint64_t>(model_cafe + 0x18);
    if (!valid_ptr(simple_g3d)) return;
    const uint64_t model_obj = ld<uint64_t>(simple_g3d + 0x08);
    const uint64_t buf_idx_ptr = ld<uint64_t>(simple_g3d + 0x38);
    if (!valid_ptr(model_obj) || !valid_ptr(buf_idx_ptr)) return;
    const uint64_t skel = ld<uint64_t>(model_obj + 0x38);
    if (!valid_ptr(skel)) return;
    const uint64_t world_addr = ld<uint64_t>(skel + 0x20);
    const uint32_t bones = ld<uint16_t>(skel + 0x50);
    if (!valid_ptr(world_addr) || bones == 0 || bones > 512) return;

    const size_t floats = size_t(bones) * 16;
    const float* world = reinterpret_cast<const float*>(world_addr);
    SkelHistory& h = g_skel_history[skel];
    if (h.tick == g_logic_tick && (!h.moving || h.blended_frame == g_render_frame)) return;

    if (h.tick != g_logic_tick) {
        const bool continuous = (h.tick != 0 && h.tick + 1 == g_logic_tick && h.bones == bones);
        if (h.bones != bones) {
            h.prev.resize(floats);
            h.curr.resize(floats);
            h.saved.resize(floats);
            h.bones = bones;
        }
        if (continuous) {
            h.prev.swap(h.curr);
        }
        std::memcpy(h.curr.data(), world, floats * sizeof(float));
        if (!continuous) {
            std::memcpy(h.prev.data(), world, floats * sizeof(float));
            h.has_prev = false;
            h.moving = false;
        } else {
            // Root bone translation in 64-byte SIMD-aligned 4x4 matrix (indices 12, 13, 14).
            const float dx = h.curr[12] - h.prev[12];
            const float dy = h.curr[13] - h.prev[13];
            const float dz = h.curr[14] - h.prev[14];
            h.has_prev = (dx * dx + dy * dy + dz * dz) <= kTeleportDistSq;
            bool changed = false;
            if (h.has_prev && std::memcmp(h.prev.data(), h.curr.data(), floats * sizeof(float)) != 0) {
                const float* p = h.prev.data();
                const float* q = h.curr.data();
                for (size_t k = 0; k < floats; ++k) {
                    if (std::fabs(q[k] - p[k]) > 1e-6f) {
                        changed = true;
                        break;
                    }
                }
            }
            h.moving = changed;
        }
        h.tick = g_logic_tick;
    }

    if (h.moving && h.blended_frame != g_render_frame) {
        const float a = std::clamp(g_alpha, 0.0f, 1.0f);
        if (a < 0.999f) {
            float* dst = reinterpret_cast<float*>(world_addr);
            if (!h.applied) {
                std::memcpy(h.saved.data(), dst, floats * sizeof(float));
                h.world_addr = world_addr;
                h.applied = true;
                g_blended_skels.push_back(&h);
            }
            const float* p = h.prev.data();
            const float* q = h.curr.data();
            for (size_t k = 0; k < floats; ++k) dst[k] = p[k] + (q[k] - p[k]) * a;

            const uint32_t calc_idx = ld<uint32_t>(buf_idx_ptr);
            c.x[0] = model_obj;
            c.x[1] = calc_idx;
            g_fn_model_calc_skeleton(c);
            c.x[0] = model_obj;
            c.x[1] = calc_idx;
            g_fn_model_calc_shape(c);
        }
        h.blended_frame = g_render_frame;
    }
}

void interpolate_model_drawer(CPU& c, uint64_t drawer) {
    if (!valid_ptr(drawer)) return;
    if (nvn::frame_cap() <= 60 || !g_fn_model_calc_skeleton || !g_fn_model_calc_shape) return;
    static const bool env_on = [] {
        const char* e = std::getenv("NX_SUPERTREASURE_HIGH_FPS");
        return !(e && e[0] == '0');
    }();
    if (!env_on) return;

    const int32_t direct_cnt = ld<int32_t>(drawer + 0x24);
    const uint64_t direct_items = ld<uint64_t>(drawer + 0x28);
    if (direct_cnt <= 0 || direct_cnt > 4096 || !valid_ptr(direct_items)) return;

    const uint64_t t_interp0 = plat::monotonic_ns();
    const uint64_t saved_x0 = c.x[0], saved_x1 = c.x[1];
    for (int32_t m = 0; m < direct_cnt; ++m) {
        interpolate_model_cafe(c, ld<uint64_t>(direct_items + uint64_t(m) * 8));
    }
    c.x[0] = saved_x0;
    c.x[1] = saved_x1;
    g_prof_interp_ns += plat::monotonic_ns() - t_interp0;
}

template <size_t I>
void hook_model_drawer_draw(CPU& c) {
    interpolate_model_drawer(c, c.x[0]);
    if (g_orig_model_drawer_draws[I]) g_orig_model_drawer_draws[I](c);
}

constexpr Fn kModelDrawerHooks[] = {
    &hook_model_drawer_draw<0>, &hook_model_drawer_draw<1>, &hook_model_drawer_draw<2>,
    &hook_model_drawer_draw<3>, &hook_model_drawer_draw<4>, &hook_model_drawer_draw<5>,
    &hook_model_drawer_draw<6>, &hook_model_drawer_draw<7>, &hook_model_drawer_draw<8>,
};

// ---- Core 60 Hz Fixed-Timestep Loop Hooks -------------------------------------------------------

bool high_fps_interp_enabled() { return nvn::frame_cap() > 60 && !plat::fast_forward(); }

void proc_frame_body(CPU& c);

// Stereo: two passes of the game's frame. Pass 0 is the ordinary frame (logic when due, the left eye drawn), pass 1 a
// draw-only frame for the right eye. The framework presents a frame's picture at the start of the next frame
// (startCommandList calls present_ for the previous command list), so a present shows what the pass before drew:
// hook_present tells the NVN layer which eye that was (g_drawn_eye). The left picture is kept, not shown; the right
// one's present shows both.
int g_drawn_eye = -1;  // the eye the last pass drew: -1 mono, 0 left, 1 right
int g_pass_eye = -1;   // the eye the current pass draws

void hook_proc_frame(CPU& c) {
    if (!stereo::active() || !g_hooks_installed) {
        if (g_stereo_pass != -1 || g_drawn_eye != -1) {
            stereo_restore();
            g_stereo_pass = -1;
            stereo::set_eye_pass(-1);
        }
        g_pass_eye = -1;
        proc_frame_body(c);
        g_drawn_eye = -1;
        return;
    }
    // (the pass draws the left eye only once the movement hook has put the left eye's camera in place: a frame
    // without a scene is drawn as it is, the same picture to both eyes)
    g_stereo_pass = 0;
    g_pass_eye = -1;
    g_stereo_kit = 0;
    // the second pass calls the guest function again: it needs the arguments (this in x0) the first one consumed
    uint64_t saved_x[32];
    std::memcpy(saved_x, c.x, sizeof(saved_x));
    proc_frame_body(c);
    g_drawn_eye = g_pass_eye;
    if (!g_stereo_kit) {  // no scene drawn with eye cameras (a loading screen, the boot): nothing to pair
        g_stereo_pass = -1;
        return;
    }
    const bool saved_run = g_run_calc;
    const int saved_ticks = g_ticks_this_frame;
    g_run_calc = false;
    g_ticks_this_frame = 0;
    g_stereo_pass = 1;
    g_pass_eye = 1;
    std::memcpy(c.x, saved_x, sizeof(saved_x));
    g_orig_proc_frame(c);
    g_drawn_eye = 1;
    g_run_calc = saved_run;
    g_ticks_this_frame = saved_ticks;
    g_stereo_pass = -1;
}

void proc_frame_body(CPU& c) {
    const uint64_t now = plat::monotonic_ns();
    if (!high_fps_interp_enabled()) {
        if (g_last_scene) {
            camera_reset();
            models_reset();
            g_last_scene = 0;
            g_last_ticked_kit = 0;
        }
        g_run_calc = true;
        g_alpha = 1.0f;
        int ticks = 1;
        if (nvn::frame_cap() < 60 && !plat::fast_forward()) {
            if (!g_prev_ns) {
                g_prev_ns = now;
                g_accum_ns = 0;
            } else {
                uint64_t dt = now > g_prev_ns ? now - g_prev_ns : 0;
                g_prev_ns = now;
                if (dt > 100'000'000ull) dt = 2 * kTickNs;
                g_accum_ns += dt;
                ticks = 0;
                while (g_accum_ns >= kTickNs && ticks < 2) {
                    g_accum_ns -= kTickNs;
                    ++ticks;
                }
                if (ticks == 0) {
                    ticks = 1;
                    g_accum_ns = 0;
                }
                if (g_accum_ns >= kTickNs) g_accum_ns = kTickNs - 1;
            }
        } else {
            g_prev_ns = now;
            g_accum_ns = 0;
        }
        g_ticks_this_frame = ticks;
        ++g_render_frame;
        g_orig_proc_frame(c);

        static uint64_t speed_ns_low = 0;
        static uint32_t speed_ticks_low = 0;
        if (!speed_ns_low) speed_ns_low = now;
        speed_ticks_low += uint32_t(g_ticks_this_frame);
        if (now - speed_ns_low >= 1'000'000'000ull) {
            const double sec = double(now - speed_ns_low) / 1e9;
            plat::overlay_game_speed(double(speed_ticks_low) / sec / 60.0 * 100.0);
            speed_ns_low = now;
            speed_ticks_low = 0;
        }
        return;
    }

    if (!g_prev_ns) {
        g_prev_ns = now;
        g_report_ns = now;
        g_run_calc = true;
        g_alpha = 1.0f;
    } else {
        uint64_t dt = now > g_prev_ns ? now - g_prev_ns : 0;
        g_prev_ns = now;
        if (dt > 100'000'000ull) dt = kTickNs;
        g_accum_ns += dt;
        if (g_accum_ns >= kTickNs) {
            g_accum_ns -= kTickNs;
            if (g_accum_ns >= 2 * kTickNs) g_accum_ns = kTickNs;
            g_run_calc = true;
            g_ticks_this_frame = 1;
            ++g_logic_tick;
        } else {
            g_run_calc = false;
            g_ticks_this_frame = 0;
        }
        g_alpha = float(double(g_accum_ns) / double(kTickNs));
    }

    ++g_render_frame;
    const uint64_t t_proc0 = plat::monotonic_ns();
    g_orig_proc_frame(c);
    g_prof_draw_ns += plat::monotonic_ns() - t_proc0;

    ++g_report_frames;
    if (g_run_calc) ++g_report_ticks;
    static uint64_t speed_ns = 0;
    static uint32_t speed_ticks = 0;
    if (!speed_ns) speed_ns = now;
    if (g_run_calc) ++speed_ticks;
    if (now - speed_ns >= 1'000'000'000ull) {
        const double sec = double(now - speed_ns) / 1e9;
        plat::overlay_game_speed(double(speed_ticks) / sec / 60.0 * 100.0);
        speed_ns = now;
        speed_ticks = 0;
    }
    if (now - g_report_ns >= 5'000'000'000ull) {
        const double sec = double(now - g_report_ns) / 1e9;
        const double render_fps = double(g_report_frames) / sec;
        const double logic_hz = double(g_report_ticks) / sec;
        const double inv_f = g_report_frames ? 1.0 / 1e6 / double(g_report_frames) : 0.0;
        const double inv_t = g_report_ticks ? 1.0 / 1e6 / double(g_report_ticks) : 0.0;
        log("supertreasure: high-fps render=%.1f fps, logic=%.1f Hz (cap=%d, proc=%.2fms, draw=%.2fms, waitgpu=%.2fms, waitsub=%.2fms, move=%.2fms, predraw=%.2fms, interp=%.2fms, pres=%.2fms)",
            render_fps, logic_hz, nvn::frame_cap(),
            double(g_prof_draw_ns) * inv_f,
            double(g_prof_draw_call_ns) * inv_f,
            double(g_prof_waitgpu_ns) * inv_f,
            double(g_prof_wait_sub_ns) * inv_f,
            double(g_prof_move_ns) * inv_t,
            double(g_prof_predraw_ns) * inv_f,
            double(g_prof_interp_ns) * inv_f,
            double(g_prof_present_ns) * inv_f);
        g_prof_draw_ns = 0;
        g_prof_draw_call_ns = 0;
        g_prof_waitgpu_ns = 0;
        g_prof_wait_sub_ns = 0;
        g_prof_move_ns = 0;
        g_prof_predraw_ns = 0;
        g_prof_interp_ns = 0;
        g_prof_present_ns = 0;
        g_report_ns = now;
        g_report_frames = 0;
        g_report_ticks = 0;
    }
}

void hook_wait_vsync_event(CPU& c) {
    if (high_fps_interp_enabled()) return;
    if (g_stereo_pass == 1) return;  // this pass presented the left eye, which is not shown: no vsync wait for it
    if (g_orig_wait_vsync_event) g_orig_wait_vsync_event(c);
}

void hook_wait_for_gpu_done(CPU& c) {
    const uint64_t t0 = plat::monotonic_ns();
    static const bool async_sync = [] {
        const char* e = std::getenv("NX_ASYNC_SYNC_WAIT");
        return !(e && e[0] == '0');
    }();
    const bool skip = async_sync && high_fps_interp_enabled();
    if (skip) nvn::set_skip_sync_wait(true);
    if (g_orig_wait_for_gpu_done) g_orig_wait_for_gpu_done(c);
    if (skip) nvn::set_skip_sync_wait(false);
    g_prof_waitgpu_ns += plat::monotonic_ns() - t0;
}

void hook_proc_draw(CPU& c) {
    const uint64_t t0 = plat::monotonic_ns();
    if (g_orig_proc_draw) g_orig_proc_draw(c);
    g_prof_draw_call_ns += plat::monotonic_ns() - t0;
}

void hook_present(CPU& c) {
    const uint64_t t0 = plat::monotonic_ns();
    // (presents the picture the previous pass drew: see hook_proc_frame)
    if (g_stereo_pass >= 0) stereo::set_eye_pass(g_drawn_eye);
    if (g_orig_present) g_orig_present(c);
    stereo::set_eye_pass(-1);
    g_prof_present_ns += plat::monotonic_ns() - t0;
}

// KinopioBrigade 1.4.2 stores base angles in degrees. Apply mouse displacement
// before the native update so its smoothing, zoom and stick logic still run.
Fn orig_camera_update{}, reverse_h{}, reverse_v{};
mouse_rotation::Delta camera_delta{};
void hook_camera_update(CPU& c) {
    const auto d = std::exchange(camera_delta, mouse_rotation::Delta{});
    const auto cam = c.x[0];
    if ((d.x || d.y) && valid_ptr(cam) && ld<uint8_t>(cam + 0x23c) && !overlay::is_open()) {
        auto sign = [&](Fn reverse) {
            CPU tmp = c;
            reverse(tmp);
            return ((tmp.x[0] & 1) != (ld<uint8_t>(cam + 0x17d) != 0)) ? -1.f : 1.f;
        };
        const float offset = ld<float>(cam + 0x100);
        const float lo = ld<float>(cam + 0xe8) - offset;
        const float hi = ld<float>(cam + 0xec) - offset;
        if (d.y && lo <= hi)
            st<float>(cam + 0xf0, std::clamp(ld<float>(cam + 0xf0) + sign(reverse_v) * d.y, lo, hi));
        if (d.x) st<float>(cam + 0xf4, ld<float>(cam + 0xf4) - sign(reverse_h) * d.x);
    }
    orig_camera_update(c);
}

void hook_controller_calc(CPU& c) {
    if (g_run_calc) {
        ++title_quit::tick;
#if defined(__linux__) && !defined(__ANDROID__)
        if (overlay::wants_mouse()) touch_panel.reset();
        else touch_panel.tick();
#endif
        g_orig_controller_calc(c);
        camera_delta = mouse_rotation::take();
    }
}

// light_half: the half of the light pre-pass's double buffers this frame is drawn with (LightPrePass::calc swaps them;
// calcContext_ takes the half from +0x8d4). Stereo gives each eye its own: the view's light data is written while drawing,
// and the last frame's right eye may still be replayed from it. -1 keeps the one the logic left.
void run_pre_draw_graphics(CPU& c, uint64_t kit, int light_half = -1) {
    if (!g_fn_pre_draw_graphics || !valid_ptr(kit)) return;
    const uint64_t t0 = plat::monotonic_ns();
    const uint64_t gfx = ld<uint64_t>(kit + 0x20);
    const uint64_t light_keeper = valid_ptr(gfx) ? ld<uint64_t>(gfx + 0x88) : 0;
    const uint64_t light_pre_pass = valid_ptr(light_keeper) ? ld<uint64_t>(light_keeper + 0x20) : 0;
    const uint32_t saved_light_idx = valid_ptr(light_pre_pass) ? ld<uint32_t>(light_pre_pass + 0x8d4) : 0;

    if (valid_ptr(light_pre_pass) && light_half >= 0) st<uint32_t>(light_pre_pass + 0x8d4, uint32_t(1 - light_half));

    const uint64_t saved_x0 = c.x[0];
    c.x[0] = kit;
    g_fn_pre_draw_graphics(c);
    c.x[0] = saved_x0;

    if (valid_ptr(light_pre_pass) && light_half < 0) st<uint32_t>(light_pre_pass + 0x8d4, saved_light_idx);
    g_prof_predraw_ns += plat::monotonic_ns() - t0;
}

// The half of the double buffers the scene draws with now, as al::ShadowMaskKeeper counts it (-1: none):
// preDrawGraphics swaps them all (projected shadows, the models' view data, ...).
int draw_buffer_half(uint64_t kit) {
    const uint64_t gfx = valid_ptr(kit) ? ld<uint64_t>(kit + 0x20) : 0;
    const uint64_t shadows = valid_ptr(gfx) ? ld<uint64_t>(gfx + 0xa0) : 0;  // al::ShadowDirector
    const uint64_t masks = valid_ptr(shadows) ? ld<uint64_t>(shadows + 0x08) : 0;
    return valid_ptr(masks) ? ld<int32_t>(masks + 0x15a8) : -1;
}

// The game's logic for this frame; returns the scene's LiveActorKit (0: no live scene).
uint64_t movement_body(CPU& c) {
    if (high_fps_interp_enabled()) {
        static const uint64_t wait_lag = [] {
            const char* e = std::getenv("NX_WAIT_LAG");
            return (e && *e) ? uint64_t(std::strtoull(e, nullptr, 10)) : 1ull;
        }();
        const uint64_t t_ws = plat::monotonic_ns();
        nvn::wait_submits_behind(wait_lag, 0);
        g_prof_wait_sub_ns += plat::monotonic_ns() - t_ws;
    }
    extern void enforce_cheat_lives(uint64_t game_system);
    enforce_cheat_lives(c.x[0]);
    camera_restore();
    models_restore();

    const uint64_t game_sys = c.x[0];
    const uint64_t seq = valid_ptr(game_sys) ? ld<uint64_t>(game_sys + 0x10) : 0;
    const uint64_t scene = valid_ptr(seq) ? ld<uint64_t>(seq + 0x78) : 0;
    const bool scene_alive = valid_ptr(scene) && ld<uint8_t>(scene + 0x80) != 0;
    const uint64_t kit = scene_alive ? ld<uint64_t>(scene + 0x90) : 0;

    if (scene != g_last_scene) {
        camera_reset();
        models_reset();
        g_last_scene = scene;
        g_last_ticked_kit = 0;
    }

    // Never run a draw-only frame on a newly created/entered scene before its first logic tick.
    if (!g_run_calc && valid_ptr(kit) && kit != g_last_ticked_kit) {
        g_run_calc = true;
        g_accum_ns = 0;
        g_alpha = 1.0f;
    }

    if (g_run_calc) {
        const uint64_t t_m0 = plat::monotonic_ns();
        g_orig_game_system_movement(c);
        for (int t = 1; t < g_ticks_this_frame; ++t) {
            if (g_fn_clear_graphics && valid_ptr(kit)) {
                const uint64_t saved_x0 = c.x[0];
                c.x[0] = kit;
                g_fn_clear_graphics(c);
                c.x[0] = saved_x0;
            }
            c.x[0] = game_sys;
            g_orig_game_system_movement(c);
        }
        g_prof_move_ns += plat::monotonic_ns() - t_m0;
        if (valid_ptr(kit)) g_last_ticked_kit = kit;
        if (high_fps_interp_enabled() && valid_ptr(kit)) {
            camera_capture(kit);
            camera_apply(kit, g_alpha);
            if (g_alpha < 0.999f && g_stereo_pass < 0) run_pre_draw_graphics(c, kit);
        }
        return valid_ptr(kit) ? kit : 0;
    }

    if (!valid_ptr(kit)) return 0;

    camera_apply(kit, g_alpha);
    if (g_stereo_pass < 0) run_pre_draw_graphics(c, kit);  // (stereo: once, after the eye camera is in place)
    return kit;
}

void hook_game_system_movement(CPU& c) {
    // Stereo: the eye camera of the last pass goes first, so the logic (and the interpolation's restore) sees the
    // camera as the game left it.
    stereo_restore();
    if (g_stereo_pass == 1) {
        // Right eye, draw only: the left eye's commands must be replayed (their uniforms copied from guest memory)
        // before the scene's draw data is recomputed for this camera.
        // All of it: with wait_submits_behind(1) the replay read light data (agl::lght::LightPrePass::updateViewGPU)
        // while it was rewritten for the other eye: bricks shimmered.
        nvn::worker_finish();
        if (valid_ptr(g_stereo_kit)) {
            stereo_apply(g_stereo_kit, 1);
            run_pre_draw_graphics(c, g_stereo_kit, 1);
            g_right_eye_half = draw_buffer_half(g_stereo_kit);
        }
        return;
    }
    const uint64_t kit = movement_body(c);
    if (g_stereo_pass == 0 && valid_ptr(kit) && kit == g_last_ticked_kit) {
        // The last frame's right eye may still be replayed from one half of the double buffers; this eye needs the
        // other. The logic's own preDrawGraphics may have swapped them already, and the one below swaps them back:
        // the right eye then showed the left one's projected shadows (under moving platforms). So once more.
        const int half = draw_buffer_half(kit);
        if (half >= 0 && half != g_right_eye_half) run_pre_draw_graphics(c, kit);
        stereo_apply(kit, 0);
        run_pre_draw_graphics(c, kit, 0);  // (lights: with one half for both eyes, Toad's headlamp flickered in the right one)
        g_stereo_kit = kit;
        g_pass_eye = 0;
    }
}

bool install_hook(const LoadedModule* lm, uint64_t off, Fn hook, Fn& orig) {
    if (!lm || !lm->table || (off & 3) || off >= lm->info->text_size) return false;
    Fn cur = lm->table[off / 4];
    if (!cur) return false;
    orig = cur;
    lm->table[off / 4] = hook;
    return true;
}

// Use the original DrcTouchPointer actor. Only override visibility inside
// player one's assist update, without changing the saved gyro preference.
Fn orig_assist_update{}, orig_cursor_visible{}, orig_pad_hold_zr{}, orig_cursor_bounds{}, orig_check_touch_flag{};
Fn orig_send_msg_touch_assist{}, orig_send_msg_touch_assist_trig{}, orig_send_msg_touch_stroke{},
    orig_send_msg_screen_point_target{};
Fn disappear_pointer{};
thread_local PointerSnapshot assist_pointer{};

void hook_assist_update(CPU& c) {
    const auto previous = assist_pointer;
    assist_pointer = {};
    // DrcAssistDirector uses ports 1 and 2, while HID uses zero-based pad IDs.
    if (native_pointer_ready.load() && valid_ptr(c.x[0]) && ld<int32_t>(c.x[0] + 0xd4) == 1)
        assist_pointer = pad_pointer.snapshot();
    const auto director = c.x[0];
    if (assist_pointer.hidden && disappear_pointer) {
        // Use the game's own forced disappearance so both the layout and
        // the 3D actor go away. Do not change the stage's enable flags.
        const auto info = ld<uint64_t>(director + 0x30);
        if (valid_ptr(info)) st<uint8_t>(info, 0);
        st<int32_t>(director + 0x68, 0);
        if (valid_ptr(ld<uint64_t>(director + 0x28)) && ld<uint32_t>(director + 0xd0) < 2)
            disappear_pointer(c);
        assist_pointer = previous;
        return;
    }
    orig_assist_update(c);
    static const bool trace = std::getenv("NX_TRACE_POINTER") != nullptr;
    if (trace && valid_ptr(director)) {
        static unsigned samples = 0;
        if (++samples % 15 == 1) {
            const auto info = ld<uint64_t>(director + 0x30);
            log("pointer: port=%d active=%d stick=%d,%d native=%.1f,%.1f t68=%d info0=%u",
                ld<int32_t>(director + 0xd4), int(assist_pointer.active), assist_pointer.x, assist_pointer.y,
                ld<float>(director + 0x48), ld<float>(director + 0x4c),
                ld<int32_t>(director + 0x68), valid_ptr(info) ? unsigned(ld<uint8_t>(info)) : 99u);
        }
    }
    assist_pointer = previous;
}

void hook_cursor_visible(CPU& c) {
    if (assist_pointer.active) c.x[0] = 1;
    else orig_cursor_visible(c);
}

void hook_pad_hold_zr(CPU& c) {
    if (assist_pointer.active) c.x[0] = assist_pointer.down ? 1 : 0;
    else orig_pad_hold_zr(c);
}

void hook_cursor_bounds(CPU& c) {
    if (!assist_pointer.active) {
        orig_cursor_bounds(c);
        return;
    }
    // updateZeroPushAmount receives the pending layout position and bounds.
    // Replace the gyro projection before the game's own hit test and draw,
    // and keep the caller's live-cursor flag (x27) on without forcing *info
    // (which acts as touch-hold) while ZR is released.
    const auto director = c.x[0], pos = c.x[2], bounds = c.x[4];
    st<float>(pos, assist_pointer.x * ld<float>(bounds) / 1280.f);
    st<float>(pos + 4, assist_pointer.y * ld<float>(bounds + 4) / 720.f);
    st<uint64_t>(director + 0x60, 0); // no gyro overshoot compensation
    c.x[27] = 1;
}

void hook_check_touch_flag(CPU& c) {
    const auto cursor = pad_pointer.snapshot();
    if (cursor.active && !cursor.down && valid_ptr(c.x[0])) {
        const auto info = ld<uint64_t>(c.x[0] + 0x110);
        if (valid_ptr(info)) {
            const uint8_t prev = ld<uint8_t>(info);
            st<uint8_t>(info, 1);
            orig_check_touch_flag(c);
            const uint64_t raw = c.x[0];
            st<uint8_t>(info, prev);
            c.x[0] = 0;
            if (raw && std::getenv("NX_TRACE_POINTER")) {
                static unsigned hits = 0;
                if (++hits <= 20 || hits % 30 == 0)
                    log("pointer-hit: raw=0x%llx prev_info0=%u stick=%d,%d",
                        (unsigned long long)raw, unsigned(prev), cursor.x, cursor.y);
            }
            return;
        }
    }
    orig_check_touch_flag(c);
}

void hook_send_msg_touch_assist(CPU& c) {
    const auto cursor = pad_pointer.snapshot();
    if (cursor.active && !cursor.down) {
        c.x[0] = 0;
        return;
    }
    orig_send_msg_touch_assist(c);
}

void hook_send_msg_touch_assist_trig(CPU& c) {
    const auto cursor = pad_pointer.snapshot();
    if (cursor.active && !cursor.down) {
        c.x[0] = 0;
        return;
    }
    orig_send_msg_touch_assist_trig(c);
}

void hook_send_msg_touch_stroke(CPU& c) {
    const auto cursor = pad_pointer.snapshot();
    if (cursor.active && !cursor.down) {
        c.x[0] = 0;
        return;
    }
    orig_send_msg_touch_stroke(c);
}

void hook_send_msg_screen_point_target(CPU& c) {
    const auto cursor = pad_pointer.snapshot();
    if (cursor.active && !cursor.down) {
        c.x[0] = 0;
        return;
    }
    orig_send_msg_screen_point_target(c);
}

void install_pointer_hooks(const LoadedModule* lm) {
    // Captain Toad 1.4.2
    if (lm && lm->info->text_size > 0x129280)
        disappear_pointer = lm->table[0x129280 / 4]; // DrcAssistDirector::disappearTouchPointer
    const bool ready = install_hook(lm, 0x1279f0, hook_assist_update, orig_assist_update) &&
                       install_hook(lm, 0x27ddb0, hook_cursor_visible, orig_cursor_visible) &&
                       install_hook(lm, 0x277070, hook_pad_hold_zr, orig_pad_hold_zr) &&
                       install_hook(lm, 0x128f40, hook_cursor_bounds, orig_cursor_bounds) &&
                       install_hook(lm, 0x12d360, hook_check_touch_flag, orig_check_touch_flag) &&
                       install_hook(lm, 0x324ee0, hook_send_msg_touch_assist, orig_send_msg_touch_assist) &&
                       install_hook(lm, 0x324f30, hook_send_msg_touch_assist_trig, orig_send_msg_touch_assist_trig) &&
                       install_hook(lm, 0x324f80, hook_send_msg_touch_stroke, orig_send_msg_touch_stroke) &&
                       install_hook(lm, 0x3900b0, hook_send_msg_screen_point_target, orig_send_msg_screen_point_target);
    native_pointer_ready.store(ready);
    log("supertreasure: native controller pointer hooks=%d", int(ready));
}

// TouchRotateGuide::control, game version 1.4.2.
constexpr uint64_t kOffTouchRotateControl = 0xe5fb0;
Fn g_orig_touch_rotate_control = nullptr;

void hook_touch_rotate_control(CPU& c) {
    const uint64_t guide = c.x[0];
    const auto buttons = hid_buttons();
    constexpr auto directions = plat::kStickRLeft | plat::kStickRRight | plat::kStickRUp | plat::kStickRDown;
    constexpr int32_t accelerometer = 3, right_stick = 1;
    // Motion can claim the gesture before the stick leaves center. Transfer
    // only that gesture and let the game compute the angle and rumble.
    if (valid_ptr(guide) && (buttons & plat::kZR) && (buttons & directions) &&
        ld<int32_t>(guide + 0x184) == accelerometer) {
        st<int32_t>(guide + 0x184, right_stick);
        st<int32_t>(guide + 0x15c, 0);   // start a fresh point history
        st<float>(guide + 0x13c, 0.f);   // discard motion velocity
        st<uint8_t>(guide + 0x164, 0);   // previous accelerometer angle valid
        st<uint8_t>(guide + 0x165, 0);   // motion gesture active
    }
    g_orig_touch_rotate_control(c);
}

void install_high_fps_hooks() {
    const ModuleInfo* main_info = game_lib().main;
    if (!main_info) return;
    const LoadedModule* lm = module_at(main_info->base);
    if (!lm) return;

    g_fn_clear_graphics = lm->table[kOffLiveActorKitClearGfx / 4];
    g_fn_pre_draw_graphics = lm->table[kOffLiveActorKitPreDrawGfx / 4];
    g_fn_model_calc_skeleton = lm->table[kOffCalculateSkeleton / 4];
    g_fn_model_calc_shape = lm->table[kOffCalculateShape / 4];

    const bool ok1 = install_hook(lm, kOffProcFrame, &hook_proc_frame, g_orig_proc_frame);
    const bool ok2 = install_hook(lm, kOffControllerMgrCalc, &hook_controller_calc, g_orig_controller_calc);
    const bool ok3 = install_hook(lm, kOffGameSystemMovement, &hook_game_system_movement, g_orig_game_system_movement);
    const bool ok4 = install_hook(lm, kOffProcDraw, &hook_proc_draw, g_orig_proc_draw);
    const bool ok5 = install_hook(lm, kOffWaitForGpuDone, &hook_wait_for_gpu_done, g_orig_wait_for_gpu_done);
    const bool ok6 = install_hook(lm, kOffWaitVsyncEvent, &hook_wait_vsync_event, g_orig_wait_vsync_event);
    const bool ok7 = install_hook(lm, kOffPresent, &hook_present, g_orig_present);
    int model_ok = 0;
    for (size_t i = 0; i < std::size(kModelDrawerDrawOffs); ++i) {
        if (install_hook(lm, kModelDrawerDrawOffs[i], kModelDrawerHooks[i], g_orig_model_drawer_draws[i]))
            ++model_ok;
    }
    g_hooks_installed = ok1 && ok2 && ok3 && model_ok > 0;
    log("supertreasure: high-fps hooks installed=%d (proc=%d ctrl=%d move=%d draw=%d waitgpu=%d vsync=%d pres=%d drawers=%d/%zu)",
        g_hooks_installed ? 1 : 0, ok1 ? 1 : 0, ok2 ? 1 : 0, ok3 ? 1 : 0, ok4 ? 1 : 0, ok5 ? 1 : 0, ok6 ? 1 : 0,
        ok7 ? 1 : 0, model_ok, std::size(kModelDrawerDrawOffs));
}

Fn g_orig_proj_set = nullptr;
Fn g_orig_proj_c1 = nullptr;
Fn g_orig_proj_c2 = nullptr;
Fn g_orig_proj_update_matrix = nullptr;
Fn g_orig_shooter_aspect = nullptr;

inline void scale_proj_aspect(CPU& c) {
    const float k = uw_aspect_scale();
    if (std::fabs(k - 1.0f) < 1e-4f) return;
    const float aspect = c.v[3].f32[0];
    if (std::fabs(aspect - 16.0f / 9.0f) < 0.08f) c.v[3].f32[0] = aspect * k;
}

void hook_proj_set(CPU& c) {
    scale_proj_aspect(c);
    g_orig_proj_set(c);
}

void hook_proj_c1(CPU& c) {
    scale_proj_aspect(c);
    g_orig_proj_c1(c);
}

void hook_proj_c2(CPU& c) {
    scale_proj_aspect(c);
    g_orig_proj_c2(c);
}

void hook_proj_update_matrix(CPU& c) {
    const uint64_t out_ptr = c.x[1];
    g_orig_proj_update_matrix(c);
    const float k = uw_aspect_scale();
    if (std::fabs(k - 1.0f) < 1e-4f || !valid_ptr(out_ptr)) return;
    const float m00 = ld<float>(out_ptr + 0x00);
    const float m11 = ld<float>(out_ptr + 0x14);
    if (std::fabs(m00) > 1e-5f && std::fabs(m11) > 1e-5f) {
        const float aspect = std::fabs(m11 / m00);
        if (std::fabs(aspect - 16.0f / 9.0f) < 0.08f) {
            st<float>(out_ptr + 0x00, m00 / k);
            const float m02 = ld<float>(out_ptr + 0x08);
            if (m02 != 0.0f) st<float>(out_ptr + 0x08, m02 / k);
            static int logged = 0;
            if (logged < 5) {
                ++logged;
                log("supertreasure: uw proj matrix aspect %.4f -> %.4f (m00 %.4f -> %.4f)",
                    double(aspect), double(aspect * k), double(m00), double(m00 / k));
            }
        }
    }
}

void hook_shooter_aspect(CPU& c) {
    g_orig_shooter_aspect(c);
    const float k = uw_aspect_scale();
    if (std::fabs(k - 1.0f) < 1e-4f) return;
    const float aspect = c.v[0].f32[0];
    if (std::fabs(aspect - 16.0f / 9.0f) < 0.08f) c.v[0].f32[0] = aspect * k;
}

void install_ultrawide_hooks() {
    const ModuleInfo* main_info = game_lib().main;
    if (!main_info) return;
    const LoadedModule* lm = module_at(main_info->base);
    if (!lm) return;

    auto hook_sym = [&](const char* sym, Fn hook, Fn& orig) {
        const uint64_t addr = find_symbol(sym);
        if (!addr || addr < main_info->base) return false;
        return install_hook(lm, addr - main_info->base, hook, orig);
    };

    const bool p_set = hook_sym("_ZN4sead21PerspectiveProjection3setEffff", &hook_proj_set, g_orig_proj_set);
    const bool p_c1 = hook_sym("_ZN4sead21PerspectiveProjectionC1Effff", &hook_proj_c1, g_orig_proj_c1);
    const bool p_c2 = hook_sym("_ZN4sead21PerspectiveProjectionC2Effff", &hook_proj_c2, g_orig_proj_c2);
    const bool p_upd = hook_sym("_ZNK4sead21PerspectiveProjection14doUpdateMatrixEPNS_8Matrix44IfEE",
                                &hook_proj_update_matrix, g_orig_proj_update_matrix);
    const bool p_shoot = hook_sym("_ZN2al19SimpleCameraShooter27calcAspectRatioByScreenSizeEii", &hook_shooter_aspect,
                                  g_orig_shooter_aspect);
    log("supertreasure: ultrawide projection hooks (set=%d c1=%d c2=%d upd=%d shooter=%d, scale=%.4f)",
        p_set ? 1 : 0, p_c1 ? 1 : 0, p_c2 ? 1 : 0, p_upd ? 1 : 0, p_shoot ? 1 : 0, double(uw_aspect_scale()));
}

Fn g_orig_get_player_life = nullptr;
Fn g_orig_add_player_life = nullptr;
Fn g_orig_init_player_life = nullptr;
Fn g_orig_fn_get_player_life = nullptr;
Fn g_orig_fn_add_player_life = nullptr;
Fn g_orig_fn_set_player_life = nullptr;
Fn g_orig_counter_player_exe_wait = nullptr;
Fn g_fn_game_data_holder_accessor_ctor = nullptr;
Fn g_orig_game_data_holder_name = nullptr;
Fn g_orig_game_data_file_read = nullptr;
uint64_t g_game_data_holder = 0;
uint64_t g_game_data_file = 0;
Fn g_orig_player_damage_ctrl = nullptr;
Fn g_orig_player_life_damage = nullptr;

void enforce_cheat_lives(uint64_t game_system) {
    uint64_t holder = 0;
    if (valid_ptr(game_system)) {
        const uint64_t seq = ld<uint64_t>(game_system + 0x10);
        if (valid_ptr(seq)) holder = ld<uint64_t>(seq + 0xc0);
    }
    if (!valid_ptr(holder)) holder = g_game_data_holder;

    uint64_t file = valid_ptr(holder) ? ld<uint64_t>(holder + 0x10) : 0;
    if (!valid_ptr(file)) file = g_game_data_file;

    if (valid_ptr(file)) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            log("supertreasure: GameDataFile=%llx (holder=%llx) life_before=%d",
                (unsigned long long)file, (unsigned long long)holder, ld<int32_t>(file + 0x20));
        }
        if (overlay::cheat_99_lives()) st<int32_t>(file + 0x20, 999);
    }
}

void hook_game_data_holder_name(CPU& c) {
    if (valid_ptr(c.x[0])) {
        if (!g_game_data_holder) log("supertreasure: captured GameDataHolder=%llx", (unsigned long long)c.x[0]);
        g_game_data_holder = c.x[0];
    }
    if (g_orig_game_data_holder_name) g_orig_game_data_holder_name(c);
}

void hook_game_data_file_read(CPU& c) {
    if (valid_ptr(c.x[0])) {
        if (!g_game_data_file) log("supertreasure: captured GameDataFile=%llx", (unsigned long long)c.x[0]);
        g_game_data_file = c.x[0];
    }
    if (g_orig_game_data_file_read) g_orig_game_data_file_read(c);
    enforce_cheat_lives(0);
}

void hook_counter_player_exe_wait(CPU& c) {
    static bool logged = false;
    uint64_t holder = g_game_data_holder;
    if (overlay::cheat_99_lives() && g_fn_game_data_holder_accessor_ctor && valid_ptr(c.x[0]) && c.x[31] > 0x1000) {
        const uint64_t orig_x0 = c.x[0], orig_x1 = c.x[1], orig_sp = c.x[31];
        const uint64_t x8 = ld<uint64_t>(orig_x0 + 0x130);
        const uint64_t scene_obj_holder = x8 ? (x8 + 0x38) : 0;
        const uint64_t acc = orig_sp - 32;
        st<uint64_t>(acc, 0);
        c.x[31] = acc;
        c.x[0] = acc;
        c.x[1] = scene_obj_holder;
        g_fn_game_data_holder_accessor_ctor(c);
        holder = ld<uint64_t>(acc);
        c.x[31] = orig_sp;
        c.x[0] = orig_x0;
        c.x[1] = orig_x1;
    }
    const uint64_t file = valid_ptr(holder) ? ld<uint64_t>(holder + 0x10) : 0;
    if (!logged) {
        logged = true;
        log("supertreasure: CounterPlayerParts::exeWait cheat=%d holder=%llx file=%llx life_before=%d",
            overlay::cheat_99_lives() ? 1 : 0, (unsigned long long)holder, (unsigned long long)file,
            valid_ptr(file) ? ld<int32_t>(file + 0x20) : -1);
    }
    if (overlay::cheat_99_lives() && valid_ptr(file)) {
        st<int32_t>(file + 0x20, 999);
    }
    if (g_orig_counter_player_exe_wait) g_orig_counter_player_exe_wait(c);
}

void hook_get_player_life(CPU& c) {
    if (overlay::cheat_99_lives() && valid_ptr(c.x[0])) {
        st<int32_t>(c.x[0] + 0x20, 999);
        c.x[0] = 999;
        return;
    }
    if (g_orig_get_player_life) g_orig_get_player_life(c);
}

void hook_add_player_life(CPU& c) {
    if (overlay::cheat_99_lives()) {
        if (static_cast<int32_t>(c.x[1]) < 0) return;
        const uint64_t self = c.x[0];
        if (g_orig_add_player_life) g_orig_add_player_life(c);
        if (valid_ptr(self)) st<int32_t>(self + 0x20, 999);
        return;
    }
    if (g_orig_add_player_life) g_orig_add_player_life(c);
}

void hook_init_player_life(CPU& c) {
    if (overlay::cheat_99_lives()) c.x[1] = 999;
    if (g_orig_init_player_life) g_orig_init_player_life(c);
}

void hook_fn_get_player_life(CPU& c) {
    if (overlay::cheat_99_lives()) {
        if (valid_ptr(c.x[0])) {
            const uint64_t file = ld<uint64_t>(c.x[0] + 0x10);
            if (valid_ptr(file)) st<int32_t>(file + 0x20, 999);
        }
        c.x[0] = 999;
        return;
    }
    if (g_orig_fn_get_player_life) g_orig_fn_get_player_life(c);
}

void hook_fn_add_player_life(CPU& c) {
    if (overlay::cheat_99_lives()) {
        if (static_cast<int32_t>(c.x[1]) < 0) return;
        const uint64_t holder = c.x[0];
        if (g_orig_fn_add_player_life) g_orig_fn_add_player_life(c);
        if (valid_ptr(holder)) {
            const uint64_t file = ld<uint64_t>(holder + 0x10);
            if (valid_ptr(file)) st<int32_t>(file + 0x20, 999);
        }
        return;
    }
    if (g_orig_fn_add_player_life) g_orig_fn_add_player_life(c);
}

void hook_fn_set_player_life(CPU& c) {
    if (overlay::cheat_99_lives()) c.x[1] = 999;
    if (g_orig_fn_set_player_life) g_orig_fn_set_player_life(c);
}

void hook_player_damage_ctrl(CPU& c) {
    if (overlay::cheat_invincible()) return;
    if (g_orig_player_damage_ctrl) g_orig_player_damage_ctrl(c);
}

void hook_player_life_damage(CPU& c) {
    if (overlay::cheat_invincible()) return;
    if (g_orig_player_life_damage) g_orig_player_life_damage(c);
}

// The native bonus book only has unlock rules for its original 24 pages.
// Recognise the importer by all four entries before opening any new courses.
Fn g_bonus_open = nullptr, g_stage_info = nullptr, g_course_open = nullptr, g_course_unlock = nullptr;

void open_bonus_pages(CPU& c, uint64_t holder) {
    if (!valid_ptr(holder)) return;
    const auto stages = ld<uint64_t>(holder + 0x18);
    if (!valid_ptr(stages)) return;
    static constexpr const char* names[] = {
        "EnterCatMarioStage", "SideWaveDesertStage", "ShadowTunnelStage", "RouteDokanTourStage"
    };
    CPU tmp = c;
    for (int i = 0; i < 4; ++i) {
        tmp.x[0] = stages;
        tmp.x[1] = 149 + i;
        g_stage_info(tmp);
        const auto info = tmp.x[0];
        if (!valid_ptr(info) || ld<int>(info) != 4 || ld<int>(info+4) != 25+i ||
            ld<int>(info+12) != 22+i) return;
        const auto name = ld<uint64_t>(info+0x28);
        if (!valid_ptr(name) || std::strcmp(reinterpret_cast<const char*>(name), names[i])) return;
    }
    for (int id = 149; id <= 152; ++id) {
        for (auto action : {g_course_open, g_course_unlock}) {
            tmp.x[0] = holder;
            tmp.x[1] = id;
            action(tmp);
        }
    }
    log("supertreasure: Wii U bonus pages 22-25 available");
}

void hook_book_init(CPU& c) {
    if (valid_ptr(c.x[1])) {
        const auto holder = ld<uint64_t>(c.x[1] + 0x10);
        if (valid_ptr(holder)) {
            const auto file = ld<uint64_t>(holder + 0x10);
            if (valid_ptr(file) && ld<int>(file + 0x24) == 4) open_bonus_pages(c, holder);
        }
    }
    g_bonus_open(c);
}

Fn orig_menu_wait{}, has_pane{}, set_text{}, menu_waiting{};

void hook_menu_wait(CPU& c) {
    // The nerve receives the state keeper in x1. The layout interface is at +8.
    const auto actor = ld<uint64_t>(c.x[1]);
    const unsigned tick = title_quit::tick.load();
    const bool entered = tick - title_quit::last_menu.exchange(tick) > 1;
    if (title_quit::requested.exchange(false) && !entered && !overlay::is_open()) {
        log("title: hold to quit");
        plat::exit_process(0);
    }
    static std::u16string last;
    if (entered || tick % 10 == 0) {
        const auto text = title_quit::prompt();
        if ((entered || last != text) && has_pane && set_text && text.size() < 96) {
            CPU tmp = c;
            const auto sp = tmp.x[31] -= 0x100;
            std::memcpy(reinterpret_cast<void*>(sp + 32), "TxtPCQuit", 10);
            tmp.x[0] = actor + 8;
            tmp.x[1] = sp + 32;
            has_pane(tmp);
            if (tmp.x[0] & 1) {
                std::memcpy(reinterpret_cast<void*>(sp + 64), text.c_str(), (text.size() + 1) * 2);
                tmp.x[0] = actor + 8;
                tmp.x[1] = sp + 32;
                tmp.x[2] = sp + 64;
                tmp.x[3] = tmp.x[4] = 0;
                set_text(tmp);
            }
            last = text;
        }
    }
    orig_menu_wait(c);
    if (menu_waiting) {
        CPU tmp = c;
        tmp.x[0] = actor;
        menu_waiting(tmp);
        if (!(tmp.x[0] & 1)) title_quit::last_menu = tick - 2;
    }
}

void install_cheat_hooks() {
    const ModuleInfo* main_info = game_lib().main;
    if (!main_info) return;
    const LoadedModule* lm = module_at(main_info->base);
    if (!lm) return;
    auto hook_sym = [&](const char* sym, Fn hook, Fn& orig) {
        const uint64_t addr = find_symbol(sym);
        if (!addr || addr < main_info->base) return false;
        return install_hook(lm, addr - main_info->base, hook, orig);
    };
    auto lookup = [&](const char* sym) -> Fn {
        const auto addr = find_symbol(sym);
        if (addr < main_info->base || addr - main_info->base >= lm->info->text_size) return nullptr;
        return lm->table[(addr - main_info->base) / 4];
    };
    reverse_h = lookup("_ZN21alCameraPoserFunction15isReverseInputHEPKN2al11CameraPoserE");
    reverse_v = lookup("_ZN21alCameraPoserFunction15isReverseInputVEPKN2al11CameraPoserE");
    const auto update = find_symbol("_ZN25CameraPoserKinopioBrigade6updateEv");
    mouse_rotation::available = g_orig_controller_calc && reverse_h && reverse_v &&
        update == main_info->base + 0x1de30 &&
        hook_sym("_ZN25CameraPoserKinopioBrigade6updateEv", hook_camera_update, orig_camera_update);
    log("mouse: stage camera mode = %s", mouse_rotation::available.load() ? "direct" : "stick");
    // The title invokes the SeasonSelect wait nerve through its vtable.
    constexpr uint64_t wait = 0xdc090;
    if (g_orig_controller_calc && wait + 8 <= main_info->text_size &&
        ld<uint32_t>(main_info->base + wait) == 0xf9400020 &&
        ld<uint32_t>(main_info->base + wait + 4) == 0x17fff277 &&
        install_hook(lm, wait, hook_menu_wait, orig_menu_wait)) {
        has_pane = lookup("_ZN2al11isExistPaneEPKNS_10IUseLayoutEPKc");
        set_text = lookup("_ZN2al13setPaneStringEPNS_10IUseLayoutEPKcPKDstj");
        menu_waiting = lookup("_ZNK12SeasonSelect6isWaitEv");
        title_quit::installed = true;
        log("title: quit hook ready, dynamic hint=%d", has_pane && set_text);
    }
    g_stage_info = lookup("_ZNK15StageListHolder21findStageDatabaseInfoEi");
    g_course_open = lookup("_ZN18CourseInfoFunction7setOpenE20GameDataHolderWriteri");
    g_course_unlock = lookup("_ZN18CourseInfoFunction9setUnlockE20GameDataHolderWriteri");
    if (g_stage_info && g_course_open && g_course_unlock)
        hook_sym("_ZN17CourseSelectScene4initERKN2al13SceneInitInfoE", hook_book_init, g_bonus_open);
    const bool l1 = hook_sym("_ZNK12GameDataFile13getPlayerLifeEv", &hook_get_player_life, g_orig_get_player_life);
    const bool l2 = hook_sym("_ZN12GameDataFile13addPlayerLifeEi", &hook_add_player_life, g_orig_add_player_life);
    const bool l3 = hook_sym("_ZN12GameDataFile14initPlayerLifeEi", &hook_init_player_life, g_orig_init_player_life);
    const bool l4 = hook_sym("_ZN16GameDataFunction13getPlayerLifeE22GameDataHolderAccessor",
                             &hook_fn_get_player_life, g_orig_fn_get_player_life);
    const bool l5 = hook_sym("_ZN16GameDataFunction13addPlayerLifeE20GameDataHolderWriteri",
                             &hook_fn_add_player_life, g_orig_fn_add_player_life);
    const bool l6 = hook_sym("_ZN16GameDataFunction13setPlayerLifeE22GameDataHolderAccessori",
                             &hook_fn_set_player_life, g_orig_fn_set_player_life);
    const uint64_t acc_ctor = find_symbol("_ZN22GameDataHolderAccessorC2EPKN2al18IUseSceneObjHolderE");
    if (acc_ctor >= main_info->base && acc_ctor - main_info->base < lm->info->text_size) {
        g_fn_game_data_holder_accessor_ctor = lm->table[(acc_ctor - main_info->base) / 4];
    }
    const bool l7 = hook_sym("_ZN18CounterPlayerParts7exeWaitEv", &hook_counter_player_exe_wait,
                             g_orig_counter_player_exe_wait);
    const bool l8 = hook_sym("_ZNK14GameDataHolder15getSceneObjNameEv", &hook_game_data_holder_name,
                             g_orig_game_data_holder_name);
    const bool l9 = hook_sym("_ZN12GameDataFile14readFromStreamEPN4sead10ReadStreamEi", &hook_game_data_file_read,
                             g_orig_game_data_file_read);
    const bool i1 = hook_sym("_ZN19PlayerDamageControl6damageEv", &hook_player_damage_ctrl, g_orig_player_damage_ctrl);
    const bool i2 = hook_sym("_ZN17PlayerLifeControl6damageEv", &hook_player_life_damage, g_orig_player_life_damage);
    log("supertreasure: cheat hooks installed (life=%d/%d/%d/%d/%d/%d/%d/%d/%d inv=%d/%d)",
        l1 ? 1 : 0, l2 ? 1 : 0, l3 ? 1 : 0, l4 ? 1 : 0, l5 ? 1 : 0, l6 ? 1 : 0, l7 ? 1 : 0, l8 ? 1 : 0, l9 ? 1 : 0,
        i1 ? 1 : 0, i2 ? 1 : 0);
}

}  // namespace

void game::after_init() {
    log("supertreasure: after_init");
    discord::set_activity("In Game", "Captain Toad: Treasure Tracker");
    if (const auto* main = game_lib().main) {
        install_pointer_hooks(module_at(main->base));
        if (!install_hook(module_at(main->base), kOffTouchRotateControl, hook_touch_rotate_control,
                          g_orig_touch_rotate_control))
            log("supertreasure: failed to install rotation input hook");
    }
    install_high_fps_hooks();
    install_ultrawide_hooks();
    install_cheat_hooks();
}

void game::renderer_start() {
    log("supertreasure: renderer_start");
}

void game::first_frame() {
    log("supertreasure: first_frame");
}

void game::frame_presented(uint64_t /*now_ns*/, int /*present_interval*/) {}

void game::file_opened(const char* /*path*/) {}

const game::Info game::kInfo = {
    "supertreasure",
    "SuperTreasure",
    0x01009BF0072D4000ull,
    "com.supertreasure.app",
    "private/supertreasure",
    0,
};

}  // namespace nx
