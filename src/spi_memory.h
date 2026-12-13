#ifndef CLUSTER_EMU_SPI_MEMORY_H
#define CLUSTER_EMU_SPI_MEMORY_H

#include <cstdint>
#include <array>
#include <filesystem>
#include <span>
#include <vector>

namespace cluster {

class SpiMemory {
public:
    void load(const std::filesystem::path &path);

    void load(std::span<const uint8_t> bytes);

    void clear();

    void reset_bus(bool clear_counters = true);

    void select(bool selected);

    uint8_t transfer(uint8_t transmitted);

    void advance(uint64_t cycles);

    void set_writable(bool enabled);

    std::span<const uint8_t> bytes() const;

    bool loaded() const;

    bool writable = false;
    uint64_t reads = 0;
    uint64_t writes = 0;
    uint64_t unsupported_commands = 0;
    uint64_t blocked_writes = 0;

private:
    enum class Phase { COMMAND, ADDRESS_HIGH, ADDRESS_LOW, DATA, WRITE_DATA, STATUS, IGNORE };

    std::vector<uint8_t> image;
    bool selected = false;
    Phase phase = Phase::COMMAND;
    uint16_t address = 0;
    bool write_command = false;
    bool write_enable = false;
    uint16_t page_address = 0;
    uint32_t page_mask = 0;
    std::array<uint8_t, 32> page{};
    uint64_t busy_cycles = 0;
};

} // namespace cluster

#endif // CLUSTER_EMU_SPI_MEMORY_H
