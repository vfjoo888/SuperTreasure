// LeiaSR (Acer SpatialLabs, Samsung Odyssey 3D) weaving for the stereoscopic 3D mode (docs/STEREO3D.md).
//
// The SR runtime is loaded straight from where the display's software installed it (the SR platform's registry key,
// C:\Program Files\LeiaSR, Acer SpatialLabs, Samsung Odyssey 3D, the PATH), and only when none is installed from the
// folder of the game's executable. Its Direct3D 11 weaver is driven through a Direct3D 11 device on the game's
// adapter; the two textures it shares with Vulkan are NT handles.
#pragma once
#include <cstdint>

namespace nx::stereo::leiasr {

// Loads the runtime, makes the Direct3D 11 device (on the adapter with this LUID, or the default one), the SR
// context and the weaver for the window, and switches the display's lens to 3D. Returns false with the reason.
bool init(const void* luid, void* hwnd, char* err, int err_len);
// (Re)creates the shared textures: the views side by side (2w x h, input) and the woven picture (w x h, output),
// both R8G8B8A8_UNORM. The NT handles are the caller's to close.
bool resize(uint32_t w, uint32_t h, void** input_handle, void** output_handle, char* err, int err_len);
// Weaves the views into the woven picture and waits for Direct3D to finish.
bool weave(char* err, int err_len);
void shutdown();
// The folder the runtime was loaded from (empty before init).
const char* runtime_dir();

}  // namespace nx::stereo::leiasr
