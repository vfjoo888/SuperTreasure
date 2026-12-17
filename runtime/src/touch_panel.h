#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>

namespace nx {

// SDL pumps events faster than the game reads its single-contact panel.
// Publish once per logic tick so even a tap between two ticks gets a press
// and a release, and all readers in the same tick see the same point.
class TouchPanel {
public:
    struct Point { bool down = false; int x = 0, y = 0; };

private:
    std::mutex lock;
    uint64_t device = 0, finger = 0;
    Point physical, current;
    bool pending = false;
    static Point point(float x, float y) {
        return {true, std::clamp(int(std::clamp(x, 0.f, 1.f) * 1280), 0, 1279),
                      std::clamp(int(std::clamp(y, 0.f, 1.f) * 720), 0, 719)};
    }

public:
    void press(uint64_t dev, uint64_t id, float x, float y) {
        std::lock_guard guard(lock);
        if (physical.down || !std::isfinite(x) || !std::isfinite(y)) return;
        device = dev;
        finger = id;
        physical = point(x, y);
        pending = true;
    }
    void move(uint64_t dev, uint64_t id, float x, float y) {
        std::lock_guard guard(lock);
        if (physical.down && device == dev && finger == id && std::isfinite(x) && std::isfinite(y))
            physical = point(x, y);
    }
    void release(uint64_t dev, uint64_t id, bool cancel) {
        std::lock_guard guard(lock);
        if (!physical.down || device != dev || finger != id) return;
        physical.down = false;
        if (cancel) pending = false;
    }
    void reset() {
        std::lock_guard guard(lock);
        physical = current = {};
        pending = false;
    }
    Point tick() {
        std::lock_guard guard(lock);
        if (pending && current.down) return current = {}; // separate successive taps
        current = physical;
        current.down |= pending;
        pending = false;
        return current;
    }
    Point snapshot() {
        std::lock_guard guard(lock);
        return current;
    }
};
inline TouchPanel touch_panel;
}  // namespace nx
