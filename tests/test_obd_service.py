"""Check Qt ownership and recovery without opening a network port."""

import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from PySide6.QtWidgets import QApplication

from ui.native import Engine
from ui.window import MainWindow


class SocketPeerStub:
    def recv(self, count):
        raise BlockingIOError()


class SocketStub:
    def __init__(self, engine, port):
        self.port = port
        self.connection = SocketPeerStub()
        self.gateway = SimpleNamespace(controller=1)
        self.last_error = ""
        self.closed = False

    def poll(self):
        pass

    def disconnect(self):
        self.connection = None

    def close(self):
        self.disconnect()
        self.closed = True


class ObdServiceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.application = QApplication.instance() or QApplication([])

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        root = Path(self.directory.name)
        self.flash = root / "flash.bin"
        data = bytearray(b"\xff" * 393216)
        data[0x5A000:0x5A002] = b"\x60\xfe"
        self.flash.write_bytes(data)
        self.eeprom = root / "eeprom.bin"
        self.eeprom.write_bytes(b"\xff" * 1024)
        self.engine = Engine()
        self.window = MainWindow(self.engine)
        self.addCleanup(self.window.close)
        self.assertTrue(self.window.load_files(self.flash, self.eeprom))

    def attach(self):
        with patch("ui.obd_service.LoopbackServer", SocketStub):
            service = self.window.start_obd(port=0)
        service.timer.stop()
        service.tick()
        service.timer.stop()
        return service

    def disconnect(self, service, message=""):
        service.server.last_error = message
        service.server.disconnect()
        with patch.object(service, "_controller_ready", return_value=True):
            service.tick()
        service.timer.stop()

    def test_window_does_not_bind_without_cli_attachment(self):
        self.assertIsNone(self.window.obd_service)
        self.assertFalse(self.window.external_diagnostics)

    def test_connection_owns_cpu_and_restores_paused_controls_and_sources(self):
        before = self.engine.can_source_state(9)
        self.window.file_buttons["write"].setEnabled(False)
        service = self.attach()
        self.assertTrue(service.active and self.window.external_diagnostics)
        self.assertFalse(self.window.run_timer.isActive())
        self.assertTrue(self.window.refresh_timer.isActive())
        self.assertEqual(self.window.execution_status.text(), "OBD")
        self.assertFalse(self.window.file_buttons["open"].isEnabled())
        self.assertFalse(self.window.reset_button.isEnabled())
        self.assertFalse(self.window.can_controls.isEnabled())
        self.assertTrue(self.window.file_buttons["save_lcd"].isEnabled())
        self.assertFalse(self.engine.can_source_state(9)["enabled"])
        self.assertTrue(self.engine.can_repeat_state()["enabled"])
        self.assertTrue(self.engine.eeprom_state()["writable"])
        state = self.engine.state()
        self.window.run_batch()
        self.window.toggle_run()
        self.window.reset()
        self.assertFalse(self.window.load_files(self.flash, self.eeprom))
        self.assertFalse(self.window.coding_available())
        self.window.set_units()
        self.assertIsNone(self.window.coding_operation)
        self.assertEqual(self.engine.state(), state)
        self.disconnect(service)
        after = self.engine.can_source_state(9)
        for field in ("identifier", "length", "flags", "interval", "emitted", "accepted", "data"):
            self.assertEqual(after[field], before[field])
        self.assertTrue(after["enabled"])
        self.assertFalse(self.window.run_timer.isActive())
        self.assertFalse(self.window.refresh_timer.isActive())
        self.assertFalse(self.window.external_diagnostics)
        self.assertFalse(self.engine.eeprom_state()["writable"])
        self.assertTrue(self.window.file_buttons["open"].isEnabled())
        self.assertFalse(self.window.file_buttons["write"].isEnabled())
        self.assertTrue(self.window.can_controls.isEnabled())

    def test_transport_error_restores_running_state(self):
        self.window.toggle_run()
        service = self.attach()
        self.assertFalse(self.window.run_timer.isActive())
        self.disconnect(service, "BMW-FAST checksum mismatch")
        self.assertTrue(self.window.run_timer.isActive())
        self.assertTrue(self.window.refresh_timer.isActive())
        self.assertEqual(self.window.execution_status.text(), "Running")
        self.assertEqual(self.window.message.text(), "BMW-FAST checksum mismatch")

    def test_disconnect_before_can_initialization_restores_controls(self):
        service = self.attach()
        self.assertTrue(service.active)
        with patch.object(service.server.connection, "recv", return_value=b""):
            service.tick()
        service.timer.stop()
        self.assertFalse(service.active or self.window.external_diagnostics)
        self.assertTrue(self.window.file_buttons["open"].isEnabled())
        self.assertTrue(self.engine.can_source_state(9)["enabled"])

    def test_disconnect_retains_preexisting_eeprom_write_permission(self):
        self.engine.set_eeprom_writable(True)
        service = self.attach()
        self.disconnect(service)
        self.assertTrue(self.engine.eeprom_state()["writable"])
        self.engine.set_eeprom_writable(False)

    def test_local_coding_keeps_ownership_when_client_connects(self):
        operation = (None for _ in ())
        self.window.coding_operation = operation
        try:
            service = self.attach()
            self.assertFalse(service.active or self.window.external_diagnostics)
            self.assertIsNone(service.server.connection)
            self.assertIs(self.window.coding_operation, operation)
        finally:
            operation.close()
            self.window.coding_operation = None

    def test_close_releases_socket_and_sources_before_destroying_engine(self):
        service = self.attach()
        close = self.engine.close

        def verify_close():
            self.assertTrue(service.closed and service.server.closed)
            self.assertFalse(service.active or service.timer.isActive())
            self.assertFalse(self.window.external_diagnostics)
            self.assertTrue(self.engine.can_source_state(9)["enabled"])
            close()

        with patch.object(self.engine, "close", side_effect=verify_close):
            self.window.close()
        self.assertTrue(self.window.closed)

    def test_bind_error_keeps_window_usable(self):
        with patch("ui.obd_service.LoopbackServer", side_effect=OSError("Address already in use")):
            with self.assertRaises(OSError):
                self.window.start_obd()
        self.assertIsNone(self.window.obd_service)
        self.assertFalse(self.window.external_diagnostics)
        self.assertTrue(self.window.file_buttons["open"].isEnabled())


if __name__ == "__main__":
    unittest.main()
