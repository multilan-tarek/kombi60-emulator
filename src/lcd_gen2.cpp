#include "lcd_gen2.h"

#include <cstddef>
#include <stdexcept>

namespace cluster {

void LcdGen2::reset() {
    registers.fill(0);
    // Power-on GRAM is not established. Zero is the deterministic initial state before firmware clears GRAM.
    ram.fill(0);
    index = 0;
    x = 0;
    y = 0;
    read_latch = 0;
    output = 0xFF;
    gram_written = false;
}

void LcdGen2::validate_window() const {
    if (registers[8] > registers[9] || registers[9] >= 90 || registers[10] > registers[11] || registers[11] >= 160 ||
        x < registers[8] || x > registers[9] || y < registers[10] || y > registers[11]) {
        throw std::runtime_error("Gen2 LCD window is outside the observed 90x160 byte space");
    }
    // Current firmware configuration and its two documented-by-code transfer orientations only.
    if ((registers[1] & 0xDF) != 0x0B) {
        throw std::runtime_error("Gen2 LCD direction/inversion mode is not modelled");
    }
}

void LcdGen2::advance_address() {
    // FDAD67: bit20 set for column-major source (Y increments first), clear for row-major source.
    if ((registers[1] & 0x20) != 0) {
        if (y < registers[11]) {
            ++y;
        } else {
            y = registers[10];
            x = x < registers[9] ? static_cast<uint8_t>(x + 1) : registers[8];
        }
    } else if (x < registers[9]) {
        ++x;
    } else {
        x = registers[8];
        y = y < registers[11] ? static_cast<uint8_t>(y + 1) : registers[10];
    }
}

void LcdGen2::write_index(uint8_t value) {
    if (value >= 32) {
        throw std::runtime_error("Gen2 LCD register index is outside the established 00..1F map");
    }
    index = value;
    // Every observed full transfer sets R8..RB before selecting RC. Do not invent an independent cursor register.
    if (index == 12) {
        x = registers[8];
        y = registers[10];
    }
}

void LcdGen2::write_data(uint8_t value) {
    if (index == 12) {
        validate_window();
        ram[static_cast<size_t>(y) * 90 + x] = value;
        gram_written = true;
        advance_address();
    } else {
        if (index == 1 && (value & 0xDF) != 0x0B) {
            throw std::runtime_error(
                "Gen2 LCD orientation/inversion setting is outside the verified normal configuration");
        }
        if ((index == 14 || index == 15) && value > 1) {
            throw std::runtime_error("Gen2 LCD oscillator/display setting outside observed zero/one values");
        }
        // FDB490..495 masks all sixteen programmable palette entries explicitly to five bits.
        registers[index] = index >= 16 ? static_cast<uint8_t>(value & 31) : value;
        if (index >= 8 && index <= 11) {
            x = registers[8];
            y = registers[10];
        }
    }
}

void LcdGen2::read_strobe(bool data) {
    if (!data) {
        if ((registers[1] & 0xDF) != 0x0B) {
            throw std::runtime_error("Gen2 LCD status read is outside the verified controller configuration");
        }
        // FDA90F ignores status bits 08/04 with the supported R1 flags (both one); other bits are discarded.
        // Zero is the model's non-fault convention, not a measured physical status byte or a busy indication.
        output = 0;
        return;
    }
    if (index != 12) {
        throw std::runtime_error("Gen2 LCD data-register readback is not established for the physical controller");
    }
    validate_window();
    // FDB807 discards one complete RD strobe before consuming data. CPU reads only inspect this cached output.
    output = read_latch;
    read_latch = ram[static_cast<size_t>(y) * 90 + x];
    advance_address();
}

std::vector<uint8_t> LcdGen2::frame() const {
    std::vector<uint8_t> pixels(130 * 155);
    if (registers[15] != 1) {
        return pixels;
    }
    // Normal Gen2 boot: transposed bus address mapping and high-first nibbles match all 4-bpp glyphs exactly.
    // This is a firmware-derived logical calibration, not measured physical COM/SEG wiring.
    for (size_t y_position = 0; y_position < 155; ++y_position) {
        for (size_t x_position = 0; x_position < 130; ++x_position) {
            const uint8_t packed = ram[x_position * 90 + y_position / 2];
            const unsigned shift = (y_position & 1) == 0 ? 4 : 0;
            const uint8_t level = (packed >> shift) & 15;
            pixels[y_position * 130 + x_position] = static_cast<uint8_t>(registers[16 + level] * 255 / 31);
        }
    }
    return pixels;
}

} // namespace cluster
