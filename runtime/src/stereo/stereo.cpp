// Stereoscopic 3D settings and per-frame eye state (stereo.h).
#include "stereo/stereo.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include <nx/runtime.h>

#include "platform.h"

namespace nx::stereo {

namespace {

std::mutex g_lock;
Settings g_settings;
bool g_loaded = false;
std::atomic<int> g_mode{kOff};
std::atomic<int> g_eye{-1};
std::atomic<float> g_parallax{0.0f};
std::atomic<float> g_convergence{1.0f};
std::atomic<bool> g_swap{false};
std::atomic<bool> g_leia_ok{false};
char g_leia_status[256] = "not started";

std::string path() { return plat::data_root() + "/stereo3d.ini"; }

void clamp(Settings& s) {
    s.mode = std::clamp(s.mode, 0, kModeCount - 1);
    s.depth = std::clamp(s.depth, 0, 100);
    s.convergence = std::clamp(s.convergence, 10, 400);
    s.ui_depth = std::clamp(s.ui_depth, -50, 50);
}

void publish(const Settings& s) {
    g_mode.store(s.mode, std::memory_order_relaxed);
    g_parallax.store(float(s.depth) / 100.0f * 0.06f, std::memory_order_relaxed);
    g_convergence.store(float(s.convergence) / 100.0f, std::memory_order_relaxed);
    g_swap.store(s.swap_eyes, std::memory_order_relaxed);
}

void save_locked(const Settings& s) {
    FILE* f = plat::fopen_utf8(path(), "w");
    if (!f) return;
    std::fprintf(f, "mode=%d\ndepth=%d\nconvergence=%d\nswap_eyes=%d\nflat_menu=%d\nui_depth=%d\n", s.mode, s.depth,
                 s.convergence, s.swap_eyes ? 1 : 0, s.flat_menu ? 1 : 0, s.ui_depth);
    std::fclose(f);
}

void load_locked() {
    if (g_loaded) return;
    g_loaded = true;
    Settings s;
    if (FILE* f = plat::fopen_utf8(path(), "r")) {
        char line[256];
        int v = 0;
        while (std::fgets(line, sizeof line, f)) {
            if (std::sscanf(line, "mode=%d", &v) == 1) s.mode = v;
            else if (std::sscanf(line, "depth=%d", &v) == 1) s.depth = v;
            else if (std::sscanf(line, "convergence=%d", &v) == 1) s.convergence = v;
            else if (std::sscanf(line, "swap_eyes=%d", &v) == 1) s.swap_eyes = v != 0;
            else if (std::sscanf(line, "flat_menu=%d", &v) == 1) s.flat_menu = v != 0;
            else if (std::sscanf(line, "ui_depth=%d", &v) == 1) s.ui_depth = v;
        }
        std::fclose(f);
    }
    if (const char* e = std::getenv("NX_STEREO"); e && *e) {
        const std::string m = e;
        if (m == "off" || m == "0") s.mode = kOff;
        else if (m == "sbs" || m == "1") s.mode = kSideBySide;
        else if (m == "ou" || m == "tab" || m == "2") s.mode = kOverUnder;
        else if (m == "leia" || m == "sr" || m == "3") s.mode = kLeiaSR;
        else if (m == "fsbs" || m == "4") s.mode = kSideBySideFull;
        else if (m == "fou" || m == "5") s.mode = kOverUnderFull;
    }
    if (const char* e = std::getenv("NX_STEREO_DEPTH"); e && *e) s.depth = std::atoi(e);
    if (const char* e = std::getenv("NX_STEREO_CONVERGENCE"); e && *e) s.convergence = std::atoi(e);
    clamp(s);
    g_settings = s;
    publish(s);
    log("stereo: mode %s, depth %d%%, convergence %d%%%s", mode_name(s.mode), s.depth, s.convergence,
        s.swap_eyes ? ", eyes swapped" : "");
}

}  // namespace

void load() {
    std::lock_guard lk(g_lock);
    load_locked();
}

Settings get() {
    std::lock_guard lk(g_lock);
    load_locked();
    return g_settings;
}

void set(const Settings& in) {
    Settings s = in;
    clamp(s);
    std::lock_guard lk(g_lock);
    load_locked();
    const bool mode_changed = s.mode != g_settings.mode;
    g_settings = s;
    publish(s);
    save_locked(s);
    if (mode_changed) log("stereo: mode %s", mode_name(s.mode));
}

const char* mode_name(int mode) {
    switch (mode) {
        case kSideBySide: return "Side-by-side (half)";
        case kOverUnder: return "Over/under (half)";
        case kLeiaSR: return "LeiaSR / SpatialLabs / Odyssey 3D";
        case kSideBySideFull: return "Side-by-side (full)";
        case kOverUnderFull: return "Over/under (full)";
        default: return "Off";
    }
}

bool active() {
    static bool once = (load(), true);
    (void)once;
    // (LeiaSR without a weaver still draws both eyes: the present shows them side by side instead)
    return g_mode.load(std::memory_order_relaxed) != kOff;
}

int eye_pass() { return g_eye.load(std::memory_order_relaxed); }
void set_eye_pass(int eye) { g_eye.store(eye, std::memory_order_relaxed); }
int output_slot(int eye) { return g_swap.load(std::memory_order_relaxed) ? 1 - eye : eye; }

float infinity_parallax() { return g_parallax.load(std::memory_order_relaxed); }
float convergence_scale() { return g_convergence.load(std::memory_order_relaxed); }

void set_leia_status(bool ok, const char* why) {
    g_leia_ok.store(ok, std::memory_order_relaxed);
    std::snprintf(g_leia_status, sizeof g_leia_status, "%s", why ? why : "");
}
bool leia_ok() { return g_leia_ok.load(std::memory_order_relaxed); }
const char* leia_status() { return g_leia_status; }

}  // namespace nx::stereo
