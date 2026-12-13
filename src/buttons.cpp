#include "buttons.h"

#include <limits>
#include <stdexcept>

namespace cluster {

void ButtonInputs::set_button(uint32_t button, bool held, uint64_t cycles) {
    if (button >= pressed.size()) {
        throw std::invalid_argument("Button must be IKE, BC or CHECK");
    }
    if (pressed[button] == held) {
        return;
    }
    pressed[button] = held;
    if (button != static_cast<uint32_t>(Button::IKE)) {
        can_active = true;
        deadline = cycles;
    }
}

void ButtonInputs::reset(bool power_on, uint64_t cycles) {
    // External switch levels persist like the analog inputs; the MCU reset does not release a held switch.
    const bool held = pressed[1] || pressed[2];
    can_active = held || (!power_on && can_active);
    deadline = can_active ? cycles : 0;
    if (power_on) {
        emitted = 0;
        coalesced = 0;
    }
}

std::optional<CanFrame> ButtonInputs::advance(uint64_t cycles) {
    if (!can_active || cycles < deadline) {
        return std::nullopt;
    }
    // Lab source spacing in emulated cycles, not a measured SZL transmission period.
    constexpr uint64_t interval = 50000;
    coalesced += (cycles - deadline) / interval;
    const uint64_t remainder = (cycles - deadline) % interval;
    const uint64_t increment = interval - remainder;
    deadline = cycles > std::numeric_limits<uint64_t>::max() - increment ? std::numeric_limits<uint64_t>::max()
                                                                         : cycles + increment;
    ++emitted;
    const uint8_t value = static_cast<uint8_t>((pressed[1] ? 0x40 : 0) | (pressed[2] ? 0x80 : 0));
    return CanFrame{0x1EE, 1, false, false, {value}};
}

void ButtonInputs::acknowledge(CanStatus status) {
    if (!pressed[1] && !pressed[2] && (status == CanStatus::RECEIVED || status == CanStatus::OVERRUN)) {
        can_active = false;
        deadline = 0;
    }
}

} // namespace cluster
