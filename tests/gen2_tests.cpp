#include "cpu.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_memory_and_reset() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    std::vector<uint8_t> image(0x80000, 0xFF);
    for (unsigned bank = 0; bank < 8; ++bank) {
        image[bank * 0x10000] = static_cast<uint8_t>(0xA0 + bank);
        image[bank * 0x10000 + 0xFFFF] = static_cast<uint8_t>(0xB0 + bank);
    }
    image[0x78000] = 0x67;
    image[0x3A000] = 0x4A;
    image[0x3A001] = 0x34;
    image[0x3A002] = 0x12;
    image[0x7FFDC] = 0x78;
    image[0x7FFDD] = 0x56;
    image[0x7FFDE] = 0xFF;
    memory.load(std::span<const uint8_t>(image));
    for (unsigned bank = 0; bank < 8; ++bank) {
        require(memory.peek(0xF80000 + bank * 0x10000) == 0xA0 + bank &&
                    memory.peek(0xF8FFFF + bank * 0x10000) == 0xB0 + bank,
                "395H flash must map all eight contiguous banks");
    }
    require(memory.peek(0xF7FFFF) == 0xFF && memory.peek(0x8000) == 0x67 && memory.peek(0x6F) == 3,
            "395H must start with the fixed upper-32-KiB mirror");
    memory.write_byte(0x6F, 1);
    require(memory.peek(0x6F) == 3 && memory.peek(0x8000) == 0x67 && memory.peek(0x4000) == 0xFF,
            "ROMM.MS must read as one and cannot hide second RAM behind a 48-KiB mirror");
    memory.write_byte(0xF80000, 0);
    memory.write_byte(0x8000, 0);
    require(memory.firmware().front() == image.front() && memory.peek(0x8000) == 0x67 && memory.rom_writes == 2,
            "Direct and mirrored ROM writes must preserve firmware bytes");
    memory.write_byte(0x6F, 0);
    require(memory.peek(0x6F) == 2 && memory.peek(0x8000) == 0xFF && memory.peek(0xFF8000) == 0x67,
            "ROMM.MI still controls mirror visibility");
    memory.write_byte(0x6F, 1);

    size_t flattened = 0;
    for (const auto &region: memory.profile.ram_regions) {
        for (uint32_t offset = 0; offset < region.size; ++offset) {
            memory.write_byte(region.address + offset, static_cast<uint8_t>((flattened + offset) * 37 + 19));
        }
        flattened += region.size;
    }
    const auto snapshot = memory.ram_snapshot();
    require(snapshot.size() == 0x7800, "RAM snapshots must include all 30 KiB across three regions");
    for (size_t offset = 0; offset < snapshot.size(); ++offset) {
        require(snapshot[offset] == static_cast<uint8_t>(offset * 37 + 19), "RAM banks must not alias each other");
    }
    for (const uint32_t hole:
         {0xC0U, 0xFFU, 0x3100U, 0x34FFU, 0x4000U, 0x40FFU, 0x7100U, 0x7FFFU, 0x7FFFFFU, 0x801800U}) {
        memory.write_byte(hole, 0x55);
        require(memory.peek(hole) == 0xFF, "Unmapped space must not become RAM");
    }
    memory.reset(false);
    require(memory.ram_snapshot() == snapshot && memory.peek(0x6F) == 3,
            "MCU software reset must preserve every RAM region and restore the fixed mirror");
    cluster::Cpu cpu(memory);
    require(cpu.state().pc == 0xFBA000, "395H hardware boot must start at FBA000 rather than the vector");
    require(cpu.run(1) && cpu.state().pc == 0xFBA003 && (cpu.state().accumulator & 0xFFFF) == 0x1234,
            "395H must execute from its mapped hardware reset entry");
    cpu.reset(false);
    require(cpu.state().pc == 0xFBA000, "Hard-wired internal vector reset remains a separate explicit operation");
    const auto cleared = memory.ram_snapshot();
    require(std::all_of(cleared.begin(), cleared.end(), [](auto value) { return value == 0; }),
            "Power-on reset must clear low, second and bank80 RAM");
    require(std::equal(image.begin(), image.end(), memory.firmware().begin()), "All resets must preserve flash");
}

void reg(cluster::LcdGen2 &controller, uint8_t index, uint8_t value) {
    controller.write_index(index);
    controller.write_data(value);
}

