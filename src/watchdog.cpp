#include "watchdog.h"

#include <array>
#include <stdexcept>

namespace cluster {

uint64_t Watchdog::interval_units() const {
    // CM44-10122-2E, Table 12.1-2: nominal HCLK periods, without assuming oscillator MHz.
    // The free timebase phase is not established; use the documented central interval.
    constexpr std::array<unsigned, 4> exponents{14, 16, 18, 21};
    return (uint64_t{1} << exponents[interval]) * 24;
}

void Watchdog::reset(ResetCause cause) {
    if (cause == ResetCause::POWER_ON) {
        causes = 0x80;
        running = false;
        interval = 3;
        expirations = 0;
    } else if (cause == ResetCause::WATCHDOG) {
        causes |= 0x20;
        running = false;
        interval = 3;
    } else {
        causes |= cause == ResetCause::SOFTWARE ? 0x08 : 0x10;
    }
    reset_requested = false;
    remaining_units = interval_units();
}

void Watchdog::write(uint8_t value) {
    if ((value & 4) != 0 || reset_requested) {
        return;
    }
    if (!running) {
        interval = value & 3;
        running = true;
    }
    remaining_units = interval_units();
}

uint8_t Watchdog::peek() const {
    // WTE reads one. WT1:0 are write-only; retain the existing deterministic reset readback.
    return static_cast<uint8_t>(causes | 7);
}

uint8_t Watchdog::read() {
    const uint8_t value = peek();
    causes = 0;
    return value;
}

void Watchdog::advance(uint64_t cpu_cycles, uint8_t cpu_main_multiplier) {
    if (!running || reset_requested || cpu_cycles == 0) {
        return;
    }
    if (cpu_main_multiplier != 1 && cpu_main_multiplier != 2 && cpu_main_multiplier != 4 && cpu_main_multiplier != 6 &&
        cpu_main_multiplier != 8 && cpu_main_multiplier != 12 && cpu_main_multiplier != 16) {
        throw std::invalid_argument("Unsupported watchdog CPU/main-clock multiplier");
    }
    // MCLK=HCLK/2. All documented PLL ratios divide 48, so 24ths of HCLK preserve
    // fractional source cycles exactly, including changes between clock selections.
    const uint64_t units_per_cpu = 48 / cpu_main_multiplier;
    const uint64_t cycles_until_expiry = (remaining_units + units_per_cpu - 1) / units_per_cpu;
    if (cpu_cycles >= cycles_until_expiry) {
        remaining_units = 0;
        reset_requested = true;
        ++expirations;
    } else {
        remaining_units -= cpu_cycles * units_per_cpu;
    }
}

void Watchdog::hold_clear() {
    // Sleep, stop and timebase-timer modes hold the counter clear (manual §12.2).
    // CPU entry/wake-up for those modes remains a separate, unsupported operation.
    remaining_units = interval_units();
}

} // namespace cluster
