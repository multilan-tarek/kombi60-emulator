#include "serial_output.h"

#include <limits>
#include <stdexcept>

namespace cluster {

SerialOutputBus::SerialOutputBus(unsigned data_pin) : data_pin(data_pin) {
    if (data_pin >= 8) {
        throw std::invalid_argument("Serial output data pin must be 0..7");
    }
}

void SerialOutputBus::reset(bool power_on) {
    if (power_on) {
        frame = {};
        clock_edges = 0;
        latch_edges = 0;
    }
    // MCU reset abandons the current transfer; external latched outputs retain their last transaction.
    shift_data = 0;
    pending_bits = 0;
    pending_known = true;
}

void SerialOutputBus::write_port(uint8_t previous, uint8_t value, uint8_t direction, uint32_t pc, uint64_t cycles) {
    const uint8_t rising = static_cast<uint8_t>(~previous & value & direction);
    if ((rising & 0x04) != 0) {
        shift_data = (shift_data << 1) | ((value >> data_pin) & 1);
        pending_known = pending_known && (direction & (1U << data_pin)) != 0;
        if (pending_bits != std::numeric_limits<uint64_t>::max()) {
            ++pending_bits;
        }
        ++clock_edges;
    }
    if ((rising & 0x08) != 0) {
        ++latch_edges;
        if (pending_bits != 0) {
            frame = {shift_data, pending_bits, pending_known && pending_bits <= 64, pc, cycles};
            shift_data = 0;
            pending_bits = 0;
            pending_known = true;
        }
    }
}

} // namespace cluster
