"""Verified unit packets, profile masks and compact selectors."""

import unittest

from PySide6.QtWidgets import QApplication

from ui.units import UNIT_CHOICES, Units, UnitsDialog


class UnitsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.application = QApplication.instance() or QApplication([])
        cls.application.setStyle("Fusion")

    def test_confirmed_packets_and_preserved_profile_bits(self):
        for units, packet in (
            (Units(), "ff d9 79"),
            (Units(1, 1, 1, 1, 1), "ff e6 ba"),
            (Units(1, 1, 2, 1, 1), "ff e6 bb"),
            (Units(consumption=3), "ff d9 7c"),
        ):
            self.assertEqual(units.payload(), bytes.fromhex(packet))
            original = bytes((0xA6, 0xE0))
            stored = units.stored_pair(original)
            self.assertEqual(stored[0] & 0xFE, original[0])
            self.assertEqual(stored[1] & 0xE0, original[1])
            image = bytearray(1024)
            image[0x263:0x265] = stored
            self.assertEqual(Units.from_eeprom(image, 2), units)
            self.assertEqual(Units.from_eeprom(image, 0), Units())

    def test_invalid_units_and_images(self):
        for field, (_, choices) in UNIT_CHOICES.items():
            for value in (-1, len(choices), "0", None):
                with self.assertRaises(ValueError):
                    Units(**{field: value})
        for image, profile in ((bytes(1023), 0), (bytes(1024), -1), (bytes(1024), 4)):
            with self.assertRaises(ValueError):
                Units.from_eeprom(image, profile)

    def test_dialog_has_five_selectors_and_roundtrips_current_values(self):
        dialog = UnitsDialog(lambda: None)
        self.addCleanup(dialog.close)
        selected = Units(1, 1, 2, 1, 1)
        dialog.set_units(selected)
        self.assertEqual(dialog.units(), selected)
        self.assertEqual(set(dialog.fields), set(UNIT_CHOICES))
        for field, combo in dialog.fields.items():
            self.assertEqual(combo.count(), len(UNIT_CHOICES[field][1]))
            self.assertGreaterEqual(combo.minimumHeight(), 30)


if __name__ == "__main__":
    unittest.main()
