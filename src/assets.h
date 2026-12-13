#ifndef CLUSTER_EMU_ASSETS_H
#define CLUSTER_EMU_ASSETS_H

#include "profile.h"

#include <cstdint>
#include <span>
#include <vector>

namespace cluster {

struct FirmwareAsset {
    uint32_t descriptor_address;
    uint32_t pixel_address;
    uint32_t file_offset;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t bits_per_pixel;
    uint32_t canvas_height;
    uint32_t top_padding;
    uint32_t bottom_padding;
};

std::vector<FirmwareAsset> find_firmware_assets(std::span<const uint8_t> firmware, const HardwareProfile &profile);

} // namespace cluster

#endif // CLUSTER_EMU_ASSETS_H
