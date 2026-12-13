"""Optional current-speed and BC distance/time integration through normal firmware execution."""

import hashlib
import sys
from pathlib import Path

from ui.can_presets import CanPresets, KNOWN_FIRMWARE
from ui.native import Engine


def word(engine, address):
    return int.from_bytes(engine.read_memory(address, 2), "little")


def run_until(engine, presets, instructions):
    while engine.state()["instructions"] < instructions:
        presets.advance()
        assert engine.run(min(100000, instructions - engine.state()["instructions"]), True), engine.error()


def check(firmware, eeprom):
    flash = firmware.read_bytes()
    original = eeprom.read_bytes()
    assert hashlib.sha256(flash).hexdigest() == KNOWN_FIRMWARE and len(original) == 1024
    engine = Engine()
    try:
        engine.load(firmware)
        engine.load_eeprom(eeprom)
        presets = CanPresets(engine)
        presets.speed = 60
        presets.rpm = 2000
        presets.injection = 250
        presets.reset(KNOWN_FIRMWARE)
        run_until(engine, presets, 3000000)
        # The selected EEPROM retains its BC page; reach average speed through real button input.
        for _ in range(8):
            profile = engine.read_memory(0x1F00, 1)[0]
            page = engine.read_memory(0x1EF9 + 2 * profile, 1)[0] >> 5
            if page == 2:
                break
            engine.set_button(1, True)
            run_until(engine, presets, engine.state()["instructions"] + 500000)
            engine.set_button(1, False)
            run_until(engine, presets, engine.state()["instructions"] + 500000)
        else:
            raise AssertionError("Average-speed page is unavailable in this EEPROM coding")
        run_until(engine, presets, 12000000)
        assert word(engine, 0x2034) & 0xFFF == 600
        assert 550 <= word(engine, 0x0C06) <= 650
        assert word(engine, 0x1E26) > 0
        first_average = word(engine, 0x1E5C)
        assert 500 <= first_average <= 750, first_average
        assert word(engine, 0x0CD2) == 4 and word(engine, 0x0CD4) == first_average
        raster_before = engine.lcd_frame()[0]
        distance = engine.can_source_state(13)
        calibration = word(engine, 0x0BDE)
        assert distance["accepted"] > 0
        expected = distance["emitted"] * 600 * calibration // 360000 % 65536
        assert int.from_bytes(distance["data"][:2], "little") == expected
        paused = engine.state()
        presets.speed = 120
        presets.update_powertrain()
        assert engine.state() == paused
        assert engine.can_source_state(13)["data"] == distance["data"]
        assert engine.can_source_state(13)["next_cycle"] == distance["next_cycle"]
        run_until(engine, presets, 22000000)
        second_average = word(engine, 0x1E5C)
        assert first_average < second_average < 1200, (first_average, second_average)
        assert 1150 <= word(engine, 0x0C06) <= 1250
        assert word(engine, 0x2034) & 0xFFF == 1200
        assert word(engine, 0x0CD2) == 4 and word(engine, 0x0CD4) == second_average
        assert engine.lcd_frame()[0] != raster_before
        assert engine.eeprom_bytes() == original and eeprom.read_bytes() == original
        assert firmware.read_bytes() == flash and engine.state()["rom_writes"] == 0
        print(
            f"1A0 + 1A6: original BC average {first_average / 10:.1f} -> {second_average / 10:.1f}; counters retained",
            flush=True,
        )
    finally:
        engine.close()


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: firmware_speed_tests.py M90F394H_DUMP EEPROM_DUMP")
    check(Path(sys.argv[1]), Path(sys.argv[2]))
