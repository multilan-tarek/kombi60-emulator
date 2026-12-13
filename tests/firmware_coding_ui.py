"""Optional Qt header-button check against the unchanged private firmware."""

import sys
import tempfile
import time
from datetime import datetime
from pathlib import Path
from unittest.mock import patch

from PySide6.QtWidgets import QApplication

from ui.coding import parse_nettodat
from ui.native import Engine
from ui.window import MainWindow


def wait_for_coding(application, window):
    deadline = time.monotonic() + 60
    while window.coding_operation is not None:
        if time.monotonic() >= deadline:
            raise RuntimeError("Qt coding operation timed out")
        application.processEvents()
        time.sleep(0.001)


def check(path):
    application = QApplication.instance() or QApplication([])
    application.setStyle("Fusion")
    engine = Engine()
    window = MainWindow(engine)
    try:
        with tempfile.TemporaryDirectory(prefix="cluster-nettodat-ui-") as temporary:
            root = Path(temporary)
            image = root / "synthetic.bin"
            original = b"\xff" * 1024
            image.write_bytes(original)
            assert window.load_files(path, image)
            assert window.coding_index_status.text() == "Coding index: C06"
            assert engine.state()["instructions"] == 0
            window.show()
            window.toggle_run()
            destination = root / "NETTODAT.TRC"
            with patch("ui.window.QFileDialog.getSaveFileName", return_value=(str(destination), "")):
                window.file_buttons["read"].click()
            wait_for_coding(application, window)
            assert window.message.text() == "NETTODAT.TRC saved", window.message.text()
            assert len(parse_nettodat(destination.read_text())) == 264
            assert window.run_timer.isActive()
            window.pause()
            manipulation = root / "NETTODAT.MAN"
            contents = b"M 00300101,0001,01,00\r\n"
            manipulation.write_bytes(contents)
            window.presets.set_clock(datetime(2024, 2, 29, 10, 23, 45))
            with patch("ui.window.QFileDialog.getOpenFileName", return_value=(str(manipulation), "")):
                window.file_buttons["write"].click()
            wait_for_coding(application, window)
            assert window.message.text() == "NETTODAT written to synthetic.bin", window.message.text()
            assert window.coding_index_status.text() == "Coding index: C06"
            assert not window.run_timer.isActive()
            assert window.centralWidget().isEnabled() and all(
                button.isEnabled() for button in window.file_buttons.values()
            )
            assert engine.eeprom_bytes()[0x33] == 0xFE
            assert engine.read_memory(0x24F9, 1) == b"\xfe"
            assert window.presets.clock_saw_init
            for _ in range(100):
                window.presets.advance()
                assert engine.run(5000, True), engine.error()
                if window.presets.clock_request is None and engine.read_memory(0x1DB9, 2) == bytes([10, 23]):
                    break
            assert window.presets.clock_request is None
            assert engine.read_memory(0x1DB9, 2) == bytes([10, 23])
            persisted = image.read_bytes()
            assert persisted != original
            assert persisted[0x33] == 0xFE
            assert image.with_name(image.name + ".bak").read_bytes() == original
            assert window.load_files(path, image)
            assert engine.eeprom_bytes() == persisted
            for _ in range(30):
                assert engine.run(100000, True), engine.error()
            assert engine.read_memory(0x24F9, 1) == b"\xfe"
            assert manipulation.read_bytes() == contents
            assert application.style().objectName() == "fusion"
            assert window.windowTitle() == "Cluster Emulator"
            print(
                "Fusion UI: required files, persistent NETTODAT write, backup, reload and live RAM passed", flush=True
            )
    finally:
        if window.coding_operation is not None:
            window.coding_timer.stop()
            window.coding_operation.close()
            window.coding_operation = None
        window.close()


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: firmware_coding_ui.py M90F394H_DUMP")
    check(Path(sys.argv[1]))
