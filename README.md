<p align="center">
  <img src="assets/supertreasure_app.png" width="140" alt="SuperTreasure" />
</p>

<h1 align="center">SuperTreasure</h1>

<p align="center">
  Static recompilation of <em>Captain Toad: Treasure Tracker</em> (Nintendo Switch, <strong>v1.4.2</strong>, 64-bit AArch64) to native PC (Windows / Linux) powered by a custom Vulkan / NVN runtime.
</p>

<p align="center">
  SuperTreasure was created by <a href="https://github.com/vfjoo888">vfjoo888</a>, who also implemented the <a href="games/supertreasure/game.cpp">high-FPS interpolation for Captain Toad</a>.<br>
  Based on <a href="https://github.com/vfjoo888/SuperWonders">SuperWonders</a>, <a href="https://github.com/vfjoo888/Super3D">Super3D</a>, and <a href="https://github.com/valentderah/totk-pc-recomp">totk-pc-recomp</a>.
</p>

---

> [!WARNING]
> **Beware of fake fixes in GitHub comments.** Never paste an unverified command into PowerShell or a terminal, especially if it downloads and immediately runs a script. A comment claiming to fix setup or clear a cache could install malware.
>
> Follow the instructions in this README and download builds from [official SuperTreasure releases](https://github.com/vfjoo888/SuperTreasure/releases). If you see a suspicious comment, report it to GitHub and alert the maintainers without reposting the command.

> [!NOTE]
> **No game files, ROMs, keys, or copyrighted assets are included in this repository.**
> You must provide your own legally dumped *Captain Toad: Treasure Tracker* **v1.4.2** ExeFS and RomFS files.
> *(v1.0.0 is 32-bit AArch32 and is not supported; v1.4.2 is 64-bit AArch64.)*

## Features

- **Native Vulkan 1.3 Renderer**: Dynamic rendering, Graphics Pipeline Library (GPL) with disk caching, async shader precompilation, GPU ASTC-to-BC3 decoding, and hardware alpha-test support.
- **High Resolution, Frame Rate & HDR**:
  - Internal resolution presets up to 4K and Native screen resolution, with FSR 1 / Mitchell-Netravali scaling, anisotropy, and shadow scale controls.
  - Frame rate caps: **30, 60, 72, 80, 90, 120, 144, and 240 FPS**, plus **On / Fast / Adaptive / Off** VSync modes.
  - **Early GPU submission** defaults to Auto. It compares frame times in stable scenes and can be forced on or off in the launcher or F1 menu.
  - **Low latency** is off by default. Enable it for NVIDIA Reflex or AMD Anti-Lag 2 on supported Vulkan drivers.
  - scRGB HDR output with live peak/paper-white and scene grading controls.
- **Ultrawide Support**: Native **16:9, 16:10, 21:9, and 32:9** aspect ratios with automatic layout mods (`tools/supertreasure_uw_layouts.py`) and Hor+ camera projection scaling.
- **2-Player Co-op**:
  - Full 2P Npad support for controllers and Keyboard + Mouse.
  - When Keyboard + Mouse is assigned to Player 2, the mouse drives the 2P gyro pointer (`LMB` to shoot turnips / `ZR`, `RMB` to recenter / `R3`).
  - Automatic Windows virtual XInput fallback (Sunshine / Moonlight / ViGEmBus) alongside SDL3 gamepads, DualSense haptics, and Joy-Con pairing.
- **Mouse controls**: In F1 > Controls, select a keyboard action and click the left, right, middle or either side button. Binding left click replaces its touchscreen action. Choose a separate camera drag button to avoid triggering two actions.
  - Enable Mouse control to rotate stages. Direct rotation uses mouse displacement without a stick deadzone. Turn it off to restore stick emulation.
- **DLC Support (Special Episode & Shifty Shrine)**:
  - Dedicated **DLCs folder** selector in the launcher with automatic subfolder detection (`StageData`/`ObjectData` for *Special Episode*, `data.szs` for *Shifty Shrine*).
  - One-click **Install DLCs** without recompiling the game.
- **Profiles & Emulator Save Import**:
  - Multi-profile management with automatic save detection and import for *Captain Toad: Treasure Tracker* (`01009BF0072D4000` / `GameData.bin`) from **Eden** and **Ryujinx / Ryubing**.
- **Localized UI**:
  - Launcher and in-game overlay (`F1`) translated into **13 languages**.
  - Supports all **10 game text languages** included in *Captain Toad: Treasure Tracker* (`en-US`, `en-GB`, `it`, `de`, `fr`, `fr-CA`, `es`, `es-419`, `nl`, `ja`).

---

## Performance & Testing

Tested on **Windows 11** with two different GPU tiers:

| Component / Setting | Dedicated GPU (4K Max) | Integrated GPU (1080p) |
| --- | --- | --- |
| **OS** | Windows 11 | Windows 11 |
| **GPU** | NVIDIA GeForce RTX 5060 Ti 16 GB | AMD Ryzen 5 9600X iGPU (AMD Radeon Graphics) |
| **CPU** | AMD Ryzen 5 9600X | AMD Ryzen 5 9600X |
| **Resolution** | 4K | 1080p |
| **Anisotropic Filtering** | 16x | 8x |
| **Shadow Scale** | 4x | 2x |
| **Anti-Aliasing** | SMAA | FXAA |
| **Upscaling / Render Scale** | FSR 200% | FSR 175% |
| **Average FPS** | **240 FPS** | **72 FPS** |
| **1% Lows** | **210 FPS** | **66 FPS** |
| **Stutter** | **0 stutter** | **0 stutter** |

---

## Quick Start (Launcher)

Windows and Linux builds select x86-64-v3 (AVX2) or x86-64-v2 (including SSE4.2 and POPCNT) at startup. Keep both runtime modules beside the executable. If you move an installation between CPU tiers, run game setup again on the destination PC.

1. Launch `SuperTreasure-launcher.exe` to open the built-in launcher.
2. Open **Game files** and select:
   - **ExeFS folder** (must contain `main` and `sdk` from v1.4.2; subfolders are searched automatically).
   - **RomFS folder** (must contain `ShaderData` / `StageData` from v1.4.2; subfolders are searched automatically).
   - **DLCs folder** *(optional)*: select the folder containing your extracted DLCs. The launcher scans subfolders, tells you which DLCs were found (*Special Episode* and/or *Shifty Shrine*), and installs them into `data/extract/aoc/` with no recompilation required. You can also select the two extracted packs one at a time. The launcher includes previously installed packs in the total.
3. Click **Set up game files** to recompile game code and pre-translate shaders into the output folder.
4. *(Optional)* Open **Profiles** to create profiles or import an existing `GameData.bin` save from Eden or Ryujinx/Ryubing.
5. Click **Play**.

---

## Default Controls & Hotkeys

| Action | Default Key | Notes |
| --- | --- | --- |
| **In-game Settings Menu** | `F1` | Video, Audio, Controls, Overlay, System |
| **Screenshot** | `F2` | Saved to `<data root>/screenshots` |
| **Fullscreen** | `F11` | Also `Alt+Enter` |
| **Fast-forward** | `Tab` | Hold to speed up |
| **Move (Left Stick)** | `W` `A` `S` `D` | Rebindable in `F1 > Controls` |
| **A / B / X / Y** | `Space` / `Shift` / `J` / `K` | Rebindable in `F1 > Controls` |
| **L / R / ZL / ZR** | `Q` / `E` / `Z` / `C` | Rebindable in `F1 > Controls` |
| **Plus / Minus** | `Enter` / `Esc` | Rebindable in `F1 > Controls` |
| **Touchscreen** | Tap or drag on Linux | Use the screen directly without toggling the stick pointer. Steam Deck defaults to handheld mode. |
| **Mouse touch** | `Left Click` | Simulates Switch touch at cursor position unless rebound. |
| **Show/hide game pointer (Player 1)** | `F6` or `L3 / LS click` | Toggle visibility independently of R3. While hidden, the right stick controls the camera. Rebind in `F1 > Controls` under the selected controller or Hotkeys. Choose `—` to free the controller button. |
| **Controller touch (Player 1)** | `R3 / RS click` | Toggle between camera and pointer on Windows and Linux. Move the in-game pointer with the right stick. Gyro input pauses while pointer mode is active. Press `ZR / R2 / RT` to tap or hold it to drag. Click R3 again before rotating mechanisms. |

---

**Steam Deck** — Tap or drag directly on the screen. If Steam sends mouse clicks instead, leave left click unbound and disable mouse camera capture. To force handheld mode in Steam launch options, use `NX_HANDHELD=1 %command%`. To use docked mode with an external controller, use `NX_HANDHELD=0 %command%`. Restart the game after changing modes.

## Building from Source (Windows)

Requires **MSYS2 UCRT64** (Clang, Ninja, CMake), **Vulkan SDK**, and **Python 3**.

```powershell
cmake -S . -B build-msys -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=C:/msys64/ucrt64/bin/clang.exe `
  -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/clang++.exe `
  -DCMAKE_MAKE_PROGRAM=C:/msys64/ucrt64/bin/ninja.exe `
  -DNX_GAME=supertreasure `
  -DNX_GAME_LIBRARY=ON `
  -DNX_VULKAN_SDK=C:/VulkanSDK/1.4.363.1
cmake --build build-msys -j 12
```

### Command-Line Setup (Alternative to Launcher)

```powershell
python tools/setup_game.py setup `
  --exefs <path-to-1.4.2-exefs> `
  --romfs <path-to-1.4.2-romfs> `
  --data-root build-msys/data `
  --romfs-mode link
```

To regenerate the ultrawide layout mods (`16:10`, `21:9`, `32:9`):

```powershell
python tools/supertreasure_uw_layouts.py `
  --romfs build-msys/data/extract/romfs `
  --mods build-msys/data/mods
```
