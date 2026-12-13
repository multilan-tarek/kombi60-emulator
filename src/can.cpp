#include "can.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace cluster {

void CanController::reset(bool power_on) {
    if (power_on) {
        registers.fill(0);
        events.clear();
        event_count = 0;
    } else {
        std::fill(registers.begin() + 0x100, registers.end(), 0);
    }
    registers[0x100] = 1;
    registers[0x106] = 0xFF;
    registers[0x107] = 0x7F;
}

uint16_t CanController::word(uint16_t offset) const {
    return registers[offset] | (static_cast<uint16_t>(registers[offset + 1]) << 8);
}

void CanController::set_word(uint16_t offset, uint16_t value) {
    registers[offset] = static_cast<uint8_t>(value);
    registers[offset + 1] = static_cast<uint8_t>(value >> 8);
}

uint32_t CanController::identifier_bits(uint16_t offset) const {
    return (static_cast<uint32_t>(registers[offset]) << 24) | (static_cast<uint32_t>(registers[offset + 1]) << 16) |
           (static_cast<uint32_t>(registers[offset + 2]) << 8) | registers[offset + 3];
}

void CanController::store_identifier(uint16_t offset, uint32_t bits) {
    for (unsigned index = 0; index < 4; ++index) {
        registers[offset + index] = static_cast<uint8_t>(bits >> (24 - index * 8));
    }
}

uint8_t CanController::read(uint16_t offset, bool rmw) const {
    if (offset >= registers.size()) {
        throw std::out_of_range("CAN register offset outside mapped controller");
    }
    if (offset == 0x204 || offset == 0x205 || (rmw && (offset == 0x202 || offset == 0x203))) {
        return 0;
    }
    if (rmw && offset >= 0x206 && offset <= 0x20D) {
        return 0xFF;
    }
    if (rmw && offset == 0x101) {
        return registers[offset] | 4;
    }
    return registers[offset];
}

void CanController::write(uint16_t offset, uint8_t value) {
    if (offset >= registers.size()) {
        throw std::out_of_range("CAN register offset outside mapped controller");
    }
    if (offset == 0x100) {
        registers[offset] = value & 0x85;
    } else if (offset == 0x101) {
        registers[offset] &= static_cast<uint8_t>(value | ~4);
    } else if (offset >= 0x104 && offset <= 0x105) {
        return;
    } else if (offset == 0x202 || offset == 0x203) {
        registers[offset] |= value;
        registers[offset + 4] &= ~value;
    } else if (offset == 0x204 || offset == 0x205) {
        registers[offset - 2] &= ~value;
    } else if (offset >= 0x206 && offset <= 0x20D) {
        registers[offset] &= value;
    } else {
        registers[offset] = value;
    }
}

void CanController::record(const CanEvent &event) {
    if (event_count == std::numeric_limits<uint64_t>::max()) {
        // Restart only the diagnostic timeline on sequence exhaustion; controller registers are unaffected.
        events.clear();
        event_count = 0;
    }
    if (events.size() == 65536) {
        events.pop_front();
    }
    events.push_back(event);
    ++event_count;
}

CanEvent CanController::receive(const CanFrame &frame, uint64_t cycles) {
    if (frame.length > 8 || frame.identifier > (frame.extended ? 0x1FFFFFFF : 0x7FF)) {
        throw std::invalid_argument("CAN frame must have a valid identifier and 0..8 data bytes");
    }
    CanEvent event{cycles, frame, CanStatus::FILTERED};
    if ((registers[0x100] & 1) != 0) {
        event.status = CanStatus::HALTED;
        record(event);
        return event;
    }
    const uint32_t bits = frame.identifier << (frame.extended ? 3 : 21);
    const uint32_t relevant = frame.extended ? 0xFFFFFFF8 : 0xFFE00000;
    const uint16_t valid = word(0x200);
    const uint16_t formats = word(0x108);
    const uint16_t complete = word(0x208);
    int first = -1;
    int selected = -1;
    for (unsigned index = 0; index < 16; ++index) {
        const uint16_t mask_bit = static_cast<uint16_t>(1 << index);
        if ((valid & mask_bit) == 0 || ((formats & mask_bit) != 0) != frame.extended) {
            continue;
        }
        const uint8_t selector = (registers[0x110 + index / 4] >> ((index % 4) * 2)) & 3;
        const uint32_t mask = selector == 0   ? 0
                              : selector == 1 ? 0xFFFFFFFF
                                              : identifier_bits(selector == 2 ? 0x114 : 0x118);
        const uint32_t expected = identifier_bits(static_cast<uint16_t>(0x20 + index * 4));
        if (((bits ^ expected) & relevant & ~mask) != 0) {
            continue;
        }
        if (first < 0) {
            first = static_cast<int>(index);
        }
        if (selector == 0 || (complete & mask_bit) == 0) {
            selected = static_cast<int>(index);
            break;
        }
    }
    if (selected < 0) {
        selected = first;
    }
    if (selected < 0) {
        record(event);
        return event;
    }
    const uint16_t bit = static_cast<uint16_t>(1 << selected);
    if ((complete & bit) != 0) {
        set_word(0x20C, word(0x20C) | bit);
        event.status = CanStatus::OVERRUN;
    } else {
        event.status = CanStatus::RECEIVED;
    }
    event.buffer = static_cast<uint8_t>(selected);
    store_identifier(static_cast<uint16_t>(0x20 + selected * 4), bits);
    set_word(static_cast<uint16_t>(0x60 + selected * 2), frame.length);
    if (!frame.remote) {
        std::copy_n(frame.data.begin(), frame.length, registers.begin() + 0x80 + selected * 8);
    }
    set_word(0x208, complete | bit);
    set_word(0x20A, frame.remote ? word(0x20A) | bit : word(0x20A) & ~bit);
    if (!frame.remote || (word(0x10A) & bit) != 0) {
        set_word(0x202, word(0x202) & ~bit);
    }
    record(event);
    return event;
}

void CanController::advance(uint64_t cycles) {
    if ((registers[0x100] & 0x81) != 0x80) {
        return;
    }
    const uint16_t requested = word(0x202) & word(0x200);
    for (unsigned index = 0; index < 16; ++index) {
        const uint16_t bit = static_cast<uint16_t>(1 << index);
        if ((requested & bit) == 0 || ((word(0x10C) & bit) != 0 && (word(0x20A) & bit) == 0)) {
            continue;
        }
        CanFrame frame;
        frame.extended = (word(0x108) & bit) != 0;
        frame.remote = (word(0x10A) & bit) != 0;
        frame.identifier = identifier_bits(static_cast<uint16_t>(0x20 + index * 4)) >> (frame.extended ? 3 : 21);
        frame.length = registers[0x60 + index * 2] & 0x0F;
        if (frame.length > 8) {
            throw std::runtime_error("CAN transmit buffer has an unsupported DLC greater than eight");
        }
        std::copy_n(registers.begin() + 0x80 + index * 8, 8, frame.data.begin());
        set_word(0x202, word(0x202) & ~bit);
        set_word(0x206, word(0x206) | bit);
        set_word(0x20A, word(0x20A) & ~bit);
        record({cycles, frame, CanStatus::TRANSMITTED, static_cast<uint8_t>(index)});
        break;
    }
}

bool CanController::receive_interrupt() const {
    return (word(0x208) & word(0x20E)) != 0;
}

bool CanController::transmit_interrupt() const {
    return (word(0x206) & word(0x10E)) != 0 || ((registers[0x100] & 4) != 0 && (registers[0x101] & 4) != 0);
}

} // namespace cluster
