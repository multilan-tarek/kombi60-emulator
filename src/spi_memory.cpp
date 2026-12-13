#include "spi_memory.h"

#include <fstream>
#include <stdexcept>

namespace cluster {

void SpiMemory::load(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("Cannot open external EEPROM image: " + path.string());
    }
    if (input.tellg() != 1024) {
        throw std::invalid_argument("The observed external EEPROM interface requires a 1024-byte image");
    }
    input.seekg(0);
    std::vector<uint8_t> bytes(1024);
    if (!input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Cannot read complete external EEPROM image");
    }
    load(std::span<const uint8_t>(bytes));
}

void SpiMemory::load(std::span<const uint8_t> bytes) {
    if (bytes.size() != 1024) {
        throw std::invalid_argument("The observed external EEPROM interface requires a 1024-byte image");
    }
    image.assign(bytes.begin(), bytes.end());
    writable = false;
    reset_bus();
}

void SpiMemory::clear() {
    image.clear();
    writable = false;
    reset_bus();
}

void SpiMemory::reset_bus(bool clear_counters) {
    selected = false;
    phase = Phase::COMMAND;
    address = 0;
    write_command = false;
    if (clear_counters) {
        write_enable = false;
        busy_cycles = 0;
        page_mask = 0;
        reads = 0;
        writes = 0;
        unsupported_commands = 0;
        blocked_writes = 0;
    }
}

void SpiMemory::select(bool enabled) {
    if (selected != enabled) {
        if (!enabled && phase == Phase::WRITE_DATA && page_mask != 0 && write_enable && writable) {
            // A fixed lab delay lets firmware poll WIP; it is not a measured physical write time.
            busy_cycles = 100'000;
        } else if (busy_cycles == 0) {
            page_mask = 0;
        }
        phase = Phase::COMMAND;
        address = 0;
        write_command = false;
    }
    selected = enabled;
}

uint8_t SpiMemory::transfer(uint8_t transmitted) {
    if (!selected) {
        return 0xFF;
    }
    switch (phase) {
        case Phase::COMMAND:
            if (busy_cycles != 0 && transmitted != 0x05) {
                phase = Phase::IGNORE;
            } else if (transmitted == 0x03) {
                phase = Phase::ADDRESS_HIGH;
            } else if (transmitted == 0x02 && writable && write_enable && !image.empty()) {
                write_command = true;
                page_mask = 0;
                phase = Phase::ADDRESS_HIGH;
            } else if (transmitted == 0x05) {
                phase = Phase::STATUS;
            } else if (transmitted == 0x04 || transmitted == 0x06) {
                write_enable = writable && transmitted == 0x06;
                phase = Phase::IGNORE;
            } else {
                phase = Phase::IGNORE;
                if (transmitted == 0x01 || transmitted == 0x02 || transmitted == 0x07) {
                    ++blocked_writes;
                } else {
                    ++unsupported_commands;
                }
            }
            return 0xFF;
        case Phase::ADDRESS_HIGH:
            address = static_cast<uint16_t>(transmitted) << 8;
            phase = Phase::ADDRESS_LOW;
            return 0xFF;
        case Phase::ADDRESS_LOW:
            address = static_cast<uint16_t>((address | transmitted) & 0x03FF);
            page_address = static_cast<uint16_t>(address & ~0x1F);
            phase = write_command ? Phase::WRITE_DATA : Phase::DATA;
            if (write_command && address < 0x20) {
                // Incremental registers use a separate protocol, outside ordinary coding writes.
                ++blocked_writes;
                phase = Phase::IGNORE;
            }
            return 0xFF;
        case Phase::DATA: {
            const uint8_t received = image.empty() ? 0xFF : image[address];
            address = static_cast<uint16_t>((address + 1) & 0x03FF);
            ++reads;
            return received;
        }
        case Phase::WRITE_DATA:
            page[address & 0x1F] = transmitted;
            page_mask |= uint32_t{1} << (address & 0x1F);
            address = static_cast<uint16_t>(page_address | ((address + 1) & 0x1F));
            return 0xFF;
        case Phase::STATUS:
            return image.empty() ? 0xFF : static_cast<uint8_t>((busy_cycles != 0 ? 1 : 0) | (write_enable ? 2 : 0));
        case Phase::IGNORE:
            return 0xFF;
    }
    return 0xFF;
}

void SpiMemory::advance(uint64_t cycles) {
    if (busy_cycles == 0) {
        return;
    }
    if (cycles < busy_cycles) {
        busy_cycles -= cycles;
        return;
    }
    for (size_t index = 0; index < page.size(); ++index) {
        if ((page_mask & (uint32_t{1} << index)) != 0) {
            image[page_address + index] = page[index];
            ++writes;
        }
    }
    busy_cycles = 0;
    page_mask = 0;
    write_enable = false;
}

void SpiMemory::set_writable(bool enabled) {
    if (enabled && image.empty()) {
        image.assign(1024, 0xFF);
    }
    writable = enabled;
    if (!enabled) {
        write_enable = false;
    }
}

std::span<const uint8_t> SpiMemory::bytes() const {
    return image;
}

bool SpiMemory::loaded() const {
    return !image.empty();
}

} // namespace cluster
