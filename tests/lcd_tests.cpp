#include "memory.h"

#include <iostream>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void set_register(cluster::LcdController &controller, uint8_t index, uint8_t value) {
    controller.write_index(index);
    controller.write_data(value);
}

void test_buffered_reads_and_addressing() {
    cluster::LcdController controller;
    set_register(controller, 4, 0x55);
    require(controller.ram[0] == 0x55 && controller.y == 1, "A GRAM write must increment the selected address");
    controller.ram[40] = 0xAA;
    set_register(controller, 3, 0);
    controller.write_index(4);
    controller.read_strobe();
    require(controller.peek_output() == 0 && controller.y == 1,
            "Dummy reads must prefetch GRAM and return the old latch");
    controller.read_strobe();
    require(controller.peek_output() == 0x55 && controller.y == 2, "The next RD pulse must return the prefetched byte");
    controller.read_strobe();
    require(controller.peek_output() == 0xAA && controller.y == 3,
            "Sequential reads must retain the one-byte pipeline");
    const uint8_t address = controller.y;
    static_cast<void>(controller.peek_output());
    require(controller.y == address, "Inspecting bus output must not clock the display controller");

    set_register(controller, 0, 0x80);
    controller.write_index(4);
    controller.read_strobe();
    require(controller.y == address, "RMW mode must retain the address across reads");
    controller.write_data(0x11);
    require(controller.y == address + 1, "RMW mode must still advance after writing");

    set_register(controller, 1, 2);
    set_register(controller, 2, 39);
    set_register(controller, 3, 7);
    set_register(controller, 4, 0x22);
    require(controller.x == 0 && controller.y == 7, "X must wrap after byte 39 without carrying into Y");
    set_register(controller, 1, 0);
    set_register(controller, 3, 127);
    set_register(controller, 4, 0x33);
    require(controller.y == 0 && controller.ram[0] == 0x55,
            "Invalid Y writes must be ignored and the counter must wrap at 127");

    bool rejected = false;
    controller.write_index(1);
    try {
        controller.write_data(0x20);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected && controller.registers[1] == 0,
            "An unsupported data mode must stop before changing the active mode");
}

void write_index(cluster::Memory &memory, uint8_t value) {
    memory.write_byte(4, value);
    memory.write_byte(9, 0x25);
    memory.write_byte(9, 0x3F);
}

void write_data(cluster::Memory &memory, uint8_t value) {
    memory.write_byte(4, value);
    memory.write_byte(9, 0x2D);
    memory.write_byte(9, 0x3D);
    memory.write_byte(9, 0x3F);
}

void test_firmware_gpio_transactions() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.write_byte(0x14, 0xFF);
    memory.write_byte(9, 0x3F);
    write_index(memory, 4);
    require(memory.lcd.command_writes == 1 && memory.lcd.controllers[0].index == 4 &&
                memory.lcd.controllers[1].index == 0,
            "The firmware's combined WR/CS/RS release must latch an index on the previously selected chip");
    write_data(memory, 0xA5);
    require(memory.lcd.data_writes == 1 && memory.lcd.controllers[0].ram[0] == 0xA5,
            "The data strobe followed by CS release must write exactly one byte");
    write_index(memory, 3);
    write_data(memory, 0);
    write_index(memory, 4);
    memory.write_byte(0x14, 0);
    memory.write_byte(9, 0x3D);
    memory.write_byte(9, 0x1D);
    // The real firmware does not read P4 during this dummy pulse.
    memory.write_byte(9, 0x3D);
    memory.write_byte(9, 0x1D);
    require(memory.read_byte(4) == 0xA5 && memory.lcd.read_strobes == 2,
            "RD pulses, including an unobserved dummy pulse, must drive input data independently of CPU reads");
    const uint8_t y = memory.lcd.controllers[0].y;
    require(memory.peek(4) == 0xA5 && memory.read_byte(4) == 0xA5 && memory.lcd.controllers[0].y == y,
            "Repeated P4 reads and debugger peeks must not create additional LCD transfers");
    require(memory.read_byte_rmw(4) == 4, "GPIO RMW reads must return the output latch rather than external LCD data");
    memory.write_byte(9, 0x3F);
    require(memory.read_byte(4) == 0xFF, "The LCD must release the input bus when RD and CS are inactive");
    memory.reset(false);
    require(memory.lcd.controllers[0].ram[0] == 0xA5 && memory.lcd.data_writes == 2,
            "MCU software reset must preserve external controller data and diagnostic counters");
    memory.reset();
    require(memory.lcd.data_writes == 0 && memory.lcd.events.empty(), "Power-on reset must clear LCD diagnostics");
}

