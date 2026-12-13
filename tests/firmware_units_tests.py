"""Optional unit CAN/SPI/save/reload check using an isolated copy of the selected EEPROM."""

import hashlib
import sys
import tempfile
import time
from pathlib import Path

from PySide6.QtWidgets import QApplication

from ui.window import MainWindow
from ui.can_presets import CanPresets, KNOWN_FIRMWARE
from ui.eeprom_file import save_eeprom
from ui.native import Engine
from ui.units import Units, apply_units


def run_until(engine, presets, instructions):
    while engine.state()["instructions"] < instructions:
        presets.advance()
        assert engine.run(min(100000, instructions - engine.state()["instructions"]), True), engine.error()


def complete(engine, operation):
    try:
        while True:
            try:
                next(operation)
            except StopIteration as result:
                return result.value
            assert engine.run(5000, True), engine.error()
    finally:
        operation.close()


def check(firmware, eeprom):
    flash = firmware.read_bytes()
    original = eeprom.read_bytes()
    assert hashlib.sha256(flash).hexdigest() == KNOWN_FIRMWARE and len(original) == 1024
    engine = Engine()
    try:
        with tempfile.TemporaryDirectory(prefix="cluster-units-") as temporary:
            image = Path(temporary) / "eeprom.bin"
            image.write_bytes(original)
            engine.load(firmware)
            engine.load_eeprom(image)
            presets = CanPresets(engine)
            presets.ignition = "Accessory"
            presets.reset(KNOWN_FIRMWARE)
            run_until(engine, presets, 3000000)
            saved = original
            for units in (Units(1, 1, 1, 1, 1), Units(), Units(1, 1, 2, 1, 1), Units(consumption=3)):
                complete(engine, apply_units(engine, units))
                assert Units.from_firmware(engine) == units
                profile = engine.read_memory(0x1F00, 1)[0]
                working = engine.eeprom_bytes()
                assert Units.from_eeprom(working, profile) == units
                offset = 0x25F + 2 * profile
                for other in range(4):
                    if other != profile:
                        start = 0x25F + 2 * other
                        assert working[start : start + 2] == saved[start : start + 2]
                assert working[offset] & 0xFE == saved[offset] & 0xFE
                save_eeprom(image, working, saved)
                saved = working
                assert image.read_bytes() == working
                assert not engine.can_source_state(12)["enabled"]
            assert image.with_name("eeprom.bin.bak").read_bytes() == original
            engine.load(firmware)
            engine.load_eeprom(image)
            presets.reset(KNOWN_FIRMWARE)
            run_until(engine, presets, 3000000)
            assert Units.from_firmware(engine) == Units(consumption=3)
            assert engine.state()["rom_writes"] == 0
            assert firmware.read_bytes() == flash and eeprom.read_bytes() == original
            application = QApplication.instance() or QApplication([])
            application.setStyle("Fusion")
            ui_engine = Engine()
            window = MainWindow(ui_engine)
            try:
                assert window.load_files(firmware, image)
                window.presets.set_ignition("Accessory")
                run_until(ui_engine, window.presets, 3000000)
                window.open_units()
                window.units_dialog.set_units(Units(1, 1, 2, 1, 1))
                window.set_units()
                deadline = time.monotonic() + 60
                while window.coding_operation is not None:
                    assert time.monotonic() < deadline, "Unit UI operation timed out"
                    application.processEvents()
                    time.sleep(0.001)
                assert window.message.text() == "Units saved to eeprom.bin", window.message.text()
                assert Units.from_firmware(ui_engine) == Units(1, 1, 2, 1, 1)
                profile = ui_engine.read_memory(0x1F00, 1)[0]
                assert Units.from_eeprom(image.read_bytes(), profile) == Units(1, 1, 2, 1, 1)
                assert not window.run_timer.isActive()
            finally:
                if window.coding_operation is not None:
                    window.coding_timer.stop()
                    window.coding_operation.close()
                    window.coding_operation = None
                window.close()
            print(
                "Four unit modes: CAN, SPI, BIN backup/reboot and Fusion selector save passed",
                flush=True,
            )
    finally:
        engine.close()


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: firmware_units_tests.py M90F394H_DUMP EEPROM_DUMP")
    check(Path(sys.argv[1]), Path(sys.argv[2]))
