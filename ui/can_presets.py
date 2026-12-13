"""M90F394H vehicle inputs routed through the native CAN controllers."""

import math
from dataclasses import dataclass
from datetime import datetime

from .check_control import CHECK_CONTROL_MESSAGES
from .firmware import GEN1_SHA256, firmware_for_hash

PRESET_CONTROLLER = 1
PRESET_INTERVAL = 50000
INPUT_INTERVAL = 1000000
IGNITION_ID = 0x130
CHECK_CONTROL_ID = 0x5C0
SPEED_ID = 0x1A0
DISTANCE_ID = 0x1A6
RPM_ID = 0x0AA
ENGINE_ID = 0x1D0
CLOCK_ID = 0x39E
TRANSMISSION_ID = 0x1D2
KNOWN_FIRMWARE = GEN1_SHA256

IGNITION_STATES = {"Off": 0x00, "Accessory": 0x01, "Ignition on": 0x05, "Starting": 0x15}
TRANSMISSION_SELECTORS = {"P": 1, "R": 2, "N": 4, "D": 8}
DRIVE_PROGRAMS = {"Drive": 0, "Sport": 1, "Manual": 2}


def ignition_payload(state):
    try:
        value = IGNITION_STATES[state]
    except (KeyError, TypeError) as error:
        raise ValueError("Unknown ignition state") from error
    return bytes((value, 0, 0))


def check_control_payload(message_id, active, duration=10):
    if message_id not in CHECK_CONTROL_MESSAGES or not isinstance(active, bool):
        raise ValueError("Invalid Check Control message or state")
    if not isinstance(duration, int) or not 0 <= duration <= 15:
        raise ValueError("Invalid Check Control duration code")
    return bytes((0x40, message_id & 0xFF, message_id >> 8, (duration << 2) | int(active), 0, 0, 0, 0))


def speed_payload(speed_kmh, reverse=False):
    if not isinstance(speed_kmh, (int, float)) or not math.isfinite(speed_kmh) or not 0 <= speed_kmh <= 409.4:
        raise ValueError("Speed must be 0..409.4 km/h")
    raw = round(speed_kmh * 10)
    direction = (2 if reverse else 1) if raw else 0
    return bytes((raw & 0xFF, (raw >> 8) | (direction << 4)))


def rpm_payload(rpm):
    if not isinstance(rpm, (int, float)) or not math.isfinite(rpm) or not 0 <= rpm <= 16383.5:
        raise ValueError("Engine speed must be 0..16383.5 rpm")
    raw = round(rpm * 4)
    return bytes((0, 0, 0, 0, raw & 0xFF, raw >> 8, 0))


def engine_payload(coolant, oil, engine_state):
    if any(not isinstance(value, int) or not -48 <= value <= 206 for value in (coolant, oil)):
        raise ValueError("Temperature must be -48..206 degrees Celsius")
    if engine_state not in (0, 1, 2):
        raise ValueError("Invalid engine state")
    return bytes((coolant + 48, oil + 48, engine_state << 4, 201, 0, 0))


def transmission_payload(selector, program="Drive", gear=0):
    try:
        position = TRANSMISSION_SELECTORS[selector]
        mode = DRIVE_PROGRAMS[program]
    except (KeyError, TypeError) as error:
        raise ValueError("Invalid transmission selector or program") from error
    if not isinstance(gear, int) or gear < 0:
        raise ValueError("Gear must be a nonnegative integer")
    if selector != "D":
        mode = 0
        gear = 0
    elif program == "Manual" and gear == 0:
        raise ValueError("Manual program requires a gear")
    raw_gear = gear + 4 if gear else 0
    if raw_gear > 0x0F:
        raise ValueError("Gear does not fit the 4-bit CAN field")
    return bytes((position | ((position ^ 0x0F) << 4), (raw_gear << 4) | 0x0F, 0, 0, 0xF0 | mode, 0))


