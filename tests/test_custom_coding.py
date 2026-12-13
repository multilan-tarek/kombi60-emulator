"""Custom record validation, partial masks and firmware capability boundaries."""

import unittest
from dataclasses import replace
from functools import reduce
from operator import xor
from types import SimpleNamespace
from unittest.mock import Mock, patch

from ui.coding import (
    BLOCKS,
    CUSTOM_BLOCK,
    _read_coding,
    _write_coding,
    format_nettodat,
    merge_block,
    parse_nettodat,
    write_coding,
)
from ui.custom_coding import (
    CUSTOM_CODING_DID,
    CUSTOM_CODING_LENGTH,
    CUSTOM_CODING_RAM,
    DEFAULT_RECORD,
    ENGINE_TYPES,
    TRANSMISSION_TYPES,
    CustomCoding,
    custom_coding_masks,
    custom_coding_record_valid,
    decode_custom_coding,
    encode_custom_coding,
    format_custom_coding,
)
from ui.firmware import FIRMWARES, GEN1_SHA256, GEN2_SHA256


class CustomRecordTests(unittest.TestCase):
    def test_default_and_stable_enum_values(self):
        self.assertEqual((CUSTOM_CODING_DID, CUSTOM_CODING_LENGTH, CUSTOM_CODING_RAM), (0x3F00, 7, 0x2F80))
        self.assertEqual(ENGINE_TYPES, {"none": 0, "dde509": 1})
        self.assertEqual(TRANSMISSION_TYPES, {"none": 0, "gke194": 1})
        self.assertEqual(DEFAULT_RECORD, bytes.fromhex("45 43 01 00 00 07 00"))
        self.assertEqual(encode_custom_coding(), DEFAULT_RECORD)
        self.assertEqual(decode_custom_coding(DEFAULT_RECORD), CustomCoding())

    def test_codec_retains_reserved_data_and_unknown_flag_bits(self):
        values = CustomCoding(engine=1, transmission=1, flags=0xE7, reserved=0xA5)
        record = encode_custom_coding(values)
        self.assertEqual(reduce(xor, record), 0)
        self.assertEqual(decode_custom_coding(record), values)

    def test_codec_rejects_bad_length_markers_checksum_and_unknown_ecus(self):
        invalid = [DEFAULT_RECORD[:-1], DEFAULT_RECORD + b"\x00", DEFAULT_RECORD[:-1] + b"\x01"]
        for offset, value in ((1, 0x44), (2, 2), (3, 2), (4, 2)):
            record = bytearray(DEFAULT_RECORD)
            record[offset] = value
            record[0] = reduce(xor, record[1:], 0)
            invalid.append(record)
        for record in invalid:
            with self.subTest(record=record), self.assertRaises(ValueError):
                decode_custom_coding(record)
        for values in (
            CustomCoding(engine=2),
            CustomCoding(transmission=2),
            CustomCoding(engine=True),
            CustomCoding(flags=256),
            CustomCoding(reserved=-1),
        ):
            with self.subTest(values=values), self.assertRaises(ValueError):
                encode_custom_coding(values)

    def test_partial_update_preserves_other_options_flags_and_reserved_byte(self):
        original = encode_custom_coding(CustomCoding(engine=1, transmission=1, flags=0xE7, reserved=0xA5))
        entries = parse_nettodat(format_custom_coding(coolant=False))
        self.assertEqual([(entry.address & 0xFF, entry.mask) for entry in entries], [(1, 0xFF), (2, 0xFF), (5, 2)])
        updated = merge_block(CUSTOM_BLOCK, original, entries)
        self.assertEqual(
            decode_custom_coding(updated), CustomCoding(engine=1, transmission=1, flags=0xE5, reserved=0xA5)
        )
        self.assertEqual(
            original, encode_custom_coding(CustomCoding(engine=1, transmission=1, flags=0xE7, reserved=0xA5))
        )

    def test_masks_reject_unknown_names_numbers_and_nonboolean_switches(self):
        for arguments in (
            {},
            {"engine": "DDE509"},
            {"engine": 2},
            {"transmission": "gke999"},
            {"transmission": 2},
            {"coolant": 1},
            {"gear_frame": "on"},
        ):
            with self.subTest(arguments=arguments), self.assertRaises(ValueError):
                custom_coding_masks(**arguments)

    def test_merge_rejects_unknown_ecu_value(self):
        for offset in (3, 4):
            entries = parse_nettodat(f"M {0x3F0000 + offset:08X},0001,FF,02\r\n")
            with self.subTest(offset=offset), self.assertRaisesRegex(ValueError, "Unknown .* ECU"):
                merge_block(CUSTOM_BLOCK, DEFAULT_RECORD, entries)

    def test_partial_update_initializes_erased_or_invalid_record_from_defaults(self):
        original = encode_custom_coding(CustomCoding(engine=1, transmission=1, flags=0xE7, reserved=0xA5))
        invalid = [b"\xff" * 7]
        for offset, value in ((1, 0x44), (2, 2)):
            record = bytearray(original)
            record[offset] = value
            record[0] = reduce(xor, record[1:], 0)
            invalid.append(bytes(record))
        invalid.append(bytes([original[0] ^ 1]) + original[1:])
        entries = parse_nettodat(format_custom_coding(transmission="gke194"))
        expected = encode_custom_coding(CustomCoding(transmission=1))
        for record in invalid:
            with self.subTest(record=record):
                self.assertFalse(custom_coding_record_valid(record))
                self.assertEqual(merge_block(CUSTOM_BLOCK, record, entries), expected)

    def test_partial_update_preserves_unselected_future_ecu_values(self):
        original = bytearray(encode_custom_coding(CustomCoding(flags=0xE7, reserved=0xA5)))
        original[3:5] = b"\x02\x7e"
        original[0] = reduce(xor, original[1:], 0)
        self.assertTrue(custom_coding_record_valid(original))
        entries = parse_nettodat(format_custom_coding(coolant=False))
        updated = merge_block(CUSTOM_BLOCK, original, entries)
        self.assertEqual(updated[1:5], bytes(original[1:5]))
        self.assertEqual(updated[5:], b"\xe5\xa5")
        self.assertTrue(custom_coding_record_valid(updated))
        entries = parse_nettodat(format_custom_coding(transmission="gke194"))
        updated = merge_block(CUSTOM_BLOCK, original, entries)
        self.assertEqual(updated[3:], b"\x02\x01\xe7\xa5")
        self.assertTrue(custom_coding_record_valid(updated))

    def test_complete_unchanged_erased_trace_roundtrips_without_initialization(self):
        blocks = {block.did: bytes(block.length) for block in BLOCKS}
        blocks[CUSTOM_CODING_DID] = b"\xff" * 7
        entries = parse_nettodat(format_nettodat(blocks))
        custom_entries = (entry for entry in entries if entry.address >> 8 == CUSTOM_CODING_DID)
        self.assertEqual(merge_block(CUSTOM_BLOCK, blocks[CUSTOM_CODING_DID], custom_entries), b"\xff" * 7)
        partial = parse_nettodat(format_custom_coding(transmission="gke194"))
        self.assertEqual(
            merge_block(CUSTOM_BLOCK, b"\xff" * 7, partial), encode_custom_coding(CustomCoding(transmission=1))
        )

    def test_full_trace_retains_unchanged_future_ecus_when_flags_change(self):
        original = bytearray(encode_custom_coding(CustomCoding(flags=0xE7, reserved=0xA5)))
        original[3:5] = b"\x02\x7e"
        original[0] = reduce(xor, original[1:], 0)
        for flags in (0xE7, 0xE5):
            requested = original.copy()
            requested[5] = flags
            text = "B 003F0000,0007," + ",".join(f"{byte:02X}" for byte in requested)
            updated = merge_block(CUSTOM_BLOCK, original, parse_nettodat(text))
            with self.subTest(flags=flags):
                self.assertEqual(updated[1:5], bytes(original[1:5]))
                self.assertEqual(updated[5:], bytes([flags, 0xA5]))
                self.assertTrue(custom_coding_record_valid(updated))


