"""Persist a verified EEPROM working image with a recoverable original."""

import os
import stat
import tempfile
from pathlib import Path


def save_eeprom(path, data, expected):
    data = bytes(data)
    expected = bytes(expected)
    if len(data) != 1024 or len(expected) != 1024:
        raise ValueError("EEPROM images must contain 1024 bytes")
    path = Path(path).resolve(strict=True)
    if path.read_bytes() != expected:
        raise ValueError("EEPROM file changed on disk; reopen the files before writing")
    if data == expected:
        return False
    mode = stat.S_IMODE(path.stat().st_mode)
    if mode & 0o222 == 0:
        raise PermissionError("EEPROM file is read-only")
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(
            prefix=f".{path.name}.", suffix=".tmp", dir=path.parent, delete=False
        ) as output:
            temporary = Path(output.name)
            output.write(data)
            output.flush()
            os.fsync(output.fileno())
        temporary.chmod(mode)
        if path.read_bytes() != expected:
            raise ValueError("EEPROM file changed on disk; reopen the files before writing")
        generation = 0
        while True:
            suffix = ".bak" if generation == 0 else f".bak.{generation}"
            backup = path.with_name(path.name + suffix)
            try:
                with backup.open("xb") as output:
                    output.write(expected)
                    output.flush()
                    os.fsync(output.fileno())
                break
            except FileExistsError:
                generation += 1
        backup.chmod(mode)
        if path.read_bytes() != expected:
            raise ValueError("EEPROM file changed on disk; reopen the files before writing")
        os.replace(temporary, path)
        temporary = None
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    return True
