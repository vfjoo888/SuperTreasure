#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <atomic>
#include <mutex>
#include "platform.h"
#include "touch_panel.h"

namespace nx {

struct PointerSnapshot {
    bool active = false;
    bool down = false;
    int x = 640, y = 360;
    bool hidden = false;
};

// Player one's stick position, shared by the HID and game update threads.
class PadPointer {
    std::mutex lock;
    PointerSnapshot state;
    float x = 640, y = 360;
    uint64_t last = 0;
    std::atomic<int> sensitivity_{100};
    bool held = false, block_trigger = false, toggle_held = false;
    bool block_mouse = false;
    void toggle_locked() {
        state.hidden = !state.hidden;
        state.down = false;
        block_mouse = mouse_down_;
        block_trigger = state.active;
        last = 0;
    }
    bool mouse_active_ = false, mouse_down_ = false;
    int mouse_x_ = 640, mouse_y_ = 360;

public:
    void set_sensitivity(int percent) {
        sensitivity_.store(std::clamp(percent, 25, 300), std::memory_order_relaxed);
    }

    int sensitivity() const {
        return sensitivity_.load(std::memory_order_relaxed);
    }

    void toggle_visibility() {
        std::lock_guard guard(lock);
        toggle_locked();
    }

    void set_mouse(bool active, int x_px = 640, int y_px = 360, bool down_now = false) {
        std::lock_guard guard(lock);
        mouse_active_ = active;
        if (!active || !down_now) block_mouse = false;
        if (active) {
            mouse_x_ = std::clamp(x_px, 0, 1279);
            mouse_y_ = std::clamp(y_px, 0, 719);
            mouse_down_ = down_now;
        } else {
            mouse_down_ = false;
        }
    }

    PointerSnapshot snapshot() {
#if defined(__linux__) && !defined(__ANDROID__)
        // Physical contact bypasses stick visibility. In handheld mode the
        // game reads the panel directly, so leave its gyro hooks inactive.
        const auto touch = touch_panel.snapshot();
        if (touch.down) {
            static const bool handheld = std::getenv("NX_HANDHELD") != nullptr;
            if (handheld) return {};
            return {true, true, touch.x, touch.y};
        }
#endif
        std::lock_guard guard(lock);
        if (state.hidden) return {false, false, state.x, state.y, true};
        if (mouse_active_) return {true, mouse_down_ && !block_mouse, mouse_x_, mouse_y_};
        return state;
    }

    void update(plat::PadState& pad, uint64_t now, bool blocked) {
        using namespace plat;
        std::lock_guard guard(lock);
        const bool toggle = pad.buttons & kTogglePointer;
        pad.buttons &= ~kTogglePointer;
        if (!blocked && toggle && !toggle_held) toggle_locked();
        toggle_held = blocked || toggle;
        const bool click = pad.buttons & kStickR;
        const bool trigger = pad.buttons & kZR;
        if (blocked) {
            state.down = false;
            last = 0;
            block_trigger = state.active;
            held = true;
            return;
        }
        if (state.hidden) {
            held = click;
            pad.buttons &= ~kStickR;
            if (block_trigger) pad.buttons &= ~kZR;
            if (!trigger) block_trigger = false;
            return;
        }
        if (click && !held) {
            state.active = !state.active;
            block_trigger = trigger;
            last = 0;
        }
        held = click;
        pad.buttons &= ~kStickR;
        if (!trigger) block_trigger = false;
        if (state.active || block_trigger) pad.buttons &= ~kZR;
        state.down = state.active && trigger && !block_trigger;
        if (!state.active) return;

        // Capped elapsed time avoids a jump after loading. Progressive curve
        // starts slow for fine aiming near center and ramps up fast at full tilt.
        const float dt = last && now > last ? std::min(0.05f, float(now - last) * 1e-9f) : 0.f;
        last = now;
        const float dx = float(pad.rx) / kStickMax, dy = float(pad.ry) / kStickMax;
        const float radius = std::hypot(dx, dy);
        if (radius > 0.06f) {
            const float sens = float(std::clamp(sensitivity_.load(std::memory_order_relaxed), 25, 300)) / 100.f;
            const float amount = (std::min(radius, 1.f) - 0.06f) / 0.94f;
            const float curve = 0.25f * amount * amount + 0.75f * amount * amount * amount * amount;
            const float step = 1100.f * sens * dt * curve / radius;
            x = std::clamp(x + dx * step, 0.f, 1279.f);
            y = std::clamp(y - dy * step, 0.f, 719.f);
        }
        state.x = int(std::lround(x));
        state.y = int(std::lround(y));
        pad.rx = pad.ry = 0;
    }
};

inline PadPointer pad_pointer;
inline std::atomic<bool> native_pointer_ready{false};
}  // namespace nx
