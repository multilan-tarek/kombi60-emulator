#include "internal_flash.h"

#include <algorithm>
#include <stdexcept>

namespace cluster {

InternalFlash::InternalFlash(const HardwareProfile &profile) : profile(profile) {
    // MB90390 hardware manual CM44-10122-2E, figures28.2-2/3 (printed546/547).
    // 395HA's memory banks are documented, but its sector geometry has not been established here.
    if (profile.chip == "M90F394H") {
        sectors = {{0xF90000, 0x10000}, {0xFA0000, 0x10000}, {0xFB0000, 0x10000},
                   {0xFD0000, 0x10000}, {0xFE0000, 0x10000}, {0xFF0000, 0x8000},
                   {0xFF8000, 0x2000},  {0xFFA000, 0x2000},  {0xFFC000, 0x4000}};
    } else if (profile.chip == "M90F395H") {
        sectors = {{0xF80000, 0x10000}, {0xF90000, 0x10000}, {0xFA0000, 0x10000}, {0xFB0000, 0x8000},
                   {0xFB8000, 0x2000},  {0xFBA000, 0x2000},  {0xFBC000, 0x4000},  {0xFC0000, 0x10000},
                   {0xFD0000, 0x10000}, {0xFE0000, 0x10000}, {0xFF0000, 0x8000},  {0xFF8000, 0x2000},
                   {0xFFA000, 0x2000},  {0xFFC000, 0x4000}};
    }
}

void InternalFlash::bind(std::span<uint8_t> bytes) {
    if (bytes.size() != profile.flash_size) {
        throw std::invalid_argument("Internal flash image size does not match the MCU profile");
    }
    if (busy()) {
        throw std::runtime_error("Cannot replace an image during a flash operation");
    }
    image = bytes;
}

void InternalFlash::reset(bool power_on) {
    if (power_on && busy()) {
        // Manual28.8: active-target contents are undefined after hardware reset. Do not invent them.
        throw std::runtime_error("Hardware reset during flash programming/erase leaves unspecified target data");
    }
    control = 0;
    sequence = Sequence::IDLE;
    if (!power_on && busy()) {
        // Software/watchdog reset does not initialize the active flash algorithm (manual28.8).
        return;
    }
    operation = Operation::IDLE;
    selected_sectors.fill(false);
    remaining_cycles = 0;
    operation_hz = 0;
    toggle = false;
    ready = true;
    ready_pending = false;
    invalid_program = false;
    if (power_on) {
        command_writes = 0;
        programmed_words = 0;
        erased_sectors = 0;
        failed_programs = 0;
    }
}

uint8_t InternalFlash::read_control(bool rmw) const {
    // FMCS0000AE: INTE7, RDYINT6(W0C, reads1 during RMW), WE5, RDY4(read-only).
    return static_cast<uint8_t>((control & 0xE0) | (ready ? 0x10 : 0) | (rmw ? 0x40 : 0));
}

void InternalFlash::write_control(uint8_t value) {
    if ((value & 0x0F) != 0) {
        throw std::runtime_error("Reserved internal-flash FMCS bits must be zero");
    }
    control = static_cast<uint8_t>((value & 0xA0) | (control & value & 0x40));
}

bool InternalFlash::interrupt_pending() const {
    return (control & 0xC0) == 0xC0;
}

bool InternalFlash::contains(uint32_t address) const {
    return std::any_of(profile.flash_regions.begin(), profile.flash_regions.end(), [address](const auto &region) {
        return address >= region.address && address - region.address < region.size;
    });
}

size_t InternalFlash::file_offset(uint32_t address) const {
    for (const auto &region: profile.flash_regions) {
        if (address >= region.address && address - region.address < region.size) {
            const size_t offset = region.file_offset + address - region.address;
            if (offset >= image.size()) {
                throw std::runtime_error("Internal flash has no loaded image");
            }
            return offset;
        }
    }
    throw std::out_of_range("Address is outside the mapped internal flash");
}

size_t InternalFlash::sector_index(uint32_t address) const {
    for (size_t index = 0; index < sectors.size(); ++index) {
        if (address >= sectors[index].address && address - sectors[index].address < sectors[index].size) {
            return index;
        }
    }
    throw std::runtime_error("Internal-flash sector geometry is not established for this profile");
}

bool InternalFlash::busy() const {
    return operation != Operation::IDLE;
}

std::span<const FlashSector> InternalFlash::sector_map() const {
    return sectors;
}

uint8_t InternalFlash::status_byte(uint32_t address) const {
    const uint8_t toggled = toggle ? 0x40 : 0;
    if (operation == Operation::PROGRAM || operation == Operation::FAILED) {
        // Manual28.6: DQ7 is inverse last-programmed bit7; DQ6 toggles; DQ2=1; DQ3=0.
        return static_cast<uint8_t>((~program_value & 0x80) | toggled | 4 |
                                    (operation == Operation::FAILED ? 0x20 : 0));
    }
    const bool target = selected_sectors[sector_index(address)];
    return static_cast<uint8_t>(toggled | (target && toggle ? 4 : 0) | (operation == Operation::SECTOR_WAIT ? 0 : 8));
}

uint8_t InternalFlash::peek_byte(uint32_t address) const {
    const size_t offset = file_offset(address);
    if (busy()) {
        // DQ15..DQ8 and unspecified status bits have no established meaning; deterministic zero.
        return (address & 1) != 0 ? 0 : status_byte(address);
    }
    return image[offset];
}

uint8_t InternalFlash::read_byte(uint32_t address) {
    if (busy()) {
        toggle = !toggle;
    }
    return peek_byte(address);
}

uint16_t InternalFlash::read_word(uint32_t address) {
    if ((address & 1) != 0) {
        throw std::invalid_argument("Internal flash word accesses require an even address");
    }
    file_offset(address + 1);
    if (busy()) {
        toggle = !toggle;
        return status_byte(address);
    }
    const size_t offset = file_offset(address);
    return static_cast<uint16_t>(image[offset] | (static_cast<uint16_t>(image[offset + 1]) << 8));
}

void InternalFlash::write_byte(uint32_t address, uint8_t value) {
    file_offset(address);
    if ((control & 0x20) == 0) {
        return;
    }
    if (operation == Operation::PROGRAM) {
        // Manual28.7.2: automatic programming ignores further command writes.
        return;
    }
    if (operation == Operation::IDLE && sequence == Sequence::IDLE && value != 0xF0 &&
        !(static_cast<uint16_t>(address) == 0xAAAA && value == 0xAA)) {
        // Table28.5-1 inference, not measured byte-bus behavior: an unrecognized first
        // command has no transition from read mode. Keep all byte commands/data unsupported.
        return;
    }
    throw std::runtime_error("Internal-flash commands and program data require aligned word bus writes");
}

void InternalFlash::begin_program(uint32_t address, uint16_t value) {
    sector_index(address);
    const size_t offset = file_offset(address);
    const uint16_t previous = static_cast<uint16_t>(image[offset] | (static_cast<uint16_t>(image[offset + 1]) << 8));
    invalid_program = (value & static_cast<uint16_t>(~previous)) != 0;
    program_address = address;
    program_value = value;
    operation = Operation::PROGRAM;
    remaining_cycles = (uint64_t{machine_hz} * 16 + 999'999) / 1'000'000;
    operation_hz = machine_hz;
    ready = false;
    ready_pending = false;
    control &= ~0x40;
}

void InternalFlash::begin_erase(size_t sector, bool entire_chip) {
    selected_sectors.fill(entire_chip);
    if (!entire_chip) {
        selected_sectors[sector] = true;
    }
    operation = entire_chip ? Operation::CHIP_ERASE : Operation::SECTOR_WAIT;
    // Datasheet nominal timings; analog/wear/preprogram overhead is not modelled.
    remaining_cycles =
        entire_chip ? sectors.size() * uint64_t{machine_hz} : (uint64_t{machine_hz} * 50 + 999'999) / 1'000'000;
    operation_hz = machine_hz;
    ready = false;
    ready_pending = false;
    control &= ~0x40;
}

void InternalFlash::complete_operation() {
    if (operation == Operation::PROGRAM) {
        if (invalid_program) {
            operation = Operation::FAILED;
            ++failed_programs;
            return;
        }
        const size_t offset = file_offset(program_address);
        image[offset] &= static_cast<uint8_t>(program_value);
        image[offset + 1] &= static_cast<uint8_t>(program_value >> 8);
        ++programmed_words;
    } else {
        for (size_t index = 0; index < sectors.size(); ++index) {
            if (selected_sectors[index]) {
                const size_t offset = file_offset(sectors[index].address);
                std::fill(image.begin() + offset, image.begin() + offset + sectors[index].size, 0xFF);
                ++erased_sectors;
            }
        }
    }
    operation = Operation::IDLE;
    control |= 0x40;
    // Figure28.4-2 separates RDYINT and RDY by one machine cycle; expose RDY at the next advance.
    ready_pending = true;
    sequence = Sequence::IDLE;
}

void InternalFlash::advance(uint64_t cpu_cycles) {
    if (ready_pending && cpu_cycles != 0) {
        ready = true;
        ready_pending = false;
    }
    if (!busy() || operation == Operation::FAILED || cpu_cycles == 0) {
        return;
    }
    if (machine_hz == 0 || machine_hz != operation_hz) {
        throw std::runtime_error("Changing the calibrated machine clock during a flash operation is not modelled");
    }
    while (cpu_cycles >= remaining_cycles) {
        cpu_cycles -= remaining_cycles;
        if (operation == Operation::SECTOR_WAIT) {
            operation = Operation::SECTOR_ERASE;
            remaining_cycles = machine_hz;
        } else {
            complete_operation();
            if (ready_pending && cpu_cycles != 0) {
                ready = true;
                ready_pending = false;
            }
            return;
        }
    }
    remaining_cycles -= cpu_cycles;
}

void InternalFlash::write_word(uint32_t address, uint16_t value) {
    file_offset(address);
    file_offset(address + 1);
    if ((control & 0x20) == 0) {
        return;
    }
    if ((address & 1) != 0) {
        throw std::invalid_argument("Internal-flash commands and program data require an even address");
    }
    if (sectors.empty()) {
        throw std::runtime_error("Internal-flash programming is not established for this profile");
    }
    if (machine_hz == 0) {
        throw std::runtime_error("Internal flash requires an explicit machine-clock calibration");
    }
    const uint8_t command = static_cast<uint8_t>(value);
    const uint16_t offset = static_cast<uint16_t>(address);
    if (busy()) {
        if (operation == Operation::FAILED && command == 0xF0) {
            operation = Operation::IDLE;
            ready = true;
            sequence = Sequence::IDLE;
        } else if (operation == Operation::SECTOR_WAIT && command == 0x30) {
            selected_sectors[sector_index(address)] = true;
            remaining_cycles = (uint64_t{machine_hz} * 50 + 999'999) / 1'000'000;
        } else if ((operation == Operation::SECTOR_WAIT || operation == Operation::SECTOR_ERASE) &&
                   (command == 0xB0 || command == 0xF0)) {
            throw std::runtime_error("Flash erase suspend/reset during active erase is not modelled");
        }
        // Program/chip-erase algorithms ignore command writes while running (manual28.7).
        return;
    }
    if (!ready) {
        return;
    }
    if (sequence == Sequence::UNLOCK_2 && offset == 0xAAAA && command == 0x90) {
        // Reject before changing command state, so a stopped CPU cannot silently skip this on retry.
        throw std::runtime_error("Flash auto-select requires externally established sector-protection state");
    }
    ++command_writes;
    if (sequence == Sequence::PROGRAM) {
        sequence = Sequence::IDLE;
        begin_program(address, value);
        return;
    }
    if (command == 0xF0) {
        sequence = Sequence::IDLE;
        return;
    }
    const Sequence previous = sequence;
    sequence = Sequence::IDLE;
    switch (previous) {
        case Sequence::IDLE:
            if (offset == 0xAAAA && command == 0xAA) {
                sequence = Sequence::UNLOCK_1;
            }
            break;
        case Sequence::UNLOCK_1:
            if (offset == 0x5554 && command == 0x55) {
                sequence = Sequence::UNLOCK_2;
            }
            break;
        case Sequence::UNLOCK_2:
            if (offset == 0xAAAA && command == 0xA0) {
                sequence = Sequence::PROGRAM;
            } else if (offset == 0xAAAA && command == 0x80) {
                sequence = Sequence::ERASE_1;
            }
            break;
        case Sequence::ERASE_1:
            if (offset == 0xAAAA && command == 0xAA) {
                sequence = Sequence::ERASE_2;
            }
            break;
        case Sequence::ERASE_2:
            if (offset == 0x5554 && command == 0x55) {
                sequence = Sequence::ERASE_3;
            }
            break;
        case Sequence::ERASE_3:
            if (command == 0x30) {
                begin_erase(sector_index(address), false);
            } else if (offset == 0xAAAA && command == 0x10) {
                begin_erase(0, true);
            }
            break;
        case Sequence::PROGRAM:
            break;
    }
}

} // namespace cluster
