#ifndef CLUSTER_EMU_PROFILE_H
#define CLUSTER_EMU_PROFILE_H

#include <array>
#include <cstdint>
#include <string_view>

namespace cluster {

struct FlashRegion {
    uint32_t address;
    uint32_t size;
    uint32_t file_offset;
};

struct RamRegion {
    uint32_t address;
    uint32_t size;
};

struct HardwareProfile {
    std::string_view chip;
    std::string_view family;
    uint32_t flash_base;
    uint32_t flash_size;
    uint32_t ram_base;
    uint32_t ram_size;
    uint32_t reset_address;
    bool supported;
    std::array<FlashRegion, 2> flash_regions;
    std::array<RamRegion, 3> ram_regions;
    uint32_t mirror_base;
    bool mirror_selectable;
    uint32_t generation;
    uint32_t input_controller;
};

inline constexpr std::array HARDWARE_PROFILES = {
    HardwareProfile{"M90F394H",
                    "MB90390 / H, 384 KiB",
                    0xF90000,
                    0x60000,
                    0x100,
                    0x2800,
                    0xFFA000,
                    true,
                    {{{0xF90000, 0x30000, 0}, {0xFD0000, 0x30000, 0x30000}}},
                    {{{0x100, 0x2800}, {0, 0}, {0, 0}}},
                    0x4000,
                    true,
                    1,
                    1},
    HardwareProfile{"M90F395H",
                    "MB90390 / H, 512 KiB",
                    0xF80000,
                    0x80000,
                    0x100,
                    0x7800,
                    0xFBA000,
                    true,
                    {{{0xF80000, 0x80000, 0}, {0, 0, 0}}},
                    {{{0x100, 0x3000}, {0x4100, 0x3000}, {0x800000, 0x1800}}},
                    0x8000,
                    false,
                    2,
                    0},
    HardwareProfile{"M90F395HA",
                    "MB90390 / HA, 512 KiB (planned)",
                    0xF80000,
                    0x80000,
                    0x100,
                    0x7800,
                    0xFBA000,
                    false,
                    {{{0xF80000, 0x80000, 0}, {0, 0, 0}}},
                    {{{0x100, 0x3000}, {0x4100, 0x3000}, {0x800000, 0x1800}}},
                    0x8000,
                    false,
                    3,
                    0}};

const HardwareProfile &profile_for(std::string_view chip);

} // namespace cluster

#endif // CLUSTER_EMU_PROFILE_H
