#include "can_input.h"

#include <limits>
#include <stdexcept>

namespace cluster {

namespace {

void validate_unit(uint32_t unit) {
    if (unit > 1) {
        throw std::out_of_range("Virtual CAN input controller must be zero or one");
    }
}

void validate_source(uint32_t unit, uint32_t index) {
    validate_unit(unit);
    if (index >= CanInput::max_sources) {
        throw std::out_of_range("CAN source index must be 0..15");
    }
}

uint32_t counter_word(const CanFrame &frame, const CanCounter &counter) {
    uint32_t value = frame.data[counter.offset];
    if (counter.mask > 0xFF) {
        value |= static_cast<uint32_t>(frame.data[counter.offset + 1]) << 8;
    }
    return value;
}

void store_counter(CanFrame &frame, const CanCounter &counter, uint32_t value) {
    const uint32_t word = (counter_word(frame, counter) & ~counter.mask) | (value & counter.mask);
    frame.data[counter.offset] = static_cast<uint8_t>(word);
    if (counter.mask > 0xFF) {
        frame.data[counter.offset + 1] = static_cast<uint8_t>(word >> 8);
    }
}

void validate_repeat(const CanFrame &frame, uint64_t interval) {
    if (frame.length > 8 || frame.identifier > (frame.extended ? 0x1FFFFFFF : 0x7FF)) {
        throw std::invalid_argument("CAN frame must have a valid identifier and 0..8 data bytes");
    }
    if (interval < CanInput::min_interval || interval > CanInput::max_interval) {
        throw std::invalid_argument("Virtual CAN repeat interval must be 1000..1000000000000 CPU cycles");
    }
}

uint64_t saturating_add(uint64_t value, uint64_t increment) {
    const uint64_t maximum = std::numeric_limits<uint64_t>::max();
    return increment > maximum - value ? maximum : value + increment;
}

} // namespace

void CanInput::set(uint32_t unit, const CanFrame &frame, uint64_t interval, uint64_t current_cycle) {
    validate_unit(unit);
    validate_repeat(frame, interval);
    auto &repeat = repeats[unit];
    repeat.enabled = true;
    repeat.frame = frame;
    repeat.interval = interval;
    repeat.next_cycle = current_cycle;
}

void CanInput::stop(uint32_t unit) {
    validate_unit(unit);
    repeats[unit].enabled = false;
}

void CanInput::set_source(uint32_t unit, uint32_t index, const CanFrame &frame, uint64_t interval,
                          uint64_t current_cycle, uint64_t delay, bool stop_on_receive) {
    validate_source(unit, index);
    validate_repeat(frame, interval);
    if (delay > max_interval || delay > std::numeric_limits<uint64_t>::max() - current_cycle) {
        throw std::out_of_range("CAN source delay exceeds the supported cycle range");
    }
    auto next = sources[unit][index];
    if (next.repeat.frame.identifier != frame.identifier || next.repeat.frame.length != frame.length ||
        next.repeat.frame.remote != frame.remote) {
        next.counters = {};
    }
    auto updated_frame = frame;
    for (const auto &counter: next.counters) {
        if (counter.mask != 0) {
            store_counter(updated_frame, counter, counter_word(next.repeat.frame, counter) & counter.mask);
        }
    }
    if (!next.repeat.enabled || next.repeat.interval != interval) {
        next.repeat.next_cycle = current_cycle + delay;
    }
    next.repeat.enabled = true;
    next.repeat.frame = updated_frame;
    next.repeat.interval = interval;
    next.stop_on_receive = stop_on_receive;
    sources[unit][index] = next;
    update_source_deadline();
}

void CanInput::stop_source(uint32_t unit, uint32_t index) {
    validate_source(unit, index);
    sources[unit][index].repeat.enabled = false;
    update_source_deadline();
}

void CanInput::set_counter(uint32_t unit, uint32_t index, uint32_t counter, uint32_t offset, uint32_t mask,
                           uint32_t step, uint32_t modulus) {
    set_counter_fraction(unit, index, counter, offset, mask, step, 1, modulus);
}

void CanInput::set_counter_fraction(uint32_t unit, uint32_t index, uint32_t counter, uint32_t offset, uint32_t mask,
                                    uint32_t numerator, uint32_t denominator, uint32_t modulus) {
    validate_source(unit, index);
    auto &source = sources[unit][index];
    const uint32_t width = mask > 0xFF ? 2 : 1;
    if (counter >= source.counters.size() || mask == 0 || mask > 0xFFFF || (mask & (mask + 1)) != 0 || offset > 7 ||
        offset + width > source.repeat.frame.length || source.repeat.frame.remote || modulus < 2 ||
        modulus > mask + 1 || denominator == 0 || numerator >= static_cast<uint64_t>(modulus) * denominator) {
        throw std::invalid_argument("Invalid CAN payload counter field, modulus or increment");
    }
    const auto &previous = source.counters[counter];
    const uint64_t remainder = previous.offset == offset && previous.mask == mask && previous.modulus == modulus &&
                                       previous.divisor == denominator
                                   ? previous.remainder
                                   : 0;
    source.counters[counter] = {offset, mask, numerator, modulus, denominator, remainder};
}

void CanInput::reset(bool power_on, uint64_t current_cycle) {
    if (!power_on) {
        return;
    }
    repeats = {};
    sources = {};
    source_deadline = std::numeric_limits<uint64_t>::max();
    for (auto &repeat: repeats) {
        repeat.next_cycle = current_cycle;
    }
    for (auto &unit: sources) {
        for (auto &source: unit) {
            source.repeat.next_cycle = current_cycle;
        }
    }
}

void CanInput::advance_sources(uint64_t current_cycle, const SourceReceiver &receiver) {
    if (current_cycle < source_deadline) {
        return;
    }
    for (uint32_t unit = 0; unit < sources.size(); ++unit) {
        for (auto &source: sources[unit]) {
            const auto &repeat = source.repeat;
            if (!repeat.enabled || current_cycle < repeat.next_cycle) {
                continue;
            }
            auto next = source;
            const uint64_t skipped = (current_cycle - repeat.next_cycle) / repeat.interval;
            const uint64_t due = repeat.next_cycle + skipped * repeat.interval;
            next.repeat.emitted = saturating_add(repeat.emitted, 1);
            next.repeat.skipped = saturating_add(repeat.skipped, skipped);
            next.repeat.next_cycle = saturating_add(due, repeat.interval);
            if (repeat.interval > std::numeric_limits<uint64_t>::max() - due) {
                next.repeat.enabled = false;
            }
            for (auto &counter: next.counters) {
                if (counter.mask != 0) {
                    const uint32_t value = counter_word(next.repeat.frame, counter) & counter.mask;
                    const uint64_t total = counter.step + counter.remainder;
                    const uint64_t increment = total / counter.divisor;
                    counter.remainder = total % counter.divisor;
                    store_counter(next.repeat.frame, counter,
                                  static_cast<uint32_t>((value + increment) % counter.modulus));
                }
            }
            next.last_status = receiver(unit, next.repeat.frame, due);
            if (next.last_status == CanStatus::RECEIVED || next.last_status == CanStatus::OVERRUN) {
                next.accepted = saturating_add(next.accepted, 1);
                if (next.stop_on_receive) {
                    next.repeat.enabled = false;
                }
            }
            source = next;
        }
    }
    update_source_deadline();
}

void CanInput::update_source_deadline() {
    source_deadline = std::numeric_limits<uint64_t>::max();
    for (const auto &unit: sources) {
        for (const auto &source: unit) {
            if (source.repeat.enabled && source.repeat.next_cycle < source_deadline) {
                source_deadline = source.repeat.next_cycle;
            }
        }
    }
}

void CanInput::advance(uint64_t current_cycle, const Receiver &receiver) {
    for (uint32_t unit = 0; unit < repeats.size(); ++unit) {
        auto &repeat = repeats[unit];
        if (!repeat.enabled || current_cycle < repeat.next_cycle) {
            continue;
        }
        validate_repeat(repeat.frame, repeat.interval);
        const uint64_t skipped = (current_cycle - repeat.next_cycle) / repeat.interval;
        // The product is bounded by the elapsed difference, so the latest due cycle cannot overflow.
        const uint64_t due_cycle = repeat.next_cycle + skipped * repeat.interval;
        auto next = repeat;
        next.emitted = saturating_add(next.emitted, 1);
        next.skipped = saturating_add(next.skipped, skipped);
        next.next_cycle = saturating_add(due_cycle, repeat.interval);
        if (repeat.interval > std::numeric_limits<uint64_t>::max() - due_cycle) {
            // Do not create a shortened final period or deliver repeatedly at the saturated deadline.
            next.enabled = false;
        }
        receiver(unit, next.frame, due_cycle);
        repeat = next;
    }
}

} // namespace cluster
