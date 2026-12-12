#pragma once

#include <algorithm>
#include <cmath>
#include "platform.h"

namespace nx::plat {

// Inputs are raw signed controller coordinates with Y up. Apply after button
// remapping so a reassigned ZR behaves the same as the physical trigger.
inline void map_right_stick(PadState& pad, int x, int y, int percent) {
    const int dz = std::clamp(percent, 0, 34) * kStickMax / 100;
    if (!(pad.buttons & kZR)) {
        // Preserve the existing per-axis response for camera control.
        auto axis = [dz](int v) {
            v = std::clamp(v, -kStickMax, kStickMax);
            const int magnitude = std::max(0, std::abs(v) - dz) * kStickMax / (kStickMax - dz);
            return v < 0 ? -magnitude : magnitude;
        };
        pad.rx = axis(x);
        pad.ry = axis(y);
        return;
    }
    // TouchRotateGuide uses consecutive directions. Cutting out X and Y
    // independently stalls the angle at each cardinal direction.
    const float radius = std::sqrt(float(x) * x + float(y) * y);
    if (radius <= dz) {
        pad.rx = pad.ry = 0;
        return;
    }
    const float magnitude = std::min(1.0f, (radius - dz) / (kStickMax - dz));
    const float scale = kStickMax * magnitude / radius;
    pad.rx = int32_t(std::lround(x * scale));
    pad.ry = int32_t(std::lround(y * scale));
}

}  // namespace nx::plat
