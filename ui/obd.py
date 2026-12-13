"""BMW-FAST byte framing and a cooperative gateway to the original firmware."""

import socket
import time
from collections import deque
from dataclasses import dataclass

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 6801
MAX_PDU_LENGTH = 255
CAN_REQUEST_GAP = 500_000
CAN_FRAME_GAP = 40_000
CAN_RESPONSE_TIMEOUT = 20_000_000
CAN_PENDING_TIMEOUT = 3_000_000_000


@dataclass(frozen=True)
class FastTelegram:
    target: int
    source: int
    payload: bytes


def encode_fast(telegram):
    payload = bytes(telegram.payload)
    if not 0 <= telegram.target <= 0xFF or not 0 <= telegram.source <= 0xFF:
        raise ValueError("BMW-FAST addresses must fit one byte")
    if not 1 <= len(payload) <= MAX_PDU_LENGTH:
        raise ValueError("BMW-FAST PDU must contain 1..255 bytes")
    if len(payload) <= 0x3F:
        header = bytes((0x80 | len(payload), telegram.target, telegram.source))
    else:
        header = bytes((0x80, telegram.target, telegram.source, len(payload)))
    packet = header + payload
    return packet + bytes((sum(packet) & 0xFF,))


class FastStream:
    """Keep TCP packet boundaries separate from BMW-FAST telegram boundaries."""

    def __init__(self):
        self.buffer = bytearray()

    def feed(self, data):
        self.buffer.extend(data)
        telegrams = []
        while self.buffer:
            if self.buffer[0] & 0xC0 != 0x80:
                raise ValueError("Expected a physically addressed BMW-FAST header")
            if len(self.buffer) < 3:
                break
            length = self.buffer[0] & 0x3F
            offset = 3
            if length == 0:
                if len(self.buffer) < 4:
                    break
                length = self.buffer[3]
                offset = 4
                if length == 0:
                    raise ValueError("Two-byte BMW-FAST lengths exceed this cluster transport")
            end = offset + length + 1
            if len(self.buffer) < end:
                break
            packet = self.buffer[:end]
            if sum(packet[:-1]) & 0xFF != packet[-1]:
                raise ValueError("BMW-FAST checksum mismatch")
            telegrams.append(FastTelegram(packet[1], packet[2], bytes(packet[offset:-1])))
            del self.buffer[:end]
        return telegrams


class FastClient:
    """A job-independent client; ECU negative responses remain ordinary bytes."""

    def __init__(self, host=DEFAULT_HOST, port=DEFAULT_PORT, timeout=30.0):
        self.socket = socket.create_connection((host, port), timeout=timeout)
        self.timeout = timeout
        self.stream = FastStream()
        self.received = deque()

    def close(self):
        self.socket.close()

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()

    def receive(self):
        while not self.received:
            data = self.socket.recv(4096)
            if not data:
                raise ConnectionError("The emulator closed the OBD connection")
            self.received.extend(self.stream.feed(data))
        return self.received.popleft()

    def request(self, payload, target=0x60, source=0xF1, pending=None):
        payload = bytes(payload)
        self.socket.sendall(encode_fast(FastTelegram(target, source, payload)))
        deadline = time.monotonic() + self.timeout
        try:
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("The ECU response timed out")
                self.socket.settimeout(remaining)
                telegram = self.receive()
                if telegram.target != source or telegram.source != target:
                    raise RuntimeError("Unexpected BMW-FAST response address")
                if telegram.payload == bytes((0x7F, payload[0], 0x78)):
                    if pending is not None:
                        pending(telegram.payload)
                    continue
                return telegram.payload
        finally:
            self.socket.settimeout(self.timeout)


