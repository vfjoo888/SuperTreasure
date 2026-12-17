#pragma once

#include <algorithm>
#include <atomic>

namespace nx {

// Only physical SDL sensor samples pass through here. In Switch axes,
// pitch is X and yaw is Z. Leave roll and gravity compensation alone.
struct GyroSensitivity {
    std::atomic<int> horizontal{100}, vertical{100};

    void set(int x, int y) {
        horizontal.store(std::clamp(x, 10, 500), std::memory_order_relaxed);
        vertical.store(std::clamp(y, 10, 500), std::memory_order_relaxed);
    }

    void apply(float (&gyro)[3]) const {
        gyro[0] *= float(vertical.load(std::memory_order_relaxed)) / 100.f;
        gyro[2] *= float(horizontal.load(std::memory_order_relaxed)) / 100.f;
    }
};

inline GyroSensitivity controller_gyro;
}  // namespace nx
