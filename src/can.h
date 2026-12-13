#ifndef CLUSTER_EMU_CAN_H
#define CLUSTER_EMU_CAN_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace cluster {

struct CanFrame {
    uint32_t identifier = 0;
    uint8_t length = 0;
    bool extended = false;
    bool remote = false;
    std::array<uint8_t, 8> data{};
};

enum class CanStatus : uint8_t { RECEIVED, FILTERED, HALTED, TRANSMITTED, OVERRUN };

struct CanEvent {
    uint64_t cycles;
    CanFrame frame;
    CanStatus status;
    uint8_t buffer = 0xFF;
};

class CanController {
public:
    void reset(bool power_on = true);

    uint8_t read(uint16_t offset, bool rmw = false) const;

    void write(uint16_t offset, uint8_t value);

    CanEvent receive(const CanFrame &frame, uint64_t cycles);

    void advance(uint64_t cycles);

    bool receive_interrupt() const;

    bool transmit_interrupt() const;

    std::deque<CanEvent> events;
    uint64_t event_count = 0;

private:
    uint16_t word(uint16_t offset) const;

    uint32_t identifier_bits(uint16_t offset) const;

    void store_identifier(uint16_t offset, uint32_t bits);

    void set_word(uint16_t offset, uint16_t value);

    void record(const CanEvent &event);

    std::array<uint8_t, 0x210> registers{};
};

} // namespace cluster

#endif // CLUSTER_EMU_CAN_H