class CustomTransferTests(unittest.TestCase):
    def test_custom_write_is_rejected_before_bus_or_diagnostic_access(self):
        custom_entries = parse_nettodat(format_custom_coding(coolant=False))
        for firmware in (
            None,
            FIRMWARES[GEN1_SHA256],
            FIRMWARES[GEN2_SHA256],
            replace(FIRMWARES[GEN2_SHA256], persistent_pages=True),
        ):
            for entries in (custom_entries, (*parse_nettodat("M 00300001,0001,01,01\n"), *custom_entries)):
                for operation in (write_coding, lambda engine, entries: _write_coding(engine, entries, None)):
                    with self.subTest(firmware=firmware, operation=operation, entries=entries):
                        engine = SimpleNamespace(
                            firmware=firmware,
                            eeprom_state=Mock(return_value={"loaded": True}),
                            can_source_state=Mock(side_effect=AssertionError("CAN accessed")),
                            set_eeprom_writable=Mock(),
                        )
                        with (
                            patch("ui.coding.DiagnosticLink") as link,
                            self.assertRaisesRegex(ValueError, "does not support custom"),
                        ):
                            list(operation(engine, iter(entries)))
                        link.assert_not_called()
                        engine.can_source_state.assert_not_called()
                        engine.set_eeprom_writable.assert_not_called()

    def test_catalog_reads_sixteenth_record_only_for_new_capability(self):
        for custom in (False, True):
            seen = []

            class RecordingLink:
                def __init__(self, ignored):
                    pass

                def prepare(self):
                    yield from ()

                def read_block(self, block):
                    seen.append(block)
                    yield from ()
                    return DEFAULT_RECORD if block is CUSTOM_BLOCK else bytes(block.length)

            engine = SimpleNamespace(firmware=replace(FIRMWARES[GEN2_SHA256], custom_coding=custom))
            progress = Mock()
            with patch("ui.coding.DiagnosticLink", RecordingLink):
                result = _read_coding(engine, progress)
                with self.assertRaises(StopIteration) as finished:
                    next(result)
            expected = (*BLOCKS, CUSTOM_BLOCK) if custom else BLOCKS
            self.assertEqual(tuple(seen), expected)
            self.assertEqual(set(finished.exception.value), {block.did for block in expected})
            progress.assert_called_with(len(expected), len(expected))


if __name__ == "__main__":
    unittest.main()
