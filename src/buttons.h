#ifndef CLUSTER_EMU_BUTTONS_H
#define CLUSTER_EMU_BUTTONS_H

#include "can.h"

#include <array>
#include <cstdint>
#include <optional>

namespace cluster {

enum class Button : uint8_t { IKE, BC, CHECK };

class ButtonInputs {
public:
    void set_button(uint32_t button, bool held, uint64_t cycles);

    void reset(bool power_on, uint64_t cycles);

    std::optional<CanFrame> advance(uint64_t cycles);

    void acknowledge(CanStatus status);

    std::array<bool, 3> pressed{};
    bool can_active = false;
    uint64_t deadline = 0;
    uint64_t emitted = 0;
    uint64_t coalesced = 0;
};

} // namespace cluster

#endif // CLUSTER_EMU_BUTTONS_H
