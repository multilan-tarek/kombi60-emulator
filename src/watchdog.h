#ifndef CLUSTER_EMU_WATCHDOG_H
#define CLUSTER_EMU_WATCHDOG_H

#include <cstdint>

namespace cluster {

enum class ResetCause { POWER_ON, SOFTWARE, WATCHDOG, EXTERNAL };

class Watchdog {
public:
    void reset(ResetCause cause = ResetCause::POWER_ON);

    void write(uint8_t value);

    uint8_t peek() const;

    uint8_t read();

    void advance(uint64_t cpu_cycles, uint8_t cpu_main_multiplier);

    void hold_clear();

    bool running = false;
    bool reset_requested = false;
    uint8_t interval = 3;
    uint64_t expirations = 0;

private:
    uint64_t interval_units() const;

    uint8_t causes = 0x80;
    uint64_t remaining_units = 0;
};

} // namespace cluster

#endif // CLUSTER_EMU_WATCHDOG_H