def clock_payload(value):
    if not isinstance(value, datetime) or not 2000 <= value.year <= 2099:
        raise ValueError("Date must be between 2000 and 2099")
    return bytes(
        (
            value.hour,
            value.minute,
            value.second,
            value.day,
            (value.month << 4) | 0x0F,
            value.year & 0xFF,
            value.year >> 8,
            0xF2,
        )
    )


@dataclass(frozen=True)
class CheckSlot:
    message_id: int | None = None
    active: bool = False


class CanPresets:
    def __init__(self, engine):
        self.engine = engine
        self.ignition = "Ignition on"
        self.speed = 0.0
        self.reverse = False
        self.rpm = 0
        self.injection = 0
        self.coolant = 90
        self.oil = 90
        self.selector = "P"
        self.program = "Drive"
        self.gear = 0
        self.slots = [CheckSlot() for _ in range(8)]
        self.assignments = {}
        self.check_dirty = False
        self.clock_request = None
        self.clock_armed = False
        self.clock_accepted = 0
        self.known_firmware = False
        self.firmware = None
        self.controller = 1
        self.clock_status = ""
        self.clock_reset_count = 0
        self.clock_saw_init = False
        self.distance_setting = None

    def _delay(self, source):
        phase = 25000 + source * 50000
        return (phase - self.engine.state()["cycles"]) % INPUT_INTERVAL

    def _source(self, source, identifier, payload, once=False):
        self.engine.set_can_source(
            source,
            identifier,
            payload,
            INPUT_INTERVAL,
            self._delay(source),
            controller=self.controller,
            stop_on_receive=once,
        )

    def reset(self, firmware_sha256=None):
        if firmware_sha256 is not None:
            self.firmware = firmware_for_hash(firmware_sha256)
            self.known_firmware = self.firmware is not None
            controller = (
                self.firmware.input_controller if self.firmware else (0 if self.engine.chip == "M90F395H" else 1)
            )
            if controller != self.controller:
                for source in range(16):
                    self.engine.stop_can_source(source, controller=self.controller)
            self.controller = controller
        self.assignments.clear()
        self.check_dirty = True
        self.clock_request = None
        self.clock_armed = False
        self.clock_status = ""
        self.clock_reset_count = self.engine.state()["software_resets"]
        self.clock_saw_init = False
        self.distance_setting = None
        self.set_ignition(self.ignition)
        self.update_transmission()
        self.advance()

    def set_ignition(self, state):
        payload = ignition_payload(state)
        self.ignition = state
        self.engine.repeat_can(IGNITION_ID, payload, PRESET_INTERVAL)
        self.update_powertrain()

    def update_powertrain(self):
        if not isinstance(self.injection, int) or not 0 <= self.injection <= 65534:
            raise ValueError("Injection increment must be 0..65534 microlitres per update")
        self._source(8, SPEED_ID, speed_payload(self.speed, self.reverse))
        self._source(9, RPM_ID, rpm_payload(self.rpm))
        self.engine.set_can_counter(9, 0, 1, 0x0F, 1, 15, controller=self.controller)
        state = 1 if self.ignition == "Starting" else 2 if self.rpm else 0
        self._source(10, ENGINE_ID, engine_payload(self.coolant, self.oil, state))
        self.engine.set_can_counter(10, 0, 4, 0xFFFF, self.injection, 65535, controller=self.controller)
        self.engine.set_can_counter(10, 1, 2, 0x0F, 1, 15, controller=self.controller)
        self.update_distance()

    def update_transmission(self, selector=None, program=None, gear=None):
        selector = self.selector if selector is None else selector
        program = self.program if program is None else program
        gear = self.gear if gear is None else gear
        self._source(14, TRANSMISSION_ID, transmission_payload(selector, program, gear))
        self.engine.set_can_counter(14, 0, 3, 0xFF, 0x10, 0xF0, controller=self.controller)
        self.selector, self.program, self.gear = selector, program, gear

    def update_distance(self):
        if not self.known_firmware:
            return
        ready = self.engine.read_memory(self.firmware.units_ready_address, 1)[0] & 1
        calibration = (
            int.from_bytes(self.engine.read_memory(self.firmware.distance_calibration_address, 2), "little")
            if ready
            else 0
        )
        if not calibration or calibration == 0xFFFF:
            if self.distance_setting is not None:
                self.engine.stop_can_source(13, controller=self.controller)
                self.distance_setting = None
            return
        setting = (round(self.speed * 10), calibration)
        if setting == self.distance_setting:
            return
        self._source(13, DISTANCE_ID, bytes(8))
        # 20 MHz guest clock: 50 ms, four timestamp ticks/ms, and 2*W distance pulses/km.
        self.engine.set_can_counter_fraction(
            13, 0, 0, 0xFFFF, setting[0] * calibration, 360000, 65536, controller=self.controller
        )
        self.engine.set_can_counter(13, 1, 6, 0x0FFF, 200, 4096, controller=self.controller)
        self.distance_setting = setting

    def set_slots(self, slots):
        if len(slots) != 8:
            raise ValueError("Check Control requires eight slots")
        for slot in slots:
            if (
                not isinstance(slot, CheckSlot)
                or not isinstance(slot.active, bool)
                or (slot.message_id is not None and slot.message_id not in CHECK_CONTROL_MESSAGES)
            ):
                raise ValueError("Invalid Check Control slot")
        self.slots = list(slots)
        self.check_dirty = True
        self._update_checks()

    def _update_checks(self):
        if not self.check_dirty:
            return
        wanted = {slot.message_id for slot in self.slots if slot.active and slot.message_id is not None}
        for message_id, source in list(self.assignments.items()):
            snapshot = self.engine.can_source_state(source, controller=self.controller)
            if message_id in wanted:
                self._source(source, CHECK_CONTROL_ID, check_control_payload(message_id, True))
            elif snapshot["enabled"] and not snapshot["flags"] & 4:
                self._source(source, CHECK_CONTROL_ID, check_control_payload(message_id, False), once=True)
            elif not snapshot["enabled"]:
                del self.assignments[message_id]
        free = [source for source in range(8) if source not in self.assignments.values()]
        missing = sorted(wanted - self.assignments.keys())
        for message_id, source in zip(missing, free):
            self._source(source, CHECK_CONTROL_ID, check_control_payload(message_id, True))
            self.assignments[message_id] = source
        self.check_dirty = bool(wanted - self.assignments.keys() or self.assignments.keys() - wanted)

    def set_clock(self, value):
        clock_payload(value)
        self.engine.stop_can_source(11, controller=self.controller)
        self.clock_request = value
        self.clock_armed = False
        self.clock_status = "Time queued"
        self.advance()

    def observe_clock(self):
        if not self.known_firmware:
            return 0, 0
        resets = self.engine.state()["software_resets"]
        if resets != self.clock_reset_count:
            self.clock_reset_count = resets
            self.clock_saw_init = False
            if self.clock_request is not None:
                self.engine.stop_can_source(11, controller=self.controller)
                self.clock_armed = False
        done = self.engine.read_memory(self.firmware.clock_done_address, 1)[0] & 4
        pending = self.engine.read_memory(self.firmware.clock_pending_address, 1)[0] & 4
        if not done:
            self.clock_saw_init = True
        return done, pending

    def advance(self):
        self._update_checks()
        self.update_distance()
        done, pending = self.observe_clock()
        if self.clock_request is None:
            return
        if not self.clock_armed:
            if self.known_firmware:
                if not self.clock_saw_init or not done or pending:
                    return
            self.clock_accepted = self.engine.can_source_state(11, controller=self.controller)["accepted"]
            self._source(11, CLOCK_ID, clock_payload(self.clock_request), once=True)
            self.clock_armed = True
        elif self.engine.can_source_state(11, controller=self.controller)["accepted"] > self.clock_accepted:
            self.clock_request = None
            self.clock_armed = False
            self.clock_status = "Time sent"
