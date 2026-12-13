#ifndef CLUSTER_EMU_INTERNAL_FLASH_H
#define CLUSTER_EMU_INTERNAL_FLASH_H

#include "profile.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace cluster {

struct FlashSector {
    uint32_t address;
    uint32_t size;
};

class InternalFlash {
public:
    explicit InternalFlash(const HardwareProfile &profile);

    InternalFlash(const InternalFlash &) = delete;

    InternalFlash &operator=(const InternalFlash &) = delete;

    void bind(std::span<uint8_t> image);

    void reset(bool power_on = true);

    void advance(uint64_t cpu_cycles);

    uint8_t read_control(bool rmw = false) const;

    void write_control(uint8_t value);

    bool interrupt_pending() const;

    bool contains(uint32_t address) const;

    uint8_t peek_byte(uint32_t address) const;

    uint8_t read_byte(uint32_t address);

    uint16_t read_word(uint32_t address);

    void write_byte(uint32_t address, uint8_t value);

    void write_word(uint32_t address, uint16_t value);

    bool busy() const;

    std::span<const FlashSector> sector_map() const;

    // Explicit nominal calibration, not a measured board clock. Timing uses emulated cycles only.
    // Change this only while idle; the integrating MCU clock model may supply its actual frequency.
    uint32_t machine_hz = 20'000'000;
    uint64_t command_writes = 0;
    uint64_t programmed_words = 0;
    uint64_t erased_sectors = 0;
    uint64_t failed_programs = 0;

private:
    enum class Sequence { IDLE, UNLOCK_1, UNLOCK_2, PROGRAM, ERASE_1, ERASE_2, ERASE_3 };
    enum class Operation { IDLE, PROGRAM, SECTOR_WAIT, SECTOR_ERASE, CHIP_ERASE, FAILED };

    size_t file_offset(uint32_t address) const;

    size_t sector_index(uint32_t address) const;

    uint8_t status_byte(uint32_t address) const;

    void begin_program(uint32_t address, uint16_t value);

    void begin_erase(size_t sector, bool entire_chip);

    void complete_operation();

    const HardwareProfile &profile;
    std::span<uint8_t> image;
    std::vector<FlashSector> sectors;
    std::array<bool, 14> selected_sectors{};
    Sequence sequence = Sequence::IDLE;
    Operation operation = Operation::IDLE;
    uint8_t control = 0;
    uint32_t program_address = 0;
    uint16_t program_value = 0;
    uint32_t operation_hz = 0;
    uint64_t remaining_cycles = 0;
    bool toggle = false;
    bool ready = true;
    bool ready_pending = false;
    bool invalid_program = false;
};

} // namespace cluster

#endif // CLUSTER_EMU_INTERNAL_FLASH_H