class FirmwareGateway:
    """Call feed, poll and drain on the same thread that owns the native engine.

    poll never clocks the CPU. The normal GUI execution timer advances it between
    polls. No identification, session, coding or flashing job is injected here.
    """

    def __init__(self, engine):
        self.engine = engine
        self.controller = 1 if engine.chip == "M90F394H" else 0
        self.stream = FastStream()
        self.requests = deque()
        self.output = bytearray()
        self.operation = None
        self.cursor = engine.can_event_count(self.controller)
        self.frames = deque()
        self.response_seen = False
        self.wall_deadline = 0
        self.last_error = ""

    def feed(self, data):
        telegrams = self.stream.feed(data)
        if len(self.requests) + len(telegrams) > 16:
            raise RuntimeError("Too many queued OBD requests")
        self.requests.extend(telegrams)

    def poll(self):
        if self.operation is None and self.requests:
            self.operation = self._exchange(self.requests.popleft())
        if self.operation is None:
            return
        while True:
            try:
                response = next(self.operation)
            except StopIteration:
                self.operation = None
                return
            except TimeoutError as error:
                # An adapter reports silence to the caller; it does not manufacture an ECU response.
                self.operation = None
                self.frames.clear()
                self.last_error = str(error)
                return
            if response is None:
                return
            self.output.extend(encode_fast(response))
            self.last_error = ""

    def drain(self):
        data = bytes(self.output)
        self.output.clear()
        return data

    def _cycles(self):
        return self.engine.state()["cycles"]

    def _pause(self, cycles=CAN_FRAME_GAP):
        deadline = self._cycles() + cycles
        while self._cycles() < deadline:
            yield

    def _send(self, request, payload):
        data = (bytes((request.target,)) + payload).ljust(8, b"\xff")
        if len(data) > 8:
            raise ValueError("Diagnostic CAN frame exceeds eight bytes")
        result = self.engine.inject_can(0x600 | request.source, data, controller=self.controller)
        if result["status"] != 0:
            raise RuntimeError("Firmware CAN diagnostics are not ready")

    def _frame(self, request, deadline):
        while self._cycles() < deadline:
            if time.monotonic() >= self.wall_deadline:
                raise TimeoutError("The firmware diagnostic response timed out")
            if self.frames:
                return self.frames.popleft()
            batch = self.engine.can_events_since(self.cursor, controller=self.controller, limit=4096)
            self.cursor = batch["next_sequence"]
            if batch["lost"] or batch["reset"]:
                raise RuntimeError("Diagnostic CAN capture was interrupted")
            for event in batch["events"]:
                if event["status"] != 3 or event["identifier"] != (0x600 | request.target):
                    continue
                data = event["data"]
                if event["flags"] != 0 or len(data) != 8:
                    raise RuntimeError("Invalid diagnostic CAN reply")
                if data[0] == request.source:
                    self.frames.append(data[1:])
            if not self.frames:
                yield
        raise TimeoutError("The firmware diagnostic response timed out")

    def _flow_control(self, request, deadline):
        while True:
            frame = yield from self._frame(request, deadline)
            if frame[0] == 0x31:
                continue
            if frame[0] != 0x30 or frame[2] not in (0x00, 0x02):
                raise RuntimeError(f"Unsupported firmware flow control: {frame.hex(' ').upper()}")
            # The original FC completion callback runs after the visible TX event.
            yield from self._pause()
            return frame[1]

    def _exchange(self, request):
        yield from self._pause(CAN_REQUEST_GAP)
        self.cursor = self.engine.can_event_count(self.controller)
        self.frames.clear()
        deadline = self._cycles() + CAN_RESPONSE_TIMEOUT
        self.wall_deadline = time.monotonic() + (3 if self.response_seen else 30)
        pdu = request.payload
        if len(pdu) <= 6:
            self._send(request, bytes((len(pdu),)) + pdu)
        else:
            self._send(request, bytes((0x10, len(pdu))) + pdu[:5])
            block_size = yield from self._flow_control(request, deadline)
            offset = 5
            sequence = 1
            block_count = 0
            while offset < len(pdu):
                self._send(request, bytes((0x20 | sequence,)) + pdu[offset : offset + 6])
                offset += 6
                sequence = (sequence + 1) & 0x0F
                block_count += 1
                yield from self._pause()
                if offset < len(pdu) and block_size and block_count == block_size:
                    block_size = yield from self._flow_control(request, deadline)
                    block_count = 0

        while True:
            frame = yield from self._frame(request, deadline)
            kind = frame[0] >> 4
            if kind == 0:
                length = frame[0] & 0x0F
                if not 1 <= length <= 6:
                    raise RuntimeError("Invalid diagnostic single-frame length")
                response = frame[1 : 1 + length]
            elif kind == 1:
                length = ((frame[0] & 0x0F) << 8) | frame[1]
                if not 7 <= length <= MAX_PDU_LENGTH:
                    raise RuntimeError("Invalid diagnostic segmented length")
                response = bytearray(frame[2:])
                yield from self._pause()
                self._send(request, b"\x30\x00\x02")
                sequence = 1
                while len(response) < length:
                    part = yield from self._frame(request, deadline)
                    if part[0] != (0x20 | sequence):
                        raise RuntimeError("Diagnostic sequence number mismatch")
                    response.extend(part[1 : 1 + min(6, length - len(response))])
                    sequence = (sequence + 1) & 0x0F
                response = bytes(response)
            else:
                raise RuntimeError("Unexpected diagnostic reply type")
            yield FastTelegram(request.source, request.target, bytes(response))
            self.response_seen = True
            if response != bytes((0x7F, pdu[0], 0x78)):
                return
            deadline = self._cycles() + CAN_PENDING_TIMEOUT
            self.wall_deadline = time.monotonic() + 150


class LoopbackServer:
    """Nonblocking socket pump; call poll from the native engine's owner thread."""

    def __init__(self, engine, port=DEFAULT_PORT):
        self.engine = engine
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.listener.bind((DEFAULT_HOST, port))
            self.listener.listen(1)
            self.listener.setblocking(False)
        except BaseException:
            self.listener.close()
            raise
        self.port = self.listener.getsockname()[1]
        self.connection = None
        self.gateway = None
        self.output = bytearray()
        self.last_error = ""

    def disconnect(self):
        if self.connection is not None:
            self.connection.close()
        self.connection = None
        self.gateway = None
        self.output.clear()

    def close(self):
        self.disconnect()
        self.listener.close()

    def poll(self):
        if self.connection is None:
            try:
                connection, _ = self.listener.accept()
            except BlockingIOError:
                connection = None
            if connection is not None:
                connection.setblocking(False)
                self.connection = connection
                self.gateway = FirmwareGateway(self.engine)
                self.last_error = ""
        if self.connection is None:
            return
        try:
            try:
                data = self.connection.recv(4096)
            except BlockingIOError:
                data = None
            if data == b"":
                self.disconnect()
                return
            if data:
                self.gateway.feed(data)
            self.gateway.poll()
            self.output.extend(self.gateway.drain())
            if self.output:
                try:
                    count = self.connection.send(self.output)
                except BlockingIOError:
                    count = 0
                del self.output[:count]
        except (OSError, RuntimeError, TimeoutError, ValueError) as error:
            self.last_error = str(error)
            self.disconnect()
