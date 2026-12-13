"""Optional real Qt/socket diagnostics; source images remain unchanged."""

import argparse
import socket
import tempfile
import threading
import time
from pathlib import Path

from PySide6.QtCore import QEventLoop
from PySide6.QtWidgets import QApplication

from ui.native import Engine
from ui.obd import FastClient
from ui.window import MainWindow


def wait_for(application, condition, message, timeout=45):
    deadline = time.monotonic() + timeout
    while not condition():
        if time.monotonic() >= deadline:
            raise RuntimeError(message)
        application.processEvents(QEventLoop.ProcessEventsFlag.AllEvents, 5)
        time.sleep(0.001)


def check(firmware, eeprom):
    application = QApplication.instance() or QApplication([])
    application.setStyle("Fusion")
    original = eeprom.read_bytes()
    with tempfile.TemporaryDirectory(prefix="cluster-obd-ui-") as temporary:
        image = Path(temporary) / "eeprom.bin"
        image.write_bytes(original)
        engine = Engine()
        window = MainWindow(engine)
        client = None
        responses = {}
        finished = threading.Event()
        release = threading.Event()

        def exchange():
            try:
                with FastClient(port=service.port, timeout=40) as connection:
                    for request in ("1a80", "222502", "1085"):
                        responses[request] = connection.request(bytes.fromhex(request))
                    finished.set()
                    release.wait(5)
            except BaseException as error:
                responses["error"] = repr(error)
                finished.set()

        try:
            assert window.load_files(firmware, image), window.message.text()
            window.show()
            assert engine.state()["instructions"] == 0
            service = window.start_obd(port=0)
            client = threading.Thread(target=exchange)
            client.start()
            wait_for(application, lambda: service.active or finished.is_set(), "OBD connection was not accepted")
            assert service.active, responses
            assert engine.eeprom_state()["writable"]
            assert not window.run_timer.isActive() and window.refresh_timer.isActive()
            assert not window.file_buttons["open"].isEnabled() and not window.reset_button.isEnabled()
            assert not engine.can_source_state(9, controller=window.presets.controller)["enabled"]
            wait_for(application, finished.is_set, "Original firmware did not answer over TCP")
            assert "error" not in responses, (responses, service.last_error)
            assert responses["1a80"][:2] == bytes.fromhex("5a80"), responses
            assert responses["1a80"][2:8] == firmware.read_bytes()[0x24:0x2A], responses
            assert responses["222502"][:3] == bytes.fromhex("622502"), responses
            assert responses["1085"] == bytes.fromhex("7f1022"), responses
            assert engine.state()["instructions"] > 1_000_000
            assert engine.can_repeat_state()["enabled"] and engine.can_repeat_state()["emitted"] > 0
            assert not window.panel_view.frame_image.isNull()
            release.set()
            wait_for(application, lambda: not service.active, "OBD ownership did not end after disconnect")
            client.join(5)
            assert not client.is_alive()
            assert not window.run_timer.isActive() and not window.external_diagnostics
            assert window.file_buttons["open"].isEnabled() and window.can_controls.isEnabled()
            assert engine.can_source_state(9, controller=window.presets.controller)["enabled"]
            assert engine.state()["rom_writes"] == 0
            assert not engine.eeprom_state()["writable"]
            assert image.read_bytes() == original

            # A malformed stream after ownership starts must restore the prior Running state.
            window.toggle_run()
            with socket.create_connection(("127.0.0.1", service.port), timeout=5) as raw:
                raw.sendall(b"\x82")
                wait_for(application, lambda: service.active, "Second OBD connection was not accepted")
                raw.sendall(bytes.fromhex("60 f1 1a 9b 89"))
                wait_for(application, lambda: not service.active, "Malformed FAST stream was not disconnected")
            assert window.run_timer.isActive() and window.can_controls.isEnabled()
            assert service.last_error == "BMW-FAST checksum mismatch"
            window.pause()
            print(
                f"{engine.chip}: real Qt TCP 1A80/222502/1085, cold boot, ownership and recovery passed; "
                + ", ".join(f"{key}={value.hex(' ')}" for key, value in responses.items()),
                flush=True,
            )
        finally:
            release.set()
            window.close()
            if client is not None:
                client.join(5)
        assert service.closed and not service.timer.isActive()
        assert eeprom.read_bytes() == original and image.read_bytes() == original


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("firmware", type=Path)
    parser.add_argument("eeprom", type=Path)
    arguments = parser.parse_args()
    check(arguments.firmware, arguments.eeprom)
