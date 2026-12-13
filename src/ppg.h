#ifndef CLUSTER_EMU_PPG_H
#define CLUSTER_EMU_PPG_H

#include <array>
#include <cstdint>

namespace cluster {

struct PpgOutput {
    bool enabled = false;
    bool running = false;
    bool high = false;
    uint16_t counter = 0;
    uint32_t low_ticks = 1;
    uint32_t high_ticks = 1;
    uint32_t divider = 1;
};

class PpgPair {
public:
    void reset(bool power_on = true);

    void advance(uint64_t cpu_cycles);

    uint8_t read_control(unsigned channel, bool rmw = false) const;

    void write_control(unsigned channel, uint8_t value);

    uint8_t read_clock() const;

    void write_clock(uint8_t value);

    uint8_t read_reload(unsigned byte) const;

    void write_reload(unsigned byte, uint8_t value);

    PpgOutput output(unsigned channel) const;

    bool interrupt_pending() const;

    std::array<uint64_t, 2> underflows{};

private:
    struct Waveform {
        bool running = false;
        bool high = false;
        uint32_t remaining = 0;
        uint32_t low_ticks = 1;
        uint32_t high_ticks = 1;
        uint32_t fraction = 0;
        uint32_t divider = 1;
    };

    unsigned mode() const;

    uint32_t clock_divider(unsigned channel) const;

    void synchronize();

    void latch_cycle(unsigned channel);

    uint64_t advance_waveform(unsigned channel, uint64_t ticks);

    uint64_t clock_ticks(unsigned channel, uint64_t cpu_cycles);

    std::array<uint8_t, 2> control{1, 1};
    uint8_t clock = 0;
    std::array<uint8_t, 4> reload{};
    std::array<uint8_t, 2> staged_reload{};
    std::array<Waveform, 2> waveforms{};
};

} // namespace cluster

#endif // CLUSTER_EMU_PPG_H
