"""Run the loopback OBD gateway on the Qt/native engine owner thread."""

from PySide6.QtCore import QObject, QTimer

from .coding import coding_bus
from .obd import DEFAULT_PORT, LoopbackServer


class ObdService(QObject):
    def __init__(self, window, port=DEFAULT_PORT):
        super().__init__(window)
        self.window = window
        self.server = LoopbackServer(window.engine, port=port)
        self.port = self.server.port
        self.active = False
        self.forwarding = False
        self.closed = False
        self.bus = None
        self.eeprom_writable = None
        self.last_error = ""
        self.timer = QTimer(self)
        self.timer.setSingleShot(True)
        self.timer.timeout.connect(self.tick)
        self.timer.start(5)

    def _controller_ready(self):
        controller = self.server.gateway.controller
        control = 0x3700 if controller == 0 else 0x3900
        return not self.window.engine.read_memory(control, 1)[0] & 1

    def _poll(self):
        if not self.active or self.forwarding:
            self.server.poll()
            return
        if self.server.connection is None:
            return
        if self._controller_ready():
            self.forwarding = True
            self.server.poll()
            return
        # Keep receiving/disconnecting while a paused, cold guest initializes CAN.
        try:
            data = self.server.connection.recv(4096)
            if not data:
                self.server.disconnect()
            else:
                self.server.gateway.feed(data)
        except BlockingIOError:
            pass
        except (OSError, RuntimeError, ValueError) as error:
            self.server.last_error = str(error)
            self.server.disconnect()

    def _release(self, message="", resume=True):
        self.active = False
        self.forwarding = False
        bus, self.bus = self.bus, None
        try:
            if bus is not None:
                bus.__exit__(None, None, None)
        except (RuntimeError, ValueError) as error:
            message = str(error)
            resume = False
        finally:
            writable, self.eeprom_writable = self.eeprom_writable, None
            if writable is not None:
                try:
                    self.window.engine.set_eeprom_writable(writable)
                except (RuntimeError, ValueError) as error:
                    message = str(error)
                    resume = False
            if self.window.external_diagnostics:
                self.window.finish_external_diagnostics(message, resume=resume)
        if message:
            self.last_error = message

    def tick(self):
        if self.closed:
            return
        try:
            self._poll()
            if self.server.connection is not None and not self.active:
                if not self.window.begin_external_diagnostics():
                    self.server.disconnect()
                else:
                    state = self.window.engine.eeprom_state()
                    if "writable" not in state:
                        raise RuntimeError("Native EEPROM write state is unavailable")
                    self.eeprom_writable = bool(state["writable"])
                    self.window.engine.set_eeprom_writable(True)
                    self.bus = coding_bus(self.window.engine)
                    self.bus.__enter__()
                    self.active = True
                    self.last_error = ""
            if self.active and self.server.connection is None:
                self._release(self.server.last_error)
            if self.active:
                if not self.window.engine.run(5000, True):
                    raise RuntimeError(self.window.engine.error())
                self._poll()
                if self.server.connection is None:
                    self._release(self.server.last_error)
        except (OSError, RuntimeError, ValueError) as error:
            self.server.disconnect()
            self._release(str(error), resume=False)
        if not self.closed:
            self.timer.start(0 if self.active else 5)

    def close(self):
        if self.closed:
            return
        self.closed = True
        self.timer.stop()
        try:
            self.server.close()
        finally:
            self._release(resume=False)
