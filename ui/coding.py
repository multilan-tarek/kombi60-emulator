"""C06 NETTODAT files and diagnostic transfers to the emulated CAN1 controller."""

import re
from collections import deque
from contextlib import contextmanager
from dataclasses import dataclass
from functools import reduce
from operator import xor

from .custom_coding import (
    CUSTOM_CODING_DID,
    CUSTOM_CODING_LENGTH,
    DEFAULT_RECORD,
    ENGINE_OFFSET,
    ENGINE_TYPES,
    TRANSMISSION_OFFSET,
    TRANSMISSION_TYPES,
    custom_coding_record_valid,
)
from .firmware import GEN1_SHA256

FIRMWARE_SHA256 = GEN1_SHA256


@dataclass(frozen=True)
class CodingBlock:
    did: int
    length: int
    checksum: bool = True


BLOCKS = (
    CodingBlock(0x3000, 18),
    CodingBlock(0x3001, 51),
    CodingBlock(0x3002, 9),
    CodingBlock(0x3003, 2),
    CodingBlock(0x3004, 12),
    CodingBlock(0x3005, 19),
    CodingBlock(0x3006, 30),
    CodingBlock(0x3007, 6),
    CodingBlock(0x3008, 20),
    CodingBlock(0x3009, 32),
    CodingBlock(0x300A, 7),
    CodingBlock(0x3106, 45),
    CodingBlock(0x3C03, 5, False),
    CodingBlock(0x3C04, 4, False),
    CodingBlock(0x3C0F, 4),
)
CUSTOM_BLOCK = CodingBlock(CUSTOM_CODING_DID, CUSTOM_CODING_LENGTH)
BLOCK_BY_DID = {block.did: block for block in (*BLOCKS, CUSTOM_BLOCK)}
RECORD_PATTERN = re.compile(r"([BM]) ([0-9A-Fa-f]{8}),([0-9A-Fa-f]{4}),([0-9A-Fa-f,]+)")


@dataclass(frozen=True)
class NettoEntry:
    address: int
    mask: int
    value: int


