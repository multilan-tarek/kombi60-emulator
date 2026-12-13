#include "memory.h"

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

uint16_t result(const cluster::Adc &adc) {
    return static_cast<uint16_t>(adc.read(0x36) | (adc.read(0x37) << 8));
}

void test_timing_and_sample_hold() {
    cluster::Adc adc;
    adc.set_input(0, 0x321);
    adc.write(0x34, 0x40);
    adc.write(0x37, 0x28);
    adc.write(0x35, 0xA2);
    require(adc.read(0x35) == 0xA0, "Software START must self-clear while BUSY remains set");
    adc.advance(97);
    adc.set_input(0, 1);
    require(adc.conversions == 0 && !adc.interrupt_pending(), "The configured sample must take exactly 98 cycles");
    adc.advance(1);
    require(result(adc) == 0x321 && adc.interrupt_pending() && adc.read(0x35) == 0x60,
            "Completion must retain the sampled input, clear BUSY and assert INT/INTE");
    static_cast<void>(adc.read(0x36));
    static_cast<void>(adc.read(0x37));
    require(adc.interrupt_pending(), "Ordinary data reads must not acknowledge A/D interrupts");
    adc.write(0x36, 0xFF);
    adc.write(0x37, 0x2B);
    require(result(adc) == 0x321, "A/D result bits are read-only and configuration bits are write-only");
    adc.write(0x35, 0x60);
    require(adc.interrupt_pending(), "Writing one to INT must preserve the flag");
    adc.write(0x35, 0x20);
    require(!adc.interrupt_pending(), "Writing zero to INT must release the interrupt");
    adc.write(0x37, 0xA8);
    adc.set_input(0, 1023);
    adc.write(0x35, 0xA2);
    adc.advance(98);
    require(result(adc) == 255, "Eight-bit conversion must discard the two least significant input bits");
    const uint64_t conversions = adc.conversions;
    adc.reset(false);
    require(adc.conversions == conversions && adc.inputs[0] == 1023, "Warm reset must preserve diagnostics and inputs");
    adc.reset();
    require(adc.conversions == 0 && adc.inputs[0] == 1023,
            "Power-on reset must clear diagnostics while preserving external inputs");
}

void test_scan_and_bank_selection() {
    cluster::Adc adc;
    adc.set_input(0, 100);
    adc.set_input(1, 200);
    adc.set_input(2, 300);
    adc.set_input(8, 800);
    adc.write(0x34, 0x42);
    adc.write(0x37, 0x28);
    adc.write(0x35, 0xA2);
    for (uint16_t expected: {100, 200, 300}) {
        adc.advance(98);
        require(result(adc) == expected, "A scan must visit each configured channel in order");
        const uint64_t conversions = adc.conversions;
        adc.advance(10000);
        require(adc.conversions == conversions, "INTE plus a pending INT must protect an unread scan result");
        adc.write(0x35, 0xA0);
    }
    require((adc.read(0x35) & 0x80) == 0, "Single mode must halt at its programmed end channel");
    adc.write(0x0D, 0xFF);
    adc.write(0x34, 0x40);
    adc.write(0x35, 0xA2);
    adc.advance(98);
    require(result(adc) == 800, "ADSEL must switch the physical analog input bank");
}

void test_interrupt_and_ei2os_bus_path() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.adc.set_input(0, 512);
    memory.write_byte(0xBA, 4);
    memory.write_byte(0x34, 0x40);
    memory.write_byte(0x37, 0x28);
    memory.write_byte(0x35, 0xA2);
    memory.advance(98);
    require(memory.next_interrupt().vector == 31 && memory.read_word(0x36) == 512,
            "Mapped A/D conversion must raise vector 31 with a complete little-endian result");
    memory.write_byte(0x35, 0x20);
    require(memory.next_interrupt().vector == 0, "Firmware INT acknowledgement must clear the bus request");

    memory.write_word(0x100, 0x300);
    memory.write_byte(0x102, 0);
    memory.write_byte(0x103, 0x18);
    memory.write_word(0x104, 0x36);
    memory.write_word(0x106, 1);
    memory.write_byte(0xBA, 0x0C);
    memory.write_byte(0x35, 0xA2);
    memory.advance(98);
    const auto request = memory.acknowledge_interrupt();
    require(request.vector == 31 && memory.peek(0x300) == 0 && memory.peek(0x301) == 2 && memory.ei2os_transfers == 1 &&
                !memory.adc.interrupt_pending(),
            "EI2OS must copy the protected ADC word before acknowledging its peripheral request");
}

} // namespace

int main() {
    try {
        test_timing_and_sample_hold();
        test_scan_and_bank_selection();
        test_interrupt_and_ei2os_bus_path();
        std::cout << "A/D conversion, scan, sample hold and interrupt checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
