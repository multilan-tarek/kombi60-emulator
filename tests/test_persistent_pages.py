"""Generated-page identities and guest-produced EEPROM persistence."""

import hashlib
import struct
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

from PySide6.QtGui import QCloseEvent
from PySide6.QtWidgets import QApplication

from ui.can_presets import CanPresets
from ui.coding import _write_coding, parse_nettodat
from ui.firmware import FIRMWARES, GEN2_SHA256, chip_for_image, firmware_for_hash, firmware_for_image
from ui.native import Engine
from ui.units import Units, apply_units
from ui.window import MainWindow


def generated_image(schema=1):
    data = bytearray(b"\xff" * 524288)
    data[:8] = b"0101LV0F"
    data[0x3A000:0x3A002] = b"\x60\xfe"
    header = bytearray(64)
    header[:8] = b"CLBCPG2\0"
    struct.pack_into("<HHHHIHBB", header, 8, 1, 64, 1, 16, 0xFF4100, schema, 7, 0)
    header[0x18:0x38] = bytes.fromhex(GEN2_SHA256)
    header[0x38:0x40] = data[:8]
    data[0x74000:0x74040] = header
    return data


class PageEngine:
    def __init__(self):
        self.firmware = replace(FIRMWARES[GEN2_SHA256], persistent_pages=True)
        self.image = bytearray(1024)
        self.ram = bytearray(0x4000)
        self.ram[0x1196] = 0xFF
        self.ram[0x2CBE] = 1
        self.runs = []
        self.finish_on_run = None
        self.writable = True
        self.permission_changes = []
        self.closed = False
        self.resets = 0
        self.loaded_files = []
        self.chip = "M90F395H"

    def read_memory(self, address, count=256):
        if address == self.firmware.coding_index_address:
            return b"\x06"
        return bytes(self.ram[address : address + count])

    def eeprom_bytes(self):
        return bytes(self.image)

    def eeprom_state(self):
        return {"loaded": True, "writable": self.writable}

    def set_eeprom_writable(self, value):
        self.writable = value
        self.permission_changes.append(value)

    def state(self):
        return {"cycles": 0}

    def can_source_state(self, *args, **kwargs):
        return {"accepted": 0}

    def set_can_source(self, *args, **kwargs):
        raise RuntimeError("Injected source failure")

    def stop_can_source(self, *args, **kwargs):
        pass

    def commit(self, record):
        self.image[0x25F:0x267] = record
        self.ram[0x2CAC:0x2CB4] = record
        self.ram[0x2CB8:0x2CBA] = b"\x00\x00"
        self.ram[0x2CA6:0x2CA8] = b"\x00\x00"
        self.ram[0x1196] = 0xFF

    def run(self, instructions, exploratory):
        self.runs.append((instructions, exploratory))
        if self.finish_on_run is not None:
            self.finish_on_run()
            self.finish_on_run = None
        return True

    def error(self):
        return ""

    def reset(self):
        self.resets += 1

    def load_files(self, *args):
        self.loaded_files.append(args)
        self.image[:] = args[3]

    def close(self):
        self.closed = True


