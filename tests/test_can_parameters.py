"""Signal encoders and scheduled native vehicle inputs."""

import math
import tempfile
import unittest
from datetime import datetime
from pathlib import Path

from ui.can_presets import (
    CanPresets,
    CheckSlot,
    INPUT_INTERVAL,
    check_control_payload,
    clock_payload,
    engine_payload,
    ignition_payload,
    rpm_payload,
    speed_payload,
    transmission_payload,
)
from ui.native import Engine


class ParameterTests(unittest.TestCase):
    def test_wire_values_and_ranges(self):
        self.assertEqual(ignition_payload("Starting"), b"\x15\x00\x00")
        self.assertEqual(speed_payload(60), b"\x58\x12")
        self.assertEqual(speed_payload(120, True), b"\xb0\x24")
        self.assertEqual(speed_payload(0, True), b"\x00\x00")
        self.assertEqual(rpm_payload(2000)[4:6], b"\x40\x1f")
        self.assertEqual(engine_payload(90, 90, 2), bytes((138, 138, 32, 201, 0, 0)))
        self.assertEqual(check_control_payload(42, True), bytes.fromhex("40 2a 00 29 00 00 00 00"))
        self.assertEqual(check_control_payload(42, False)[3], 0x28)
        self.assertEqual(clock_payload(datetime(2024, 2, 29, 23, 59, 58)), bytes.fromhex("17 3b 3a 1d 2f e8 07 f2"))
        for value in (-1, 409.5, math.nan, math.inf, "60"):
            with self.assertRaises(ValueError):
                speed_payload(value)
        for value in (-1, 16383.75, math.nan, math.inf, None):
            with self.assertRaises(ValueError):
                rpm_payload(value)
        for value in (datetime(1999, 12, 31), datetime(2100, 1, 1), None):
            with self.assertRaises(ValueError):
                clock_payload(value)
        for message_id in (0, 401, None):
            with self.assertRaises(ValueError):
                check_control_payload(message_id, True)
        with self.assertRaises(ValueError):
            check_control_payload(42, True, 16)
        with self.assertRaises(ValueError):
            engine_payload(207, 90, 2)

    def test_transmission_wire_values_and_valid_combinations(self):
        for selector, expected in (("P", "e1"), ("R", "d2"), ("N", "b4"), ("D", "78")):
            self.assertEqual(transmission_payload(selector), bytes.fromhex(f"{expected} 0f 00 00 f0 00"))
        self.assertEqual(transmission_payload("D", "Sport", 6), bytes.fromhex("78 af 00 00 f1 00"))
        self.assertEqual(transmission_payload("D", "Manual", 1), bytes.fromhex("78 5f 00 00 f2 00"))
        self.assertEqual(transmission_payload("D", "Manual", 6), bytes.fromhex("78 af 00 00 f2 00"))
        self.assertEqual(transmission_payload("D", "Drive", 3), bytes.fromhex("78 7f 00 00 f0 00"))
        self.assertEqual(transmission_payload("D", "Drive", 7), bytes.fromhex("78 bf 00 00 f0 00"))
        self.assertEqual(transmission_payload("D", "Drive", 11), bytes.fromhex("78 ff 00 00 f0 00"))
        self.assertEqual(transmission_payload("R", "Manual", 6), bytes.fromhex("d2 0f 00 00 f0 00"))
        for selector, program, gear in (("X", "Drive", 0), ("P", "X", 0), ("D", "Manual", 0), ("D", "Drive", 12)):
            with self.assertRaises(ValueError):
                transmission_payload(selector, program, gear)

    def test_transmission_alive_and_deadline_survive_parameter_edits(self):
        source = self.engine.can_source_state(14)
        phases = [self.engine.can_source_state(index)["next_cycle"] for index in (8, 9, 10, 14)]
        self.assertEqual(len(set(phases)), 4)
        while self.engine.state()["cycles"] < 3 * INPUT_INTERVAL:
            self.assertTrue(self.engine.run(100000), self.engine.error())
        source = self.engine.can_source_state(14)
        self.assertGreater(source["emitted"], 0)
        self.assertEqual(source["data"][3], source["emitted"] * 16 % 240)
        paused = self.engine.state()
        self.inputs.selector = "D"
        self.inputs.program = "Manual"
        self.inputs.gear = 6
        self.inputs.update_transmission()
        updated = self.engine.can_source_state(14)
        self.assertEqual(updated["next_cycle"], source["next_cycle"])
        self.assertEqual(updated["data"][3], source["data"][3])
        self.assertEqual(updated["data"][0:3], bytes.fromhex("78 af 00"))
        self.assertEqual(updated["data"][4:], bytes.fromhex("f2 00"))
        self.assertEqual(self.engine.state(), paused)
        self.assertTrue(self.engine.can_repeat_state()["enabled"])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        path = Path(self.directory.name) / "loop.bin"
        image = bytearray(b"\xff" * 393216)
        image[0x5A000:0x5A002] = b"\x60\xfe"
        path.write_bytes(image)
        self.engine = Engine()
        self.addCleanup(self.engine.close)
        self.engine.load(path)
        self.inputs = CanPresets(self.engine)
        self.inputs.reset()

    def test_sources_are_staggered_and_counters_advance_once_per_emission(self):
        self.inputs.injection = 250
        self.inputs.rpm = 2000
        self.inputs.update_powertrain()
        self.inputs.set_slots([CheckSlot(message, True) for message in (42, 27, 39, 213, 275, 31, 164, 81)])
        phases = [self.engine.can_source_state(index)["next_cycle"] for index in range(11)]
        self.assertEqual(len(set(phases)), 11)
        self.assertTrue(all(cycle % 50000 == 25000 for cycle in phases))
        before = self.engine.state()
        self.inputs.advance()
        self.assertEqual(self.engine.state(), before)
        self.assertEqual(self.engine.can_events(), [])
        while self.engine.state()["cycles"] < 3 * INPUT_INTERVAL:
            self.inputs.advance()
            self.assertTrue(self.engine.run(100000), self.engine.error())
        fuel = self.engine.can_source_state(10)
        self.assertEqual(int.from_bytes(fuel["data"][4:6], "little"), fuel["emitted"] * 250 % 65535)
        self.assertEqual(fuel["data"][2] & 15, fuel["emitted"] % 15)
        self.assertEqual(fuel["data"][2] >> 4, 2)
        deadline = fuel["next_cycle"]
        self.inputs.coolant = 100
        self.inputs.injection = 500
        self.inputs.update_powertrain()
        updated = self.engine.can_source_state(10)
        self.assertEqual(updated["next_cycle"], deadline)
        self.assertEqual(updated["data"][4:6], fuel["data"][4:6])
        self.assertEqual(updated["data"][0], 148)

    def test_duplicate_slots_remain_active_until_the_last_request_is_removed(self):
        slots = [CheckSlot(42, True), CheckSlot(42, True)] + [CheckSlot()] * 6
        self.inputs.set_slots(slots)
        self.assertEqual(len(self.inputs.assignments), 1)
        source = self.inputs.assignments[42]
        slots[0] = CheckSlot(42, False)
        self.inputs.set_slots(slots)
        self.assertEqual(self.engine.can_source_state(source)["data"][3], 0x29)
        slots[1] = CheckSlot(42, False)
        self.inputs.set_slots(slots)
        self.assertEqual(self.engine.can_source_state(source)["data"][3], 0x28)
        self.assertTrue(self.engine.can_source_state(source)["flags"] & 4)
        self.assertTrue(self.engine.can_repeat_state()["enabled"])

    def test_source_bounds_and_snapshots_do_not_clock_the_cpu(self):
        before = self.engine.state()
        for source in (-1, 16):
            with self.assertRaises(ValueError):
                self.engine.can_source_state(source)
            with self.assertRaises(ValueError):
                self.engine.stop_can_source(source)
        with self.assertRaises(ValueError):
            self.engine.set_can_source(0, 0x800, b"", 1000)
        with self.assertRaises(ValueError):
            self.engine.set_can_source(0, 0x100, bytes(9), 1000)
        with self.assertRaises(RuntimeError):
            self.engine.set_can_counter(10, 0, 7, 0xFFFF, 1, 65535)
        with self.assertRaises(RuntimeError):
            self.engine.set_can_counter_fraction(10, 0, 4, 0xFFFF, 1, 0, 65536)
        with self.assertRaises(ValueError):
            self.engine.set_can_counter_fraction(10, 0, 4, 0xFFFF, -1, 360000, 65536)
        self.assertEqual(self.engine.state(), before)


if __name__ == "__main__":
    unittest.main()
