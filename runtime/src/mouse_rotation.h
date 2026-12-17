#pragma once
#include <atomic>
#include <mutex>
#include <utility>

namespace nx::mouse_rotation {
struct Delta { float x{}, y{}; };
inline std::atomic<bool> direct{true};
inline std::atomic<bool> available{false};
inline std::mutex lock;
inline Delta pending;

inline bool queue(int dx, int dy, float sensitivity) {
    if (!direct.load(std::memory_order_relaxed) || !available.load(std::memory_order_relaxed)) return false;
    const float degrees = 0.15f * sensitivity;
    std::lock_guard guard(lock);
    pending.x += dx * degrees;
    pending.y += dy * degrees;
    return true;
}

// Drain every logic tick, including menus without a stage camera.
inline Delta take() {
    std::lock_guard guard(lock);
    return std::exchange(pending, Delta{});
}
}  // namespace nx::mouse_rotation
