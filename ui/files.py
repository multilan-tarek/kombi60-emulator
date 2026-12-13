"""Required firmware and EEPROM selection."""

from pathlib import Path

from PySide6.QtWidgets import (
    QComboBox,
    QDialog,
    QDialogButtonBox,
    QFileDialog,
    QFormLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QPushButton,
    QVBoxLayout,
    QWidget,
)


from .firmware import FLASH_SIZES, chip_for_image, firmware_for_image


def read_images(firmware, eeprom, chip=None):
    if not firmware or not eeprom:
        raise ValueError("Select firmware and EEPROM files")
    firmware = Path(firmware).expanduser().resolve(strict=True)
    eeprom = Path(eeprom).expanduser().resolve(strict=True)
    if not firmware.is_file():
        raise ValueError("Select a firmware file")
    chip_for_image(firmware.read_bytes(), chip)
    if not eeprom.is_file():
        raise ValueError("Select an EEPROM file")
    image = eeprom.read_bytes()
    if len(image) != 1024:
        raise ValueError("EEPROM must contain 1024 bytes")
    return firmware, eeprom, image


class FilesDialog(QDialog):
    def __init__(self, firmware=None, eeprom=None, parent=None, chip=None):
        super().__init__(parent)
        self.setWindowTitle("Open files")
        self.setMinimumWidth(600)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(16, 16, 16, 16)
        layout.setSpacing(12)
        form = QFormLayout()
        form.setHorizontalSpacing(16)
        form.setVerticalSpacing(12)
        self.chip_input = QComboBox()
        self.chip_input.addItems(FLASH_SIZES)
        self.chip_input.setMinimumHeight(30)
        self.chip_input.setCurrentText(chip or "M90F394H")
        form.addRow("Chip", self.chip_input)
        self.firmware_input = self.add_file(form, "Firmware", firmware)
        self.eeprom_input = self.add_file(form, "EEPROM", eeprom)
        layout.addLayout(form)
        self.error = QLabel()
        self.error.setWordWrap(True)
        self.error.hide()
        layout.addWidget(self.error)
        self.buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Open | QDialogButtonBox.StandardButton.Cancel)
        self.buttons.accepted.connect(self.accept)
        self.buttons.rejected.connect(self.reject)
        for button in self.buttons.buttons():
            button.setMinimumHeight(32)
        layout.addWidget(self.buttons)
        self.firmware_input.textChanged.connect(self.update_open)
        self.eeprom_input.textChanged.connect(self.update_open)
        self.update_open()

    def add_file(self, form, title, path):
        row = QWidget()
        layout = QHBoxLayout(row)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(8)
        field = QLineEdit(str(path) if path else "")
        field.setTextMargins(8, 3, 8, 3)
        field.setMinimumHeight(30)
        button = QPushButton("Browse…")
        button.setMinimumHeight(32)
        button.clicked.connect(lambda: self.browse(field, title))
        layout.addWidget(field, 1)
        layout.addWidget(button)
        form.addRow(title, row)
        return field

    def browse(self, field, title):
        path, _ = QFileDialog.getOpenFileName(self, f"Open {title}", field.text(), "Binary (*.bin);;All files (*)")
        if path:
            field.setText(path)

    def update_open(self):
        path = Path(self.firmware_input.text()).expanduser()
        try:
            if path.is_file():
                known = firmware_for_image(path.read_bytes())
                if known:
                    self.chip_input.setCurrentText(known.chip)
        except OSError:
            pass
        self.buttons.button(QDialogButtonBox.StandardButton.Open).setEnabled(
            bool(self.firmware_input.text().strip() and self.eeprom_input.text().strip())
        )

    def paths(self):
        return self.firmware_input.text().strip(), self.eeprom_input.text().strip()

    def accept(self):
        try:
            read_images(*self.paths(), self.chip_input.currentText())
        except (OSError, ValueError) as error:
            self.error.setText(str(error))
            self.error.show()
            return
        super().accept()
