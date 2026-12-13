#ifndef CLUSTER_EMU_CAN_INPUT_H
#define CLUSTER_EMU_CAN_INPUT_H

#include "can.h"

#include <array>
#include <cstdint>
#include <functional>
#include <limits>

namespace cluster {

struct CanRepeat {
    bool enabled = false;
    CanFrame frame;
    uint64_t interval = 0;
    uint64_t next_cycle = 0;
    uint64_t emitted = 0;
    uint64_t skipped = 0;
};

struct CanCounter {
    uint32_t offset = 0;
    uint32_t mask = 0;
    uint32_t step = 0;
    uint32_t modulus = 0;
    uint32_t divisor = 1;
    uint64_t remainder = 0;
};

struct CanSource {
    CanRepeat repeat;
    std::array<CanCounter, 2> counters{};
    bool stop_on_receive = false;
    uint64_t accepted = 0;
    CanStatus last_status = CanStatus::HALTED;
};

class CanInput {
public:
    using Receiver = std::function<void(uint32_t, const CanFrame &, uint64_t)>;

    using SourceReceiver = std::function<CanStatus(uint32_t, const CanFrame &, uint64_t)>;

    static constexpr uint64_t min_interval = 1000;
    static constexpr uint64_t max_interval = 1000000000000ULL;

    static constexpr uint32_t max_sources = 16;

    // Arming replaces the frame/deadline and preserves diagnostics. The first advance at or after now emits it.
    void set(uint32_t unit, const CanFrame &frame, uint64_t interval, uint64_t current_cycle);

    void stop(uint32_t unit);

    // Independent sources retain deadlines on payload updates. Initial delays allow mailbox-safe staggering.
    void set_source(uint32_t unit, uint32_t index, const CanFrame &frame, uint64_t interval, uint64_t current_cycle,
                    uint64_t delay, bool stop_on_receive);

    void stop_source(uint32_t unit, uint32_t index);

    // Two optional low-bit little-endian counters per source; mask is 0x0F, 0xFF, 0xFFFF, etc.
    void set_counter(uint32_t unit, uint32_t index, uint32_t counter, uint32_t offset, uint32_t mask, uint32_t step,
                     uint32_t modulus);

    // Fractional increments retain their remainder across speed changes and software resets.
    void set_counter_fraction(uint32_t unit, uint32_t index, uint32_t counter, uint32_t offset, uint32_t mask,
                              uint32_t numerator, uint32_t denominator, uint32_t modulus);

    void advance_sources(uint64_t current_cycle, const SourceReceiver &receiver);

    // External senders survive software MCU resets, including their deadlines and counters.
    void reset(bool power_on = true, uint64_t current_cycle = 0);

    // At most one packet per unit is delivered, in unit order. Late occurrences coalesce into the latest due packet.
    // No calls while execution is paused means no emissions; repeated calls at an unchanged cycle add no packets.
    // A throwing receiver leaves that unit unchanged. Receivers must not modify schedules during a callback.
    void advance(uint64_t current_cycle, const Receiver &receiver);

    // Diagnostics saturate. If the next deadline exceeds uint64_t, it saturates and the source is disabled.
    std::array<CanRepeat, 2> repeats{};

    std::array<std::array<CanSource, max_sources>, 2> sources{};

private:
    void update_source_deadline();

    uint64_t source_deadline = std::numeric_limits<uint64_t>::max();
};

} // namespace cluster

#endif // CLUSTER_EMU_CAN_INPUT_H
