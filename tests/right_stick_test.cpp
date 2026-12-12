#include "right_stick.h"
#include <cstdio>
#include <numbers>

using namespace nx::plat;

int main() {
    PadState p{};
    p.buttons = kZR | kA;
    p.lx = 123;
    map_right_stick(p, 3000, -3000, 16);
    if (p.rx || p.ry || p.lx != 123 || p.buttons != (kZR | kA)) return 1;
    map_right_stick(p, 0, 0, 0);
    if (p.rx || p.ry) return 2;
    map_right_stick(p, -32768, 32768, 16);
    if (p.rx != -p.ry || std::abs(std::hypot(p.rx, p.ry) - kStickMax) > 1) return 3;

    // Check both directions through the four axes, quantized to 8 bits per axis.
    for (int dz : {0, 16, 34}) {
        for (int dir : {-1, 1}) {
            int stalls[2]{};
            for (int mode : {0, 1}) {
                p.buttons = mode ? kZR : 0;
                for (int i = 0; i <= 360; ++i) {
                    const double a = dir * i * std::numbers::pi / 180;
                    int x = int(std::lround(127 * std::cos(a))) * 258;
                    int y = int(std::lround(127 * std::sin(a))) * 258;
                    int last_x = p.rx, last_y = p.ry;
                    map_right_stick(p, x, y, dz);
                    if (i && p.rx == last_x && p.ry == last_y) ++stalls[mode];
                    if (mode) {
                        if (std::abs(std::remainder(std::atan2(p.ry,p.rx) - a, 2 * std::numbers::pi)) > 0.006) return 4;
                        if (i && dir * (int64_t(last_x) * p.ry - int64_t(last_y) * p.rx) <= 0) return 5;
                    }
                }
            }
            std::printf("dz %d%%, direction %d: stationary samples (camera / ZR) %d / %d\n", dz, dir, stalls[0], stalls[1]);
            if (stalls[1] || (dz && !stalls[0])) return 6;
        }
    }

    // Releasing ZR must restore the original per-axis camera response.
    p.buttons = 0;
    for (int raw = -32768; raw <= 32768; ++raw) {
        map_right_stick(p, raw, -raw, 16);
        const int dz = kStickMax * 16 / 100;
        int expected = (std::clamp(std::abs(raw), dz, kStickMax) - dz) * kStickMax / (kStickMax - dz);
        if (p.rx != (raw < 0 ? -expected : expected) || p.ry != -p.rx) return 7;
    }
}
