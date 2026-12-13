#include "ppg.h"

#include <stdexcept>

namespace cluster {

void PpgPair::reset(bool power_on) {
    control = {1, 1};
    clock = 0;
    waveforms = {};
    if (power_on) {
        // PRL and the temporary latch have undefined power-on values; zero is deterministic initialization.
        reload.fill(0);
        staged_reload.fill(0);
        underflows.fill(0);
    }
}

unsigned PpgPair::mode() const {
    return (control[1] >> 1) & 3;
}

uint32_t PpgPair::clock_divider(unsigned channel) const {
    const unsigned selector = (clock >> (channel == 0 || mode() != 0 ? 2 : 5)) & 7;
    return selector < 5 ? 1U << selector : 0;
}

uint8_t PpgPair::read_control(unsigned channel, bool rmw) const {
    return control.at(channel) | (rmw ? 8 : 0);
}

void PpgPair::write_control(unsigned channel, uint8_t value) {
    const unsigned previous_mode = mode();
    auto &reg = control.at(channel);
    reg = static_cast<uint8_t>((value & (channel == 0 ? 0xB0 : 0xB6)) | (reg & value & 8) | 1);
    if (mode() != previous_mode) {
        waveforms = {};
    }
    synchronize();
}

uint8_t PpgPair::read_clock() const {
    return clock;
}

void PpgPair::write_clock(uint8_t value) {
    clock = value & 0xFC;
}

uint8_t PpgPair::read_reload(unsigned byte) const {
    return reload.at(byte);
}

void PpgPair::write_reload(unsigned byte, uint8_t value) {
    if (byte >= reload.size()) {
        throw std::out_of_range("PPG reload byte must be 0..3");
    }
    if (byte < 2) {
        staged_reload[byte] = value;
        if (mode() != 3) {
            reload[byte] = value;
        }
    } else {
        reload[byte] = value;
        if (mode() == 3) {
            reload[0] = staged_reload[0];
            reload[1] = staged_reload[1];
        }
    }
}

void PpgPair::latch_cycle(unsigned channel) {
    auto &waveform = waveforms[channel];
    if (mode() == 3) {
        waveform.low_ticks = 1U + reload[0] + (static_cast<uint32_t>(reload[2]) << 8);
        waveform.high_ticks = 1U + reload[1] + (static_cast<uint32_t>(reload[3]) << 8);
    } else {
        waveform.low_ticks = 1U + reload[channel * 2];
        waveform.high_ticks = 1U + reload[channel * 2 + 1];
    }
    waveform.remaining = waveform.low_ticks;
    waveform.high = false;
}

void PpgPair::synchronize() {
    const bool paired_running = (control[0] & control[1] & 0x80) != 0;
    for (unsigned channel = 0; channel < 2; ++channel) {
        auto &waveform = waveforms[channel];
        const bool running = mode() == 3 ? channel == 0 && paired_running : (control[channel] & 0x80) != 0;
        if (!running) {
            waveform = {};
        } else if (!waveform.running) {
            waveform = {};
            waveform.running = true;
            latch_cycle(channel);
        }
    }
}

uint64_t PpgPair::clock_ticks(unsigned channel, uint64_t cpu_cycles) {
    auto &waveform = waveforms[channel];
    const uint32_t divider = clock_divider(channel);
    if (divider == 0) {
        throw std::runtime_error("PPG timebase and reserved clock selections are not modelled");
    }
    if (waveform.divider != divider) {
        waveform.fraction = 0;
        waveform.divider = divider;
    }
    const uint64_t fraction = waveform.fraction + cpu_cycles % divider;
    waveform.fraction = static_cast<uint32_t>(fraction % divider);
    return cpu_cycles / divider + fraction / divider;
}

uint64_t PpgPair::advance_waveform(unsigned channel, uint64_t ticks) {
    auto &waveform = waveforms[channel];
    if (!waveform.running || ticks == 0) {
        return 0;
    }
    if (ticks < waveform.remaining) {
        waveform.remaining -= static_cast<uint32_t>(ticks);
        return 0;
    }
    ticks -= waveform.remaining;
    uint64_t borrows = 1;
    if (!waveform.high) {
        waveform.high = true;
        waveform.remaining = waveform.high_ticks;
        if (ticks < waveform.remaining) {
            waveform.remaining -= static_cast<uint32_t>(ticks);
            return borrows;
        }
        ticks -= waveform.remaining;
        ++borrows;
    }
    // Both widths are captured at the next low edge; a mid-cycle write cannot shorten this cycle.
    latch_cycle(channel);
    const uint32_t period = waveform.low_ticks + waveform.high_ticks;
    borrows += (ticks / period) * 2;
    ticks %= period;
    if (ticks < waveform.low_ticks) {
        waveform.remaining = waveform.low_ticks - static_cast<uint32_t>(ticks);
    } else {
        waveform.high = true;
        waveform.remaining = period - static_cast<uint32_t>(ticks);
        ++borrows;
    }
    return borrows;
}

void PpgPair::advance(uint64_t cpu_cycles) {
    if (cpu_cycles == 0 || ((control[0] | control[1]) & 0x80) == 0) {
        return;
    }
    if (mode() == 2) {
        throw std::runtime_error("PPG count mode 2 is reserved");
    }
    if (mode() == 3 && ((control[0] ^ control[1]) & 0x80) != 0) {
        throw std::runtime_error("16-bit PPG requires simultaneous enable/disable of both counters");
    }
    if (mode() == 1 && (control[1] & 0x80) != 0 && (control[0] & 0x80) == 0) {
        throw std::runtime_error("Cascaded PPG requires counter zero to be enabled");
    }
    uint64_t first_borrows = 0;
    for (unsigned channel = 0; channel < (mode() == 3 ? 1U : 2U); ++channel) {
        if (!waveforms[channel].running) {
            continue;
        }
        const uint64_t ticks = channel == 1 && mode() == 1 ? first_borrows : clock_ticks(channel, cpu_cycles);
        const uint64_t borrows = advance_waveform(channel, ticks);
        if (channel == 0) {
            first_borrows = borrows;
        }
        underflows[channel] += borrows;
        if (borrows != 0) {
            control[channel] |= 8;
        }
        if (mode() == 3) {
            underflows[1] += borrows;
            if (borrows != 0) {
                control[1] |= 8;
            }
        }
    }
}

PpgOutput PpgPair::output(unsigned channel) const {
    const auto &reg = control.at(channel);
    const auto &waveform = waveforms[mode() == 3 ? 0 : channel];
    return {(reg & 0x20) != 0,
            waveform.running,
            waveform.running && waveform.high,
            static_cast<uint16_t>(waveform.remaining == 0 ? 0 : waveform.remaining - 1),
            waveform.low_ticks,
            waveform.high_ticks,
            channel == 1 && mode() == 1 ? 0 : clock_divider(channel)};
}

bool PpgPair::interrupt_pending() const {
    return (control[0] & 0x18) == 0x18 || (control[1] & 0x18) == 0x18;
}

} // namespace cluster
