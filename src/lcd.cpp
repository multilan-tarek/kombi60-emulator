#include "lcd.h"

#include <cstddef>
#include <stdexcept>

namespace cluster {

static unsigned display_duty(uint8_t control) {
    static constexpr std::array<unsigned, 4> duties = {100, 80, 64, 8};
    return duties[(control >> 2) & 3];
}

static unsigned scan_common(unsigned duty, bool reversed, unsigned raster) {
    if (reversed) {
        raster = duty - 1 - raster;
    }
    return raster < duty / 2 ? raster + 1 : 100 - (raster - duty / 2);
}

static int scan_raster(unsigned duty, bool reversed, unsigned common) {
    unsigned raster = 0;
    if (common <= duty / 2) {
        raster = common - 1;
    } else if (common > 100 - duty / 2) {
        raster = duty / 2 + 100 - common;
    } else {
        return -1;
    }
    return static_cast<int>(reversed ? duty - 1 - raster : raster);
}

LcdController::LcdController() {
    reset();
}

void LcdController::reset() {
    registers.fill(0);
    ram.fill(0);
    index = 0;
    x = 0;
    y = 0;
    read_latch = 0;
    output = 0xFF;
    gram_written = false;
}

void LcdController::write_index(uint8_t value) {
    index = value & 0x1F;
}

void LcdController::advance_address() {
    if ((registers[1] & 0x02) != 0) {
        x = x >= 39 ? 0 : static_cast<uint8_t>(x + 1);
    } else {
        y = static_cast<uint8_t>((y + 1) & 0x7F);
    }
}

void LcdController::write_data(uint8_t value) {
    if (index > 0x11) {
        return;
    }
    if (index == 1 && (value & 0x20) != 0) {
        throw std::runtime_error("LCD six-bit RAM word mode is not implemented");
    }
    if (index == 0x11 && (value & 0x07) != 0) {
        throw std::runtime_error("LCD monochrome/alternate-plane mode is not implemented");
    }
    if (index == 1 && (value & 1) != 0) {
        throw std::runtime_error("LCD hardware blinking requires an established frame clock");
    }
    if (index == 0x0B && (value & 0x10) != 0) {
        throw std::runtime_error("LCD synchronization output gating is not modelled");
    }
    if (index == 0 && gram_written && ((value ^ registers[0]) & 1) != 0) {
        throw std::runtime_error("LCD ADC direction must be configured before writing display RAM");
    }
    static constexpr std::array<uint8_t, 18> masks = {0xFF, 0xFF, 0x3F, 0x7F, 0xFF, 0x7F, 0x7F, 0x7F, 0xFF,
                                                      0xFF, 0x0F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x7F, 0x07};
    value &= masks[index];
    if (index == 0 || index == 1 || index == 5 || index == 0x0B) {
        auto configuration = registers;
        configuration[index] = value;
        if ((configuration[0] & 0x60) == 0x40) {
            if ((configuration[0] & 2) != 0) {
                throw std::runtime_error("LCD active-display HOLT behaviour is not modelled");
            }
            const unsigned selected_duty = display_duty(configuration[1]);
            if (configuration[5] >= selected_duty || (selected_duty == 8 && (configuration[0x0B] & 15) >= 12)) {
                throw std::runtime_error("LCD scan start or partial block is outside its documented range");
            }
        }
    }

    if (index == 2) {
        x = value & 0x3F;
        registers[index] = x;
    } else if (index == 3) {
        y = value & 0x7F;
        registers[index] = y;
    } else if (index == 4) {
        if (x < 40 && y < 100) {
            ram[static_cast<size_t>(y) * 40 + x] = value;
            gram_written = true;
        }
        registers[index] = value;
        advance_address();
    } else {
        registers[index] = value;
    }
}

void LcdController::read_strobe() {
    if (index != 4) {
        // The data registers other than GRAM are write-only.
        output = 0xFF;
        return;
    }

    output = read_latch;
    read_latch = x < 40 && y < 100 ? ram[static_cast<size_t>(y) * 40 + x] : 0xFF;
    if ((registers[0] & 0x80) == 0) {
        advance_address();
    }
}

uint8_t LcdController::peek_output() const {
    return output;
}

unsigned LcdController::duty() const {
    return display_duty(registers[1]);
}

uint8_t LcdController::luminance(unsigned segment, unsigned common) const {
    if (segment >= 160 || common == 0 || common > 100 || (registers[0] & 0x60) != 0x40) {
        return 0;
    }
    const bool reversed = (registers[0] & 1) != 0;
    int raster = -1;
    if (duty() == 8) {
        const unsigned block = registers[0x0B] & 15;
        if (block < 6) {
            const unsigned first = block * 8 + 1;
            if (common >= first && common < first + 8) {
                raster = static_cast<int>(common - first);
            }
        } else if (block < 12) {
            const unsigned first = 100 - (block - 6) * 8;
            if (common <= first && common > first - 8) {
                raster = static_cast<int>(first - common);
            }
        }
        if (raster >= 0 && reversed) {
            raster = 7 - raster;
        }
    } else {
        raster = scan_raster(duty(), reversed, common);
    }
    if (raster < 0) {
        return 0;
    }
    const size_t row = (registers[5] + static_cast<unsigned>(raster)) % 100;
    const unsigned column = reversed ? 159 - segment : segment;
    const size_t address = row * 40 + column / 4;
    const unsigned shift = 6 - (column % 4) * 2;
    uint8_t level = (ram[address] >> shift) & 3;
    if ((registers[0] & 4) != 0) {
        level = static_cast<uint8_t>(3 - level);
    }
    // The detailed R1 description (datasheet p37) specifies GRAY=0 for programmable palettes.
    if ((registers[1] & 0x10) != 0) {
        return static_cast<uint8_t>(level * 85);
    }
    const unsigned palette = registers[0x0C + level] & 0x1F;
    return static_cast<uint8_t>(palette * 255 / 31);
}

Lcd::Lcd(uint32_t hardware_generation) : hardware_generation(hardware_generation) {
    reset();
}

size_t Lcd::width() const {
    return hardware_generation == 2 ? 130 : 128;
}

size_t Lcd::height() const {
    return 155;
}

uint64_t Lcd::enabled() const {
    if (hardware_generation == 2) {
        return gen2.registers[15] == 1 ? 1 : 0;
    }
    return ((controllers[0].registers[0] & 0x60) == 0x40 ? 1 : 0) |
           ((controllers[1].registers[0] & 0x60) == 0x40 ? 2 : 0);
}

void Lcd::reset(bool power_on) {
    if (!power_on) {
        // MCU software reset does not reset the external display controllers.
        return;
    }
    gen2.reset();
    for (auto &controller: controllers) {
        controller.reset();
    }
    command_writes = 0;
    data_writes = 0;
    read_strobes = 0;
    generation = 0;
    events.clear();
}

void Lcd::record(const LcdEvent &event) {
    if (events.size() == 65536) {
        events.pop_front();
    }
    events.push_back(event);
}

void Lcd::write_control(uint8_t previous, uint8_t control, uint8_t data, uint8_t direction, uint32_t pc,
                        uint64_t cycles) {
    if (hardware_generation == 2) {
        write_gen2(previous, control, data, direction, pc, cycles);
        return;
    }
    if ((control & 1) == 0) {
        if ((previous & 1) != 0) {
            // P9.0 is treated as a shared active-low reset. Firmware resets both bus selectors before setup.
            for (auto &controller: controllers) {
                controller.reset();
            }
            ++generation;
        }
        return;
    }
    if ((previous & 1) == 0) {
        // Releasing reset can raise WR while both chip selects also change; it is not a byte transfer.
        return;
    }

    const bool write = (previous & 0x10) == 0 && (control & 0x10) != 0;
    const bool read = (previous & 0x20) != 0 && (control & 0x20) == 0;
    for (size_t chip = 0; chip < controllers.size(); ++chip) {
        auto &controller = controllers[chip];
        const uint8_t select = static_cast<uint8_t>(1 << (chip + 1));
        if (write && (previous & select) == 0) {
            if (direction != 0xFF) {
                throw std::runtime_error("LCD write requires all eight data pins to be outputs");
            }
            const bool data_access = (previous & 8) != 0;
            if (data_access) {
                controller.write_data(data);
                ++data_writes;
                ++generation;
            } else {
                controller.write_index(data);
                ++command_writes;
            }
            record({pc, cycles, static_cast<uint8_t>(chip), controller.index, data, data_access, true});
        }
        if (read && (control & select) == 0 && (control & 8) != 0) {
            controller.read_strobe();
            ++read_strobes;
            record({pc, cycles, static_cast<uint8_t>(chip), controller.index, controller.peek_output(), true, false});
        }
    }
}

void Lcd::write_gen2(uint8_t previous, uint8_t control, uint8_t data, uint8_t direction, uint32_t pc, uint64_t cycles) {
    if ((control & 1) == 0) {
        if ((previous & 1) != 0) {
            gen2.reset();
            ++generation;
        }
        return;
    }
    if ((previous & 1) == 0) {
        return;
    }
    // P9.1 is the only chip select. P9.2 is not a second controller on this board.
    if ((previous & 2) == 0 && (previous & 0x10) == 0 && (control & 0x10) != 0 && (previous & 0x20) != 0) {
        if (direction != 0xFF) {
            throw std::runtime_error("Gen2 LCD write requires all eight data pins to be outputs");
        }
        const bool payload = (previous & 8) != 0;
        if (payload) {
            gen2.write_data(data);
            ++data_writes;
            ++generation;
        } else {
            gen2.write_index(data);
            ++command_writes;
        }
        record({pc, cycles, 0, gen2.index, data, payload, true});
    }
    if ((control & 2) == 0 && (previous & 0x20) != 0 && (control & 0x20) == 0 && (control & 0x10) != 0) {
        const bool payload = (control & 8) != 0;
        gen2.read_strobe(payload);
        ++read_strobes;
        record({pc, cycles, 0, gen2.index, gen2.output, payload, false});
    }
}

uint8_t Lcd::read_bus(uint8_t control) const {
    if (hardware_generation == 2) {
        return (control & 3) == 1 && (control & 0x20) == 0 ? gen2.output : 0xFF;
    }
    if ((control & 0x29) != 0x09) {
        return 0xFF;
    }

    uint8_t value = 0xFF;
    for (size_t chip = 0; chip < controllers.size(); ++chip) {
        if ((control & (1 << (chip + 1))) == 0) {
            value &= controllers[chip].peek_output();
        }
    }
    return value;
}

std::vector<uint8_t> Lcd::frame() const {
    if (hardware_generation == 2) {
        return gen2.frame();
    }
    constexpr size_t width = 128;
    constexpr size_t height = 155;
    std::vector<uint8_t> pixels(width * height, 0);
    for (size_t row = 0; row < height; ++row) {
        for (size_t column = 0; column < width; ++column) {
            const size_t chip = column < 64 ? 0 : 1;
            const auto &controller = controllers[chip];
            // Calibrated against firmware's normal duty64, ADC1/ADC0 layout and four 32-column bands.
            // These fixed board routes are inferred from the verified logical raster, not measured glass wiring.
            const bool baseline_reversed = chip == 0;
            const unsigned segment = static_cast<unsigned>(row) + (chip == 0 ? 5 : 0);
            const unsigned common = scan_common(64, baseline_reversed, (column % 64) ^ 32);
            pixels[row * width + column] = controller.luminance(baseline_reversed ? 159 - segment : segment, common);
        }
    }
    return pixels;
}

} // namespace cluster
