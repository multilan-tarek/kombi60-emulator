"""Generation selection, transactional file loading and controller routing."""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from PySide6.QtWidgets import QApplication, QDialog

from ui.files import read_images
from ui.firmware import FIRMWARES, GEN1_SHA256, GEN2_SHA256, chip_for_image
from ui.native import Engine
from ui.window import MainWindow


class FirmwareTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.application = QApplication.instance() or QApplication([])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.gen1 = self.root / "gen1.bin"
        self.gen2 = self.root / "gen2.bin"
        self.eeprom = self.root / "eeprom.bin"
        for path, size, offset in ((self.gen1, 393216, 0x5A000), (self.gen2, 524288, 0x3A000)):
            data = bytearray(b"\xff" * size)
            data[offset : offset + 2] = bytes.fromhex("60 fe")
            path.write_bytes(data)
        self.eeprom.write_bytes(b"\xff" * 1024)
        self.engine = Engine()
        self.window = MainWindow(self.engine)
        self.addCleanup(self.window.close)

    def test_unknown_512k_image_requires_explicit_chip(self):
        with self.assertRaisesRegex(ValueError, "Select the chip"):
            read_images(self.gen2, self.eeprom)
        self.assertEqual(chip_for_image(self.gen2.read_bytes(), "M90F395H"), "M90F395H")
        read_images(self.gen2, self.eeprom, "M90F395H")
        with self.assertRaisesRegex(ValueError, "Unsupported chip"):
            chip_for_image(self.gen2.read_bytes(), "M90F395HA")
        with self.assertRaisesRegex(ValueError, "393216 bytes"):
            read_images(self.gen2, self.eeprom, "M90F394H")

    def test_oem_firmwares_have_no_custom_coding_capability(self):
        for digest in (GEN1_SHA256, GEN2_SHA256):
            with self.subTest(digest=digest):
                self.assertFalse(FIRMWARES[digest].custom_coding)

    def test_generation_switch_changes_the_native_machine_and_frame_size(self):
        self.assertTrue(self.window.load_files(self.gen2, self.eeprom, "M90F395H"))
        self.assertEqual(self.engine.chip, "M90F395H")
        self.assertEqual(self.window.cpu_status.text(), self.engine.chip)
        self.assertEqual(self.engine.state()["pc"], 0xFBA000)
        self.assertTrue(self.engine.run(50, True))
        pixels, state = self.engine.lcd_frame()
        self.assertEqual((state["width"], state["height"], len(pixels)), (130, 155, 20150))
        self.assertEqual(self.engine.source_size(1), 0x7800)
        self.assertIsNone(self.engine.firmware)
        self.assertEqual(self.window.coding_index_status.text(), "")
        self.window.presets.reset(GEN2_SHA256)
        self.window.speed_input.setValue(100)
        self.window.rpm_input.setValue(2000)
        self.assertTrue(self.engine.can_source_state(8, controller=0)["enabled"])
        self.assertFalse(self.engine.can_source_state(8, controller=1)["enabled"])
        self.assertTrue(self.engine.can_repeat_state(controller=1)["enabled"])
        self.assertFalse(self.engine.can_repeat_state(controller=0)["enabled"])
        self.assertTrue(self.window.load_files(self.gen1, self.eeprom))
        self.assertEqual(self.engine.chip, "M90F394H")
        self.assertEqual(self.engine.state()["pc"], 0xFFA000)
        self.assertEqual(self.window.cpu_status.text(), "M90F394H")
        self.assertEqual(self.engine.lcd_frame()[1]["width"], 128)
        self.assertTrue(self.engine.can_source_state(8, controller=1)["enabled"])
        self.assertFalse(self.engine.can_source_state(8, controller=0)["enabled"])

    def test_cancelled_or_failed_switch_preserves_the_loaded_session(self):
        self.assertTrue(self.window.load_files(self.gen1, self.eeprom))
        self.assertTrue(self.engine.run(40, True))
        before = self.engine.state()
        with patch("ui.window.FilesDialog.exec", return_value=QDialog.DialogCode.Rejected):
            self.assertFalse(self.window.open_files(chip="M90F395H"))
        self.assertEqual(self.engine.state(), before)
        self.assertEqual(self.window.cpu_status.text(), "M90F394H")
        with patch("ui.native.Engine.load_eeprom", side_effect=RuntimeError("File changed")):
            self.assertFalse(self.window.load_files(self.gen2, self.eeprom, "M90F395H"))
        self.assertEqual(self.engine.state(), before)
        self.assertEqual(self.engine.chip, "M90F394H")
        self.assertTrue(self.window.loaded and self.window.run_button.isEnabled())
        self.assertEqual(self.window.message.text(), "File changed")


if __name__ == "__main__":
    unittest.main()