def parse_nettodat(text):
    entries = {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        match = RECORD_PATTERN.fullmatch(line)
        if match is None:
            raise ValueError(f"Invalid NETTODAT record on line {number}")
        kind, address, count, values = match.groups()
        address = int(address, 16)
        count = int(count, 16)
        tokens = values.split(",")
        if not tokens or any(len(token) != 2 for token in tokens):
            raise ValueError(f"C06 requires byte records on line {number}")
        if not 1 <= count <= (16 if kind == "B" else 8) or len(tokens) != count * (1 if kind == "B" else 2):
            raise ValueError(f"Invalid NETTODAT length on line {number}")
        values = [int(token, 16) for token in tokens]
        for offset in range(count):
            mask, value = (0xFF, values[offset]) if kind == "B" else values[offset * 2 : offset * 2 + 2]
            current_address = address + offset
            block = BLOCK_BY_DID.get(current_address >> 8)
            if block is None or (current_address & 0xFF) >= block.length:
                raise ValueError(f"Address {current_address:08X} is outside C06 coding")
            previous = entries.get(current_address)
            if previous is not None:
                if (previous.value ^ value) & previous.mask & mask:
                    raise ValueError(f"Conflicting values at {current_address:08X}")
                value = (previous.value & previous.mask) | (value & mask)
                mask |= previous.mask
            entries[current_address] = NettoEntry(current_address, mask, value & mask)
    if not entries:
        raise ValueError("NETTODAT file is empty")
    return tuple(entries[address] for address in sorted(entries))


def format_nettodat(blocks):
    lines = []
    catalog = (*BLOCKS, CUSTOM_BLOCK) if CUSTOM_CODING_DID in blocks else BLOCKS
    for block in catalog:
        data = bytes(blocks[block.did])
        if len(data) != block.length:
            raise ValueError(f"Invalid length for coding block {block.did:04X}")
        for offset in range(0, len(data), 16):
            part = data[offset : offset + 16]
            values = ",".join(f"{byte:02X}" for byte in part)
            lines.append(f"B {(block.did << 8) | offset:08X},{len(part):04X},{values}")
    return "\r\n".join(lines) + "\r\n"


def merge_block(block, original, entries):
    data = bytearray(original)
    if len(data) != block.length:
        raise ValueError(f"Invalid length for coding block {block.did:04X}")
    entries = tuple(entries)
    for entry in entries:
        if entry.address >> 8 != block.did or not 0 <= (entry.address & 0xFF) < block.length:
            raise ValueError("NETTODAT entry does not belong to this block")
    original_valid = custom_coding_record_valid(data) if block.did == CUSTOM_CODING_DID else False
    if block.did == CUSTOM_CODING_DID:
        covered = {entry.address & 0xFF for entry in entries if entry.mask == 0xFF}
        # A complete raw trace also preserves an unchanged erased or invalid record.
        if len(covered) == block.length and all(
            ((entry.value ^ data[entry.address & 0xFF]) & entry.mask) == 0 for entry in entries
        ):
            return bytes(data)
    if block.did == CUSTOM_CODING_DID and not original_valid:
        data = bytearray(DEFAULT_RECORD)
    selected_offsets = set()
    for entry in entries:
        offset = entry.address & 0xFF
        data[offset] = (data[offset] & (~entry.mask & 0xFF)) | (entry.value & entry.mask)
        if entry.mask:
            selected_offsets.add(offset)
    if block.checksum:
        data[0] = reduce(xor, data[1:], 0)
    if block.did == CUSTOM_CODING_DID:
        if not custom_coding_record_valid(data):
            raise ValueError("Invalid custom coding record")
        for offset, choices, name in (
            (ENGINE_OFFSET, ENGINE_TYPES, "engine ECU"),
            (TRANSMISSION_OFFSET, TRANSMISSION_TYPES, "transmission ECU"),
        ):
            if (
                offset in selected_offsets
                and data[offset] not in choices.values()
                and (not original_valid or data[offset] != original[offset])
            ):
                raise ValueError(f"Unknown {name} value: {data[offset]}")
    return bytes(data)


class DiagnosticLink:
    """Yield while waiting; the caller advances the CPU between iterations."""

    def __init__(self, engine):
        self.engine = engine
        self.controller = engine.firmware.diagnostic_controller if engine.firmware else 1
        self.cursor = engine.can_event_count(self.controller)
        self.frames = deque()

    def cycles(self):
        return self.engine.state()["cycles"]

    def pause(self, cycles=500_000):
        deadline = self.cycles() + cycles
        while self.cycles() < deadline:
            yield

    def send(self, payload):
        data = bytes([0x60]) + bytes(payload)
        if len(data) > 8:
            raise ValueError("Diagnostic CAN frame exceeds eight bytes")
        result = self.engine.inject_can(0x6F1, data.ljust(8, b"\xff"), controller=self.controller)
        if result["status"] != 0:
            raise RuntimeError("Firmware CAN diagnostics are not ready")

    def frame(self, deadline):
        while self.cycles() < deadline:
            if self.frames:
                return self.frames.popleft()
            batch = self.engine.can_events_since(self.cursor, controller=self.controller, limit=4096)
            self.cursor = batch["next_sequence"]
            if batch["lost"] or batch["reset"]:
                raise RuntimeError("Diagnostic CAN capture was interrupted")
            for event in batch["events"]:
                if event["status"] == 3 and event["identifier"] == 0x660 and event["flags"] == 0:
                    data = event["data"]
                    if len(data) != 8 or data[0] != 0xF1:
                        raise RuntimeError("Invalid diagnostic reply address or length")
                    self.frames.append(data[1:])
            if not self.frames:
                yield
        raise RuntimeError("Coding request timed out")

    def flow_control(self, deadline):
        while True:
            frame = yield from self.frame(deadline)
            if frame[0] == 0x31:
                continue
            if frame[0] != 0x30 or frame[2] != 0x02:
                raise RuntimeError("Unsupported diagnostic flow control")
            # The original FC completion callback runs after the visible TX event.
            yield from self.pause()
            return frame[1]

    def exchange(self, pdu):
        pdu = bytes(pdu)
        if not 1 <= len(pdu) <= 255:
            raise ValueError("Diagnostic PDU must contain 1..255 bytes")
        yield from self.pause()
        self.cursor = self.engine.can_event_count(self.controller)
        self.frames.clear()
        deadline = self.cycles() + 100_000_000
        if len(pdu) <= 6:
            self.send(bytes([len(pdu)]) + pdu)
        else:
            self.send(bytes([0x10, len(pdu)]) + pdu[:5])
            block_size = yield from self.flow_control(deadline)
            offset = 5
            sequence = 1
            block_count = 0
            while offset < len(pdu):
                self.send(bytes([0x20 | sequence]) + pdu[offset : offset + 6])
                offset += 6
                sequence = (sequence + 1) & 0x0F
                block_count += 1
                yield from self.pause()
                if offset < len(pdu) and block_size and block_count == block_size:
                    block_size = yield from self.flow_control(deadline)
                    block_count = 0
        while True:
            frame = yield from self.frame(deadline)
            kind = frame[0] >> 4
            if kind == 0:
                length = frame[0] & 0x0F
                if not 1 <= length <= 6:
                    raise RuntimeError("Invalid diagnostic single-frame length")
                response = frame[1 : 1 + length]
            elif kind == 1:
                length = ((frame[0] & 0x0F) << 8) | frame[1]
                if not 7 <= length <= 255:
                    raise RuntimeError("Invalid diagnostic segmented length")
                response = bytearray(frame[2:])
                yield from self.pause()
                self.send(b"\x30\x00\x02")
                sequence = 1
                while len(response) < length:
                    part = yield from self.frame(deadline)
                    if part[0] != (0x20 | sequence):
                        raise RuntimeError("Diagnostic sequence number mismatch")
                    response.extend(part[1 : 1 + min(6, length - len(response))])
                    sequence = (sequence + 1) & 0x0F
                response = bytes(response)
            else:
                raise RuntimeError("Unexpected diagnostic reply type")
            if response[:2] == bytes([0x7F, pdu[0]]):
                if len(response) == 3 and response[2] == 0x78:
                    continue
                code = response[2] if len(response) > 2 else 0
                raise RuntimeError(f"Coding request {pdu[0]:02X} failed (NRC {code:02X})")
            if response[0] != pdu[0] + 0x40:
                raise RuntimeError("Unexpected diagnostic response service")
            return bytes(response)

    def prepare(self):
        while self.engine.state()["instructions"] < 3_000_000:
            yield
        response = yield from self.exchange(b"\x1a\x9b")
        if response != b"\x5a\x9b\x06":
            raise RuntimeError("The loaded firmware does not use C06 coding")

    def read_block(self, block):
        did = block.did.to_bytes(2, "big")
        response = yield from self.exchange(b"\x22" + did)
        if response[:3] != b"\x62" + did or len(response) != block.length + 3:
            raise RuntimeError(f"Invalid read response for coding block {block.did:04X}")
        return response[3:]


@contextmanager
def coding_bus(engine):
    # Vehicle inputs share the diagnostic receive mailbox. Keep 130 running and retain source counters.
    sources = []
    for controller in range(2):
        for source in range(16):
            state = engine.can_source_state(source, controller=controller)
            if state["enabled"]:
                sources.append((controller, source, state))
                engine.stop_can_source(source, controller=controller)
    try:
        yield
    finally:
        now = engine.state()["cycles"]
        for controller, source, state in sources:
            engine.set_can_source(
                source,
                state["identifier"],
                state["data"],
                state["interval"],
                (state["next_cycle"] - now) % state["interval"],
                controller=controller,
                stop_on_receive=bool(state["flags"] & 4),
            )


def read_coding(engine, progress=None):
    if not engine.eeprom_state()["loaded"]:
        raise ValueError("Open firmware and EEPROM files first")
    with coding_bus(engine):
        return (yield from _read_coding(engine, progress))


def _read_coding(engine, progress):
    link = DiagnosticLink(engine)
    yield from link.prepare()
    result = {}
    blocks = (*BLOCKS, CUSTOM_BLOCK) if getattr(engine.firmware, "custom_coding", False) else BLOCKS
    for index, block in enumerate(blocks):
        result[block.did] = yield from link.read_block(block)
        if progress:
            progress(index + 1, len(blocks))
    return result


def write_coding(engine, entries, progress=None):
    if not engine.eeprom_state()["loaded"]:
        raise ValueError("Open firmware and EEPROM files first")
    entries = tuple(entries)
    _check_custom_coding(engine, entries)
    with coding_bus(engine):
        return (yield from _write_coding(engine, entries, progress))


def _check_custom_coding(engine, entries):
    if any(entry.address >> 8 == CUSTOM_CODING_DID for entry in entries):
        if not getattr(engine.firmware, "custom_coding", False):
            raise ValueError("This firmware does not support custom coding")


def _write_coding(engine, entries, progress):
    entries = tuple(entries)
    _check_custom_coding(engine, entries)
    grouped = {}
    for entry in entries:
        did = entry.address >> 8
        block = BLOCK_BY_DID.get(did)
        if (
            block is None
            or entry.address & 0xFF >= block.length
            or not 0 <= entry.mask <= 0xFF
            or not 0 <= entry.value <= 0xFF
        ):
            raise ValueError("NETTODAT entry is outside C06 coding")
        grouped.setdefault(did, []).append(entry)
    if not grouped:
        raise ValueError("NETTODAT file is empty")
    link = DiagnosticLink(engine)
    yield from link.prepare()
    written = 0
    previous_writable = bool(engine.eeprom_state()["writable"])
    engine.set_eeprom_writable(True)
    try:
        for index, did in enumerate(sorted(grouped)):
            block = BLOCK_BY_DID[did]
            original = yield from link.read_block(block)
            updated = merge_block(block, original, grouped[did])
            if updated != original:
                encoded_did = did.to_bytes(2, "big")
                response = yield from link.exchange(b"\x2e" + encoded_did + updated)
                if response != b"\x6e" + encoded_did:
                    raise RuntimeError(f"Invalid write response for coding block {did:04X}")
                verified = yield from link.read_block(block)
                if verified != updated:
                    raise RuntimeError(f"Coding block {did:04X} failed readback")
                written += 1
            if progress:
                progress(index + 1, len(grouped))
        if written:
            before_reset = engine.state()["software_resets"]
            response = yield from link.exchange(b"\x11\x01")
            if response != b"\x51\x01":
                raise RuntimeError("Firmware coding reset was not acknowledged")
            deadline = link.cycles() + 100_000_000
            while engine.state()["software_resets"] == before_reset:
                if link.cycles() >= deadline:
                    raise RuntimeError("Firmware coding reset timed out")
                yield
            ready_after = engine.state()["instructions"] + 3_000_000
            while engine.state()["instructions"] < ready_after:
                yield
    except (RuntimeError, ValueError) as error:
        if written:
            raise RuntimeError(f"Writing stopped after {written} blocks: {error}") from error
        raise
    finally:
        engine.set_eeprom_writable(previous_writable)
    return written
