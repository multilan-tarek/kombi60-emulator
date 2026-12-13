"""Launch the cross-platform Qt desktop."""

import argparse
import sys
from pathlib import Path

from PySide6.QtCore import QTimer
from PySide6.QtWidgets import QApplication

from .native import Engine
from .firmware import FLASH_SIZES
from .obd import DEFAULT_PORT
from .window import MainWindow


def main(argv=None):
    parser = argparse.ArgumentParser(description="E60 instrument cluster emulator")
    parser.add_argument("dump", nargs="?", type=Path)
    parser.add_argument("--screenshot", type=Path, help="Save the rendered window and exit")
    parser.add_argument("--run", action="store_true", help="Start firmware execution after loading")
    parser.add_argument(
        "--chip",
        choices=tuple(FLASH_SIZES),
        help="Chip profile (known firmware is detected automatically)",
    )
    parser.add_argument("--eeprom", type=Path, help="Open a required 1024-byte EEPROM file")
    parser.add_argument(
        "--obd-port",
        type=int,
        default=DEFAULT_PORT,
        help="Loopback OBD TCP port (default: 6801; 0 disables)",
    )
    arguments = parser.parse_args(argv)
    if not 0 <= arguments.obd_port <= 65535:
        parser.error("OBD port must be 0..65535")
    eeprom_path = arguments.eeprom
    if arguments.screenshot and (not arguments.dump or not eeprom_path):
        parser.error("Firmware and EEPROM files are required")
    application = QApplication.instance() or QApplication(sys.argv[:1])
    application.setStyle("Fusion")
    application.setApplicationName("Cluster Emulator")
    application.setOrganizationName("Cluster Emu")
    try:
        engine = Engine()
    except (OSError, RuntimeError) as error:
        print(str(error), file=sys.stderr)
        return 2
    window = MainWindow(engine)
    if arguments.dump and eeprom_path:
        if not window.load_files(arguments.dump, eeprom_path, chip=arguments.chip):
            print(window.message.text(), file=sys.stderr)
            window.close()
            return 2
    else:
        window.show()
        if not window.open_files(arguments.dump, eeprom_path, chip=arguments.chip):
            window.close()
            return 0
    try:
        if arguments.obd_port:
            window.start_obd(arguments.obd_port)
    except (OSError, RuntimeError) as error:
        print(f"Cannot start OBD socket: {error}", file=sys.stderr)
        window.close()
        return 2
    window.show()
    window.raise_()
    window.activateWindow()
    if arguments.run:
        QTimer.singleShot(0, window.toggle_run)
    screenshot_result = [0]
    if arguments.screenshot:

        def capture():
            if not window.grab().save(str(arguments.screenshot), "PNG"):
                screenshot_result[0] = 1
            window.close()

        QTimer.singleShot(200, capture)
    try:
        return application.exec() or screenshot_result[0]
    finally:
        window.close()


if __name__ == "__main__":
    raise SystemExit(main())
