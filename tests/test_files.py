"""Required file-pair selection and validation."""

import tempfile
import unittest
from pathlib import Path

from PySide6.QtWidgets import QApplication, QDialog, QDialogButtonBox

from ui.files import FilesDialog, read_images


class FilesTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.application = QApplication.instance() or QApplication([])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.firmware = Path(self.directory.name) / "firmware.bin"
        self.eeprom = Path(self.directory.name) / "eeprom.bin"
        self.firmware.write_bytes(b"\xff" * 393216)
        self.eeprom.write_bytes(b"\xaa" * 1024)

    def test_both_files_are_required_and_validated_before_loading(self):
        for firmware, eeprom in ((None, self.eeprom), (self.firmware, None)):
            with self.assertRaisesRegex(ValueError, "Select firmware and EEPROM"):
                read_images(firmware, eeprom)
        firmware, eeprom, data = read_images(self.firmware, self.eeprom)
        self.assertEqual((firmware, eeprom), (self.firmware.resolve(), self.eeprom.resolve()))
        self.assertEqual(data, b"\xaa" * 1024)
        self.eeprom.write_bytes(b"bad")
        with self.assertRaisesRegex(ValueError, "1024 bytes"):
            read_images(self.firmware, self.eeprom)

    def test_dialog_requires_a_complete_file_pair(self):
        dialog = FilesDialog(self.firmware)
        self.addCleanup(dialog.close)
        button = dialog.buttons.button(QDialogButtonBox.StandardButton.Open)
        self.assertFalse(button.isEnabled())
        dialog.eeprom_input.setText(str(self.eeprom))
        self.assertTrue(button.isEnabled())
        dialog.accept()
        self.assertEqual(dialog.result(), QDialog.DialogCode.Accepted)
        self.assertEqual(dialog.paths(), (str(self.firmware), str(self.eeprom)))

    def test_invalid_selection_stays_open_with_a_short_error(self):
        self.eeprom.write_bytes(b"bad")
        dialog = FilesDialog(self.firmware, self.eeprom)
        self.addCleanup(dialog.close)
        dialog.accept()
        self.assertNotEqual(dialog.result(), QDialog.DialogCode.Accepted)
        self.assertEqual(dialog.error.text(), "EEPROM must contain 1024 bytes")


if __name__ == "__main__":
    unittest.main()
