#ifndef CLUSTER_EMU_SERIAL_OUTPUT_H
#define CLUSTER_EMU_SERIAL_OUTPUT_H

#include <cstdint>

namespace cluster {

struct SerialOutputFrame {
    uint64_t data = 0;
    uint64_t bits = 0;
    bool known = false;
    uint32_t pc = 0;
    uint64_t cycles = 0;
};

// Capture clocked output transactions without assuming the physical driver's register width.
class SerialOutputBus {
public:
    explicit SerialOutputBus(unsigned data_pin = 1);

    void reset(bool power_on = true);

    void write_port(uint8_t previous, uint8_t value, uint8_t direction, uint32_t pc, uint64_t cycles);

    SerialOutputFrame frame;
    uint64_t shift_data = 0;
    uint64_t pending_bits = 0;
    uint64_t clock_edges = 0;
    uint64_t latch_edges = 0;

private:
    const unsigned data_pin;
    bool pending_known = true;
};

} // namespace cluster

#endif // CLUSTER_EMU_SERIAL_OUTPUT_H
