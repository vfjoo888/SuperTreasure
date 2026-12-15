// Native stereoscopic 3D (docs/STEREO3D.md): the game draws every frame twice, once per eye, each from its own camera
// (the game's camera moved half the eye separation to the left or right, with an off-axis projection so the plane at
// the convergence distance has no parallax). The left eye's picture is kept, the right eye's present puts both on the
// display: side by side, over/under, or woven for a LeiaSR (Acer SpatialLabs, Samsung Odyssey 3D) light field display.
//
// Settings live in <data root>/stereo3d.ini and change live from the F1 menu (Video > Stereoscopic 3D).
// NX_STEREO=off|sbs|ou|leia|fsbs|fou overrides the mode at start.
#pragma once

#include <cstdint>

namespace nx::stereo {

enum Mode : int {
    kOff = 0,
    kSideBySide = 1,       // half side-by-side (each eye squeezed into half the width: 3D TVs, projectors)
    kOverUnder = 2,        // half over/under (top-and-bottom)
    kLeiaSR = 3,           // LeiaSR / SpatialLabs / Odyssey 3D weaving (the installed SR runtime)
    kSideBySideFull = 4,   // full side-by-side: each eye keeps its aspect (a window twice as wide, or cross-view)
    kOverUnderFull = 5,    // full over/under
    kModeCount = 6,
};

struct Settings {
    int mode = kOff;
    int depth = 35;           // 0..100: separation, as on-screen parallax at infinity (100: 6% of the width)
    int convergence = 100;    // 10..400 percent of the distance from the camera to the point it looks at
    bool swap_eyes = false;   // cross-eyed viewing, or a display that expects right first
    bool flat_menu = true;    // the F1 menu drawn flat over the whole window while it is open (readable, clickable)
    int ui_depth = 0;         // -50..50: the overlay's (F1 menu, metrics) parallax in tenths of a percent of the width
};

Settings get();
void set(const Settings& s);  // takes effect from the next frame and is saved
void load();                  // reads stereo3d.ini (once, at start; get() also loads on first use)

const char* mode_name(int mode);

// True when the game should draw two eyes this frame.
bool active();
// The eye pass the game is drawing: -1 mono, 0 left, 1 right (set by the game hooks, read by the NVN present).
int eye_pass();
void set_eye_pass(int eye);
// Eye 0 or 1 after "swap eyes": which side of the output an eye goes to.
int output_slot(int eye);

// Parallax at infinity as a fraction of the screen width (both eyes together), from depth.
float infinity_parallax();
// Convergence distance as a multiple of the camera-to-target distance.
float convergence_scale();

// LeiaSR: the SR runtime and the display were found (set by the present path), and the reason when not.
void set_leia_status(bool ok, const char* why);
bool leia_ok();
const char* leia_status();

}  // namespace nx::stereo
