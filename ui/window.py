"""LCD, physical buttons and editable CAN inputs."""

import hashlib
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import QDateTime, QLocale, QTimer, Qt
from PySide6.QtGui import QAction, QKeySequence
from PySide6.QtWidgets import (
    QAbstractSpinBox,
    QCheckBox,
    QComboBox,
    QDateTimeEdit,
    QDialog,
    QDialogButtonBox,
    QDoubleSpinBox,
    QFileDialog,
    QFormLayout,
    QGroupBox,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QProgressDialog,
    QPushButton,
    QScrollArea,
    QSizePolicy,
    QSpinBox,
    QSplitter,
    QTableWidget,
    QVBoxLayout,
    QWidget,
)

from .can_presets import CanPresets, CheckSlot, DRIVE_PROGRAMS, IGNITION_STATES, TRANSMISSION_SELECTORS
from .check_control import CHECK_CONTROL_MESSAGES
from .coding import format_nettodat, parse_nettodat, read_coding, write_coding
from .display import PanelView, serial_backlights
from .eeprom_file import save_eeprom
from .files import FilesDialog, read_images
from .firmware import chip_for_image, firmware_for_hash
from .obd import DEFAULT_PORT
from .obd_service import ObdService
from .units import Units, UnitsDialog, apply_units


