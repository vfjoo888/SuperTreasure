"""Regression tests for Wii U ObjectData containing AppleDouble metadata."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from wiiu_bfres.convert import convert_models
from wiiu_stages import STAGES, archive


class WiiUImport(unittest.TestCase):
    def test_skip_appledouble_but_validate_real_archive(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            objects = root / "ObjectData"
            objects.mkdir()
            (objects / "._CloudEnterCatMario.szs").write_bytes(b"\x00\x05\x16\x07")
            model = objects / "CloudEnterCatMario.szs"
            model.write_bytes(b"invalid archive")
            with patch("wiiu_bfres.convert.command", return_value=["unused"]):
                with self.assertRaises(ValueError) as error:
                    convert_models(root, root, root, STAGES, archive, None)
            self.assertEqual(str(error.exception), f"Not SARC: {model}")


if __name__ == "__main__":
    unittest.main()
