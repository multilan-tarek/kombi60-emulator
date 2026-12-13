#include "timing.h"

#include <cstddef>
#include <stdexcept>

namespace cluster {

int Timing::free_timer_index(uint32_t address) {
    if (address >= 0x352C && address <= 0x352F) {
        return 0;
    }
    if (address >= 0x353C && address <= 0x353F) {
        return 1;
    }
    return -1;
}

void Timing::validate_time(const std::array<uint8_t, 3> &time) {
    if (time[0] > 59 || time[1] > 59 || time[2] > 23) {
        throw std::runtime_error("Watch timer requires binary seconds/minutes 0..59 and hours 0..23");
    }
}

void Timing::validate_free_mode(uint8_t control, uint8_t external_clock) {
    if ((control & 0x20) == 0 && ((control & 0x10) != 0 || external_clock != 0)) {
        throw std::runtime_error("Free-run timer external clocks and compare-reset modes are not modelled yet");
    }
}

void Timing::reset(bool power_on) {
    free_timers = {};
    watch_control = 0;
    watch_status = 0;
    watch_remaining = 0;
    clock_fraction = 0;
    previous_clock_divider = watch_clock_divider;
    programmed_time.fill(0);
    current_time.fill(0);
    if (power_on) {
        // WTBR is undefined after power-on and is not reset by subsequent MCU resets.
        watch_reload = 0;
        watch_underflows = 0;
        free_overflows = 0;
    }
}

uint8_t Timing::read(uint32_t address, bool rmw) const {
    const int index = free_timer_index(address);
    if (index >= 0) {
        const auto &timer = free_timers[static_cast<std::size_t>(index)];
        switch (address & 3) {
            case 0:
                return static_cast<uint8_t>(timer.counter);
            case 1:
                return static_cast<uint8_t>(timer.counter >> 8);
            case 2:
                return rmw ? timer.control | 0x80 : timer.control;
            case 3:
                return timer.external_clock;
        }
    }
    switch (address) {
        case 0x60:
            return rmw ? watch_control & ~4 : watch_control;
        case 0x61:
            return rmw ? watch_status | 0x55 : watch_status;
        case 0x354A:
        case 0x354B:
        case 0x354C:
            return static_cast<uint8_t>(watch_reload >> ((address - 0x354A) * 8));
        case 0x354D:
        case 0x354E:
        case 0x354F:
            return current_time[address - 0x354D];
        default:
            throw std::out_of_range("Address is outside the watch/free-run timer registers");
    }
}

void Timing::write(uint32_t address, uint8_t value) {
    const int index = free_timer_index(address);
    if (index >= 0) {
        auto &timer = free_timers[static_cast<std::size_t>(index)];
        const unsigned byte = address & 3;
        if (byte < 2) {
            if ((timer.control & 0x20) == 0) {
                throw std::runtime_error("Stop the free-run timer before writing its counter");
            }
            timer.counter = byte == 0
                                ? static_cast<uint16_t>((timer.counter & 0xFF00) | value)
                                : static_cast<uint16_t>((timer.counter & 0x00FF) | (static_cast<uint16_t>(value) << 8));
            timer.fraction = 0;
        } else if (byte == 2) {
            const uint8_t control = static_cast<uint8_t>((value & 0x77) | (timer.control & value & 0x80));
            validate_free_mode(control, timer.external_clock);
            if ((control & 7) != (timer.control & 7)) {
                timer.fraction = 0;
            }
            timer.control = control;
            if ((value & 0x28) == 0x08) {
                // CLR initializes an operating timer; a stopped timer is initialized through TCDT.
                timer.counter = 0;
                timer.fraction = 0;
            }
        } else {
            const uint8_t external_clock = value & 0x80;
            validate_free_mode(timer.control, external_clock);
            timer.external_clock = external_clock;
        }
        return;
    }
    switch (address) {
        case 0x60: {
            const bool starting = (watch_control & 1) == 0 && (value & 1) != 0;
            if (starting) {
                validate_time(programmed_time);
            }
            watch_control = static_cast<uint8_t>((value & 3) | ((watch_control | value) & 4));
            if ((value & 1) == 0) {
                current_time.fill(0);
                watch_remaining = 0;
                clock_fraction = 0;
            } else if (starting) {
                current_time = programmed_time;
                watch_control &= ~4;
                watch_remaining = watch_reload == 0 ? 0 : static_cast<uint64_t>(watch_reload) + 1;
            }
            return;
        }
        case 0x61:
            watch_status = static_cast<uint8_t>((value & 0xAA) | (watch_status & value & 0x55));
            return;
        case 0x354A:
        case 0x354B:
        case 0x354C: {
            const unsigned shift = (address - 0x354A) * 8;
            watch_reload = ((watch_reload & ~(0xFFU << shift)) | (static_cast<uint32_t>(value) << shift)) & 0x3FFFFF;
            if (watch_reload == 0) {
                watch_remaining = 0;
            }
            return;
        }
        case 0x354D:
        case 0x354E:
        case 0x354F:
            programmed_time[address - 0x354D] = value & (address == 0x354F ? 0x1F : 0x3F);
            return;
        default:
            throw std::out_of_range("Address is outside the watch/free-run timer registers");
    }
}

void Timing::advance_free(FreeTimer &timer, uint64_t cpu_cycles) {
    if ((timer.control & 0x20) != 0) {
        return;
    }
    validate_free_mode(timer.control, timer.external_clock);
    const uint32_t divider = 1U << (timer.control & 7);
    const uint64_t fraction = timer.fraction + cpu_cycles % divider;
    const uint64_t ticks = cpu_cycles / divider + fraction / divider;
    timer.fraction = fraction % divider;
    const uint32_t sum = static_cast<uint32_t>(timer.counter) + static_cast<uint32_t>(ticks & 0xFFFF);
    const uint64_t overflows = ticks / 0x10000 + sum / 0x10000;
    timer.counter = static_cast<uint16_t>(sum);
    if (overflows != 0) {
        timer.control |= 0x80;
        free_overflows += overflows;
    }
}

void Timing::advance_seconds(uint64_t seconds) {
    if (seconds == 0) {
        return;
    }
    watch_status |= 1;
    if ((watch_control & 4) != 0) {
        if (current_time[0] != 59) {
            validate_time(programmed_time);
            current_time = programmed_time;
            --seconds;
        }
        // During second 59, UPDT is consumed by normal carry rather than loading the programmed values.
        watch_control &= ~4;
    }
    const uint64_t total_seconds = seconds + current_time[0];
    const uint64_t minutes = total_seconds / 60;
    current_time[0] = static_cast<uint8_t>(total_seconds % 60);
    const uint64_t total_minutes = minutes + current_time[1];
    const uint64_t hours = total_minutes / 60;
    current_time[1] = static_cast<uint8_t>(total_minutes % 60);
    const uint64_t total_hours = hours + current_time[2];
    current_time[2] = static_cast<uint8_t>(total_hours % 24);
    if (minutes != 0) {
        watch_status |= 4;
    }
    if (hours != 0) {
        watch_status |= 0x10;
    }
    if (total_hours >= 24) {
        watch_status |= 0x40;
    }
}

void Timing::advance_watch(uint64_t cpu_cycles) {
    if ((watch_control & 1) == 0 || watch_reload == 0) {
        return;
    }
    if (watch_clock_divider == 0 || watch_clock_divider > 16) {
        throw std::runtime_error("Watch timer clock divider must be between 1 and 16");
    }
    if (previous_clock_divider != watch_clock_divider) {
        clock_fraction =
            previous_clock_divider == 0 ? 0 : clock_fraction * watch_clock_divider / previous_clock_divider;
        previous_clock_divider = watch_clock_divider;
    }
    // Watch uses HCLK/2. Main mode also uses HCLK/2; PLL mode uses HCLK times the selected multiplier.
    // The relative divider therefore needs no guessed crystal frequency.
    const uint64_t fraction = cpu_cycles % watch_clock_divider + clock_fraction;
    const uint64_t ticks = cpu_cycles / watch_clock_divider + fraction / watch_clock_divider;
    clock_fraction = fraction % watch_clock_divider;
    if (watch_remaining == 0) {
        watch_remaining = static_cast<uint64_t>(watch_reload) + 1;
    }
    if (ticks < watch_remaining) {
        watch_remaining -= ticks;
        return;
    }
    const uint64_t remaining_ticks = ticks - watch_remaining;
    const uint64_t period = static_cast<uint64_t>(watch_reload) + 1;
    const uint64_t underflows = 1 + remaining_ticks / period;
    watch_remaining = period - remaining_ticks % period;
    watch_underflows += underflows;
    advance_seconds(underflows);
}

void Timing::advance(uint64_t cpu_cycles) {
    for (auto &timer: free_timers) {
        advance_free(timer, cpu_cycles);
    }
    advance_watch(cpu_cycles);
}

bool Timing::watch_interrupt() const {
    return (watch_status & (watch_status >> 1) & 0x55) != 0;
}

bool Timing::free_interrupt() const {
    for (const auto &timer: free_timers) {
        if ((timer.control & 0xC0) == 0xC0) {
            return true;
        }
    }
    return false;
}

} // namespace cluster
