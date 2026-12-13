#include "profile.h"

#include <stdexcept>
#include <string>

namespace cluster {

const HardwareProfile &profile_for(std::string_view chip) {
    for (const auto &profile: HARDWARE_PROFILES) {
        if (profile.chip == chip) {
            return profile;
        }
    }
    throw std::invalid_argument("Unknown chip: " + std::string(chip));
}

} // namespace cluster