void test_logical_raster_and_lighting() {
    cluster::Lcd lcd;
    for (size_t chip = 0; chip < lcd.controllers.size(); ++chip) {
        auto &controller = lcd.controllers[chip];
        set_register(controller, 0, chip == 0 ? 0x41 : 0x40);
        set_register(controller, 1, 0x18);
    }
    lcd.controllers[0].ram[32 * 40 + 1] = 0x2C;
    lcd.controllers[1].ram[32 * 40] = 0xC0;
    lcd.controllers[0].ram[31 * 40 + 39] = 3;
    auto frame = lcd.frame();
    require(frame.size() == 128 * 155 && frame[0] == 170 && frame[128] == 255 && frame[64] == 255 &&
                frame[154 * 128 + 63] == 255,
            "The raster must join the rotated halves, preserve packed levels and apply the left five-segment offset");
    set_register(lcd.controllers[0], 0, 0x45);
    require(lcd.frame()[0] == 85, "Reverse mode must invert pixel intensity");
    set_register(lcd.controllers[0], 0, 0x61);
    require(lcd.frame()[0] == 0 && lcd.frame()[64] == 255, "Standby must blank only the affected controller");
    set_register(lcd.controllers[0], 0, 0x41);
    set_register(lcd.controllers[0], 1, 8);
    set_register(lcd.controllers[0], 0x0E, 13);
    require(lcd.frame()[0] == 13 * 255 / 31, "Programmable grayscale must use the selected palette entry");
    lcd.write_control(0x3F, 0x3C, 0, 0xFF, 0, 0);
    lcd.write_control(0x3C, 0x3F, 0, 0xFF, 0, 1);
    require(lcd.command_writes == 0 && lcd.controllers[0].registers[0] == 0,
            "Reset release must not create a ghost command transfer");
}

void test_scan_pin_tables_and_scrolling() {
    constexpr std::array<unsigned, 3> duties = {100, 80, 64};
    for (unsigned selection = 0; selection < duties.size(); ++selection) {
        const unsigned duty = duties[selection];
        // Independent expected pin order from datasheet table1: two opposite COM banks.
        std::vector<unsigned> commons;
        for (unsigned common = 1; common <= duty / 2; ++common) {
            commons.push_back(common);
        }
        for (unsigned common = 100; common > 100 - duty / 2; --common) {
            commons.push_back(common);
        }
        for (unsigned adc = 0; adc < 2; ++adc) {
            cluster::LcdController controller;
            set_register(controller, 1, static_cast<uint8_t>(0x10 | (selection << 2)));
            set_register(controller, 0, static_cast<uint8_t>(0x40 | adc));
            for (size_t address = 0; address < controller.ram.size(); ++address) {
                controller.ram[address] = static_cast<uint8_t>((address / 40) * 37 + (address % 40) * 53);
            }
            auto pins = commons;
            if (adc != 0) {
                std::reverse(pins.begin(), pins.end());
            }
            for (unsigned start: {0U, duty - 1}) {
                set_register(controller, 5, static_cast<uint8_t>(start));
                for (unsigned common = 1; common <= 100; ++common) {
                    const auto found = std::find(pins.begin(), pins.end(), common);
                    for (unsigned segment = 0; segment < 160; ++segment) {
                        uint8_t expected = 0;
                        if (found != pins.end()) {
                            const size_t row = (start + static_cast<size_t>(found - pins.begin())) % 100;
                            const unsigned column = adc != 0 ? 159 - segment : segment;
                            const uint8_t packed = static_cast<uint8_t>(row * 37 + (column / 4) * 53);
                            const uint8_t level = (packed >> (6 - (column % 4) * 2)) & 3;
                            expected = static_cast<uint8_t>(level * 85);
                        }
                        require(controller.luminance(segment, common) == expected,
                                "COM/SEG order, duty masking and scroll wrap must match the independent pin table");
                    }
                }
            }
        }
    }
    cluster::LcdController controller;
    set_register(controller, 1, 0x14);
    set_register(controller, 0, 0x40);
    controller.ram[0] = 0x40;
    controller.ram[80 * 40] = 0xC0;
    set_register(controller, 5, 79);
    require(controller.luminance(0, 2) == 255, "Duty80 must still read RAM80 rather than wrap at its scan duty");
    set_register(controller, 1, 0x10);
    set_register(controller, 5, 99);
    require(controller.luminance(0, 2) == 85, "Scroll must wrap from RAM99 to RAM0, not at address127");
    require(controller.luminance(160, 1) == 0 && controller.luminance(0, 0) == 0 && controller.luminance(0, 101) == 0,
            "Out-of-range physical pins must remain blank without reading outside GRAM");
}

