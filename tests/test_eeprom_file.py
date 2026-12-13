"""EEPROM persistence, recoverable versions and failed-save behaviour."""

import stat
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from ui.eeprom_file import save_eeprom


class EepromFileTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "eeprom space.bin"
        self.original = b"\xaa" * 1024
        self.path.write_bytes(self.original)

    def test_successful_saves_keep_original_and_previous_versions(self):
        self.path.chmod(0o640)
        first = b"\xbb" * 1024
        second = b"\xcc" * 1024
        self.assertTrue(save_eeprom(self.path, first, self.original))
        self.assertEqual(self.path.read_bytes(), first)
        self.assertEqual(self.path.with_name(self.path.name + ".bak").read_bytes(), self.original)
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode), 0o640)
        self.assertTrue(save_eeprom(self.path, second, first))
        self.assertEqual(self.path.read_bytes(), second)
        self.assertEqual(self.path.with_name(self.path.name + ".bak").read_bytes(), self.original)
        self.assertEqual(self.path.with_name(self.path.name + ".bak.1").read_bytes(), first)
        before = self.path.stat().st_mtime_ns
        self.assertFalse(save_eeprom(self.path, second, second))
        self.assertEqual(self.path.stat().st_mtime_ns, before)
        self.assertFalse(self.path.with_name(self.path.name + ".bak.2").exists())

    def test_concurrent_file_change_is_not_overwritten(self):
        external = b"\x11" * 1024
        self.path.write_bytes(external)
        with self.assertRaisesRegex(ValueError, "changed on disk"):
            save_eeprom(self.path, b"\xbb" * 1024, self.original)
        self.assertEqual(self.path.read_bytes(), external)
        self.assertEqual(len(list(self.path.parent.iterdir())), 1)

    def test_failed_replace_preserves_file_and_cleans_temporary_output(self):
        with patch("ui.eeprom_file.os.replace", side_effect=OSError("Cannot replace file")):
            with self.assertRaisesRegex(OSError, "Cannot replace"):
                save_eeprom(self.path, b"\xbb" * 1024, self.original)
        self.assertEqual(self.path.read_bytes(), self.original)
        self.assertEqual(self.path.with_name(self.path.name + ".bak").read_bytes(), self.original)
        self.assertFalse(list(self.path.parent.glob("*.tmp")))

    def test_invalid_images_and_read_only_file_are_rejected(self):
        for data, expected in ((b"\x00", self.original), (self.original, b"\x00")):
            with self.assertRaises(ValueError):
                save_eeprom(self.path, data, expected)
        self.path.chmod(0o444)
        with self.assertRaises(PermissionError):
            save_eeprom(self.path, b"\xbb" * 1024, self.original)
        self.assertEqual(self.path.read_bytes(), self.original)


if __name__ == "__main__":
    unittest.main()
