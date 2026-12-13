"""Verified firmware identities and their generation-specific application locations."""

import hashlib
import struct
from dataclasses import dataclass, replace

GEN1_SHA256 = "5c46be0e17d54a6bf37751730096236fd6ebdef3c69e1f733ee088882a6e9f55"
GEN2_SHA256 = "92f88e4c93179747da706d2b90164211aa9f69d0096c48135ecf5436c3461ad8"
FLASH_SIZES = {"M90F394H": 393216, "M90F395H": 524288}
_generated_firmwares = {}


@dataclass(frozen=True)
class Firmware:
    chip: str
    generation: int
    coding_index_address: int
    input_controller: int
    diagnostic_controller: int
    units_profile_address: int
    units_state_address: int
    units_ready_address: int
    clock_done_address: int
    clock_pending_address: int
    distance_calibration_address: int
    persistent_pages: bool = False
    custom_coding: bool = False


FIRMWARES = {
    GEN1_SHA256: Firmware("M90F394H", 1, 0xF90042, 1, 1, 0x1F00, 0x1F01, 0x1F08, 0x0508, 0x1DB8, 0x0BDE),
    GEN2_SHA256: Firmware("M90F395H", 2, 0xF80042, 0, 0, 0x2CB4, 0x2CB5, 0x2CBE, 0x0D64, 0x2B76, 0x1632),
}


def chip_for_image(data, chip=None):
    known = firmware_for_image(data)
    if known:
        if chip is not None and chip != known.chip:
            raise ValueError(f"This firmware belongs to {known.chip}")
        return known.chip
    if chip is None:
        if len(data) != FLASH_SIZES["M90F394H"]:
            raise ValueError("Select the chip for this firmware")
        chip = "M90F394H"
    if chip not in FLASH_SIZES:
        raise ValueError(f"Unsupported chip profile: {chip}")
    if len(data) != FLASH_SIZES[chip]:
        raise ValueError(f"{chip} firmware must contain {FLASH_SIZES[chip]} bytes")
    return chip


def firmware_for_hash(digest):
    return FIRMWARES.get(digest) or _generated_firmwares.get(digest)


def firmware_for_image(data):
    digest = hashlib.sha256(data).hexdigest()
    known = firmware_for_hash(digest)
    if known is not None:
        return known
    if len(data) != FLASH_SIZES["M90F395H"]:
        return None
    header = data[0x74000:0x74040]
    if header[:8] != b"CLBCPG2\0":
        return None
    version, size, count, entry_size, registry, schema, group, reserved = struct.unpack_from("<HHHHIHBB", header, 8)
    if (version, size, entry_size, group, reserved) != (1, 64, 16, 7, 0) or schema not in (1, 2):
        return None
    if not 1 <= count <= 128 or not 0xFF4100 <= registry < 0xFF8000:
        return None
    if registry + count * entry_size > 0xFF8000:
        return None
    if header[0x18:0x38] != bytes.fromhex(GEN2_SHA256) or header[0x38:0x40] != b"0101LV0F":
        return None
    if data[:8] != header[0x38:0x40]:
        return None
    # This schema declares the known Gen2 state layout; it does not verify a flash signature.
    known = replace(FIRMWARES[GEN2_SHA256], persistent_pages=True, custom_coding=schema == 2)
    _generated_firmwares[digest] = known
    return known