void test_lcd_window_and_projection() {
    cluster::Lcd lcd(2);
    auto &controller = lcd.gen2;
    reg(controller, 1, 0x0B);
    reg(controller, 8, 1);
    reg(controller, 9, 2);
    reg(controller, 10, 3);
    reg(controller, 11, 4);
    controller.write_index(12);
    for (const uint8_t value: {0x12, 0x34, 0x56, 0x78}) {
        controller.write_data(value);
    }
    require(controller.ram[3 * 90 + 1] == 0x12 && controller.ram[3 * 90 + 2] == 0x34 &&
                controller.ram[4 * 90 + 1] == 0x56 && controller.ram[4 * 90 + 2] == 0x78 && controller.x == 1 &&
                controller.y == 3,
            "Row-major transfers must fill the inclusive window and wrap both axes");
    reg(controller, 1, 0x2B);
    controller.write_index(12);
    controller.read_strobe(true);
    require(controller.output == 0 && controller.read_latch == 0x12 && controller.y == 4,
            "First RD strobe primes the read buffer");
    controller.read_strobe(true);
    require(controller.output == 0x12 && controller.read_latch == 0x56 && controller.x == 2 && controller.y == 3,
            "Column-major transfers must advance Y first and return the previous read latch");
    const auto before_x = controller.x;
    for (unsigned index = 0; index < 5; ++index) {
        require(lcd.read_bus(0x19) == 0x12, "P4 inspection must expose the cached bus output");
    }
    require(controller.x == before_x && controller.y == 3 && lcd.read_strobes == 0,
            "Host bus peeks must never advance the LCD read pipeline");
    const auto buffered = controller.read_latch;
    controller.read_strobe(false);
    require(controller.output == 0 && controller.read_latch == buffered && controller.x == before_x &&
                controller.y == 3,
            "Supported-mode status convention must not advance or corrupt the GRAM read pipeline");
    controller.ram[129 * 90 + 77] = 0xF1;
    reg(controller, 16, 0);
    reg(controller, 17, 7);
    reg(controller, 31, 31);
    reg(controller, 15, 1);
    const auto frame = lcd.frame();
    require(lcd.width() == 130 && lcd.height() == 155 && frame.size() == 130 * 155 && frame[154 * 130 + 129] == 255 &&
                frame[2 * 130 + 3] == 57,
            "Transposed GRAM, high-first nibbles and the firmware palette define the logical raster");
    reg(controller, 15, 0);
    const auto dark = lcd.frame();
    require(std::none_of(dark.begin(), dark.end(), [](auto value) { return value != 0; }) && !lcd.enabled(),
            "Display-off must blank all pixels without erasing GRAM");
    lcd.reset(false);
    require(controller.ram[129 * 90 + 77] == 0xF1, "MCU reset must retain external controller RAM");
    lcd.reset();
    require(!controller.gram_written && controller.ram[129 * 90 + 77] == 0, "Cold reset clears display state");
    lcd.write_control(0x31, 0x21, 0, 0xFF, 0, 0);
    lcd.write_control(0x21, 0x31, 1, 0xFF, 0, 0);
    require(lcd.command_writes == 1 && controller.index == 1 && lcd.controllers[1].index == 0,
            "P9.2 low must not select a phantom second controller");
    lcd.write_control(0x29, 0x39, 0x0B, 0xFF, 0, 0);
    require(lcd.data_writes == 1 && controller.registers[1] == 0x0B, "WR edges use the previous CS and RS");
    lcd.write_control(0x31, 0x11, 0, 0, 0, 0);
    require(lcd.read_strobes == 1 && lcd.read_bus(0x11) == 0 && !lcd.events.back().data && !lcd.events.back().write,
            "RS-low RD must expose the bounded status convention and record a read without a data transfer");
    bool rejected = false;
    try {
        reg(controller, 1, 0x10);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected && controller.registers[1] == 0x0B, "Unknown controller modes must stop explicitly");
    controller.reset();
    rejected = false;
    try {
        controller.read_strobe(false);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "Unconfigured status reads must remain explicitly unsupported");
}

void test_serial_pin() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    memory.write_byte(0x13, 0x8C);
    for (unsigned bit = 0; bit < 32; ++bit) {
        const uint8_t value = ((0x00E1D860U >> (31 - bit)) & 1) != 0 ? 0x80 : 0;
        memory.write_byte(3, value);
        memory.write_byte(3, value | 4);
    }
    memory.write_byte(3, 8);
    require(memory.serial_output.frame.data == 0x00E1D860 && memory.serial_output.frame.bits == 32 &&
                memory.serial_output.frame.known,
            "Gen2 serial output must sample DATA=P3.7 while retaining clock and latch pins");
}

void test_indirect_subtraction() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const std::array<uint8_t, 7> program{0xA9, 0x01, 0x41, 0x42, 0x64, 0x75, 0x29};
    std::copy(program.begin(), program.end(), image.begin() + 0x3A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    for (const uint8_t initial: {100, 103, 99, 0x80}) {
        cpu.reset();
        memory.write_byte(0x4101, initial);
        require(cpu.run(2), "Prepare the indirect subtraction operands");
        const auto before = cpu.state();
        require(cpu.run(1) && memory.peek(0x4101) == static_cast<uint8_t>(initial - 100) &&
                    cpu.state().accumulator == before.accumulator && cpu.state().pc == 0xFBA007 &&
                    cpu.state().cycles - before.cycles == 7,
                "Gen2's byte SUB @RW1,A must preserve A, consume two bytes and update the second RAM region");
        const auto flags = cpu.state().ps;
        require(((flags & 4) != 0) == (initial == 100) && ((flags & 8) != 0) == (initial == 99) &&
                    ((flags & 1) != 0) == (initial < 100),
                "Indirect SUB must report zero, negative and borrow from its actual byte result");
    }
}

} // namespace

int main() {
    try {
        test_memory_and_reset();
        test_lcd_window_and_projection();
        test_serial_pin();
        test_indirect_subtraction();
        std::cout << "Gen2 memory, CPU, display and serial routing passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
