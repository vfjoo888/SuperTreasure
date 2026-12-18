# Stereoscopic 3D

SuperTreasure can draw the game in true stereoscopic 3D: every frame is drawn twice, once per eye, each from its own
camera. Nothing is reconstructed from a depth buffer, so the lighting, shadows, fog, transparency and effects are
correct for each eye.

## Turning it on

Press **F1** and open **Video › Stereoscopic 3D**. Changes apply right away and are saved to `data/stereo3d.ini`.

| Setting | What it does |
| --- | --- |
| 3D mode | Off, Side-by-side (half), Over/under (half), LeiaSR / SpatialLabs / Odyssey 3D, Side-by-side (full), Over/under (full) |
| Depth | Eye separation, 0–100 %. 100 % puts the horizon 6 % of the screen width apart. Default 35 %. |
| Convergence | The distance that sits at screen depth, as a share of the camera's distance to the stage (10–400 %). Lower values bring the diorama out of the screen, higher values push it in. Default 100 % (the stage sits at screen depth). |
| Swap eyes | Right eye first, for cross-eyed viewing or displays that expect it. |
| Flat menu | Draws the F1 menu flat over the whole window while it is open, so it stays readable and clickable. |
| Overlay depth | Depth of the runtime overlay (metrics, notifications) in 3D. |

The half modes squeeze each eye into half the frame (3D TVs, projectors, VR video players). The full modes keep each
eye's aspect ratio (letterboxed), for a wide window or free viewing.

Command-line / environment overrides at start-up: `NX_STEREO=off|sbs|ou|leia|fsbs|fou`, `NX_STEREO_DEPTH=0..100`,
`NX_STEREO_CONVERGENCE=10..400`.

## LeiaSR / SpatialLabs / Odyssey 3D displays

The **LeiaSR / SpatialLabs / Odyssey 3D** mode weaves both eyes for a light-field display (Acer SpatialLabs, Samsung
Odyssey 3D and other LeiaSR displays) through the SR runtime's Direct3D 11 weaver, with head tracking. No extra DLL
is needed next to the game: the runtime is loaded from where the display's software installed it, searched in this
order:

1. `NX_LEIASR_DIR`, if set (a folder holding the SR runtime);
2. the folder the SR platform records in the registry (`HKLM\SOFTWARE\Dimenco\Simulated Reality`);
3. `C:\Program Files\LeiaSR` (Samsung Odyssey 3D Hub / LeiaSR), `C:\Program Files\Acer\SpatialLabs\Platform`
   and the other vendor folders, including their `bin` / `Platform\bin` subfolders;
4. the folders on the `PATH` (the SR installers add their `bin` folder);
5. the game's own folder.

Only users without Acer SpatialLabs or Samsung Odyssey 3D software installed need to copy the runtime next to
`SuperTreasure.exe`: `SimulatedRealityCore.dll`, `SimulatedRealityDirectX.dll`, `SimulatedRealityDisplays.dll` and
the DLLs they load (the SR platform's `bin` folder). The SR service still has to be running for the display's head
tracking.

The log says which folder was used (`stereo: LeiaSR runtime from ...`). If no runtime, service or display is
found, the log and the menu (under the 3D mode) say why and the picture falls back to full side-by-side. Run the game
on the 3D display, windowed or fullscreen; the weaver follows the window's position.

## How it works

- `games/supertreasure/game.cpp` runs `al::GameFrameworkNx::procFrame_` twice per frame. Pass 0 runs the game logic
  and draws the left eye; pass 1 is a draw-only pass (the same machinery as the high-frame-rate mode) for the right
  eye. Before each pass draws, every scene view's `sead::LookAtCamera` is moved by half the eye separation along its
  right axis and its `sead::PerspectiveProjection` gets an off-axis offset, so the convergence plane has zero
  parallax. Both are restored before the logic runs again, so gameplay, collision and the pointer never see an eye
  camera.
- The framework presents a frame's picture at the start of the next frame, so each present is tagged with the eye
  the previous pass drew. The NVN layer (`runtime/src/nvn/nvn_stereo.cpp`) keeps the left picture and composes both
  on the right eye's present.
- Because each eye is a real camera, shadow maps, deferred lighting and screen-space effects are computed per eye.
  The game's 2D layouts (HUD, menus, text) use their own orthographic cameras and stay at screen depth in both eyes.
  The ImGui overlay is drawn once per eye (or flat while the F1 menu is open).
- LeiaSR (`runtime/src/stereo/leiasr_win.cpp`): Vulkan draws the side-by-side views into a Direct3D 11 shared
  texture, the SR weaver weaves them into a second shared texture, and Vulkan presents that. The SR runtime is MSVC
  C++, so its classes are called through their exported member functions, each call inside a small SEH frame of the
  game's own: an error the runtime throws (no service, no display) turns into a message instead of a crash.
  The weaver is told the game's window (`setWindow`) when it is made and when the window moves or is resized, not
  before every weave: that call takes about 4.6 ms, and made every frame it held LeiaSR to about 90 frames a second
  in a course (Wingo's Watchtower, 3840 x 2160, RTX 5090, frame cap 240: 92.8 fps, 1% low 58.9). Now 168.6 fps, 1%
  low 131.1.
- The right eye's pass waits until the left eye's commands are replayed (about 3.3 ms a frame in that course). Letting
  the replay be one submit behind gave 205.7 fps there, but made the stonework shimmer: one eye's pass rewrote
  light data (the light pre-pass's view data) that the other's replay still needed.
  Check a change here with frames some way apart (every 37th): dumping every third frame stalls the game and hides it.
- What the game does keep twice (its projected shadows, the models' view data) is swapped by `preDrawGraphics`, and each
  eye must use the other half than the eye before it: the left eye starts while the last frame's right eye may still be
  replayed. On a frame with logic the game has already swapped them once, so the left eye's pass swaps them once more
  (`draw_buffer_half` in game.cpp). Without it the right eye showed pieces of the left one's shadows under moving
  platforms (Secret of the Inverted Pyramid). Waiting for the right eye's replay instead cures it too, but costs about
  16% of the frame rate there.
- The light pre-pass has two halves as well, with an index of its own, swapped by the logic only: both eyes drew with the
  same one, and the next left eye rewrote it while the right one was still replayed. The light of Toad's headlamp then
  flickered in the right eye (Plucky Pass Beginnings, on the wall ahead of Toad). Now the left eye always takes half 0 and
  the right eye half 1 (`run_pre_draw_graphics`).
