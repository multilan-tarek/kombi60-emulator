#ifndef CLUSTER_EMU_TIMING_H
#define CLUSTER_EMU_TIMING_H

#include <array>
#include <cstdint>

namespace cluster {

class Timing {
public:
    void reset(bool power_on = true);

    void advance(uint64_t cpu_cycles);

    uint8_t read(uint32_t address, bool rmw = false) const;

    void write(uint32_t address, uint8_t value);

    bool watch_interrupt() const;

    bool free_interrupt() const;

    uint64_t watch_underflows = 0;
    uint64_t free_overflows = 0;

    // Machine cycles per watch-prescaler tick, supplied by the MCU clock selection model.
    uint8_t watch_clock_divider = 1;

private:
    struct FreeTimer {
        uint16_t counter = 0;
        uint8_t control = 0;
        uint8_t external_clock = 0;
        uint64_t fraction = 0;
    };

    static int free_timer_index(uint32_t address);

    static void validate_time(const std::array<uint8_t, 3> &time);

    static void validate_free_mode(uint8_t control, uint8_t external_clock);

    void advance_free(FreeTimer &timer, uint64_t cpu_cycles);

    void advance_watch(uint64_t cpu_cycles);

    void advance_seconds(uint64_t seconds);

    std::array<FreeTimer, 2> free_timers{};
    uint8_t watch_control = 0;
    uint8_t watch_status = 0;
    uint32_t watch_reload = 0;
    uint64_t watch_remaining = 0;
    uint64_t clock_fraction = 0;
    uint8_t previous_clock_divider = 1;
    std::array<uint8_t, 3> programmed_time{};
    std::array<uint8_t, 3> current_time{};
};

} // namespace cluster

#endif // CLUSTER_EMU_TIMING_H