class PageIdentityTests(unittest.TestCase):
    def test_header_registers_separate_identity_and_original_is_unchanged(self):
        image = generated_image()
        original = FIRMWARES[GEN2_SHA256]
        firmware = firmware_for_image(image)
        self.assertTrue(firmware.persistent_pages)
        self.assertFalse(firmware.custom_coding)
        self.assertEqual(firmware.input_controller, 0)
        self.assertEqual(firmware.units_profile_address, 0x2CB4)
        self.assertEqual(chip_for_image(image), "M90F395H")
        self.assertIs(firmware_for_hash(hashlib.sha256(image).hexdigest()), firmware)
        self.assertIs(FIRMWARES[GEN2_SHA256], original)
        self.assertFalse(original.persistent_pages)
        self.assertFalse(original.custom_coding)
        with self.assertRaisesRegex(ValueError, "belongs to M90F395H"):
            chip_for_image(image, "M90F394H")

    def test_schema_two_adds_custom_coding_without_changing_original_or_schema_one(self):
        old_image = generated_image()
        image = generated_image(schema=2)
        old_firmware = firmware_for_image(old_image)
        firmware = firmware_for_image(image)
        self.assertTrue(firmware.persistent_pages and firmware.custom_coding)
        self.assertFalse(old_firmware.custom_coding)
        self.assertFalse(FIRMWARES[GEN2_SHA256].custom_coding)
        self.assertIs(firmware_for_hash(hashlib.sha256(image).hexdigest()), firmware)
        self.assertIs(firmware_for_hash(hashlib.sha256(old_image).hexdigest()), old_firmware)

    def test_invalid_headers_and_out_of_bounds_registry_are_not_registered(self):
        for offset, value, width in (
            (0, 0, 1),
            (8, 2, 2),
            (10, 63, 2),
            (12, 0, 2),
            (12, 129, 2),
            (14, 8, 2),
            (16, 0xFF40FF, 4),
            (16, 0xFF7FF1, 4),
            (20, 3, 2),
            (22, 6, 1),
            (23, 1, 1),
            (24, 0, 1),
            (56, 0, 1),
        ):
            with self.subTest(offset=offset, value=value):
                image = generated_image()
                image[0x74000 + offset : 0x74000 + offset + width] = value.to_bytes(width, "little")
                self.assertIsNone(firmware_for_image(image))
        image = generated_image()
        image[0] = 0
        self.assertIsNone(firmware_for_image(image))
        self.assertIsNone(firmware_for_image(generated_image()[:-1]))
        struct.pack_into("<H", image, 0x7400C, 128)
        struct.pack_into("<I", image, 0x74010, 0xFF7800)
        image[:8] = b"0101LV0F"
        self.assertTrue(firmware_for_image(image).persistent_pages)

    def test_native_loader_permission_and_can_routing_follow_generated_image(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            image = root / "generated.bin"
            unknown = root / "unknown.bin"
            eeprom = root / "eeprom.bin"
            image.write_bytes(generated_image())
            data = generated_image()
            data[0x74000] = 0
            unknown.write_bytes(data)
            eeprom.write_bytes(bytes(1024))
            engine = Engine(profile="M90F395H")
            try:
                engine.load(image)
                engine.load_eeprom(eeprom)
                self.assertTrue(engine.eeprom_state()["writable"])
                presets = CanPresets(engine)
                presets.reset(hashlib.sha256(image.read_bytes()).hexdigest())
                self.assertTrue(engine.can_source_state(9, controller=0)["enabled"])
                self.assertFalse(engine.can_source_state(9, controller=1)["enabled"])
                self.assertTrue(engine.can_repeat_state(controller=1)["enabled"])
                engine.load(unknown)
                self.assertIsNone(engine.firmware)
                self.assertFalse(engine.eeprom_state()["writable"])
                engine.load_eeprom(eeprom)
                self.assertFalse(engine.eeprom_state()["writable"])
                engine.set_eeprom_writable(True)
                engine.load(unknown)
                self.assertTrue(engine.eeprom_state()["writable"])
                self.assertEqual(image.read_bytes(), generated_image())
                self.assertEqual(eeprom.read_bytes(), bytes(1024))
            finally:
                engine.close()


class PagePersistenceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.application = QApplication.instance() or QApplication([])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "eeprom.bin"
        self.path.write_bytes(bytes(1024))
        self.native = Engine()
        self.window = MainWindow(self.native)
        self.engine = PageEngine()
        self.window.engine = self.engine
        self.window.presets = SimpleNamespace(advance=Mock(), reset=Mock())
        self.window.loaded = True
        self.window.eeprom_path = self.path.resolve()
        self.window.eeprom_saved_bytes = bytes(1024)
        self.window.update_transmission = Mock()
        self.window.refresh_display = Mock()
        self.addCleanup(self.cleanup_window)

    def cleanup_window(self):
        self.window.loaded = False
        self.window.close()
        self.native.close()

    def test_complete_updates_coalesce_and_timer_never_clocks_the_guest(self):
        first = bytes.fromhex("02 e0 00 00 00 00 00 00")
        second = bytes.fromhex("04 e0 00 00 00 00 00 00")
        self.engine.commit(first)
        self.window.observe_page_persistence()
        self.assertTrue(self.window.page_save_timer.isActive())
        self.assertEqual(self.path.read_bytes(), bytes(1024))
        self.engine.commit(second)
        self.window.observe_page_persistence()
        self.window.save_pending_pages()
        self.assertEqual(self.path.read_bytes(), self.engine.eeprom_bytes())
        self.assertEqual(self.path.with_name("eeprom.bin.bak").read_bytes(), bytes(1024))
        self.assertFalse(self.path.with_name("eeprom.bin.bak.1").exists())
        self.assertEqual(self.engine.runs, [])

    def test_partial_cross_page_commit_and_failed_status_are_not_saved(self):
        self.engine.image[0x25F] = 2
        self.engine.ram[0x2CAC:0x2CB4] = bytes.fromhex("02 e0 00 00 00 00 00 00")
        self.engine.ram[0x2CB8:0x2CBA] = b"\x10\x04"
        self.window.observe_page_persistence()
        self.window.save_pending_pages()
        self.assertEqual(self.path.read_bytes(), bytes(1024))
        self.engine.commit(bytes.fromhex("02 e0 00 00 00 00 00 00"))
        self.engine.ram[0x2CA6] = 1
        self.window.save_pending_pages()
        self.assertEqual(self.path.read_bytes(), bytes(1024))
        self.engine.ram[0x2CA6] = 0
        self.engine.ram[0x1196] = 0
        self.window.save_pending_pages()
        self.assertEqual(self.path.read_bytes(), bytes(1024))
        self.engine.ram[0x1196] = 0xFF
        self.engine.ram[0x2CB4] = 4
        self.window.save_pending_pages()
        self.assertEqual(self.path.read_bytes(), bytes(1024))
        self.engine.ram[0x2CB4] = 0
        self.window.save_pending_pages()
        self.assertEqual(self.path.read_bytes(), self.engine.eeprom_bytes())

    def test_external_change_and_read_only_file_retain_the_session(self):
        self.engine.commit(bytes.fromhex("02 e0 00 00 00 00 00 00"))
        external = b"\x5a" * 1024
        self.path.write_bytes(external)
        self.window.save_pending_pages()
        self.assertEqual(self.path.read_bytes(), external)
        self.assertEqual(self.window.eeprom_saved_bytes, bytes(1024))
        self.assertIn("changed on disk", self.window.message.text())
        self.path.write_bytes(bytes(1024))
        self.path.chmod(0o444)
        try:
            self.window.save_pending_pages()
            self.assertIn("read-only", self.window.message.text())
            self.assertEqual(self.path.read_bytes(), bytes(1024))
        finally:
            self.path.chmod(0o600)

    def test_reset_finishes_native_transaction_before_saving_and_resetting(self):
        complete = bytes.fromhex("04 e0 00 00 00 00 00 00")
        self.engine.ram[0x2CB8] = 0x20
        self.engine.finish_on_run = lambda: self.engine.commit(complete)
        self.window.reset()
        self.assertEqual(self.engine.resets, 1)
        self.assertEqual(len(self.engine.runs), 1)
        self.assertEqual(self.path.read_bytes()[0x25F:0x267], complete)
        self.window.presets.advance.assert_called_once()

    def test_close_finishes_native_write_and_conflict_refuses_close(self):
        self.engine.ram[0x2CB8] = 0x20
        self.engine.finish_on_run = lambda: self.engine.commit(bytes.fromhex("02 e0 00 00 00 00 00 00"))
        event = QCloseEvent()
        self.window.closeEvent(event)
        self.assertTrue(event.isAccepted() and self.window.closed and self.engine.closed)
        self.assertEqual(self.path.read_bytes(), self.engine.eeprom_bytes())

    def test_failed_close_retains_pending_bytes_and_native_session(self):
        self.engine.commit(bytes.fromhex("02 e0 00 00 00 00 00 00"))
        self.path.write_bytes(b"\x5a" * 1024)
        event = QCloseEvent()
        self.window.closeEvent(event)
        self.assertFalse(event.isAccepted())
        self.assertFalse(self.window.closed or self.engine.closed)
        self.assertEqual(self.path.read_bytes(), b"\x5a" * 1024)

    def test_drain_timeout_and_original_firmware_do_not_discard_working_bytes(self):
        self.engine.ram[0x2CB8] = 0x20
        with self.assertRaisesRegex(RuntimeError, "did not finish"):
            self.window.finish_page_persistence()
        self.assertEqual(sum(batch for batch, _ in self.engine.runs), 5_000_000)
        self.assertEqual(self.path.read_bytes(), bytes(1024))
        self.engine.firmware = FIRMWARES[GEN2_SHA256]
        self.engine.runs.clear()
        self.window.finish_page_persistence()
        self.window.observe_page_persistence()
        self.assertEqual(self.engine.runs, [])

    def test_accepted_load_flushes_the_old_session_before_replacement(self):
        image = Path(self.directory.name) / "new.bin"
        next_eeprom = Path(self.directory.name) / "new-eeprom.bin"
        image.write_bytes(generated_image())
        next_eeprom.write_bytes(bytes(1024))
        self.engine.ram[0x2CB8] = 0x20
        self.engine.finish_on_run = lambda: self.engine.commit(bytes.fromhex("02 e0 00 00 00 00 00 00"))
        self.assertTrue(self.window.load_files(image, next_eeprom))
        self.assertEqual(len(self.engine.loaded_files), 1)
        self.assertEqual(self.path.read_bytes()[0x25F], 2)

    def test_reload_of_same_eeprom_uses_the_just_committed_guest_image(self):
        image = Path(self.directory.name) / "new.bin"
        image.write_bytes(generated_image())
        record = bytes.fromhex("02 e0 00 00 00 00 00 00")
        self.engine.ram[0x2CB8] = 0x20
        self.engine.finish_on_run = lambda: self.engine.commit(record)
        self.assertTrue(self.window.load_files(image, self.path))
        expected = self.path.read_bytes()
        self.assertEqual(expected[0x25F:0x267], record)
        self.assertEqual(self.engine.loaded_files[0][3], expected)


class PriorPermissionTests(unittest.TestCase):
    def test_units_and_coding_restore_both_prior_permissions_on_failure(self):
        for prior in (False, True):
            with self.subTest(prior=prior):
                engine = PageEngine()
                engine.writable = prior
                with self.assertRaisesRegex(RuntimeError, "Injected source failure"):
                    list(apply_units(engine, Units(distance=1)))
                self.assertEqual(engine.permission_changes, [True, prior])
                engine.permission_changes.clear()

                class FailingLink:
                    def __init__(self, ignored):
                        pass

                    def prepare(self):
                        yield from ()

                    def read_block(self, ignored):
                        raise RuntimeError("Injected read failure")
                        yield

                with patch("ui.coding.DiagnosticLink", FailingLink):
                    with self.assertRaisesRegex(RuntimeError, "Injected read failure"):
                        list(_write_coding(engine, parse_nettodat("M 00300001,0001,01,01\n"), None))
                self.assertEqual(engine.permission_changes, [True, prior])


if __name__ == "__main__":
    unittest.main()
