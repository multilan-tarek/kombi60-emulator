#include "adc.h"

#include <stdexcept>

namespace cluster {

void Adc::reset(bool power_on) {
    analog_enable = 0x7FFF;
    result = 0;
    sampled_input = 0;
    remaining_cycles = 0;
    control = 0;
    status = 0;
    configuration = 0;
    current_channel = 0;
    next_channel = 0;
    sampled_8_bit = false;
    stop_waiting = false;
    ei2os_enabled = false;
    ei2os_waiting = false;
    if (power_on) {
        conversions = 0;
    }
}

void Adc::advance(uint64_t cpu_cycles) {
    while (remaining_cycles != 0 && cpu_cycles >= remaining_cycles) {
        cpu_cycles -= remaining_cycles;
        remaining_cycles = 0;
        finish_conversion();
    }
    if (remaining_cycles != 0) {
        remaining_cycles -= static_cast<uint32_t>(cpu_cycles);
    }
}

uint8_t Adc::read(uint32_t address, bool rmw) const {
    // Unlike timer flags, ADCS has no forced-one RMW readback in the MB90390 manual.
    static_cast<void>(rmw);
    switch (address) {
        case 0x0C:
            return static_cast<uint8_t>(analog_enable);
        case 0x0D:
            return static_cast<uint8_t>(analog_enable >> 8);
        case 0x34:
            // ANS reads the current/last channel, even after a new start channel is programmed.
            return static_cast<uint8_t>((control & 0xC7) | (current_channel << 3));
        case 0x35:
            return status;
        case 0x36:
            return static_cast<uint8_t>(result);
        case 0x37:
            // S10/ST/CT are write-only. Undefined data bits deterministically read zero.
            return static_cast<uint8_t>(result >> 8);
        default:
            throw std::invalid_argument("Address does not belong to the A/D converter");
    }
}

void Adc::write(uint32_t address, uint8_t value) {
    switch (address) {
        case 0x0C:
            analog_enable = static_cast<uint16_t>((analog_enable & 0xFF00) | value);
            return;
        case 0x0D:
            analog_enable = static_cast<uint16_t>((analog_enable & 0x00FF) | (static_cast<uint16_t>(value) << 8));
            return;
        case 0x34:
            control = value;
            return;
        case 0x35:
            if ((value & 0x82) == 0x02) {
                throw std::runtime_error("A/D software start and forced stop cannot be selected simultaneously");
            }
            if ((value & 0x0C) != 0) {
                throw std::runtime_error("A/D external and reload-timer activation sources are not modelled yet");
            }

            // BUSY, INT and PAUS can be cleared, never set, by a software write.
            status = static_cast<uint8_t>((status & value & 0xD0) | (value & 0x2C));
            if ((status & 0x80) == 0) {
                remaining_cycles = 0;
                stop_waiting = false;
                ei2os_waiting = false;
            }
            if ((value & 0x02) != 0) {
                start_conversion();
            } else {
                resume_conversion();
            }
            return;
        case 0x36:
            // Conversion data is read-only.
            return;
        case 0x37:
            if (remaining_cycles != 0 && ((configuration ^ value) & 0x80) != 0) {
                throw std::runtime_error("Changing A/D resolution during conversion has undefined hardware results");
            }
            configuration = value & 0xF8;
            return;
        default:
            throw std::invalid_argument("Address does not belong to the A/D converter");
    }
}

bool Adc::interrupt_pending() const {
    return (status & 0x60) == 0x60;
}

void Adc::set_input(uint8_t channel, uint16_t value) {
    if (channel >= inputs.size() || value > 0x03FF) {
        throw std::invalid_argument("A/D input requires a channel from 0 to 14 and a raw value from 0 to 1023");
    }
    inputs[channel] = value;
}

void Adc::set_ei2os(bool enabled) {
    ei2os_enabled = enabled;
    if (!enabled) {
        ei2os_waiting = false;
        resume_conversion();
    }
}

void Adc::acknowledge_ei2os() {
    // Call after the I/O-to-memory transfer, not on an ordinary CPU/debugger data read.
    status &= ~0x40;
    ei2os_waiting = false;
    resume_conversion();
}

void Adc::start_conversion() {
    const uint8_t mode = control >> 6;
    if ((status & 0x80) != 0 && mode != 0) {
        // Single mode 2 and continuous mode ignore reactivation. STRT cannot resume stop mode.
        return;
    }

    stop_waiting = false;
    ei2os_waiting = false;
    begin_channel(static_cast<uint8_t>((control >> 3) & 7));
    status |= 0x80;
}

void Adc::begin_channel(uint8_t channel) {
    const uint8_t physical_channel = static_cast<uint8_t>(channel + ((analog_enable & 0x8000) != 0 ? 8 : 0));
    if (physical_channel >= inputs.size()) {
        throw std::runtime_error("A/D channel 7 with ADSEL set has no documented AN15 input");
    }
    if (inputs[physical_channel] > 0x03FF) {
        throw std::invalid_argument("A/D raw input is outside the 10-bit range");
    }

    // MB90390, chapter 18: ST and CT are machine-cycle durations, not a host-time delay.
    static constexpr std::array<uint32_t, 4> sampling_cycles = {20, 32, 48, 128};
    static constexpr std::array<uint32_t, 4> comparison_cycles = {44, 66, 88, 176};
    current_channel = channel;
    sampled_input = inputs[physical_channel];
    sampled_8_bit = (configuration & 0x80) != 0;
    remaining_cycles = sampling_cycles[(configuration >> 5) & 3] + comparison_cycles[(configuration >> 3) & 3];
}

void Adc::finish_conversion() {
    result = sampled_8_bit ? static_cast<uint16_t>(sampled_input >> 2) : sampled_input;
    ++conversions;
    status |= 0x40;

    const uint8_t mode = control >> 6;
    const bool end_channel = current_channel == (control & 7);
    if (end_channel && mode < 2) {
        status &= ~0x80;
    } else {
        next_channel =
            end_channel ? static_cast<uint8_t>((control >> 3) & 7) : static_cast<uint8_t>((current_channel + 1) & 7);
        stop_waiting = mode == 3;
    }
    if (ei2os_enabled && (status & 0x20) != 0) {
        status |= 0x10;
        ei2os_waiting = true;
    }
    resume_conversion();
}

void Adc::resume_conversion() {
    if ((status & 0x80) == 0 || remaining_cycles != 0 || stop_waiting) {
        return;
    }
    if ((status & 0x20) != 0 && ((status & 0x40) != 0 || ei2os_waiting)) {
        return;
    }
    begin_channel(next_channel);
}

} // namespace cluster
