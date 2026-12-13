#include "pad_pointer.h"
using namespace nx::plat;

int main() {
    nx::PadPointer cursor;
    uint64_t now = 1;
    auto poll = [&](uint64_t keys, int rx = 0, int ry = 0, bool menu = false) {
        PadState pad{keys, 123, 456, rx, ry};
        cursor.update(pad, now, menu);
        now += 16666667;
        return pad;
    };
    auto p = poll(kZR, kStickMax);
    if (p.rx != kStickMax || p.buttons != kZR || cursor.snapshot().active) return 1;
    poll(kStickR);
    p = poll(kStickR | kA, kStickMax);
    auto s = cursor.snapshot();
    if (!s.active || s.down || s.x != 658 || p.rx || p.buttons != kA || p.lx != 123) return 2;
    p = poll(kZR, 0, kStickMax);
    if (!cursor.snapshot().down || cursor.snapshot().y != 342 || p.ry || p.buttons) return 3;
    // Half deflection moves much slower than half of full speed (slow start, fast ramp).
    const int x_before_half = cursor.snapshot().x;
    p = poll(0, kStickMax / 2, 0);
    const int half_delta = cursor.snapshot().x - x_before_half;
    if (half_delta < 1 || half_delta > 4) return 12;
    // Double sensitivity doubles travel speed.
    cursor.set_sensitivity(200);
    const int x_before_200 = cursor.snapshot().x;
    poll(0, kStickMax, 0);
    if (cursor.snapshot().x - x_before_200 < 35) return 13;
    cursor.set_sensitivity(100);
    for (int i = 0; i < 160; ++i) poll(kZR, kStickMax, -kStickMax);
    s = cursor.snapshot();
    if (!s.down || s.x != 1279 || s.y != 719) return 4;
    poll(0);
    if (cursor.snapshot().down) return 5;
    poll(kZR);
    poll(0, 0, 0, true);
    if (cursor.snapshot().down) return 6;
    poll(kZR);
    if (cursor.snapshot().down) return 7;
    poll(0);
    poll(kZR);
    p = poll(kStickR | kZR);
    if (cursor.snapshot().active || cursor.snapshot().down || p.buttons) return 8;
    poll(0);
    p = poll(kZR, -kStickMax);
    if (p.buttons != kZR || p.rx != -kStickMax) return 9;
    poll(kStickR | kZR);
    if (cursor.snapshot().down) return 10;
    poll(0);
    for (int i = 0; i < 160; ++i) poll(0, -kStickMax, kStickMax);
    if (cursor.snapshot().x || cursor.snapshot().y) return 11;
    // Mouse pointer override takes precedence while active, then restores stick state when cleared.
    cursor.set_mouse(true, 320, 240, true);
    s = cursor.snapshot();
    if (!s.active || !s.down || s.x != 320 || s.y != 240) return 14;
    cursor.set_mouse(false);
    s = cursor.snapshot();
    if (!s.active || s.down || s.x || s.y) return 15;
    p = poll(kTogglePointer, kStickMax);
    s = cursor.snapshot();
    if (!s.hidden || s.active || s.down || p.buttons || p.rx != kStickMax) return 16;
    poll(kTogglePointer, kStickMax);
    if (!cursor.snapshot().hidden) return 17;
    poll(0);
    poll(kTogglePointer | kZR);
    s = cursor.snapshot();
    if (s.hidden || !s.active || s.down || s.x || s.y) return 18;
    poll(0);
    poll(kZR);
    if (!cursor.snapshot().down) return 19;
    cursor.toggle_visibility();
    cursor.set_mouse(true, 400, 123, true);
    if (!cursor.snapshot().hidden || cursor.snapshot().down) return 20;
    cursor.toggle_visibility();
    if (cursor.snapshot().down || cursor.snapshot().x != 400) return 21;
    cursor.set_mouse(false);
    poll(0);
    poll(kStickR);
    poll(0);
    cursor.toggle_visibility();
    cursor.toggle_visibility();
    if (cursor.snapshot().active || cursor.snapshot().hidden) return 22;
}
