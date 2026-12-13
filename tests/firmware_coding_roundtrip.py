"""Optional original-firmware NETTODAT read/write check with an isolated synthetic EEPROM."""

import hashlib
import sys
import tempfile
from pathlib import Path

from ui.can_presets import CanPresets, CheckSlot
from ui.coding import BLOCKS, FIRMWARE_SHA256, format_nettodat, merge_block, parse_nettodat, read_coding, write_coding
from ui.native import Engine


def complete(engine, operation):
    try:
        while True:
            try:
                next(operation)
            except StopIteration as result:
                return result.value
            if not engine.run(5000, True):
                raise RuntimeError(engine.error())
    finally:
        operation.close()


def check(path):
    original_flash = path.read_bytes()
    assert hashlib.sha256(original_flash).hexdigest() == FIRMWARE_SHA256
    engine = Engine()
    try:
        with tempfile.TemporaryDirectory(prefix="cluster-nettodat-") as temporary:
            root = Path(temporary)
            image = root / "synthetic.bin"
            original_eeprom = b"\xff" * 1024
            image.write_bytes(original_eeprom)
            engine.load(path)
            engine.load_eeprom(image)
            presets = CanPresets(engine)
            presets.reset(FIRMWARE_SHA256)
            presets.rpm = 2000
            presets.injection = 250
            presets.update_powertrain()
            presets.set_slots([CheckSlot(42, True)] + [CheckSlot() for _ in range(7)])
            for _ in range(35):
                assert engine.run(100000, True), engine.error()
            source_before = engine.can_source_state(10)
            blocks = complete(engine, read_coding(engine))
            assert len(blocks) == 15 and sum(map(len, blocks.values())) == 264
            assert engine.can_source_state(10)["data"] == source_before["data"]
            assert engine.can_source_state(10)["emitted"] == source_before["emitted"]
            trace = root / "NETTODAT.TRC"
            trace.write_bytes(format_nettodat(blocks).encode("ascii"))
            assert len(parse_nettodat(trace.read_text())) == 264
            assert all(data == b"\xff" * len(data) for data in blocks.values())

            changed = dict(blocks)
            data = bytearray(changed[0x3001])
            data[1] &= 0xFE
            changed[0x3001] = bytes(data)
            changed[0x3C03] = b"\xff\xff\xff\xff\x01"
            changed[0x3C0F] = b"\x00\x06\x0a\x00"
            manipulation = root / "NETTODAT.MAN"
            input_bytes = format_nettodat(changed).encode("ascii")
            manipulation.write_bytes(input_bytes)
            entries = parse_nettodat(manipulation.read_text())
            expected = {
                block.did: merge_block(block, blocks[block.did], [e for e in entries if e.address >> 8 == block.did])
                for block in BLOCKS
            }
            before_reset = engine.state()["software_resets"]
            written = complete(engine, write_coding(engine, entries))
            assert written > 0
            assert engine.state()["software_resets"] > before_reset
            assert engine.read_memory(0x24F8, 51) == expected[0x3001]
            actual = complete(engine, read_coding(engine))
            assert actual == expected
            assert engine.eeprom_bytes()[0x32:0x65] == expected[0x3001]
            assert engine.eeprom_bytes()[:0x20] == original_eeprom[:0x20]
            assert image.read_bytes() == original_eeprom
            assert manipulation.read_bytes() == input_bytes
            assert path.read_bytes() == original_flash
            assert engine.state()["rom_writes"] == 0
            assert engine.can_repeat_state()["enabled"]
            assert engine.can_repeat_state()["data"] == b"\x05\x00\x00"
            assert engine.can_source_state(10)["enabled"]
            assert engine.can_source_state(10)["data"] == source_before["data"]
            print(f"C06:15 blocks read, {written} blocks written/read back, reset and active RAM verified", flush=True)

            engine.repeat_can(0x130, b"\x15\x00\x00", 50000)
            assert engine.run(100000, True), engine.error()
            before_block = engine.eeprom_bytes()[0x32:0x65]
            try:
                complete(engine, write_coding(engine, parse_nettodat("M 00300101,0001,01,01\n")))
            except RuntimeError as error:
                assert "NRC 40" in str(error), str(error)
            else:
                raise AssertionError("Starter-active firmware must reject the coding write")
            assert engine.eeprom_bytes()[0x32:0x65] == before_block
            assert engine.can_source_state(10)["enabled"]
            assert image.read_bytes() == original_eeprom and path.read_bytes() == original_flash
            print(
                "Starter-active write rejected through the firmware; working block and input files unchanged",
                flush=True,
            )
    finally:
        engine.close()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: firmware_coding_roundtrip.py M90F394H_DUMP")
    check(Path(sys.argv[1]))
