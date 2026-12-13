"""Typed ownership and buffer boundaries for the native emulator API."""

import ctypes
import os
import sys
from pathlib import Path

from .firmware import firmware_for_image

STATE_FIELDS = (
    "pc",
    "accumulator",
    "ps",
    "ssp",
    "usp",
    "dtb",
    "adb",
    "dpr",
    "instructions",
    "cycles",
    "io_reads",
    "io_writes",
    "rom_writes",
    "last_pc",
    "software_resets",
    "interrupts",
    "ei2os_transfers",
    "serial_bytes",
    "timer0_underflows",
    "timer1_underflows",
)


def find_library():
    configured = os.environ.get("CLUSTER_NATIVE_LIBRARY")
    if configured:
        return Path(configured)

    root = Path(__file__).resolve().parents[1]
    name = "libcluster_native.dylib" if sys.platform == "darwin" else "libcluster_native.so"
    for folder in (root / "build", root / "dist" / "lib", root / "build-qt"):
        candidate = folder / name
        if candidate.is_file():
            return candidate
    raise RuntimeError("Native core not found. Run cmake -S . -B build && cmake --build build first.")


class Engine:
    def __init__(self, library_path=None, profile="M90F394H"):
        self.library = ctypes.CDLL(str(library_path or find_library()))
        self.handle = None
        self.library.emu_api_version.argtypes = []
        self.library.emu_api_version.restype = ctypes.c_uint32
        if self.library.emu_api_version() != 17:
            raise RuntimeError("Native API version mismatch; rebuild the core.")
        self._bind_api()
        self.profile_index = None
        self.firmware = None
        self.select_profile(profile)

    def _bind_api(self):
        pointer = ctypes.c_void_p
        uint = ctypes.c_uint32
        wide = ctypes.c_uint64
        size = ctypes.c_size_t
        byte_pointer = ctypes.POINTER(ctypes.c_uint8)
        uint_pointer = ctypes.POINTER(uint)
        wide_pointer = ctypes.POINTER(ctypes.c_uint64)
        signatures = {
            "emu_api_version": ([], uint),
            "emu_create": ([uint], pointer),
            "emu_destroy": ([pointer], None),
            "emu_error": ([pointer], ctypes.c_char_p),
            "emu_load": ([pointer, ctypes.c_char_p], ctypes.c_int),
            "emu_eeprom_load": ([pointer, ctypes.c_char_p], ctypes.c_int),
            "emu_eeprom_state": ([pointer, wide_pointer, size], ctypes.c_int),
            "emu_eeprom_writable": ([pointer, uint], ctypes.c_int),
            "emu_eeprom_copy": ([pointer, byte_pointer, size], ctypes.c_int),
            "emu_reset": ([pointer], ctypes.c_int),
            "emu_run": ([pointer, uint, ctypes.c_int], ctypes.c_int),
            "emu_state": ([pointer, wide_pointer, size], ctypes.c_int),
            "emu_read_memory": ([pointer, uint, byte_pointer, size], ctypes.c_int),
            "emu_can_receive": (
                [pointer, uint, uint, uint, byte_pointer, size, uint_pointer, size],
                ctypes.c_int,
            ),
            "emu_can_events": ([pointer, uint, wide_pointer, size], size),
            "emu_can_event_count": ([pointer, uint], wide),
            "emu_can_events_since": (
                [pointer, uint, wide, wide_pointer, size, wide_pointer, size],
                size,
            ),
            "emu_can_repeat": (
                [pointer, uint, uint, uint, byte_pointer, size, wide],
                ctypes.c_int,
            ),
            "emu_can_repeat_stop": ([pointer, uint], ctypes.c_int),
            "emu_can_repeat_state": ([pointer, uint, wide_pointer, size], ctypes.c_int),
            "emu_can_source": (
                [pointer, uint, uint, uint, uint, byte_pointer, size, wide, wide],
                ctypes.c_int,
            ),
            "emu_can_source_stop": ([pointer, uint, uint], ctypes.c_int),
            "emu_can_source_counter": (
                [pointer, uint, uint, uint, uint, uint, uint, uint],
                ctypes.c_int,
            ),
            "emu_can_source_counter_fraction": (
                [pointer, uint, uint, uint, uint, uint, uint, uint, uint],
                ctypes.c_int,
            ),
            "emu_can_source_state": (
                [pointer, uint, uint, wide_pointer, size],
                ctypes.c_int,
            ),
            "emu_lcd_frame": (
                [pointer, byte_pointer, size, wide_pointer, size],
                ctypes.c_int,
            ),
            "emu_lcd_controller_state": (
                [pointer, uint, wide_pointer, size],
                ctypes.c_int,
            ),
            "emu_serial_output_state": ([pointer, wide_pointer, size], ctypes.c_int),
            "emu_button": ([pointer, uint, uint], ctypes.c_int),
            "emu_button_state": ([pointer, wide_pointer, size], ctypes.c_int),
            "emu_adc_input": ([pointer, uint, uint], ctypes.c_int),
            "emu_adc_state": ([pointer, wide_pointer, size], ctypes.c_int),
            "emu_ppg_state": ([pointer, uint, wide_pointer, size], ctypes.c_int),
            "emu_disassemble": ([pointer, uint, ctypes.c_char_p, size], uint),
            "emu_source_size": ([pointer, uint], size),
            "emu_bitmap": (
                [
                    pointer,
                    uint,
                    uint,
                    uint,
                    uint,
                    uint,
                    uint,
                    uint,
                    uint,
                    byte_pointer,
                    size,
                    wide_pointer,
                ],
                ctypes.c_int,
            ),
            "emu_events": ([pointer, uint_pointer, size], size),
            "emu_assets": ([pointer, uint_pointer, size], size),
            "emu_profile_count": ([], size),
            "emu_profile_chip": ([size], ctypes.c_char_p),
            "emu_profile_supported": ([size], ctypes.c_int),
        }
        for name, (arguments, result) in signatures.items():
            function = getattr(self.library, name)
            function.argtypes = arguments
            function.restype = result

    def select_profile(self, chip):
        profiles = self.profiles()
        index = next(
            (index for index, (name, supported) in enumerate(profiles) if name == chip and supported),
            None,
        )
        if index is None:
            raise ValueError(f"Unsupported chip profile: {chip}")
        if index == self.profile_index and self.handle:
            return
        candidate = self.library.emu_create(index)
        if not candidate:
            raise RuntimeError(f"Cannot create {chip} emulator")
        if self.handle:
            self.library.emu_destroy(self.handle)
        self.handle = candidate
        self.profile_index = index
        self.firmware = None

    @property
    def chip(self):
        return self.library.emu_profile_chip(self.profile_index).decode("ascii")

    def close(self):
        if self.handle:
            self.library.emu_destroy(self.handle)
            self.handle = None

    def _require_handle(self):
        if not self.handle:
            raise RuntimeError("Emulator is closed")

    def error(self):
        self._require_handle()
        return self.library.emu_error(self.handle).decode("utf-8", errors="replace")

    def load(self, path):
        self._require_handle()
        previously_persistent = self.firmware is not None and self.firmware.persistent_pages
        if self.library.emu_load(self.handle, os.fsencode(path)) != 0:
            raise RuntimeError(self.error())
        self.firmware = firmware_for_image(Path(path).read_bytes())
        if previously_persistent and (self.firmware is None or not self.firmware.persistent_pages):
            self.set_eeprom_writable(False)

    def load_files(self, firmware, eeprom, chip, expected_image):
        candidate = Engine(self.library._name, profile=chip)
        try:
            candidate.load(firmware)
            candidate.load_eeprom(eeprom)
            if candidate.eeprom_bytes() != expected_image or Path(eeprom).read_bytes() != expected_image:
                raise ValueError("EEPROM changed while opening; open the files again")
            previous = self.handle
            self.handle, candidate.handle = candidate.handle, previous
            self.profile_index = candidate.profile_index
            self.firmware = candidate.firmware
        finally:
            candidate.close()

    def reset(self):
        self._require_handle()
        if self.library.emu_reset(self.handle) != 0:
            raise RuntimeError(self.error())

    def load_eeprom(self, path=None):
        self._require_handle()
        if self.library.emu_eeprom_load(self.handle, os.fsencode(path) if path is not None else None) != 0:
            raise RuntimeError(self.error())
        if path is not None and self.firmware is not None and self.firmware.persistent_pages:
            self.set_eeprom_writable(True)

    def eeprom_state(self):
        self._require_handle()
        fields = (
            "loaded",
            "reads",
            "unsupported_commands",
            "blocked_writes",
            "writable",
        )
        values = (ctypes.c_uint64 * len(fields))()
        if self.library.emu_eeprom_state(self.handle, values, len(values)) != 0:
            raise RuntimeError("Cannot read external EEPROM state")
        return dict(zip(fields, values))

    def set_eeprom_writable(self, enabled):
        self._require_handle()
        if not isinstance(enabled, bool):
            raise ValueError("EEPROM write permission must be a boolean")
        if self.library.emu_eeprom_writable(self.handle, enabled) != 0:
            raise RuntimeError(self.error() or "Cannot enable EEPROM working copy")

    def eeprom_bytes(self):
        self._require_handle()
        values = (ctypes.c_uint8 * 1024)()
        if self.library.emu_eeprom_copy(self.handle, values, len(values)) != 0:
            raise RuntimeError("No EEPROM image is loaded")
        return bytes(values)

    def run(self, instructions, exploratory_io=False):
        self._require_handle()
        if not 1 <= instructions <= 100000:
            raise ValueError("Instruction batch must be between 1 and 100000")
        result = self.library.emu_run(self.handle, instructions, exploratory_io)
        if result < 0:
            raise RuntimeError(self.error())
        return result == 1

    def state(self):
        self._require_handle()
        values = (ctypes.c_uint64 * len(STATE_FIELDS))()
        if self.library.emu_state(self.handle, values, len(values)) != 0:
            raise RuntimeError("Cannot read CPU state")
        return dict(zip(STATE_FIELDS, values))

    def read_memory(self, address, count=256):
        self._require_handle()
        if not 0 <= address <= 0xFFFFFF or not 1 <= count <= 65536 or address + count > 0x1000000:
            raise ValueError("Invalid debugger memory range")
        values = (ctypes.c_uint8 * count)()
        if self.library.emu_read_memory(self.handle, address, values, count) != 0:
            raise RuntimeError("Cannot inspect emulated memory")
        return bytes(values)

    def inject_can(self, identifier, data, controller=1, extended=False, remote=False):
        self._require_handle()
        if controller not in (0, 1) or not 0 <= identifier <= (0x1FFFFFFF if extended else 0x7FF):
            raise ValueError("Invalid CAN controller or identifier")
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise ValueError("CAN data must contain 0..8 bytes")
        data = bytes(data)
        if len(data) > 8:
            raise ValueError("CAN data must contain 0..8 bytes")
        payload = (ctypes.c_uint8 * len(data)).from_buffer_copy(data)
        result = (ctypes.c_uint32 * 2)()
        flags = bool(extended) | (bool(remote) << 1)
        if (
            self.library.emu_can_receive(
                self.handle,
                controller,
                identifier,
                flags,
                payload,
                len(payload),
                result,
                len(result),
            )
            != 0
        ):
            raise RuntimeError(self.error() or "Cannot inject CAN frame")
        return {"status": result[0], "buffer": result[1]}

    def can_events(self, controller=1, limit=256):
        self._require_handle()
        if controller not in (0, 1) or not 1 <= limit <= 4096:
            raise ValueError("Invalid CAN controller or event limit")
        values = (ctypes.c_uint64 * (limit * 14))()
        count = self.library.emu_can_events(self.handle, controller, values, len(values))
        events = []
        for index in range(count):
            row = values[index * 14 : index * 14 + 14]
            events.append(
                {
                    "cycles": row[0],
                    "identifier": row[1],
                    "length": row[2],
                    "flags": row[3],
                    "status": row[4],
                    "buffer": row[5],
                    "data": bytes(row[6 : 6 + row[2]]),
                }
            )
        return events

    def can_event_count(self, controller=1):
        self._require_handle()
        if controller not in (0, 1):
            raise ValueError("Invalid CAN controller")
        return self.library.emu_can_event_count(self.handle, controller)

    def can_events_since(self, after, controller=1, limit=256):
        self._require_handle()
        if controller not in (0, 1) or not isinstance(after, int) or not 0 <= after <= 0xFFFFFFFFFFFFFFFF:
            raise ValueError("Invalid CAN controller or event sequence")
        if not 1 <= limit <= 4096:
            raise ValueError("Invalid CAN event limit")
        values = (ctypes.c_uint64 * (limit * 15))()
        metadata = (ctypes.c_uint64 * 3)()
        count = self.library.emu_can_events_since(
            self.handle, controller, after, values, len(values), metadata, len(metadata)
        )
        events = []
        for index in range(count):
            row = values[index * 15 : index * 15 + 15]
            events.append(
                {
                    "sequence": row[0],
                    "cycles": row[1],
                    "identifier": row[2],
                    "length": row[3],
                    "flags": row[4],
                    "status": row[5],
                    "buffer": row[6],
                    "data": bytes(row[7 : 7 + row[3]]),
                }
            )
        return {
            "events": events,
            "next_sequence": metadata[0],
            "lost": metadata[1],
            "reset": bool(metadata[2]),
        }

    def repeat_can(self, identifier, data, interval, controller=1, extended=False, remote=False):
        self._require_handle()
        if controller not in (0, 1) or not 0 <= identifier <= (0x1FFFFFFF if extended else 0x7FF):
            raise ValueError("Invalid CAN controller or identifier")
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise ValueError("CAN data must contain 0..8 bytes")
        data = bytes(data)
        if len(data) > 8:
            raise ValueError("CAN data must contain 0..8 bytes")
        if not isinstance(interval, int) or not 1000 <= interval <= 1_000_000_000_000:
            raise ValueError("Repeat interval must be 1000..1,000,000,000,000 emulated CPU cycles")
        payload = (ctypes.c_uint8 * len(data)).from_buffer_copy(data)
        flags = bool(extended) | (bool(remote) << 1)
        if (
            self.library.emu_can_repeat(
                self.handle,
                controller,
                identifier,
                flags,
                payload,
                len(payload),
                interval,
            )
            != 0
        ):
            raise RuntimeError(self.error() or "Cannot schedule CAN input")

    def stop_can_repeat(self, controller=1):
        self._require_handle()
        if controller not in (0, 1):
            raise ValueError("Invalid CAN controller")
        if self.library.emu_can_repeat_stop(self.handle, controller) != 0:
            raise RuntimeError(self.error() or "Cannot stop repeated CAN input")

    def can_repeat_state(self, controller=1):
        self._require_handle()
        if controller not in (0, 1):
            raise ValueError("Invalid CAN controller")
        values = (ctypes.c_uint64 * 16)()
        if self.library.emu_can_repeat_state(self.handle, controller, values, len(values)) != 0:
            raise RuntimeError("Cannot inspect repeated CAN input")
        fields = (
            "enabled",
            "identifier",
            "length",
            "flags",
            "interval",
            "next_cycle",
            "emitted",
            "skipped",
        )
        state = dict(zip(fields, values[:8]))
        state["data"] = bytes(values[8 : 8 + state["length"]])
        return state

    def set_can_source(
        self,
        source,
        identifier,
        data,
        interval,
        delay=0,
        controller=1,
        stop_on_receive=False,
    ):
        self._require_handle()
        if controller not in (0, 1) or not isinstance(source, int) or not 0 <= source < 16:
            raise ValueError("Invalid CAN controller or source")
        if not isinstance(identifier, int) or not 0 <= identifier <= 0x7FF:
            raise ValueError("Invalid standard CAN identifier")
        if not isinstance(data, (bytes, bytearray, memoryview)) or len(bytes(data)) > 8:
            raise ValueError("CAN payload must contain 0..8 bytes")
        if not isinstance(interval, int) or not 1000 <= interval <= 1_000_000_000_000:
            raise ValueError("Invalid CAN source interval")
        if not isinstance(delay, int) or not 0 <= delay <= 1_000_000_000_000:
            raise ValueError("Invalid CAN source delay")
        data = bytes(data)
        payload = (ctypes.c_uint8 * len(data)).from_buffer_copy(data)
        result = self.library.emu_can_source(
            self.handle,
            controller,
            source,
            identifier,
            4 if stop_on_receive else 0,
            payload,
            len(data),
            interval,
            delay,
        )
        if result != 0:
            raise RuntimeError(self.error() or "Cannot schedule CAN source")

    def stop_can_source(self, source, controller=1):
        self._require_handle()
        if controller not in (0, 1) or not isinstance(source, int) or not 0 <= source < 16:
            raise ValueError("Invalid CAN controller or source")
        if self.library.emu_can_source_stop(self.handle, controller, source) != 0:
            raise RuntimeError(self.error() or "Cannot stop CAN source")

    def set_can_counter(self, source, counter, offset, mask, step, modulus, controller=1):
        self._require_handle()
        values = (source, counter, offset, mask, step, modulus)
        if controller not in (0, 1) or any(
            not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF for value in values
        ):
            raise ValueError("Invalid CAN counter parameters")
        if self.library.emu_can_source_counter(self.handle, controller, *values) != 0:
            raise RuntimeError(self.error() or "Cannot configure CAN counter")

    def set_can_counter_fraction(
        self,
        source,
        counter,
        offset,
        mask,
        numerator,
        denominator,
        modulus,
        controller=1,
    ):
        self._require_handle()
        values = (source, counter, offset, mask, numerator, denominator, modulus)
        if controller not in (0, 1) or any(
            not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF for value in values
        ):
            raise ValueError("Invalid CAN counter parameters")
        if self.library.emu_can_source_counter_fraction(self.handle, controller, *values) != 0:
            raise RuntimeError(self.error() or "Cannot configure fractional CAN counter")

    def can_source_state(self, source, controller=1):
        self._require_handle()
        if controller not in (0, 1) or not isinstance(source, int) or not 0 <= source < 16:
            raise ValueError("Invalid CAN controller or source")
        values = (ctypes.c_uint64 * 18)()
        if self.library.emu_can_source_state(self.handle, controller, source, values, len(values)) != 0:
            raise RuntimeError("Cannot inspect CAN source")
        fields = (
            "enabled",
            "identifier",
            "length",
            "flags",
            "interval",
            "next_cycle",
            "emitted",
            "skipped",
        )
        state = dict(zip(fields, values[:8]))
        state["data"] = bytes(values[8 : 8 + state["length"]])
        state["accepted"], state["status"] = values[16], values[17]
        return state

    def profiles(self):
        return [
            (
                self.library.emu_profile_chip(index).decode("ascii"),
                bool(self.library.emu_profile_supported(index)),
            )
            for index in range(self.library.emu_profile_count())
        ]

    def lcd_frame(self):
        self._require_handle()
        fields = (
            "width",
            "height",
            "index_writes",
            "data_writes",
            "read_strobes",
            "enabled",
            "generation",
        )
        values = (ctypes.c_uint64 * len(fields))()
        if self.library.emu_lcd_frame(self.handle, None, 0, values, len(values)) != 0:
            raise RuntimeError("Cannot query emulated LCD dimensions")
        pixels = (ctypes.c_uint8 * (values[0] * values[1]))()
        if self.library.emu_lcd_frame(self.handle, pixels, len(pixels), values, len(values)) != 0:
            raise RuntimeError("Cannot read emulated LCD output")
        return bytes(pixels), dict(zip(fields, values))

    def set_adc_input(self, channel, value):
        self._require_handle()
        if not 0 <= channel < 15 or not 0 <= value <= 1023:
            raise ValueError("Analog input requires channel 0..14 and raw value 0..1023")
        if self.library.emu_adc_input(self.handle, channel, value) != 0:
            raise RuntimeError(self.error() or "Cannot set analog input")

    def adc_state(self):
        self._require_handle()
        values = (ctypes.c_uint64 * 19)()
        if self.library.emu_adc_state(self.handle, values, len(values)) != 0:
            raise RuntimeError("Cannot inspect A/D converter")
        state = dict(zip(("conversions", "control", "data", "enable"), values[:4]))
        state["inputs"] = list(values[4:])
        return state

    def lcd_controller_state(self, controller=0):
        self._require_handle()
        if controller not in (0, 1):
            raise ValueError("LCD controller must be zero or one")
        register_count = 32 if self.chip == "M90F395H" else 18
        values = (ctypes.c_uint64 * (register_count + 6))()
        if self.library.emu_lcd_controller_state(self.handle, controller, values, len(values)) != 0:
            raise RuntimeError("Cannot inspect LCD controller")
        state = dict(
            zip(
                ("x", "y", "read_latch", "bus_output", "duty", "gram_written"),
                values[register_count:],
            )
        )
        state["registers"] = list(values[:register_count])
        return state

    def serial_output_state(self):
        self._require_handle()
        values = (ctypes.c_uint64 * 9)()
        if self.library.emu_serial_output_state(self.handle, values, len(values)) != 0:
            raise RuntimeError("Cannot read serial output state")
        fields = (
            "data",
            "bits",
            "known",
            "pending_data",
            "pending_bits",
            "clock_edges",
            "latch_edges",
            "pc",
            "cycles",
        )
        return dict(zip(fields, values))

    def set_button(self, button, pressed):
        self._require_handle()
        if button not in (0, 1, 2) or not isinstance(pressed, bool):
            raise ValueError("Button must be 0..2 and pressed must be a boolean")
        if self.library.emu_button(self.handle, button, pressed) != 0:
            raise RuntimeError("Cannot set button input")

    def button_state(self):
        self._require_handle()
        values = (ctypes.c_uint64 * 7)()
        if self.library.emu_button_state(self.handle, values, len(values)) != 0:
            raise RuntimeError("Cannot read button inputs")
        fields = (
            "ike",
            "bc",
            "check",
            "can_active",
            "deadline",
            "emitted",
            "coalesced",
        )
        return dict(zip(fields, values))

    def ppg_state(self, pair):
        self._require_handle()
        if not 0 <= pair < 6:
            raise ValueError("PPG pair must be 0..5")
        values = (ctypes.c_uint64 * 21)()
        if self.library.emu_ppg_state(self.handle, pair, values, len(values)) != 0:
            raise RuntimeError("Cannot inspect PPG pair")
        state = dict(zip(("control0", "control1", "clock", "reload0", "reload1"), values[:5]))
        fields = (
            "enabled",
            "running",
            "high",
            "counter",
            "low_ticks",
            "high_ticks",
            "divider",
        )
        state["outputs"] = [dict(zip(fields, values[5 + channel * 7 : 12 + channel * 7])) for channel in range(2)]
        for channel, output in enumerate(state["outputs"]):
            output["underflows"] = values[19 + channel]
        return state

    def source_size(self, source=0):
        self._require_handle()
        return self.library.emu_source_size(self.handle, source)

    def disassemble(self, address, count=12):
        self._require_handle()
        lines = []
        for _ in range(count):
            text = ctypes.create_string_buffer(256)
            size = self.library.emu_disassemble(self.handle, address, text, len(text))
            if not size:
                raise RuntimeError(self.error() or "Cannot disassemble instruction")
            lines.append(f"{address:06X}  {text.value.decode('utf-8', errors='replace')}")
            address = (address & 0xFF0000) | ((address + size) & 0xFFFF)
        return "\n".join(lines)

    def bitmap(
        self,
        source,
        offset,
        width,
        height,
        stride=0,
        layout=0,
        flags=0,
        bits_per_pixel=1,
    ):
        self._require_handle()
        if source not in (0, 1) or not 1 <= width <= 2048 or not 1 <= height <= 2048:
            raise ValueError("Invalid bitmap source or dimensions")
        if not 0 <= offset <= 0xFFFFFFFF or not 0 <= stride <= 65536 or not 0 <= layout <= 5:
            raise ValueError("Invalid bitmap offset, stride or layout")
        if bits_per_pixel not in (1, 2):
            raise ValueError("Bitmap depth must be 1 or 2 bits per pixel")
        pixels = (ctypes.c_uint8 * (width * height))()
        missing = ctypes.c_uint64()
        result = self.library.emu_bitmap(
            self.handle,
            source,
            offset,
            width,
            height,
            stride,
            layout,
            flags,
            bits_per_pixel,
            pixels,
            len(pixels),
            ctypes.byref(missing),
        )
        if result != 0:
            raise RuntimeError(self.error() or "Cannot decode bitmap")
        return bytes(pixels), missing.value

    def events(self, limit=512):
        self._require_handle()
        if not 1 <= limit <= 4096:
            raise ValueError("Event limit must be between 1 and 4096")
        values = (ctypes.c_uint32 * (limit * 4))()
        count = self.library.emu_events(self.handle, values, len(values))
        return [tuple(values[index * 4 : index * 4 + 4]) for index in range(count)]

    def assets(self):
        self._require_handle()
        count = self.library.emu_assets(self.handle, None, 0)
        values = (ctypes.c_uint32 * (count * 10))()
        received = self.library.emu_assets(self.handle, values, len(values))
        fields = (
            "descriptor_address",
            "pixel_address",
            "file_offset",
            "width",
            "height",
            "stride",
            "bits_per_pixel",
            "canvas_height",
            "top_padding",
            "bottom_padding",
        )
        return [dict(zip(fields, values[index * 10 : index * 10 + 10])) for index in range(received)]
