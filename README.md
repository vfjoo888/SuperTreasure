# SuperTreasure

Static recompilation of *Captain Toad: Treasure Tracker* (Nintendo Switch, **v1.4.2**, 64-bit AArch64) to native PC (Windows / Linux) using a custom Vulkan/NVN runtime.

Based on [SuperWonders](https://github.com/vfjoo888/SuperWonders) and [totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp).

> [!NOTE]
> **No game files, ROMs, keys, or copyrighted assets are included in this repository.**
> You must provide your own legally dumped *Captain Toad: Treasure Tracker* **v1.4.2** ExeFS and RomFS files.
> *(Note: v1.0.0 is 32-bit AArch32 and is not supported; v1.4.2 is 64-bit AArch64.)*

## Building (Windows, MSYS2 UCRT64 + Clang + Ninja)

```powershell
cmake -S . -B build-msys -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_C_COMPILER=C:/msys64/ucrt64/bin/clang.exe `
  -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/clang++.exe `
  -DCMAKE_MAKE_PROGRAM=C:/msys64/ucrt64/bin/ninja.exe `
  -DNX_GAME=supertreasure `
  -DNX_GAME_LIBRARY=ON `
  -DNX_VULKAN_SDK=C:/VulkanSDK/1.4.363.1
cmake --build build-msys
```

## Setting up your game files

```powershell
python tools/setup_game.py setup `
  --exefs <path-to-1.4.2-exefs> `
  --romfs <path-to-1.4.2-romfs> `
  --data-root build-msys/data `
  --romfs-mode link
```
