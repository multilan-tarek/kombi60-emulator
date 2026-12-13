#include "memory.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void shift(cluster::Memory &memory, std::span<const uint8_t> bytes) {
    for (const uint8_t byte: bytes) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            const uint8_t data = ((byte >> (7 - bit)) & 1) != 0 ? 2 : 0;
            memory.write_byte(3, data);
            memory.write_byte(3, data | 4);
            memory.write_byte(3, data | 4);
            memory.write_byte(3, data);
        }
    }
}

void latch(cluster::Memory &memory) {
    memory.write_byte(3, 8);
    memory.write_byte(3, 8);
    memory.write_byte(3, 0);
}

void test_gpio_edges_and_widths() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.strict_io = false;
    const std::array<uint8_t, 4> normal = {0xA5, 0x1C, 0x02, 0x81};
    shift(memory, normal);
    latch(memory);
    require(memory.serial_output.clock_edges == 0 && memory.serial_output.latch_edges == 0,
            "Input-configured GPIO must not generate output-bus edges");
    memory.write_byte(0x13, 0x0E);
    memory.current_pc = 0xFD55FD;
    memory.advance(25);
    shift(memory, normal);
    require(memory.serial_output.pending_bits == 32 && memory.serial_output.frame.bits == 0,
            "Shift data must stay pending until the latch edge");
    memory.current_pc = 0xFD53BB;
    latch(memory);
    const auto &bus = memory.serial_output;
    require(bus.frame.data == 0xA51C0281 && bus.frame.bits == 32 && bus.frame.known && bus.frame.pc == 0xFD53BB &&
                bus.frame.cycles == 25 && bus.clock_edges == 32 && bus.latch_edges == 1 && bus.pending_bits == 0 &&
                bus.shift_data == 0,
            "Capture must preserve byte order, MSB order, edge count and latch metadata");
    const auto before = memory.elapsed_cycles;
    for (unsigned index = 0; index < 10; ++index) {
        memory.peek(3);
        memory.peek(0x13);
    }
    latch(memory);
    require(bus.frame.data == 0xA51C0281 && bus.frame.bits == 32 && bus.clock_edges == 32 && bus.latch_edges == 2 &&
                memory.elapsed_cycles == before,
            "Peeks and a latch without clocks must preserve the last output transaction");

    const std::array<uint8_t, 5> service = {0x12, 0x34, 0x56, 0x78, 0x9A};
    shift(memory, service);
    latch(memory);
    require(bus.frame.data == 0x123456789AULL && bus.frame.bits == 40 && bus.frame.known,
            "The original service path's five-byte transfer must not truncate to a guessed 32-bit chain");
    const std::array<uint8_t, 10> overlong = {0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10, 0xAB, 0xCD};
    shift(memory, overlong);
    latch(memory);
    require(bus.frame.bits == 80 && !bus.frame.known && bus.frame.data == 0xBA9876543210ABCDULL,
            "An overlong transaction must retain its bit count and flag incomplete retained data");
}

void test_unknown_data_and_reset() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.strict_io = false;
    const std::array<uint8_t, 4> bytes = {0x80, 0x01, 0, 0};
    memory.write_byte(0x13, 0x0C);
    shift(memory, bytes);
    latch(memory);
    require(memory.serial_output.frame.bits == 32 && !memory.serial_output.frame.known,
            "Clocks with an undriven data pin must not become a known output word");
    memory.write_byte(0x13, 0x0E);
    shift(memory, bytes);
    latch(memory);
    shift(memory, std::span<const uint8_t>(bytes).first(1));
    memory.reset(false);
    const auto &bus = memory.serial_output;
    require(bus.frame.data == 0x80010000 && bus.frame.bits == 32 && bus.frame.known && bus.pending_bits == 0 &&
                bus.clock_edges == 72 && bus.latch_edges == 2,
            "MCU reset must abandon a partial transfer while retaining external outputs and capture counters");
    memory.reset();
    require(bus.frame.bits == 0 && !bus.frame.known && bus.clock_edges == 0 && bus.latch_edges == 0,
            "Cold reset must clear the capture without inventing a power-on output word");
}

} // namespace

int main() {
    try {
        test_gpio_edges_and_widths();
        test_unknown_data_and_reset();
        std::cout << "GPIO serial output capture: edges, directions, 32/40-bit frames, bounds and reset passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
