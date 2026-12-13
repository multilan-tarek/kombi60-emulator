#ifndef CLUSTER_EMU_ADC_H
#define CLUSTER_EMU_ADC_H

#include <array>
#include <cstdint>

namespace cluster {

class Adc {
public:
    void reset(bool power_on = true);

    void advance(uint64_t cpu_cycles);

    uint8_t read(uint32_t address, bool rmw = false) const;

    void write(uint32_t address, uint8_t value);

    bool interrupt_pending() const;

    void set_input(uint8_t channel, uint16_t value);

    void set_ei2os(bool enabled);

    void acknowledge_ei2os();

    // External raw samples, relative to AVRL/AVRH. Zero is a synthetic grounded input.
    std::array<uint16_t, 15> inputs{};
    uint64_t conversions = 0;

private:
    void start_conversion();

    void begin_channel(uint8_t channel);

    void finish_conversion();

    void resume_conversion();

    uint16_t analog_enable = 0x7FFF;
    uint16_t result = 0;
    uint16_t sampled_input = 0;
    uint32_t remaining_cycles = 0;
    uint8_t control = 0;
    uint8_t status = 0;
    uint8_t configuration = 0;
    uint8_t current_channel = 0;
    uint8_t next_channel = 0;
    bool sampled_8_bit = false;
    bool stop_waiting = false;
    bool ei2os_enabled = false;
    bool ei2os_waiting = false;
};

} // namespace cluster

#endif // CLUSTER_EMU_ADC_H
