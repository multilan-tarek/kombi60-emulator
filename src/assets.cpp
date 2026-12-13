#include "assets.h"

#include <optional>

namespace cluster {

static uint16_t read_word(std::span<const uint8_t> bytes, size_t offset) {
    return static_cast<uint16_t>(bytes[offset]) | (static_cast<uint16_t>(bytes[offset + 1]) << 8);
}

static uint32_t read_long(std::span<const uint8_t> bytes, size_t offset) {
    return static_cast<uint32_t>(read_word(bytes, offset)) |
           (static_cast<uint32_t>(read_word(bytes, offset + 2)) << 16);
}

static std::optional<uint32_t> file_offset(uint32_t address, uint32_t length, const HardwareProfile &profile) {
    for (const auto &region: profile.flash_regions) {
        if (address >= region.address && address - region.address < region.size &&
            length <= region.size - (address - region.address)) {
            return region.file_offset + address - region.address;
        }
    }
    return std::nullopt;
}

static uint32_t cpu_address(uint32_t offset, const HardwareProfile &profile) {
    for (const auto &region: profile.flash_regions) {
        if (offset >= region.file_offset && offset - region.file_offset < region.size) {
            return region.address + offset - region.file_offset;
        }
    }
    return 0;
}

std::vector<FirmwareAsset> find_firmware_assets(std::span<const uint8_t> firmware, const HardwareProfile &profile) {
    std::vector<FirmwareAsset> assets;
    // Observed descriptor: width, height, row stride, depth (LE16), pixel address (LE32).
    for (size_t offset = 0; offset + 12 <= firmware.size(); offset += 2) {
        const uint32_t width = read_word(firmware, offset);
        const uint32_t height = read_word(firmware, offset + 2);
        const uint32_t stride = read_word(firmware, offset + 4);
        const uint32_t depth = read_word(firmware, offset + 6);
        if (depth != 2 || width < 1 || width > 512 || height < 1 || height > 256 || stride != (width * depth + 7) / 8) {
            continue;
        }
        const uint32_t address = read_long(firmware, offset + 8);
        const auto pixel_offset = file_offset(address, stride * height, profile);
        if (!pixel_offset || *pixel_offset > firmware.size() || stride * height > firmware.size() - *pixel_offset) {
            continue;
        }
        uint32_t top_padding = 0;
        uint32_t bottom_padding = 0;
        uint32_t canvas_height = height;
        const uint32_t descriptor_address = cpu_address(static_cast<uint32_t>(offset), profile);
        if (offset >= 4 && width == 56 && read_word(firmware, offset - 4) == (descriptor_address & 0xFFFF) &&
            firmware[offset - 2] + height + firmware[offset - 1] == 56) {
            top_padding = firmware[offset - 2];
            bottom_padding = firmware[offset - 1];
            canvas_height = 56;
        }
        assets.push_back({descriptor_address, address, *pixel_offset, width, height, stride, depth, canvas_height,
                          top_padding, bottom_padding});
    }
    return assets;
}

} // namespace cluster
