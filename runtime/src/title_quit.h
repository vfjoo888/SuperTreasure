#pragma once

#include "overlay/overlay.h"
#include "platform.h"
#include "svc_am.h"
#include <atomic>
#include <string>

namespace nx::title_quit {
inline std::atomic<bool> installed{false};
inline std::atomic<unsigned> tick{2}, last_menu{0};
inline std::atomic<bool> requested{false};

// Called on player one's HID samples. A short press is replayed for one
// controller update so the normal menu action (including 2P) still works.
inline void filter(uint64_t& buttons, bool blocked) {
    using namespace plat;
    constexpr uint64_t bits[] = {kA, kB, kX, kY, kL, kR, kZL, kZR, kPlus, kMinus,
                                 kStickL, kStickR, kLeft, kUp, kRight, kDown};
    static uint64_t since = 0, previous = 0, tap = 0;
    static unsigned tap_tick = 0;
    static bool armed = false;
    const unsigned now = tick.load();
    const uint64_t bit = bits[overlay::title_quit_button()];
    const bool outside = now - last_menu.load() > 1;
    if (blocked || outside || previous != bit) {
        since = tap = 0;
        armed = !blocked && !(buttons & bit);
        requested = false;
        previous = bit;
        return;
    }
    if (buttons & bit) {
        if (!armed) {
            buttons &= ~bit;
            return;
        }
        buttons &= ~bit;
        const auto time = monotonic_ns();
        if (!since) since = time;
        if (time - since >= 650000000) requested = true;
    } else {
        armed = true;
        if (since) {
            tap_tick = now;
            tap = bit;
            since = 0;
        }
        if (tap_tick == now) buttons |= tap;
    }
}

inline std::u16string prompt() {
    constexpr const char16_t* labels[] = {
        u"Hold % to quit", u"Tieni premuto % per uscire", u"% zum Beenden halten",
        u"Maintenir % pour quitter", u"Mantén % para salir", u"Houd % vast om te stoppen",
        u"% 長押しで終了", u"Hold % to quit", u"Maintenir % pour quitter", u"Mantén % para salir"
    };
    const auto cfg = plat::button_prompt_config();
    const int action = overlay::title_quit_button();
    const int physical = cfg.bindings[action];
    constexpr int defaults[] = {1,0,3,2,4,5,6,7,8,9,10,11,12,13,14,15};
    std::u16string text = labels[game_language_index()];
    text[text.find(u'%')] = char16_t(0xf100 + (physical >= 0 && physical < 16 ? physical : defaults[action]));
    return text;
}
} // namespace nx::title_quit