class MainWindow(QMainWindow):
    def __init__(self, engine):
        super().__init__()
        self.engine = engine
        self.loaded = False
        self.closed = False
        self.firmware_path = None
        self.eeprom_path = None
        self.eeprom_saved_bytes = None
        self.firmware_sha256 = None
        self.presets = CanPresets(engine)
        self.coding_operation = None
        self.coding_progress = None
        self.coding_complete = None
        self.coding_resume = False
        self.obd_service = None
        self.external_diagnostics = False
        self.obd_resume = False
        self.obd_controls = []
        self.page_pending_bytes = None
        self.page_save_timer = QTimer(self)
        self.page_save_timer.setSingleShot(True)
        self.page_save_timer.setInterval(500)
        self.page_save_timer.timeout.connect(self.save_pending_pages)
        self.coding_timer = QTimer(self)
        self.coding_timer.setSingleShot(True)
        self.coding_timer.timeout.connect(self.coding_tick)
        self.setLocale(QLocale.c())
        self.setWindowTitle("Cluster Emulator")
        self.resize(1120, 800)
        self.setMinimumSize(860, 640)
        self.setAcceptDrops(True)
        self.run_timer = QTimer(self)
        self.run_timer.setInterval(20)
        self.run_timer.timeout.connect(self.run_batch)
        self.refresh_timer = QTimer(self)
        self.refresh_timer.setInterval(100)
        self.refresh_timer.timeout.connect(self.refresh_display)
        self._create_widgets()
        self._create_shortcuts()
        self.refresh_display()

    def _create_widgets(self):
        container = QWidget()
        self.setCentralWidget(container)
        layout = QVBoxLayout(container)
        layout.setContentsMargins(16, 16, 16, 12)
        layout.setSpacing(16)
        header = QHBoxLayout()
        header.setSpacing(8)
        self.file_buttons = {}
        for name, title, shortcut, handler in (
            ("open", "Open…", "Ctrl+O", self.browse),
            ("read", "Read NETTODAT…", None, self.read_nettodat),
            ("write", "Write NETTODAT…", None, self.write_nettodat),
            ("save_lcd", "Save LCD…", "Ctrl+S", self.export_lcd),
        ):
            button = QPushButton(title)
            if shortcut:
                button.setShortcut(QKeySequence(shortcut))
            button.clicked.connect(handler)
            self.file_buttons[name] = button
            header.addWidget(button)
        header.addStretch()
        self.run_button = QPushButton("Run")
        self.run_button.setToolTip("F5")
        self.run_button.clicked.connect(self.toggle_run)
        self.run_button.setEnabled(False)
        self.reset_button = QPushButton("Reset")
        self.reset_button.setToolTip("F9")
        self.reset_button.clicked.connect(self.reset)
        self.reset_button.setEnabled(False)
        header.addWidget(self.run_button)
        header.addWidget(self.reset_button)
        layout.addLayout(header)
        self.splitter = QSplitter(Qt.Orientation.Horizontal)
        self.splitter.setHandleWidth(16)
        self.lcd_panel = self._create_lcd_panel()
        self.splitter.addWidget(self.lcd_panel)
        self.can_controls = self._create_can_controls()
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QScrollArea.Shape.NoFrame)
        scroll.setWidget(self.can_controls)
        scroll.setMinimumWidth(310)
        scroll.setMaximumWidth(440)
        self.splitter.addWidget(scroll)
        self.splitter.setChildrenCollapsible(False)
        self.splitter.setStretchFactor(0, 1)
        self.splitter.setStretchFactor(1, 0)
        self.splitter.setSizes([760, 330])
        layout.addWidget(self.splitter, 1)
        self.message = QLabel()
        self.message.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Preferred)
        self.statusBar().setContentsMargins(12, 4, 12, 4)
        self.statusBar().addWidget(self.message, 1)
        self.cpu_status = QLabel()
        self.cpu_status.setContentsMargins(0, 0, 16, 0)
        self.statusBar().addPermanentWidget(self.cpu_status)
        self.cpu_status.hide()
        self.coding_index_status = QLabel()
        self.coding_index_status.setContentsMargins(0, 0, 16, 0)
        self.statusBar().addPermanentWidget(self.coding_index_status)
        self.coding_index_status.hide()
        self.execution_status = QLabel("Paused")
        self.statusBar().addPermanentWidget(self.execution_status)
        self.check_dialog = self._create_check_dialog()
        self.vehicle_dialog = self._create_vehicle_dialog()
        self.engine_dialog = self._create_engine_dialog()
        self.transmission_dialog = self._create_transmission_dialog()
        self.units_dialog = UnitsDialog(self.set_units, self)
        for dialog in self.findChildren(QDialog):
            dialog.setLocale(self.locale())
        self._apply_spacing()
        self.can_controls.setEnabled(False)

    def _apply_spacing(self):
        for field in self.findChildren(QAbstractSpinBox):
            field.lineEdit().setTextMargins(8, 3, 8, 3)
            field.setMinimumHeight(30)
        for field in self.findChildren(QComboBox):
            field.setMinimumHeight(30)
        for button in self.findChildren(QPushButton):
            button.setMinimumHeight(32)

    def _create_shortcuts(self):
        for key, handler in (("F5", self.toggle_run), ("F9", self.reset)):
            action = QAction(self)
            action.setShortcut(QKeySequence(key))
            action.triggered.connect(handler)
            self.addAction(action)

    def _create_lcd_panel(self):
        panel = QWidget()
        layout = QVBoxLayout(panel)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(16)
        self.panel_view = PanelView()
        layout.addWidget(self.panel_view, 1)
        return panel

    def _create_can_controls(self):
        panel = QWidget()
        layout = QVBoxLayout(panel)
        layout.setContentsMargins(8, 0, 0, 0)
        layout.setSpacing(20)
        vehicle = QGroupBox("CAN")
        vehicle_layout = QVBoxLayout(vehicle)
        vehicle_layout.setContentsMargins(16, 20, 16, 16)
        vehicle_layout.setSpacing(12)
        self.vehicle_button = QPushButton("Vehicle…")
        self.vehicle_button.clicked.connect(lambda: self.vehicle_dialog.show())
        vehicle_layout.addWidget(self.vehicle_button)
        self.engine_button = QPushButton("Engine…")
        self.engine_button.clicked.connect(lambda: self.engine_dialog.show())
        vehicle_layout.addWidget(self.engine_button)
        self.transmission_button = QPushButton("Transmission…")
        self.transmission_button.clicked.connect(lambda: self.transmission_dialog.show())
        vehicle_layout.addWidget(self.transmission_button)
        layout.addWidget(vehicle)
        clock = QGroupBox("Clock")
        clock_layout = QVBoxLayout(clock)
        clock_layout.setContentsMargins(16, 20, 16, 16)
        clock_layout.setSpacing(12)
        self.clock_input = QDateTimeEdit(QDateTime.currentDateTime())
        self.clock_input.setDateTimeRange(
            QDateTime(datetime(2000, 1, 1)), QDateTime(datetime(2099, 12, 31, 23, 59, 59))
        )
        self.clock_input.setDisplayFormat("dd.MM.yyyy HH:mm:ss")
        self.clock_input.setCalendarPopup(True)
        clock_layout.addWidget(self.clock_input)
        actions = QHBoxLayout()
        actions.setSpacing(8)
        self.clock_set_button = QPushButton("Set")
        self.clock_set_button.clicked.connect(self.set_clock)
        now = QPushButton("Now")
        now.clicked.connect(self.set_clock_now)
        actions.addWidget(self.clock_set_button)
        actions.addWidget(now)
        clock_layout.addLayout(actions)
        layout.addWidget(clock)
        self.button_group = QGroupBox("Buttons")
        buttons = QVBoxLayout(self.button_group)
        buttons.setContentsMargins(16, 20, 16, 16)
        buttons.setSpacing(8)
        self.panel_buttons = []
        for index, name in enumerate(("Trip", "BC", "CHECK")):
            button = QPushButton(name)
            button.setEnabled(False)
            button.pressed.connect(lambda index=index: self._set_panel_button(index, True))
            button.released.connect(lambda index=index: self._set_panel_button(index, False))
            buttons.addWidget(button)
            self.panel_buttons.append(button)
        layout.addWidget(self.button_group)
        units = QPushButton("Units…")
        units.clicked.connect(self.open_units)
        layout.addWidget(units)
        self.check_button = QPushButton("Check Control…")
        self.check_button.clicked.connect(lambda: self.check_dialog.show())
        layout.addWidget(self.check_button)
        layout.addStretch()
        return panel

    def _create_vehicle_dialog(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("Vehicle")
        dialog.setMinimumWidth(360)
        layout = QVBoxLayout(dialog)
        layout.setContentsMargins(16, 16, 16, 16)
        layout.setSpacing(16)
        form = QFormLayout()
        form.setHorizontalSpacing(16)
        form.setVerticalSpacing(12)
        form.setFieldGrowthPolicy(QFormLayout.FieldGrowthPolicy.AllNonFixedFieldsGrow)
        self.ignition_combo = QComboBox()
        self.ignition_combo.addItems(IGNITION_STATES)
        self.ignition_combo.setCurrentText(self.presets.ignition)
        form.addRow("Ignition", self.ignition_combo)
        self.speed_input = QDoubleSpinBox()
        self.speed_input.setRange(0, 409.4)
        self.speed_input.setDecimals(1)
        self.speed_input.setSuffix(" km/h")
        form.addRow("Speed", self.speed_input)
        self.direction_input = QComboBox()
        self.direction_input.addItems(["Forward", "Reverse"])
        self.direction_input.setToolTip("Travel direction reported in CAN 0x1A0; transmission is separate.")
        form.addRow("Direction", self.direction_input)
        self.ignition_combo.currentIndexChanged.connect(self.update_parameters)
        self.speed_input.valueChanged.connect(self.update_parameters)
        self.direction_input.currentIndexChanged.connect(self.update_parameters)
        layout.addLayout(form)
        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Close)
        buttons.rejected.connect(dialog.close)
        layout.addWidget(buttons)
        return dialog

    def _create_engine_dialog(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("Engine")
        dialog.setMinimumWidth(360)
        layout = QVBoxLayout(dialog)
        layout.setContentsMargins(16, 16, 16, 16)
        layout.setSpacing(16)
        form = QFormLayout()
        form.setHorizontalSpacing(16)
        form.setVerticalSpacing(12)
        form.setFieldGrowthPolicy(QFormLayout.FieldGrowthPolicy.AllNonFixedFieldsGrow)
        self.rpm_input = QSpinBox()
        self.rpm_input.setRange(0, 8000)
        self.rpm_input.setSingleStep(100)
        self.rpm_input.setSuffix(" rpm")
        form.addRow("RPM", self.rpm_input)
        self.injection_input = QSpinBox()
        self.injection_input.setRange(0, 65534)
        self.injection_input.setSingleStep(10)
        self.injection_input.setSuffix(" µl/update")
        self.injection_input.setToolTip("Volume added to the cumulative fuel counter at each CAN update.")
        form.addRow("Injection", self.injection_input)
        self.coolant_input = QSpinBox()
        self.oil_input = QSpinBox()
        for field in (self.coolant_input, self.oil_input):
            field.setRange(-48, 206)
            field.setSuffix(" °C")
            field.setValue(90)
        form.addRow("Coolant", self.coolant_input)
        form.addRow("Oil temp", self.oil_input)
        for field in (self.rpm_input, self.injection_input, self.coolant_input, self.oil_input):
            field.valueChanged.connect(self.update_parameters)
        layout.addLayout(form)
        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Close)
        buttons.rejected.connect(dialog.close)
        layout.addWidget(buttons)
        return dialog

    def _create_transmission_dialog(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("Transmission")
        dialog.setMinimumWidth(360)
        layout = QVBoxLayout(dialog)
        layout.setContentsMargins(16, 16, 16, 16)
        layout.setSpacing(16)
        form = QFormLayout()
        form.setHorizontalSpacing(16)
        form.setVerticalSpacing(12)
        form.setFieldGrowthPolicy(QFormLayout.FieldGrowthPolicy.AllNonFixedFieldsGrow)
        self.selector_input = QComboBox()
        self.selector_input.addItems(TRANSMISSION_SELECTORS)
        self.program_input = QComboBox()
        self.program_input.addItems(DRIVE_PROGRAMS)
        self.gear_input = QSpinBox()
        self.gear_input.setRange(0, 0x7FFFFFFF)
        self.gear_input.setSpecialValueText("None")
        form.addRow("Selector", self.selector_input)
        form.addRow("Program", self.program_input)
        form.addRow("Gear", self.gear_input)
        self.program_input.setEnabled(False)
        self.gear_input.setEnabled(False)
        self.selector_input.currentIndexChanged.connect(self.update_transmission)
        self.program_input.currentIndexChanged.connect(self.update_transmission)
        self.gear_input.valueChanged.connect(self.update_transmission)
        layout.addLayout(form)
        buttons = QDialogButtonBox(QDialogButtonBox.StandardButton.Close)
        buttons.rejected.connect(dialog.close)
        layout.addWidget(buttons)
        return dialog

    def _create_check_dialog(self):
        dialog = QDialog(self)
        dialog.setWindowTitle("Check Control")
        dialog.resize(540, 410)
        layout = QVBoxLayout(dialog)
        layout.setContentsMargins(16, 16, 16, 16)
        layout.setSpacing(12)
        self.check_table = QTableWidget(8, 2)
        self.check_table.setHorizontalHeaderLabels(["Message", "Active"])
        self.check_table.setVerticalHeaderLabels([str(index + 1) for index in range(8)])
        self.check_table.horizontalHeader().setStretchLastSection(False)
        self.check_table.setColumnWidth(0, 350)
        self.check_table.setColumnWidth(1, 80)
        self.check_choices = []
        self.check_active = []
        for row in range(8):
            self.check_table.setRowHeight(row, 36)
            choice = QComboBox()
            choice.addItem("Empty", None)
            for message_id, label in CHECK_CONTROL_MESSAGES.items():
                choice.addItem(label, message_id)
            choice.setMaxVisibleItems(12)
            active = QCheckBox()
            active.setEnabled(False)
            active.setAccessibleName(f"Slot {row + 1} active")
            active_cell = QWidget()
            active_layout = QHBoxLayout(active_cell)
            active_layout.setContentsMargins(8, 0, 8, 0)
            active_layout.setAlignment(Qt.AlignmentFlag.AlignCenter)
            active_layout.addWidget(active)
            self.check_choices.append(choice)
            self.check_active.append(active)
            self.check_table.setCellWidget(row, 0, choice)
            self.check_table.setCellWidget(row, 1, active_cell)
            choice.currentIndexChanged.connect(lambda index, row=row: self.change_check_message(row))
            active.toggled.connect(self.update_checks)
        layout.addWidget(self.check_table)
        close = QDialogButtonBox(QDialogButtonBox.StandardButton.Close)
        close.rejected.connect(dialog.close)
        layout.addWidget(close)
        return dialog

    def change_check_message(self, row):
        occupied = self.check_choices[row].currentData() is not None
        active = self.check_active[row]
        active.blockSignals(True)
        active.setChecked(occupied)
        active.setEnabled(occupied)
        active.blockSignals(False)
        self.update_checks()

    def update_checks(self):
        if self.loaded and not self.external_diagnostics:
            slots = [
                CheckSlot(choice.currentData(), active.isChecked())
                for choice, active in zip(self.check_choices, self.check_active)
            ]
            try:
                self.presets.set_slots(slots)
            except (ValueError, RuntimeError) as error:
                self._set_message(str(error))

    def update_transmission(self):
        driving = self.selector_input.currentText() == "D"
        self.program_input.setEnabled(driving)
        program = self.program_input.currentText()
        blocked = self.gear_input.blockSignals(True)
        manual = driving and program == "Manual"
        self.gear_input.setMinimum(1 if manual else 0)
        self.gear_input.setSpecialValueText("" if manual else "None")
        self.gear_input.blockSignals(blocked)
        self.gear_input.setEnabled(driving)
        if self.loaded and not self.external_diagnostics:
            try:
                self.presets.update_transmission(
                    self.selector_input.currentText(), self.program_input.currentText(), self.gear_input.value()
                )
                self._set_message("")
            except (ValueError, RuntimeError) as error:
                self._set_message(str(error))

    def update_parameters(self):
        if not self.loaded or self.external_diagnostics:
            return
        self.presets.speed = self.speed_input.value()
        self.presets.reverse = self.direction_input.currentIndex() == 1
        self.presets.rpm = self.rpm_input.value()
        self.presets.injection = self.injection_input.value()
        self.presets.coolant = self.coolant_input.value()
        self.presets.oil = self.oil_input.value()
        try:
            if self.presets.ignition != self.ignition_combo.currentText():
                self.presets.set_ignition(self.ignition_combo.currentText())
            else:
                self.presets.update_powertrain()
        except (ValueError, RuntimeError) as error:
            self._set_message(str(error))

    def set_clock(self):
        if self.loaded and not self.external_diagnostics:
            try:
                self.presets.set_clock(self.clock_input.dateTime().toPython())
                self._set_message(self.presets.clock_status)
            except (ValueError, RuntimeError) as error:
                self._set_message(str(error))

    def set_clock_now(self):
        self.clock_input.setDateTime(QDateTime.currentDateTime())
        self.set_clock()

    def _set_message(self, text):
        self.message.setText(text.splitlines()[0] if text else "")
        self.message.setToolTip(text)

    def _set_panel_button(self, button, pressed):
        if self.loaded and not self.external_diagnostics:
            try:
                self.engine.set_button(button, pressed)
            except (ValueError, RuntimeError) as error:
                self._set_message(str(error))

    def browse(self):
        self.open_files()

    def open_files(self, firmware=None, eeprom=None, chip=None):
        if self.coding_operation is not None or self.external_diagnostics:
            return False
        current_firmware = self.firmware_path if chip is None or chip == self.engine.chip else None
        dialog = FilesDialog(
            firmware or current_firmware, eeprom or self.eeprom_path, self, chip=chip or self.engine.chip
        )
        if dialog.exec() != QDialog.DialogCode.Accepted:
            return False
        return self.load_files(*dialog.paths(), chip=dialog.chip_input.currentText())

    def load_files(self, firmware, eeprom, chip=None):
        if self.coding_operation is not None or self.external_diagnostics:
            return False
        try:
            firmware, eeprom, image = read_images(firmware, eeprom, chip)
            chip = chip_for_image(firmware.read_bytes(), chip)
        except (OSError, ValueError) as error:
            self._set_message(str(error))
            return False
        was_running = self.run_timer.isActive()
        self.pause()
        previously_saved = self.eeprom_saved_bytes
        try:
            self.finish_page_persistence()
        except (OSError, RuntimeError, ValueError) as error:
            self._set_message(str(error))
            return False
        if eeprom == self.eeprom_path and self.eeprom_saved_bytes != previously_saved:
            image = self.eeprom_saved_bytes
        try:
            self.engine.load_files(firmware, eeprom, chip, image)
        except (OSError, RuntimeError, ValueError) as error:
            if was_running:
                self.toggle_run()
            self._set_message(str(error))
            return False
        self.units_dialog.close()
        self.cpu_status.setText(self.engine.chip)
        self.cpu_status.show()
        self.firmware_path = firmware
        self.eeprom_path = eeprom
        self.eeprom_saved_bytes = image
        self.page_pending_bytes = None
        self.firmware_sha256 = hashlib.sha256(self.firmware_path.read_bytes()).hexdigest()
        self.coding_index_status.clear()
        if self.engine.firmware:
            # The original identification handler reads its coding index from ROM.
            index = self.engine.read_memory(self.engine.firmware.coding_index_address, 1)[0]
            self.coding_index_status.setText(f"Coding index: C{index:02X}")
        self.coding_index_status.setVisible(bool(self.coding_index_status.text()))
        self.loaded = True
        self.presets.reset(self.firmware_sha256)
        self.can_controls.setEnabled(True)
        self.run_button.setEnabled(True)
        self.reset_button.setEnabled(True)
        for button in self.panel_buttons:
            button.setEnabled(True)
        self._set_message("")
        self.refresh_display()
        return True

    def pause(self):
        self.run_timer.stop()
        self.refresh_timer.stop()
        self.run_button.setText("Run")
        self.execution_status.setText("Paused")

    def toggle_run(self):
        if not self.loaded or self.coding_operation is not None or self.external_diagnostics:
            return
        if self.run_timer.isActive():
            self.pause()
            self.refresh_display()
        else:
            self._set_message("")
            self.run_button.setText("Pause")
            self.execution_status.setText("Running")
            self.run_timer.start()
            self.refresh_timer.start()

    def run_batch(self):
        if not self.loaded or self.external_diagnostics:
            return
        try:
            previous_clock_status = self.presets.clock_status
            self.presets.advance()
            if self.presets.clock_status != previous_clock_status:
                self._set_message(self.presets.clock_status)
            if not self.engine.run(50000, True):
                self.pause()
                self._set_message(self.engine.error())
            else:
                self.observe_page_persistence()
        except RuntimeError as error:
            self.pause()
            self._set_message(str(error))

    def reset(self):
        if self.coding_operation is not None or self.external_diagnostics:
            return
        if self.loaded:
            self.pause()
            try:
                self.finish_page_persistence()
            except (OSError, RuntimeError, ValueError) as error:
                self._set_message(str(error))
                return
            self.engine.reset()
            self.presets.reset(self.firmware_sha256)
            self._set_message("")
            self.update_transmission()
            self.refresh_display()

    def refresh_display(self):
        if self.closed or not self.loaded:
            return
        pixels, state = self.engine.lcd_frame()
        self.panel_view.upper_color, self.panel_view.lower_color = serial_backlights(self.engine.serial_output_state())
        self.panel_view.set_live_frame(pixels, state["width"], state["height"])

    def export_lcd(self):
        image = self.panel_view.frame_image
        if not image.isNull():
            path, _ = QFileDialog.getSaveFileName(self, "Save LCD", "lcd.png", "PNG image (*.png)")
            if path and not image.save(path, "PNG"):
                self._set_message("Cannot save LCD image")

    def coding_available(self):
        if self.coding_operation is not None or self.external_diagnostics:
            return False
        if not self.loaded or not firmware_for_hash(self.firmware_sha256):
            self._set_message("NETTODAT requires a supported C06 firmware")
            return False
        return True

    def read_nettodat(self):
        if not self.coding_available():
            return
        default = Path(__file__).resolve().parents[1] / "NETTODAT.TRC"
        path, _ = QFileDialog.getSaveFileName(self, "Read NETTODAT.TRC", str(default), "NETTODAT (*.TRC)")
        if not path:
            return
        destination = Path(path).resolve()
        protected = [value.resolve() for value in (self.firmware_path, self.eeprom_path) if value is not None]
        if destination in protected:
            self._set_message("Choose a separate output file")
            return

        def complete(blocks):
            destination.write_bytes(format_nettodat(blocks).encode("ascii"))
            return f"{destination.name} saved"

        self.start_coding("Read NETTODAT.TRC", read_coding(self.engine, self.coding_value), complete)

    def write_nettodat(self):
        if not self.coding_available():
            return
        path, _ = QFileDialog.getOpenFileName(
            self, "Write NETTODAT", "", "NETTODAT (*.TRC *.MAN *.trc *.man);;All files (*)"
        )
        if not path:
            return
        try:
            entries = parse_nettodat(Path(path).read_text(encoding="utf-8-sig"))
        except (OSError, UnicodeError, ValueError) as error:
            self._set_message(str(error))
            return

        def complete(count):
            saved = self.save_eeprom_file()
            return f"NETTODAT written to {self.eeprom_path.name}" if count or saved else "Coding is unchanged"

        self.start_coding(
            "Write NETTODAT",
            write_coding(self.engine, entries, self.coding_value),
            complete,
        )

    def save_eeprom_file(self):
        data = self.engine.eeprom_bytes()
        saved = save_eeprom(self.eeprom_path, data, self.eeprom_saved_bytes)
        self.eeprom_saved_bytes = data
        return saved

    def persistent_pages(self):
        return (
            self.loaded
            and not self.closed
            and getattr(getattr(self.engine, "firmware", None), "persistent_pages", False)
        )

    def completed_page_snapshot(self):
        data = self.engine.eeprom_bytes()
        if self.engine.read_memory(0x2CB4, 1)[0] > 3:
            return None
        flags = self.engine.read_memory(0x2CB8, 2)
        if flags[0] & 0x30 or flags[1] & 0x06:
            return None
        if self.engine.read_memory(0x2CA6, 2) != b"\x00\x00":
            return None
        if self.engine.read_memory(0x1196, 1) != b"\xff" or self.engine.read_memory(0x1192, 1)[0] & 4:
            return None
        if self.engine.read_memory(0x2CAC, 8) != data[0x25F:0x267]:
            return None
        return data

    def observe_page_persistence(self):
        if not self.persistent_pages() or self.external_diagnostics or self.coding_operation is not None:
            return
        data = self.completed_page_snapshot()
        if data is None or data == self.eeprom_saved_bytes:
            return
        if data != self.page_pending_bytes or not self.page_save_timer.isActive():
            self.page_pending_bytes = data
            self.page_save_timer.start()

    def save_pending_pages(self):
        if not self.persistent_pages() or self.external_diagnostics or self.coding_operation is not None:
            return
        try:
            data = self.completed_page_snapshot()
            if data is not None and data != self.eeprom_saved_bytes:
                self.save_eeprom_file()
            self.page_pending_bytes = None
        except (OSError, RuntimeError, ValueError) as error:
            self.pause()
            self._set_message(str(error))

    def finish_page_persistence(self):
        self.page_save_timer.stop()
        if not self.persistent_pages():
            return
        if self.external_diagnostics:
            raise RuntimeError("Wait for diagnostics before replacing or closing this session")
        data = self.engine.eeprom_bytes()
        flags = self.engine.read_memory(0x2CB8, 2)
        pending = data != self.eeprom_saved_bytes or flags[0] & 0x30 or flags[1] & 0x06
        if self.engine.read_memory(0x2CBE, 1)[0] & 1:
            pending = pending or self.completed_page_snapshot() is None
        if not pending:
            return
        # Explicit reset/load/close actions finish the original queued SPI transaction.
        # Inspection and the debounce timer never advance the guest.
        remaining = 5_000_000
        while self.completed_page_snapshot() is None:
            if remaining == 0:
                raise RuntimeError("EEPROM profile write did not finish; the current session was retained")
            self.presets.advance()
            batch = min(5000, remaining)
            if not self.engine.run(batch, True):
                raise RuntimeError(self.engine.error())
            remaining -= batch
        self.save_eeprom_file()
        self.page_pending_bytes = None

    def open_units(self):
        if not self.loaded or self.coding_operation is not None or self.external_diagnostics:
            return
        if not firmware_for_hash(self.firmware_sha256):
            self._set_message("Units require a supported C06 firmware")
            return
        if self.engine.read_memory(self.engine.firmware.units_ready_address, 1)[0] & 1:
            units = Units.from_firmware(self.engine)
        else:
            units = Units.from_eeprom(self.engine.eeprom_bytes())
        self.units_dialog.set_units(units)
        self.units_dialog.show()
        self.units_dialog.raise_()

    def set_units(self):
        if not self.loaded or self.coding_operation is not None or self.external_diagnostics:
            return
        if not firmware_for_hash(self.firmware_sha256):
            self._set_message("Units require a supported C06 firmware")
            return

        def complete(changed):
            saved = self.save_eeprom_file()
            return f"Units saved to {self.eeprom_path.name}" if changed or saved else "Units are unchanged"

        self.start_coding("Set units", apply_units(self.engine, self.units_dialog.units()), complete, total=0)

    def start_coding(self, title, operation, complete, total=15):
        if self.external_diagnostics:
            operation.close()
            return
        self.coding_resume = self.run_timer.isActive()
        self.pause()
        self.coding_operation = operation
        self.coding_complete = complete
        self.centralWidget().setEnabled(False)
        self.coding_progress = QProgressDialog("", "", 0, total, self)
        self.coding_progress.setWindowTitle(title)
        self.coding_progress.setWindowModality(Qt.WindowModality.ApplicationModal)
        self.coding_progress.setWindowFlag(Qt.WindowType.WindowCloseButtonHint, False)
        self.coding_progress.setCancelButton(None)
        self.coding_progress.setAutoClose(False)
        self.coding_progress.setAutoReset(False)
        self.coding_progress.setMinimumDuration(0)
        self.coding_progress.setValue(0)
        self.coding_progress.show()
        self.execution_status.setText(title)
        self.refresh_timer.start()
        self.coding_timer.start(0)

    def coding_value(self, value, total):
        if self.coding_progress is not None:
            self.coding_progress.setMaximum(total)
            self.coding_progress.setValue(value)

    def coding_tick(self):
        if self.coding_operation is None:
            return
        try:
            next(self.coding_operation)
            self.presets.observe_clock()
            if not self.engine.run(5000, True):
                raise RuntimeError(self.engine.error())
        except StopIteration as result:
            try:
                message = self.coding_complete(result.value)
            except (OSError, ValueError) as error:
                self.finish_coding(str(error), False)
            else:
                self.finish_coding(message, True)
        except (RuntimeError, ValueError) as error:
            self.finish_coding(str(error), False)
        else:
            self.coding_timer.start(0)

    def finish_coding(self, message, success):
        self.coding_timer.stop()
        operation = self.coding_operation
        self.coding_operation = None
        if operation is not None:
            operation.close()
        self.coding_complete = None
        self.coding_progress.close()
        self.coding_progress.deleteLater()
        self.coding_progress = None
        self.centralWidget().setEnabled(True)
        self.pause()
        clock = self.engine.can_source_state(11, controller=self.presets.controller)
        if self.presets.clock_request is not None and clock["enabled"]:
            # The coding bus restored a previously queued one-shot after the firmware reset.
            self.presets.clock_accepted = clock["accepted"]
            self.presets.clock_armed = True
        self.presets.advance()
        self.refresh_display()
        if success and self.coding_resume:
            self.toggle_run()
        self._set_message(message)

    def dragEnterEvent(self, event):
        if self.external_diagnostics:
            event.ignore()
            return
        if event.mimeData().hasUrls() and any(url.isLocalFile() for url in event.mimeData().urls()):
            event.acceptProposedAction()

    def dropEvent(self, event):
        if self.external_diagnostics:
            event.ignore()
            return
        firmware = None
        eeprom = None
        for url in event.mimeData().urls():
            if url.isLocalFile():
                path = Path(url.toLocalFile())
                try:
                    if path.stat().st_size == 1024:
                        eeprom = path
                    else:
                        firmware = path
                except OSError as error:
                    self._set_message(str(error))
                    return
        if firmware is not None or eeprom is not None:
            self.open_files(firmware, eeprom)
            event.acceptProposedAction()

    def start_obd(self, port=DEFAULT_PORT):
        if self.obd_service is not None:
            raise RuntimeError("The OBD socket is already running")
        self.obd_service = ObdService(self, port=port)
        return self.obd_service

    def begin_external_diagnostics(self):
        if not self.loaded or self.closed or self.coding_operation is not None or self.external_diagnostics:
            return False
        self.obd_resume = self.run_timer.isActive()
        self.pause()
        for button in range(3):
            self.engine.set_button(button, False)
        controls = [
            self.file_buttons["open"],
            self.file_buttons["read"],
            self.file_buttons["write"],
            self.run_button,
            self.reset_button,
            self.can_controls,
            self.vehicle_dialog,
            self.engine_dialog,
            self.transmission_dialog,
            self.check_dialog,
            self.units_dialog,
        ]
        self.obd_controls = [(control, control.isEnabled()) for control in controls]
        self.external_diagnostics = True
        for control, _ in self.obd_controls:
            control.setEnabled(False)
        self.execution_status.setText("OBD")
        self.refresh_timer.start()
        return True

    def finish_external_diagnostics(self, message="", resume=True):
        self.external_diagnostics = False
        for control, enabled in self.obd_controls:
            control.setEnabled(enabled)
        self.obd_controls.clear()
        self.pause()
        clock = self.engine.can_source_state(11, controller=self.presets.controller)
        if self.presets.clock_request is not None and clock["enabled"]:
            self.presets.clock_accepted = clock["accepted"]
            self.presets.clock_armed = True
        self.presets.observe_clock()
        self.refresh_display()
        if resume and self.obd_resume:
            self.toggle_run()
        if message:
            self._set_message(message)

    def closeEvent(self, event):
        if self.coding_operation is not None:
            event.ignore()
            return
        self.pause()
        try:
            self.finish_page_persistence()
        except (OSError, RuntimeError, ValueError) as error:
            self._set_message(str(error))
            event.ignore()
            return
        if self.obd_service is not None:
            self.obd_service.close()
        self.pause()
        self.page_save_timer.stop()
        self.check_dialog.close()
        self.vehicle_dialog.close()
        self.units_dialog.close()
        self.transmission_dialog.close()
        self.engine_dialog.close()
        if not self.closed:
            self.engine.close()
            self.closed = True
        super().closeEvent(event)
