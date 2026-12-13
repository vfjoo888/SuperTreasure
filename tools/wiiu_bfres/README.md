# Wii U Bonus courses

Set up the Switch version first (tested with 1.4.2). In Game Files, select
the Wii U game directory containing content, or content itself. Choose
Import 4 courses. The launcher installs the finished overlay in mods/WiiU
and backs up the user directory once in backups/pre-wiiu. Never remove the
overlay while using the resulting saves. The normal Bonus unlock still applies.
The release includes Python and a self-contained converter. Import runs
locally without downloading software or installing .NET. Only the player’s
extracted game files supply the courses.

## Preparing the converter for a release or development build

Install Git and the .NET 10 SDK on the build machine. From the repository
root, run the command for each required platform with a fresh output folder.
The first publish may need NuGet access for the target runtime packs.

```sh
git clone https://github.com/KillzXGaming/BfresLibrary.git build/bfres6
python3 tools/wiiu_bfres/convert.py build/bfres6 build/wiiu-converter/linux-x64 --rid linux-x64
python3 tools/wiiu_bfres/convert.py build/bfres6 build/wiiu-converter/win-x64 --rid win-x64
```

Prepare the Linux output before starting the AppImage container. The release
packer reads build/wiiu-converter/<rid> or SUPERTREASURE_WIIU_CONVERTER
and checks the target and dependencies. Keep the output directory outside
source control. The development launcher uses the matching output directly.

## Standalone conversion experiments

Use Python 3, Git, the .NET 10 SDK and a trusted local clone of
[KillzXGaming/BfresLibrary](https://github.com/KillzXGaming/BfresLibrary).
The helper builds revision e2c5debca60e9b95e0fd220d32886102d65166bf
and uses the binaries shipped in that revision in a temporary directory.
Local library modifications are ignored. Run from the SuperTreasure root.

```sh
python3 tools/wiiu_stages.py "/path/to/extracted/Wii U/game" build/stage-test --bfres-library /path/to/BfresLibrary
```

Choose a fresh output directory. Without the library argument the script
only prepares BYML and collision data. The optional --verify-3d-world
argument accepts a local Switch 3D World RomFS for comparison.

Keep the output outside any installed mod directory. ObjectData contains
test archives for four bonus stages. The script checks vertex positions,
mesh indices, material assignments, texture faces and mip levels after
reloading, then reads each archive back. These checks do not test rendering.
The grass alpha blend is approximate. Three external WallBlock00 GTX textures
in SideWaveDesertStepA are omitted. Stage graphics settings, actor support,
stage registration and in-game loading are still unverified.

## Stage previews

With `--bfres-library`, adding `--preview-hill /path/to/CaptainToadSwitch/romfs` creates
`Hill/romfs` under the fresh output directory. Use Hill as a mod in a
disposable NX_DATA_ROOT with a fresh save. It replaces the opening stage
in that profile. The preview keeps the Switch opening lighting and native
sky and borrows Switch executor and collision settings. It clears the opening
shadow clip area so shadows stay visible as the camera turns. The default
AddViewDepth bias is raised from 15 to 40 to reduce moving shadow bands. It loads the Wii U
stage geometry, camera and clipping radius. Stage BYML strings are
re-encoded from Shift-JIS to UTF-8 so the Switch game recognises the camera
classes. Use `--preview-stage` to choose another course. The default is
`EnterCatMario` (Super Bell Hill). The other choices are `ShadowTunnel`,
`SideWaveDesert` and `RouteDokanTour`. Their overlays are generated under
`<course>Preview/romfs`. Enable only one overlay per test profile since all
four replace the same opening slot. Super Bell Hill and Conkdor Canyon use fixed shadow cameras
at native resolution. ShadowTunnel imports the Wii U graphics areas,
depth shadow settings and directional light to project silhouettes on walls.
The default light color is adjusted for contrast with Switch ambient lighting. RouteDokanTour keeps a moving projection because its
goal and bonus rooms are far from the start. Loading a preview does not
verify all interactions, bonus rooms or stage completion. Do not distribute the generated data.

## Bonus book test (Switch 1.4.2)

Build the current SuperTreasure executable and run the importer from the repo root.

```sh
python3 tools/wiiu_stages.py "/path/to/Wii U/game" build/book-output \
    --bfres-library /path/to/BfresLibrary --bonus-book /path/to/Switch/romfs
```

Install only the resulting `WiiU` folder under `mods` in a separate test data
root. Use a copy of a save that already has the Bonus book open. The importer
keeps the original course IDs and appends IDs 149–152. The four entries use
Bonus pages 22–25, before the three coin courses. This changes the size of
the course list saved by the game. Keep your original save separate and
do not load the extended save in a build without this overlay.

Each preview image is converted from the user's Wii U ScreenShot archive.
Existing Switch challenge labels are preserved. Missing course names use
the matching Wii U language, falling back to English when available.

The bonus importer also converts the four Wii U stereo DSP streams and
adds their names, paths and stage assignments to the Switch BGM archives.
It expects the unmodified Switch 1.4.2 sound database and the original Wii U
SoundData directory. Another mod replacing BgmData.bfsar or BgmDataBase.szs
can conflict with the music overlay. Keep the converted audio local.
