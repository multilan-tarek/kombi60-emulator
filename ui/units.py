"""Personal display units handled by the original C06 CAN consumer."""

from dataclasses import dataclass

from PySide6.QtWidgets import QComboBox, QDialog, QDialogButtonBox, QFormLayout, QVBoxLayout

UNIT_CHOICES = {
    "distance": ("Distance", ("km", "miles")),
    "temperature": ("Temperature", ("°C", "°F")),
    "consumption": ("Consumption", ("L/100 km", "mpg (UK)", "mpg (US)", "km/L")),
    "clock": ("Time", ("24-hour", "12-hour")),
    "date": ("Date", ("DD.MM.YYYY", "MM/DD/YYYY")),
}
UNITS_SOURCE = 12


@dataclass(frozen=True)
class Units:
    distance: int = 0
    temperature: int = 0
    consumption: int = 0
    clock: int = 0
    date: int = 0

    def __post_init__(self):
        for field, (_, choices) in UNIT_CHOICES.items():
            value = getattr(self, field)
            if not isinstance(value, int) or not 0 <= value < len(choices):
                raise ValueError(f"Invalid {field} unit")

    @classmethod
    def from_eeprom(cls, image, profile=0):
        if len(image) != 1024 or not 0 <= profile <= 3:
            raise ValueError("Invalid EEPROM units profile")
        first, second = image[0x25F + 2 * profile : 0x261 + 2 * profile]
        return cls((second >> 2) & 1, second & 1, (second >> 3) & 3, (second >> 1) & 1, first & 1)

    @classmethod
    def from_firmware(cls, engine):
        if engine.firmware is None:
            raise ValueError("Units require a supported C06 firmware")
        data = engine.read_memory(engine.firmware.units_state_address, 5)
        return cls(data[0] & 1, (data[3] >> 7) & 1, (data[0] >> 4) & 3, (data[3] >> 6) & 1, data[4] & 1)

    def payload(self):
        # FF leaves the unmodelled fields alone; replace only verified unit fields.
        second = 0xC0 | (1 if self.date == 0 else 2) | (8 if self.clock == 0 else 4)
        second |= 0x10 if self.temperature == 0 else 0x20
        third = 0x38 | ((self.distance + 1) << 6) | (self.consumption + 1)
        return bytes((0xFF, second, third))

    def stored_pair(self, original):
        first, second = original
        first = (first & 0xFE) | self.date
        second = (second & 0xE0) | self.temperature | (self.clock << 1)
        second |= (self.distance << 2) | (self.consumption << 3)
        return bytes((first, second))


def apply_units(engine, units):
    if not engine.eeprom_state()["loaded"]:
        raise ValueError("Open firmware and EEPROM files first")
    firmware = engine.firmware
    if firmware is None:
        raise ValueError("Units require a supported C06 firmware")
    controller = firmware.input_controller
    deadline = engine.state()["cycles"] + 100_000_000
    while not engine.read_memory(firmware.units_ready_address, 1)[0] & 1:
        if engine.state()["cycles"] >= deadline:
            raise RuntimeError("Firmware unit settings are not ready")
        yield
    profile = engine.read_memory(firmware.units_profile_address, 1)[0]
    if not 0 <= profile <= 3:
        raise RuntimeError("Invalid firmware units profile")
    if Units.from_firmware(engine) == units and Units.from_eeprom(engine.eeprom_bytes(), profile) == units:
        return False
    accepted = engine.can_source_state(UNITS_SOURCE, controller=controller)["accepted"]
    previous_writable = bool(engine.eeprom_state()["writable"])
    engine.set_eeprom_writable(True)
    try:
        engine.set_can_source(UNITS_SOURCE, 0x2F7, units.payload(), 50000, controller=controller, stop_on_receive=True)
        while True:
            if engine.state()["cycles"] >= deadline:
                raise RuntimeError("Firmware unit update timed out")
            if engine.read_memory(firmware.units_profile_address, 1)[0] != profile:
                raise RuntimeError("Units profile changed during the update")
            received = engine.can_source_state(UNITS_SOURCE, controller=controller)["accepted"] > accepted
            if received and Units.from_firmware(engine) == units:
                # The same profile save also commits the current BC page in its unrelated upper bits.
                if Units.from_eeprom(engine.eeprom_bytes(), profile) == units:
                    return True
            yield
    finally:
        engine.stop_can_source(UNITS_SOURCE, controller=controller)
        engine.set_eeprom_writable(previous_writable)


class UnitsDialog(QDialog):
    def __init__(self, apply, parent=None):
        super().__init__(parent)
        self.setWindowTitle("Units")
        self.setMinimumWidth(360)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(16, 16, 16, 16)
        layout.setSpacing(16)
        form = QFormLayout()
        form.setHorizontalSpacing(16)
        form.setVerticalSpacing(12)
        form.setFieldGrowthPolicy(QFormLayout.FieldGrowthPolicy.AllNonFixedFieldsGrow)
        self.fields = {}
        for field, (title, choices) in UNIT_CHOICES.items():
            combo = QComboBox()
            combo.setMinimumHeight(30)
            for value, label in enumerate(choices):
                combo.addItem(label, value)
            self.fields[field] = combo
            form.addRow(title, combo)
        layout.addLayout(form)
        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Apply | QDialogButtonBox.StandardButton.Close)
        buttons.button(QDialogButtonBox.StandardButton.Apply).clicked.connect(apply)
        buttons.rejected.connect(self.close)
        for button in buttons.buttons():
            button.setMinimumHeight(32)
        layout.addWidget(buttons)

    def set_units(self, units):
        for field, combo in self.fields.items():
            combo.setCurrentIndex(combo.findData(getattr(units, field)))

    def units(self):
        return Units(**{field: combo.currentData() for field, combo in self.fields.items()})
