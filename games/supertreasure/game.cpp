// Captain Toad: Treasure Tracker (01009BF0072D4000, 1.4.2): what the shared runtime needs to know about the game.
#include <nx/game.h>
#include <nx/runtime.h>
#include <nx/gamelib.h>
#include <nx/module.h>

#include <cstdint>

namespace nx {

void game::after_init() {
    log("supertreasure: after_init");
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
