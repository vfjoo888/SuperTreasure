#include "launcher/game_version.h"
#include <cassert>
#include <chrono>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
int main() {
    using namespace nx::launcher;
    const auto tmp = fs::temp_directory_path() /
        ("supertreasure_romfs_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto write = [](const fs::path& path, const std::string& data) {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out.write(data.data(), data.size());
        assert(out.good());
    };
    const auto rom = tmp / "extract" / "romfs";
    const auto audio = rom / "SoundData" / "SeResourceStdAppendDLC.sarc";
    const char* lib = "supertreasure_game.dll";
    for (auto file : {"analysis/main.bin", "analysis/sdk.bin", "spirv/results.tsv", "shader_programs.bin",
                      "game/supertreasure_game.dll", "extract/romfs/ShaderData/RenderMaterial.szs",
                      "extract/romfs/SystemData/StageList.szs"})
        write(tmp / file, "stub");
    write(tmp / "game/build-id.txt", "version 1.4.2\n");
    assert(!inspect_romfs(rom).valid);
    auto missing = inspect_output_dir(tmp, lib);
    assert(!missing.ready && missing.missing_reason.find("1.4.2") != std::string::npos);
    std::string header("SARC\x14\0\xff\xfe\x14\0\0\0", 12);
    write(audio, header);
    assert(!inspect_romfs(rom).valid);
    header.resize(20);
    write(audio, header);
    assert(inspect_romfs(rom).valid && inspect_output_dir(tmp, lib).ready);
    write(audio, std::string(20, 'X'));
    assert(!inspect_output_dir(tmp, lib).ready);
    fs::remove_all(tmp);
}
