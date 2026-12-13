"""Exercise the LCD and CAN parameter window through the real native API."""

import struct
import tempfile
import time
import unittest
from datetime import datetime
from pathlib import Path
from unittest.mock import patch

from PySide6.QtCore import QDateTime, QLocale, Qt
from PySide6.QtGui import QImage
from PySide6.QtTest import QTest
from PySide6.QtWidgets import QApplication, QComboBox, QGroupBox, QLabel, QMenuBar, QPushButton, QTabWidget

from ui.can_presets import ignition_payload, clock_payload, speed_payload
from ui.coding import BLOCKS, FIRMWARE_SHA256, parse_nettodat
from ui.display import bitmap_image, panel_image, LCD_AMBIENT_COLOR, serial_backlights
from ui.native import Engine
from ui.window import MainWindow


class DesktopTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.application = QApplication.instance() or QApplication([])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "fixture ä space.bin"
        firmware = bytearray(b"\xff" * 393216)
        firmware[0x5A000:0x5A002] = b"\x60\xfe"
        firmware[0x10000:0x10004] = b"\x1b\xc0\xe4\x00"
        struct.pack_into("<HHHHI", firmware, 0x500, 5, 2, 2, 2, 0xFA0000)
        self.path.write_bytes(firmware)
        self.eeprom_path = Path(self.directory.name) / "eeprom.bin"
        self.eeprom_path.write_bytes(b"\xff" * 1024)
        self.engine = Engine()
        self.window = MainWindow(self.engine)
        self.addCleanup(self.window.close)

    def test_window_contains_lcd_buttons_and_parameters_without_tabs(self):
        self.assertEqual(self.window.windowTitle(), "Cluster Emulator")
        self.assertEqual(self.window.findChildren(QTabWidget), [])
        self.assertTrue(self.window.can_controls.isAncestorOf(self.window.button_group))
        self.assertFalse(self.window.lcd_panel.isAncestorOf(self.window.button_group))
        clock = next(group for group in self.window.can_controls.findChildren(QGroupBox) if group.title() == "Clock")
        for size in ((1120, 800), (860, 640)):
            self.window.resize(*size)
            self.window.show()
            self.application.processEvents()
            self.assertTrue(self.window.panel_view.isVisible())
            self.assertGreater(self.window.button_group.geometry().top(), clock.geometry().bottom())
            previous = None
            for button in self.window.panel_buttons:
                self.assertTrue(button.isVisible())
                self.assertTrue(self.window.button_group.rect().contains(button.geometry()))
                if previous is not None:
                    self.assertEqual(button.geometry().left(), previous.left())
                    self.assertEqual(button.geometry().width(), previous.width())
                    self.assertGreaterEqual(button.geometry().top() - previous.bottom(), 8)
                previous = button.geometry()
        visible_text = [widget.text() for widget in self.window.findChildren(QLabel) if widget.isVisible()]
        visible_text += [widget.text() for widget in self.window.findChildren(QPushButton) if widget.isVisible()]
        self.assertFalse(any("·" in text for text in visible_text))
        self.assertNotIn("Frame presets", [group.title() for group in self.window.findChildren(QGroupBox)])
        self.assertNotIn("Inspector", visible_text)
        self.assertTrue(self.window.check_dialog.isHidden() and self.window.vehicle_dialog.isHidden())

    def test_header_actions_replace_the_menu_and_adapter(self):
        self.window.show()
        for size in ((1120, 800), (860, 640)):
            self.window.resize(*size)
            self.application.processEvents()
            self.assertEqual(self.window.width(), size[0])
            self.assertIsNone(self.window.menuWidget())
            self.assertEqual(self.window.findChildren(QMenuBar), [])
            buttons = list(self.window.file_buttons.values()) + [self.window.run_button, self.window.reset_button]
            previous = None
            for button in buttons:
                self.assertTrue(button.isVisible())
                if previous is not None:
                    self.assertGreaterEqual(button.geometry().left() - previous.right(), 8)
                    self.assertEqual(button.geometry().center().y(), previous.center().y())
                self.assertTrue(self.window.centralWidget().rect().contains(button.geometry()))
                previous = button.geometry()
            self.assertFalse(any(combo.isVisible() for combo in self.window.findChildren(QComboBox)))
        self.assertNotIn("Adapter…", [button.text() for button in self.window.findChildren(QPushButton)])
        self.assertFalse(hasattr(self.window, "can_bridge"))
        with patch.object(self.window, "open_files", return_value=False) as open_files:
            self.window.file_buttons["open"].click()
            open_files.assert_called_once()
        self.assertEqual(self.window.file_buttons["open"].shortcut().toString(), "Ctrl+O")
        self.assertEqual(self.window.file_buttons["save_lcd"].shortcut().toString(), "Ctrl+S")

    def test_vehicle_window_uses_dot_decimals_and_sends_direction_without_changing_selector(self):
        original_locale = QLocale()
        try:
            QLocale.setDefault(QLocale(QLocale.Language.German, QLocale.Country.Germany))
            window = MainWindow(Engine())
        finally:
            QLocale.setDefault(original_locale)
        self.addCleanup(window.close)
        self.assertTrue(window.load_files(self.path, self.eeprom_path))
        window.show()
        self.assertTrue(window.vehicle_dialog.isHidden())
        window.vehicle_button.click()
        self.application.processEvents()
        self.assertEqual(window.vehicle_dialog.windowTitle(), "Vehicle")
        self.assertTrue(window.vehicle_dialog.isVisible())
        for field in (window.ignition_combo, window.speed_input, window.direction_input):
            self.assertTrue(window.vehicle_dialog.isAncestorOf(field))
            self.assertFalse(window.can_controls.isAncestorOf(field))
        before = window.engine.state()
        window.speed_input.setValue(60.5)
        self.assertEqual(window.speed_input.text(), "60.5 km/h")
        self.assertEqual(window.engine.can_source_state(8)["data"], speed_payload(60.5))
        transmission = window.engine.can_source_state(14)["data"]
        window.direction_input.setCurrentText("Reverse")
        self.assertEqual(window.engine.can_source_state(8)["data"], speed_payload(60.5, True))
        self.assertEqual(window.engine.can_source_state(14)["data"], transmission)
        self.assertEqual(window.selector_input.currentText(), "P")
        window.speed_input.setValue(0)
        self.assertEqual(window.engine.can_source_state(8)["data"], b"\x00\x00")
        self.assertEqual(window.engine.state(), before)

    def test_run_pause_reset_and_parameter_changes(self):
        self.assertTrue(self.window.load_files(self.path, self.eeprom_path))
        self.window.show()
        self.application.processEvents()
        self.window.toggle_run()
        QTest.qWait(150)
        self.assertGreater(self.engine.state()["instructions"], 50000)
        self.assertEqual(self.window.execution_status.text(), "Running")
        self.window.toggle_run()
        self.assertFalse(self.window.run_timer.isActive())
        before = self.engine.state()
        self.window.speed_input.setValue(60)
        self.window.rpm_input.setValue(2000)
        self.window.injection_input.setValue(250)
        self.window.ignition_combo.setCurrentText("Accessory")
        self.assertEqual(self.engine.state(), before)
        self.assertEqual(self.engine.can_repeat_state()["data"], ignition_payload("Accessory"))
        self.assertEqual(self.engine.can_source_state(8)["data"], b"\x58\x12")
        self.assertEqual(self.engine.can_source_state(9)["data"][4:6], b"\x40\x1f")
        self.window.reset()
        self.assertEqual(self.engine.state()["instructions"], 0)
        self.assertTrue(self.engine.can_repeat_state()["enabled"])
        self.assertEqual(self.engine.can_source_state(8)["data"], b"\x58\x12")
        self.assertEqual(self.window.speed_input.value(), 60)

    def test_transmission_selectors_are_compact_live_can_inputs(self):
        self.assertTrue(self.window.load_files(self.path, self.eeprom_path))
        self.window.show()
        self.assertTrue(self.window.transmission_dialog.isHidden())
        before = self.engine.state()
        self.window.transmission_button.click()
        self.application.processEvents()
        self.assertTrue(self.window.transmission_dialog.isVisible())
        self.assertEqual(self.window.transmission_dialog.windowTitle(), "Transmission")
        self.assertFalse(self.window.program_input.isEnabled())
        self.assertFalse(self.window.gear_input.isEnabled())
        self.window.selector_input.setCurrentText("D")
        self.assertTrue(self.window.program_input.isEnabled() and self.window.gear_input.isEnabled())
        self.assertEqual(self.window.gear_input.specialValueText(), "None")
        self.window.program_input.setCurrentText("Manual")
        self.assertEqual(self.window.gear_input.minimum(), 1)
        self.assertEqual(self.window.gear_input.specialValueText(), "")
        self.window.gear_input.setValue(6)
        self.assertEqual(self.engine.can_source_state(14)["data"], bytes.fromhex("78 af 00 00 f2 00"))
        self.window.program_input.setCurrentText("Sport")
        self.assertTrue(self.window.gear_input.isEnabled())
        self.assertEqual(self.engine.can_source_state(14)["data"], bytes.fromhex("78 af 00 00 f1 00"))
        self.window.gear_input.setValue(7)
        self.assertEqual(self.engine.can_source_state(14)["data"], bytes.fromhex("78 bf 00 00 f1 00"))
        self.window.gear_input.setValue(6)
        self.assertEqual(self.window.gear_input.maximum(), 0x7FFFFFFF)
        self.window.selector_input.setCurrentText("R")
        self.assertFalse(self.window.program_input.isEnabled())
        self.assertEqual(self.engine.can_source_state(14)["data"], bytes.fromhex("d2 0f 00 00 f0 00"))
        self.assertEqual(self.engine.state(), before)
        self.window.selector_input.setCurrentText("D")
        self.window.program_input.setCurrentText("Manual")
        self.window.reset()
        self.assertEqual(self.engine.can_source_state(14)["data"], bytes.fromhex("78 af 00 00 f2 00"))
        self.window.gear_input.setValue(12)
        self.assertEqual(self.window.gear_input.value(), 12)
        self.assertEqual(self.window.presets.gear, 6)
        self.assertIn("4-bit CAN field", self.window.message.text())
        self.window.reset()
        self.assertIn("4-bit CAN field", self.window.message.text())
        self.assertEqual(self.engine.can_source_state(14)["data"], bytes.fromhex("78 af 00 00 f2 00"))
        self.window.gear_input.setValue(6)
        self.assertEqual(self.window.message.text(), "")
        for field in (self.window.selector_input, self.window.program_input, self.window.gear_input):
            self.assertGreaterEqual(field.minimumHeight(), 30)

    def test_engine_values_are_in_a_separate_live_window(self):
        self.assertTrue(self.window.load_files(self.path, self.eeprom_path))
        self.window.show()
        before = self.engine.state()
        self.assertTrue(self.window.engine_dialog.isHidden())
        self.window.engine_button.click()
        self.application.processEvents()
        self.assertTrue(self.window.engine_dialog.isVisible())
        self.assertEqual(self.window.engine_dialog.windowTitle(), "Engine")
        for field in (
            self.window.rpm_input,
            self.window.injection_input,
            self.window.coolant_input,
            self.window.oil_input,
        ):
            self.assertTrue(self.window.engine_dialog.isAncestorOf(field))
            self.assertFalse(self.window.can_controls.isAncestorOf(field))
            self.assertGreaterEqual(field.minimumHeight(), 30)
        self.window.rpm_input.setValue(2350)
        self.window.injection_input.setValue(1234)
        self.window.coolant_input.setValue(88)
        self.window.oil_input.setValue(110)
        self.assertEqual(self.engine.can_source_state(9)["data"][4:6], (2350 * 4).to_bytes(2, "little"))
        self.assertEqual(self.engine.can_source_state(10)["data"][:2], bytes((136, 158)))
        self.assertEqual(self.window.presets.injection, 1234)
        self.assertEqual(self.engine.state(), before)

    def test_buttons_drive_physical_inputs_without_clocking_cpu(self):
        self.assertTrue(all(not button.isEnabled() for button in self.window.panel_buttons))
        self.window.load_files(self.path, self.eeprom_path)
        self.window.show()
        self.application.processEvents()
        before = self.engine.state()
        for index, field in enumerate(("ike", "bc", "check")):
            button = self.window.panel_buttons[index]
            QTest.mousePress(button, Qt.MouseButton.LeftButton)
            self.assertTrue(self.engine.button_state()[field])
            self.assertEqual(self.engine.state(), before)
            QTest.mouseRelease(button, Qt.MouseButton.LeftButton)
            self.assertFalse(self.engine.button_state()[field])
        self.assertEqual(self.engine.state(), before)

    def test_check_slots_aggregate_duplicates_and_queue_clear(self):
        self.window.load_files(self.path, self.eeprom_path)
        self.assertEqual(self.window.check_table.rowCount(), 8)
        for row in (0, 1):
            combo = self.window.check_choices[row]
            combo.setCurrentIndex(combo.findData(42))
        self.assertEqual(len(self.window.presets.assignments), 1)
        source = self.window.presets.assignments[42]
        self.assertEqual(self.engine.can_source_state(source)["data"][3], 0x29)
        before = self.engine.state()
        self.window.check_active[0].setChecked(False)
        self.assertEqual(self.engine.can_source_state(source)["data"][3], 0x29)
        self.window.check_active[1].setChecked(False)
        self.assertEqual(self.engine.can_source_state(source)["data"][3], 0x28)
        self.assertEqual(self.engine.state(), before)
        self.assertTrue(self.engine.can_source_state(source)["flags"] & 4)

    def test_clock_is_a_single_can_command(self):
        self.window.load_files(self.path, self.eeprom_path)
        value = datetime(2024, 2, 29, 23, 59, 58)
        before = self.engine.state()
        self.window.clock_input.setDateTime(QDateTime(value))
        self.window.set_clock()
        self.assertEqual(self.engine.state(), before)
        snapshot = self.engine.can_source_state(11)
        self.assertEqual(snapshot["data"], clock_payload(value))
        self.assertEqual(snapshot["identifier"], 0x39E)
        self.assertTrue(snapshot["flags"] & 4)
        self.assertIn("Time queued", self.window.message.text())

    def test_bad_image_does_not_replace_loaded_firmware(self):
        self.window.load_files(self.path, self.eeprom_path)
        bad = Path(self.directory.name) / "bad.bin"
        bad.write_bytes(b"abc")
        self.assertFalse(self.window.load_files(bad, self.eeprom_path))
        self.assertEqual(self.window.firmware_path, self.path.resolve())
        self.assertEqual(self.engine.source_size(), 393216)
        self.assertTrue(self.window.message.text())

    def test_firmware_and_eeprom_are_required_together(self):
        before = self.engine.state()
        self.assertFalse(self.window.load_files(self.path, None))
        self.assertFalse(self.window.load_files(None, self.eeprom_path))
        self.assertFalse(self.window.loaded)
        self.assertFalse(self.window.run_button.isEnabled())
        self.assertEqual(self.engine.state(), before)
        self.assertTrue(self.window.load_files(self.path, self.eeprom_path))
        self.assertTrue(self.engine.eeprom_state()["loaded"])
        original = self.eeprom_path.read_bytes()
        self.window.reset()
        self.assertEqual(self.eeprom_path.read_bytes(), original)
        self.assertTrue(self.engine.can_repeat_state()["enabled"])
        titles = [button.text() for button in self.window.file_buttons.values()]
        self.assertIn("Open…", titles)
        self.assertNotIn("Disconnect EEPROM", titles)
        self.assertNotIn("Open EEPROM…", titles)
        self.window.set_units()
        self.assertIsNone(self.window.coding_operation)
        self.assertIn("Units require", self.window.message.text())

    def test_nettodat_file_action_finishes_without_reentrant_execution(self):
        self.window.load_files(self.path, self.eeprom_path)
        self.window.firmware_sha256 = FIRMWARE_SHA256
        self.window.toggle_run()
        destination = Path(self.directory.name) / "NETTODAT.TRC"

        def operation():
            self.window.coding_value(1, 2)
            yield
            self.window.coding_value(2, 2)
            yield
            return {block.did: bytes(block.length) for block in BLOCKS}

        titles = [button.text() for button in self.window.file_buttons.values()]
        self.assertIn("Read NETTODAT…", titles)
        self.assertIn("Write NETTODAT…", titles)
        with (
            patch("ui.window.QFileDialog.getSaveFileName", return_value=(str(destination), "")),
            patch("ui.window.read_coding", return_value=operation()),
            patch.object(self.engine, "run", return_value=True),
        ):
            self.window.file_buttons["read"].click()
            self.assertFalse(self.window.run_timer.isActive())
            self.assertFalse(self.window.centralWidget().isEnabled())
            before = self.engine.state()
            self.window.reset()
            self.window.toggle_run()
            self.assertEqual(self.engine.state(), before)
            deadline = time.monotonic() + 2
            while self.window.coding_operation is not None and time.monotonic() < deadline:
                self.application.processEvents()
                QTest.qWait(1)
        self.assertIsNone(self.window.coding_operation)
        self.assertIsNone(self.window.coding_progress)
        self.assertTrue(self.window.centralWidget().isEnabled())
        self.assertTrue(self.window.run_timer.isActive())
        self.assertTrue(self.window.message.text().startswith("NETTODAT.TRC saved"))
        self.assertEqual(len(parse_nettodat(destination.read_text())), 264)

    def test_nettodat_rejects_bad_input_without_running_or_changing_files(self):
        self.window.load_files(self.path, self.eeprom_path)
        self.window.firmware_sha256 = FIRMWARE_SHA256
        source = Path(self.directory.name) / "NETTODAT.MAN"
        contents = "B 00310700,0001,00\n"
        source.write_text(contents)
        before = self.engine.state()
        with patch("ui.window.QFileDialog.getOpenFileName", return_value=(str(source), "")):
            self.window.write_nettodat()
        self.assertIsNone(self.window.coding_operation)
        self.assertEqual(self.engine.state(), before)
        self.assertEqual(source.read_text(), contents)
        self.assertIn("outside C06", self.window.message.text())

    def test_nettodat_export_preserves_original_flash(self):
        self.window.load_files(self.path, self.eeprom_path)
        self.window.firmware_sha256 = FIRMWARE_SHA256
        original = self.path.read_bytes()
        with patch("ui.window.QFileDialog.getSaveFileName", return_value=(str(self.path), "")):
            self.window.read_nettodat()
        self.assertIsNone(self.window.coding_operation)
        self.assertEqual(self.path.read_bytes(), original)
        self.assertEqual(self.window.message.text(), "Choose a separate output file")

    def load_lcd_fixture(self, scroll=None):
        firmware = bytearray(self.path.read_bytes())
        program = bytearray()

        def write_port(address, value):
            program.extend((0x42, value, 0x51, address))

        def write_register(index, value):
            for address, byte in ((4, index), (9, 0x25), (9, 0x3F), (4, value), (9, 0x2D), (9, 0x3D), (9, 0x3F)):
                write_port(address, byte)

        write_port(0x14, 0xFF)
        write_port(9, 0x3F)
        for index, value in ((0, 0x41), (1, 0x18), (2, 1), (3, 32), (4, 0x30)):
            write_register(index, value)
        setup_steps = len(program) // 2
        if scroll is not None:
            write_register(5, scroll)
        scroll_steps = len(program) // 2 - setup_steps
        program.extend((0x60, 0xFE))
        firmware[0x5A000 : 0x5A000 + len(program)] = program
        self.path.write_bytes(firmware)
        self.assertTrue(self.window.load_files(self.path, self.eeprom_path))
        return setup_steps, scroll_steps

    def test_cpu_gpio_to_native_lcd_frame_and_png(self):
        setup_steps, _ = self.load_lcd_fixture()
        self.assertTrue(self.engine.run(setup_steps, True), self.engine.error())
        self.window.refresh_display()
        pixels, state = self.engine.lcd_frame()
        self.assertEqual((state["width"], state["height"], state["enabled"]), (128, 155, 1))
        self.assertEqual((pixels[0], pixels[128]), (255, 0))
        self.assertEqual(self.window.panel_view.frame_pixels, pixels)
        self.assertEqual(self.window.panel_view.upper_color, "Unknown")
        expected = bitmap_image(pixels, 128, 155, "Unknown", max_value=255)
        self.assertEqual(self.window.panel_view.frame_image.pixelColor(0, 0), expected.pixelColor(0, 0))
        output_path = Path(self.directory.name) / "lcd.png"
        with patch("ui.window.QFileDialog.getSaveFileName", return_value=(str(output_path), "PNG")):
            self.window.export_lcd()
        self.assertEqual(QImage(str(output_path)).size().toTuple(), (128, 155))

    def test_cpu_scroll_changes_scan_without_rewriting_gram(self):
        setup_steps, scroll_steps = self.load_lcd_fixture(1)
        self.assertTrue(self.engine.run(setup_steps, True), self.engine.error())
        before, _ = self.engine.lcd_frame()
        self.assertEqual((before[0], before[63]), (255, 0))
        initial = self.engine.lcd_controller_state()
        self.assertEqual((initial["duty"], initial["registers"][0], initial["registers"][1]), (64, 0x41, 0x18))
        self.assertEqual((initial["x"], initial["y"], initial["gram_written"]), (1, 33, 1))
        self.assertTrue(self.engine.run(scroll_steps, True), self.engine.error())
        state = self.engine.state()
        self.window.refresh_display()
        after, _ = self.engine.lcd_frame()
        current = self.engine.lcd_controller_state()
        self.assertEqual((after[0], after[63]), (0, 255))
        self.assertEqual(sum(value != 0 for value in after), sum(value != 0 for value in before))
        self.assertEqual(current["registers"][4], initial["registers"][4])
        self.assertEqual((current["x"], current["y"]), (initial["x"], initial["y"]))
        expected = bitmap_image(after, 128, 155, "Unknown", max_value=255)
        self.assertEqual(self.window.panel_view.frame_pixels, after)
        self.assertEqual(self.window.panel_view.frame_image.pixelColor(63, 0), expected.pixelColor(63, 0))
        self.assertNotEqual(self.window.panel_view.frame_image.pixelColor(0, 0), expected.pixelColor(63, 0))
        self.assertEqual(self.engine.state(), state)
        for controller in (-1, 2):
            with self.assertRaises(ValueError):
                self.engine.lcd_controller_state(controller)

    def test_guest_serial_outputs_select_inferred_upper_colour(self):
        setup_steps, _ = self.load_lcd_fixture()
        firmware = bytearray(self.path.read_bytes())
        program = bytearray(firmware[0x5A000 : 0x5A000 + setup_steps * 2])

        def write_port(address, value):
            program.extend((0x42, value, 0x51, address))

        counts = []
        previous_steps = setup_steps
        write_port(0x13, 0x0E)
        frames = (
            (b"\x00\xfc\x00\x00", "Orange", "Orange"),
            (b"\x00\xe1\x00\x00", "Yellow", "Orange"),
            (b"\x00\xe2\x00\x00", "Red", "Orange"),
            (b"\x00\xe0\x00\x00", "Off", "Orange"),
            (b"\x00\x01\x00\x00", "Yellow", "Off"),
            (bytes(4), "Off", "Off"),
            (b"\x00\x03\x00\x00", "Unknown", "Off"),
            (b"\x00\x20\x00\x00", "Off", "Unknown"),
            (b"\x00\x01\x00\x00\x00", "Unknown", "Unknown"),
        )
        for data, _, _ in frames:
            for byte in data:
                for bit in range(8):
                    value = 2 if byte & (0x80 >> bit) else 0
                    for port in (value, value | 4, value):
                        write_port(3, port)
            for port in (8, 8, 0):
                write_port(3, port)
            steps = len(program) // 2
            counts.append(steps - previous_steps)
            previous_steps = steps
        program.extend((0x60, 0xFE))
        firmware[0x5A000 : 0x5A000 + len(program)] = program
        self.path.write_bytes(firmware)
        self.assertTrue(self.window.load_files(self.path, self.eeprom_path))
        self.assertTrue(self.engine.run(setup_steps, True), self.engine.error())
        self.assertEqual(self.window.panel_view.upper_color, "Unknown")
        pixels, _ = self.engine.lcd_frame()
        for count, (data, color, lower_color) in zip(counts, frames):
            self.assertTrue(self.engine.run(count, True), self.engine.error())
            before = self.engine.state()
            output = self.engine.serial_output_state()
            self.window.refresh_display()
            self.assertEqual(self.engine.state(), before)
            self.assertEqual(self.engine.serial_output_state(), output)
            self.assertEqual(
                (output["data"], output["bits"], output["known"]), (int.from_bytes(data, "big"), len(data) * 8, 1)
            )
            self.assertEqual(self.window.panel_view.frame_pixels, pixels)
            self.assertEqual(self.window.panel_view.upper_color, color)
            self.assertEqual(self.window.panel_view.lower_color, lower_color)
            image = self.window.panel_view.frame_image
            if color == "Off":
                self.assertEqual(image.pixel(0, 0), image.pixel(1, 0))
            else:
                expected = bitmap_image(pixels, 128, 155, color, max_value=255)
                self.assertEqual(image.pixelColor(0, 0), expected.pixelColor(0, 0))
            lower = bitmap_image(pixels, 128, 155, lower_color, max_value=255, backlit=True)
            self.assertEqual(image.pixelColor(1, 65), lower.pixelColor(1, 65))
            if color == "Off":
                self.assertEqual(image.pixelColor(0, 0), LCD_AMBIENT_COLOR)
            if lower_color == "Off":
                self.assertEqual(image.pixelColor(1, 65), LCD_AMBIENT_COLOR)

        self.window.resize(900, 680)
        self.window.show()
        self.application.processEvents()
        self.assertTrue(self.window.panel_view.parentWidget().rect().contains(self.window.panel_view.geometry()))

    def test_independent_lighting_gates_hide_retained_pixels(self):
        pixels = bytes([255]) * (128 * 155)
        for value, expected in (
            (0x00000000, ("Off", "Off")),
            (0x001C0000, ("Orange", "Off")),
            (0x00E00000, ("Off", "Orange")),
            (0x00FC0000, ("Orange", "Orange")),
        ):
            colors = serial_backlights({"data": value, "bits": 32, "known": True})
            self.assertEqual(colors, expected)
            image = panel_image(pixels, 128, 155, *colors, 255)
            for row, color in ((20, colors[0]), (100, colors[1])):
                if color == "Off":
                    self.assertEqual(image.pixelColor(10, row), LCD_AMBIENT_COLOR)
                else:
                    self.assertNotEqual(image.pixelColor(10, row), LCD_AMBIENT_COLOR)
        for state, expected in (
            ({"data": 0, "bits": 0, "known": False}, ("Unknown", "Unknown")),
            ({"data": 0x00FC0000, "bits": 40, "known": True}, ("Unknown", "Unknown")),
            ({"data": 0x003C0000, "bits": 32, "known": True}, ("Orange", "Unknown")),
        ):
            self.assertEqual(serial_backlights(state), expected)


if __name__ == "__main__":
    unittest.main()
