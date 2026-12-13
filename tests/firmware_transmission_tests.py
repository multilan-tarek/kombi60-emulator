"""Optional original-ROM gear display comparison through normal CAN/CPU execution."""

import hashlib
import sys
from pathlib import Path

from ui.can_presets import CanPresets, KNOWN_FIRMWARE
from ui.native import Engine

# Font4 metadata only; expected pixels are independently decoded from the supplied private ROM.
GLYPHS = {
    "P": (0xF94480, 15, 4),
    "R": (0xF94430, 16, 4),
    "N": (0xF944D0, 19, 5),
    "D": (0xF945AC, 18, 5),
    "S": (0xF943E0, 14, 4),
    "M": (0xF94534, 22, 6),
    "1": (0xF94908, 15, 4),
    "3": (0xF94868, 15, 4),
    "6": (0xF94778, 15, 4),
    "7": (0xF94728, 15, 4),
}
ROI_X = 42
ROI_Y = 75
ROI_WIDTH = 46
GLYPH_HEIGHT = 20


def expected_pixels(engine, flash, label):
    palettes = [engine.lcd_controller_state(chip)["registers"][12:16] for chip in range(2)]
    expected = bytearray(ROI_WIDTH * GLYPH_HEIGHT)
    width = sum(GLYPHS[character][1] for character in label)
    x = 64 - width // 2
    for character in label:
        address, width, stride = GLYPHS[character]
        offset = address - 0xF90000
        assert 0 <= offset < 0x30000
        for row in range(GLYPH_HEIGHT):
            for column in range(width):
                packed = flash[offset + row * stride + column // 4]
                level = (packed >> (6 - 2 * (column % 4))) & 3
                palette = palettes[(x + column) // 64]
                expected[row * ROI_WIDTH + x + column - ROI_X] = (palette[level] & 31) * 255 // 31
        x += width
    return bytes(expected)


def displayed_pixels(engine):
    pixels, state = engine.lcd_frame()
    assert (state["width"], state["height"]) == (128, 155)
    assert state["enabled"] == 3
    return b"".join(
        pixels[row * 128 + ROI_X : row * 128 + ROI_X + ROI_WIDTH] for row in range(ROI_Y, ROI_Y + GLYPH_HEIGHT)
    )


def wait_for_label(engine, presets, flash, label):
    deadline = engine.state()["instructions"] + 8000000
    pair = label.rjust(2).encode("ascii")
    while engine.state()["instructions"] < deadline:
        presets.advance()
        assert engine.run(100000, True), engine.error()
        if engine.read_memory(0x0795, 2) != pair or engine.read_memory(0x0CAA, 2) != pair:
            continue
        if displayed_pixels(engine) == expected_pixels(engine, flash, label):
            return
    actual = engine.read_memory(0x0795, 2)
    mismatches = sum(a != b for a, b in zip(displayed_pixels(engine), expected_pixels(engine, flash, label)))
    raise AssertionError(f"Gear {label}: parser={actual!r}, LCD mismatches={mismatches}")


def check(firmware, eeprom):
    flash = firmware.read_bytes()
    original_eeprom = eeprom.read_bytes()
    assert hashlib.sha256(flash).hexdigest() == KNOWN_FIRMWARE and len(original_eeprom) == 1024
    engine = Engine()
    try:
        engine.load(firmware)
        engine.load_eeprom(eeprom)
        presets = CanPresets(engine)
        presets.rpm = 2000
        presets.reset(KNOWN_FIRMWARE)
        for selector, program, gear, label in (
            ("P", "Drive", 0, "P"),
            ("R", "Drive", 0, "R"),
            ("N", "Drive", 0, "N"),
            ("D", "Drive", 0, "D"),
            ("D", "Drive", 1, "D1"),
            ("D", "Drive", 7, "D7"),
            ("D", "Sport", 0, "DS"),
            ("D", "Manual", 1, "M1"),
            ("D", "Manual", 3, "M3"),
            ("D", "Manual", 6, "M6"),
            ("P", "Manual", 6, "P"),
        ):
            presets.selector, presets.program, presets.gear = selector, program, gear
            presets.update_transmission()
            wait_for_label(engine, presets, flash, label)
            before = engine.state()
            assert displayed_pixels(engine) == expected_pixels(engine, flash, label)
            assert engine.state() == before
            source = engine.can_source_state(14)
            assert source["identifier"] == 0x1D2 and source["accepted"] > 0
            assert source["data"][3] == source["emitted"] * 16 % 240
            assert engine.can_repeat_state()["enabled"]
            print(f"1D2 {label}: original font/controller ROI matches ROM pixels", flush=True)
        presets.update_transmission("D", "Sport", 0)
        wait_for_label(engine, presets, flash, "DS")
        received = engine.can_source_state(14)["accepted"]
        presets.update_transmission("D", "Sport", 6)
        for _ in range(30):
            presets.advance()
            assert engine.run(100000, True), engine.error()
        assert engine.can_source_state(14)["accepted"] > received
        assert engine.read_memory(0x2067, 1) == b"\xaf"
        assert engine.read_memory(0x206A, 1) == b"\xf1"
        assert engine.read_memory(0x0795, 2) == b"DS"
        assert displayed_pixels(engine) == expected_pixels(engine, flash, "DS")
        print("Sport with gear6 is received; original firmware retains DS pixels", flush=True)
        presets.update_transmission("P", "Drive", 0)
        wait_for_label(engine, presets, flash, "P")
        presets.set_ignition("Accessory")
        deadline = engine.state()["instructions"] + 8000000
        while engine.state()["instructions"] < deadline:
            presets.advance()
            assert engine.run(100000, True), engine.error()
            if not any(displayed_pixels(engine)):
                break
        else:
            raise AssertionError("Accessory state did not blank the transmission display")
        assert engine.can_source_state(14)["enabled"]
        presets.set_ignition("Ignition on")
        wait_for_label(engine, presets, flash, "P")
        assert engine.state()["rom_writes"] == 0
        assert engine.eeprom_bytes() == original_eeprom
        assert firmware.read_bytes() == flash and eeprom.read_bytes() == original_eeprom
        print("Transmission CAN, live changes, original LCD pixels and input immutability passed", flush=True)
    finally:
        engine.close()


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: firmware_transmission_tests.py M90F394H_DUMP EEPROM_DUMP")
    check(Path(sys.argv[1]), Path(sys.argv[2]))