void test_partial_blocks_and_board_projection() {
    constexpr std::array<unsigned, 12> first_com = {1, 9, 17, 25, 33, 41, 100, 92, 84, 76, 68, 60};
    for (unsigned adc = 0; adc < 2; ++adc) {
        for (unsigned block = 0; block < first_com.size(); ++block) {
            cluster::LcdController controller;
            set_register(controller, 1, 0x1C);
            set_register(controller, 0x0B, static_cast<uint8_t>(block));
            set_register(controller, 5, 3);
            set_register(controller, 0, static_cast<uint8_t>(0x40 | adc));
            for (unsigned row = 0; row < 100; ++row) {
                controller.ram[row * 40] = static_cast<uint8_t>(row * 37);
                controller.ram[row * 40 + 39] = static_cast<uint8_t>(row * 37);
            }
            std::array<bool, 101> selected{};
            for (unsigned position = 0; position < 8; ++position) {
                const unsigned common = block < 6 ? first_com[block] + position : first_com[block] - position;
                selected[common] = true;
                const unsigned row = 3 + (adc != 0 ? 7 - position : position);
                const uint8_t packed = static_cast<uint8_t>(row * 37);
                const unsigned shift = adc != 0 ? 0 : 6;
                require(controller.luminance(0, common) == ((packed >> shift) & 3) * 85,
                        "Partial blocks must select eight COM pins in their documented ADC order");
            }
            for (unsigned common = 1; common <= 100; ++common) {
                if (!selected[common]) {
                    require(controller.luminance(0, common) == 0, "Unselected partial commons must remain blank");
                }
            }
        }
    }

    cluster::Lcd lcd;
    set_register(lcd.controllers[0], 0, 0x41);
    set_register(lcd.controllers[1], 0, 0x40);
    for (auto &controller: lcd.controllers) {
        set_register(controller, 1, 0x18);
    }
    lcd.controllers[0].ram[32 * 40 + 1] = 0x20;
    lcd.controllers[1].ram[32 * 40] = 0x40;
    lcd.controllers[0].ram[48 * 40 + 1] = 0x30;
    lcd.controllers[1].ram[40 * 40] = 0xC0;
    require(lcd.frame()[0] == 170 && lcd.frame()[64] == 85, "Duty64 must retain the verified logical projection");
    for (auto &controller: lcd.controllers) {
        set_register(controller, 1, 0x14);
    }
    require(lcd.frame()[0] == 255 && lcd.frame()[64] == 255,
            "Duty80 must map the fixed board's left COM32 to RAM48 and right COM100 to RAM40");
    for (auto &controller: lcd.controllers) {
        controller.ram.fill(0xFF);
        set_register(controller, 1, 0x1C);
    }
    set_register(lcd.controllers[0], 0x0B, 3);
    set_register(lcd.controllers[1], 0x0B, 6);
    const auto frame = lcd.frame();
    for (size_t row = 0; row < 155; ++row) {
        for (size_t column = 0; column < 128; ++column) {
            require(frame[row * 128 + column] == (column % 64 < 8 ? 255 : 0),
                    "Partial mode must preserve board rotation and blank the other 56 columns per chip");
        }
    }
}

void test_masks_and_unsupported_scan_modes() {
    cluster::LcdController controller;
    set_register(controller, 0x0A, 0xF5);
    require(controller.registers[0x0A] == 5, "Reserved blink-group bits must be ignored");
    set_register(controller, 5, 0x80);
    require(controller.registers[5] == 0, "Reserved scroll bits must not become address bits");
    set_register(controller, 1, 8);
    set_register(controller, 0, 0x40);
    const auto reject = [&controller](uint8_t index, uint8_t value) {
        controller.write_index(index);
        const auto previous = controller.registers;
        bool rejected = false;
        try {
            controller.write_data(value);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected && controller.registers == previous,
                "Unsupported scan controls must stop before changing the active configuration");
    };
    reject(5, 64);
    reject(1, 9);
    reject(0x0B, 0x10);
    reject(0, 0x42);
    set_register(controller, 0x0B, 12);
    reject(1, 0x0C);
    set_register(controller, 0x0B, 0);
    set_register(controller, 4, 0xFF);
    reject(0, 0x41);
    controller.reset();
    set_register(controller, 0, 0x41);
    require(!controller.gram_written && controller.registers[0] == 0x41,
            "A controller reset must permit ADC initialization before the next GRAM write");
}

} // namespace

int main() {
    try {
        test_buffered_reads_and_addressing();
        test_firmware_gpio_transactions();
        test_logical_raster_and_lighting();
        test_scan_pin_tables_and_scrolling();
        test_partial_blocks_and_board_projection();
        test_masks_and_unsupported_scan_modes();
        std::cout << "LCD controller, GPIO and raster checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
