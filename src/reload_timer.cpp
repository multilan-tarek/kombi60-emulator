#include "reload_timer.h"

#include <array>
#include <stdexcept>

namespace cluster {

void ReloadTimer::reset() {
    control = 0;
    reload = 0;
    counter = 0;
    prescaler_cycles = 0;
    running = false;
    underflows = 0;
}

uint8_t ReloadTimer::read_control(unsigned byte, bool rmw) const {
    const uint16_t value = rmw ? control | 4 : control;
    return static_cast<uint8_t>(value >> (byte * 8));
}

void ReloadTimer::write_control(unsigned byte, uint8_t value) {
    const uint16_t combined =
        byte == 0 ? (control & 0xFF00) | value : (control & 0x00FF) | (static_cast<uint16_t>(value) << 8);
    const bool triggered = byte == 0 && (value & 3) == 3;
    if ((running || triggered) && (combined & 2) != 0) {
        if ((combined & 0x0C00) == 0x0C00 || (combined & 0x0380) != 0) {
            throw std::runtime_error("Reload timer external clock, trigger and gate modes are not modelled yet");
        }
    }
    const uint16_t previous = control;
    control = static_cast<uint16_t>((combined & 0x0FFA) | (previous & 4));
    if (byte == 0 && (value & 4) == 0) {
        control &= ~4;
    }
    if ((previous & 0x0C00) != (control & 0x0C00)) {
        prescaler_cycles = 0;
    }
    if ((control & 2) == 0) {
        running = false;
        prescaler_cycles = 0;
    }
    if (triggered) {
        counter = reload;
        prescaler_cycles = 0;
        running = true;
    }
}

void ReloadTimer::write_reload(unsigned byte, uint8_t value) {
    reload = byte == 0 ? static_cast<uint16_t>((reload & 0xFF00) | value)
                       : static_cast<uint16_t>((reload & 0x00FF) | (static_cast<uint16_t>(value) << 8));
}

void ReloadTimer::advance(uint64_t cycles) {
    if (!running) {
        return;
    }
    static constexpr std::array<uint32_t, 4> dividers = {2, 8, 32, 0};
    const uint32_t divider = dividers[(control >> 10) & 3];
    if (divider == 0 || (control & 0x0380) != 0) {
        throw std::runtime_error("Reload timer requires an internal clock without an external gate");
    }
    const uint64_t fraction = prescaler_cycles + cycles % divider;
    const uint64_t ticks = cycles / divider + fraction / divider;
    prescaler_cycles = fraction % divider;
    if (ticks <= counter) {
        counter = static_cast<uint16_t>(counter - ticks);
        return;
    }
    ++underflows;
    control |= 4;
    if ((control & 0x10) != 0) {
        const uint64_t remaining = ticks - counter - 1;
        const uint32_t period = static_cast<uint32_t>(reload) + 1;
        underflows += remaining / period;
        counter = static_cast<uint16_t>(reload - remaining % period);
    } else {
        counter = 0xFFFF;
        running = false;
        prescaler_cycles = 0;
    }
}

bool ReloadTimer::interrupt_pending() const {
    return (control & 0x0C) == 0x0C;
}

void ReloadTimer::clear_underflow() {
    control &= ~4;
}

} // namespace cluster
