#ifndef CLUSTER_EMU_RELOAD_TIMER_H
#define CLUSTER_EMU_RELOAD_TIMER_H

#include <cstdint>

namespace cluster {

class ReloadTimer {
public:
    void reset();

    uint8_t read_control(unsigned byte, bool rmw = false) const;

    void write_control(unsigned byte, uint8_t value);

    void write_reload(unsigned byte, uint8_t value);

    void advance(uint64_t cycles);

    bool interrupt_pending() const;

    void clear_underflow();

    uint16_t counter = 0;
    uint64_t underflows = 0;

private:
    uint16_t control = 0;
    uint16_t reload = 0;
    uint64_t prescaler_cycles = 0;
    bool running = false;
};

} // namespace cluster

#endif // CLUSTER_EMU_RELOAD_TIMER_H
