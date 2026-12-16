"""RecompLauncher can start Python with its own directory as cwd."""
import sys
import tempfile
import struct
import unittest
from pathlib import Path, PureWindowsPath
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import pack_release
from setup_game import Setup


class ReleaseSetup(unittest.TestCase):
    def test_update_required_even_when_exefs_is_current(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for name in ("SystemData/StageList.szs", "ShaderData/RenderMaterial.szs"):
                path = root / name
                path.parent.mkdir()
                path.touch()
            audio = root / "SoundData/SeResourceStdAppendDLC.sarc"
            audio.parent.mkdir()
            self.assertIn("1.4.2", Setup.inspect_romfs(root)["error"])
            header = struct.pack("<4sHHI8x", b"SARC", 20, 0xfeff, 20)
            for bad in (header[:-1], b"FAIL" + header[4:], bytes(20)):
                audio.write_bytes(bad)
                self.assertFalse(Setup.inspect_romfs(root)["valid"])
            audio.write_bytes(header)
            self.assertTrue(Setup.inspect_romfs(root)["valid"])

    def test_windows_setup_from_python_directory(self):
        with patch.object(pack_release, "WIN", True):
            config = pack_release.recomplauncher_json((Path(pack_release.REPO) / "VERSION").read_text().strip())
        root = PureWindowsPath(r"D:\Recomp Launcher\supertreasure")
        dump = PureWindowsPath(r"E:\Dump Files\Captain Toad")
        prepare = config["prepare"]
        cwd = (root / prepare["program"][0]).parent
        args = [arg.replace("{install}", str(root)).replace("{input:game}", str(dump))
                for arg in prepare["args"]]
        self.assertEqual(cwd / args[1], root / "game-build/setup_game.py")
        for flag, expected in [("--exefs", dump / "exefs"), ("--romfs", dump / "romfs"),
                               ("--data-root", root / "data")]:
            self.assertEqual(PureWindowsPath(args[args.index(flag) + 1]), expected)


if __name__ == "__main__":
    unittest.main()
