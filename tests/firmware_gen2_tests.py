"""Optional original Gen2 CAN/coding checks; persistence uses a temporary EEPROM copy."""

import argparse
import hashlib
import tempfile
import time
from datetime import datetime
from pathlib import Path
from unittest.mock import patch

from PySide6.QtWidgets import QApplication

from ui.can_presets import CheckSlot, clock_payload, speed_payload
from ui.coding import format_nettodat, merge_block, parse_nettodat, read_coding, BLOCKS
from ui.firmware import GEN2_SHA256
from ui.native import Engine
from ui.units import Units
from ui.window import MainWindow


def run_batches(window, batches):
    for _ in range(batches):
        window.presets.advance()
        assert window.engine.run(100000, True), window.engine.error()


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


def wait_for_operation(application, window):
    deadline = time.monotonic() + 90
    while window.coding_operation is not None:
        assert time.monotonic() < deadline, "Gen2 coding operation timed out"
        application.processEvents()
        time.sleep(0.001)
    assert window.coding_progress is None
    assert window.centralWidget().isEnabled()
    assert not window.run_timer.isActive()


def check(firmware, eeprom, capture=None):
    flash = firmware.read_bytes()
    original = eeprom.read_bytes()
    assert hashlib.sha256(flash).hexdigest() == GEN2_SHA256 and len(original) == 1024
    application = QApplication.instance() or QApplication([])
    application.setStyle("Fusion")
    with tempfile.TemporaryDirectory(prefix="cluster-gen2-") as temporary:
        root = Path(temporary)
        image = root / "eeprom.bin"
        image.write_bytes(original)
        engine = Engine()
        window = MainWindow(engine)
        try:
            assert window.load_files(firmware, image), window.message.text()
            assert engine.chip == window.cpu_status.text() == "M90F395H"
            assert window.coding_index_status.text() == "Coding index: C06"
            # The default stationary run first polls LCD status at about 61M instructions.
            run_batches(window, 800)
            assert engine.lcd_frame()[1]["read_strobes"] > 0
            assert engine.state()["rom_writes"] == 0
            print("Gen2: 80M default idle instructions including the original LCD status check passed", flush=True)
            window.speed_input.setValue(100)
            window.rpm_input.setValue(2000)
            window.injection_input.setValue(250)
            run_batches(window, 60)
            assert engine.read_memory(0x0171, 1) == b"\x04"
            assert engine.read_memory(0x0374, 2) == speed_payload(100)
            assert int.from_bytes(engine.read_memory(0x1384, 2), "little") == 2000
            assert engine.can_source_state(13, controller=0)["accepted"] > 0
            assert not engine.can_source_state(8, controller=1)["enabled"]
            pixels, lcd = engine.lcd_frame()
            assert (lcd["width"], lcd["height"], len(pixels)) == (130, 155, 20150)
            assert lcd["enabled"] == 1 and sum(value != 0 for value in pixels) > 500
            before = engine.state()
            for _ in range(3):
                engine.lcd_frame()
                engine.lcd_controller_state()
                window.refresh_display()
            assert engine.state() == before
            serial = engine.serial_output_state()
            assert serial["bits"] == 32 and serial["known"]

            value = datetime(2024, 2, 29, 23, 59, 58)
            window.presets.set_clock(value)
            for _ in range(40):
                run_batches(window, 1)
                if window.presets.clock_request is None:
                    break
            assert window.presets.clock_request is None, window.presets.clock_status
            assert engine.read_memory(0x03BA, 8) == clock_payload(value)
            assert engine.read_memory(0x2B77, 3) == bytes((23, 59, 58))

            for selector, program, gear, pair in (
                ("D", "Drive", 1, b"D1"),
                ("D", "Sport", 0, b"DS"),
                ("D", "Manual", 3, b"M3"),
                ("R", "Drive", 0, b" R"),
            ):
                window.selector_input.setCurrentText(selector)
                window.program_input.setCurrentText(program)
                window.gear_input.setValue(gear)
                run_batches(window, 30)
                assert engine.read_memory(0x10D1, 2) == pair, (selector, program, engine.read_memory(0x10D1, 2))
            window.presets.set_slots([CheckSlot(400, True)] + [CheckSlot() for _ in range(7)])
            run_batches(window, 10)

            def warning_duration():
                # FA5D73 bounds the original pool to 43 ten-byte records, independent of allocation order.
                pool = engine.read_memory(0x0938, 43 * 10)
                records = [pool[offset : offset + 10] for offset in range(0, len(pool), 10)]
                record = next(record for record in records if record[:2] == b"\x90\x01")
                return int.from_bytes(record[2:4], "little")

            assert warning_duration() > 0
            window.presets.set_slots([CheckSlot() for _ in range(8)])
            run_batches(window, 10)
            assert warning_duration() == 0
            page = engine.read_memory(0x2CB6, 1)
            engine.set_button(1, True)
            run_batches(window, 2)
            engine.set_button(1, False)
            run_batches(window, 20)
            assert engine.read_memory(0x2CB6, 1) != page
            print("Gen2: boot, LCD, lighting, clock, engine, transmission, Check Control and BC passed", flush=True)

            blocks = complete(engine, read_coding(engine))
            assert len(blocks) == 15 and sum(map(len, blocks.values())) == 264
            window.units_dialog.set_units(Units(1, 1, 2, 1, 1))
            window.set_units()
            wait_for_operation(application, window)
            assert window.message.text() == "Units saved to eeprom.bin", window.message.text()
            assert Units.from_firmware(engine) == Units(1, 1, 2, 1, 1)
            assert image.with_name("eeprom.bin.bak").read_bytes() == original
            assert image.read_bytes() == engine.eeprom_bytes()
            assert not engine.can_source_state(12, controller=0)["enabled"]

            before_coding = image.read_bytes()
            changed = blocks[0x3001][1] ^ 1
            entries = parse_nettodat(f"M 00300101,0001,{changed:02X},01\n")
            block = next(block for block in BLOCKS if block.did == 0x3001)
            expected = merge_block(block, blocks[0x3001], entries)
            source = root / "NETTODAT.MAN"
            text = f"M 00300101,0001,{changed:02X},01\n"
            source.write_text(text)
            resets = engine.state()["software_resets"]
            with patch("ui.window.QFileDialog.getOpenFileName", return_value=(str(source), "")):
                window.write_nettodat()
            wait_for_operation(application, window)
            assert window.message.text() == "NETTODAT written to eeprom.bin", window.message.text()
            assert engine.state()["software_resets"] > resets
            assert engine.read_memory(0x0BC6, len(expected)) == expected
            assert image.read_bytes()[0x32:0x65] == expected
            assert image.with_name("eeprom.bin.bak.1").read_bytes() == before_coding
            assert source.read_text() == text
            assert engine.can_repeat_state(controller=1)["enabled"]
            assert engine.can_source_state(9, controller=0)["enabled"]
            readback = complete(engine, read_coding(engine))
            assert readback[0x3001] == expected
            assert len(parse_nettodat(format_nettodat(readback))) == 264
            print("Gen2: C06 NETTODAT read/write, SPI, BIN backups, firmware reset and readback passed", flush=True)

            saved = image.read_bytes()
            assert window.load_files(firmware, image)
            run_batches(window, 60)
            assert Units.from_firmware(engine) == Units(1, 1, 2, 1, 1)
            window.presets.set_ignition("Off")
            run_batches(window, 60)
            assert engine.read_memory(0x0171, 1) == b"\x02"
            assert engine.state()["rom_writes"] == 0
            assert image.read_bytes() == saved
            assert eeprom.read_bytes() == original and firmware.read_bytes() == flash
            if capture:
                window.presets.set_ignition("Ignition on")
                run_batches(window, 50)
                window.show()
                window.refresh_display()
                application.processEvents()
                assert window.grab().save(str(capture), "PNG")
            print("Gen2: persistent units, ignition-off worker and unchanged original files passed", flush=True)
        finally:
            if window.coding_operation is not None:
                window.coding_timer.stop()
                window.coding_operation.close()
                window.coding_operation = None
            window.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("firmware", type=Path)
    parser.add_argument("eeprom", type=Path)
    parser.add_argument("--capture", type=Path)
    args = parser.parse_args()
    check(args.firmware, args.eeprom, args.capture)
