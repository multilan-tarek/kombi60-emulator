# Cluster Emulator

C++20 and PySide6 for macOS and Linux. Requires CMake 3.24+, a C++20 compiler and Python 3.10-3.14 with pip.

## Build

```sh
./build.sh
```

The script prepares `.venv`, installs the UI dependencies and builds the native core in `build/`.

## Run

```sh
./start.sh
```

Choose firmware and EEPROM in the file dialog.

```sh
./start.sh /path/to/cluster.bin --eeprom /path/to/eeprom.bin --run
```

## Flasher connection

Start the emulator with its local OBD socket:

```sh
./start.sh --obd-port 6801 --run
```

Start the flasher in another terminal:

```sh
../kombi60-obd-flasher/start.sh --host 127.0.0.1 --port 6801
```

Both ports must match. `--obd-port 0` disables the socket.
