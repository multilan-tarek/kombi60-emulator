#include "cpu.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Callback> void rejected(Callback callback, const char *message) {
    bool stopped = false;
    try {
        callback();
    } catch (const std::exception &) {
        stopped = true;
    }
    require(stopped, message);
}

void unlock(address_space &bus, uint32_t bank, uint8_t command) {
    // Command high bytes are ignored by the documented internal16-bit bus interface.
    bus.write_word(bank + 0xAAAA, 0xCEAA);
    bus.write_word(bank + 0x5554, 0xAA55);
    bus.write_word(bank + 0xAAAA, static_cast<uint16_t>(0xFE00 | command));
}

void erase(address_space &bus, uint32_t bank, uint32_t target) {
    unlock(bus, bank, 0x80);
    bus.write_word(bank + 0xAAAA, 0xAA);
    bus.write_word(bank + 0x5554, 0x55);
    bus.write_word(target, 0x30);
}

size_t offset(const cluster::HardwareProfile &profile, uint32_t address) {
    for (const auto &region: profile.flash_regions) {
        if (address >= region.address && address - region.address < region.size) {
            return region.file_offset + address - region.address;
        }
    }
    throw std::runtime_error("Invalid test flash address");
}

void check_geometry() {
    for (const auto chip: {"M90F394H", "M90F395H"}) {
        cluster::Memory memory(cluster::profile_for(chip));
        const auto sectors = memory.flash.sector_map();
        require(sectors.size() == (memory.profile.generation == 1 ? 9 : 14), "Exact asymmetric sector count");
        size_t total = 0;
        for (const auto &sector: sectors) {
            require(memory.flash.contains(sector.address) && memory.flash.contains(sector.address + sector.size - 1),
                    "Every documented sector must map to flash");
            total += sector.size;
        }
        require(total == memory.profile.flash_size, "Sector geometry must cover exactly the packed image");
    }
    cluster::Memory gen1(cluster::profile_for("M90F394H"));
    require(!gen1.flash.contains(0xF80000) && !gen1.flash.contains(0xFC0000), "394H flash holes are not sectors");
    const auto &ha = cluster::profile_for("M90F395HA");
    require(!ha.supported && ha.ram_size == 0x7800 && ha.ram_regions[1].address == 0x4100 &&
                ha.ram_regions[2].address == 0x800000,
            "HA datasheet30-KiB geometry is metadata, not original-HA execution support");
}

void check_program_and_status() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    const std::vector<uint8_t> original(memory.profile.flash_size, 0xFF);
    memory.load(original);
    address_space &bus = memory;
    unlock(bus, 0xF90000, 0xA0);
    bus.write_word(0xF90010, 0);
    require(!memory.flash.busy() && memory.peek(0xF90010) == 0xFF, "WE0 must ignore complete program commands");
    bus.write_byte(0xAE, 0xE0);
    require(memory.read_word(0xAE) == 0xB0 && memory.read_word_rmw(0xAE) == 0xF0,
            "FMCS RDYINT cannot be set by software and reads1 during RMW");
    const uint64_t idle_commands = memory.flash.command_writes;
    bus.write_byte(0xFF00A8, 0xFB);
    bus.write_byte(0xF9AAAA, 0x99);
    bus.write_byte(0xF90010, 0xAA);
    require(!memory.flash.busy() && memory.flash.command_writes == idle_commands &&
                std::equal(memory.firmware().begin(), memory.firmware().end(), original.begin()),
            "Unrecognized first-command byte strobes must leave read mode and the entire array unchanged");
    rejected([&] { bus.write_byte(0xF9AAAA, 0xAA); }, "A byte unlock must not become an accepted word command");
    rejected([&] { bus.write_byte(0xF90010, 0xF0); },
             "A byte reset must remain unsupported even at a non-unlock address");
    bus.write_word(0xF9AAAA, 0xAA);
    rejected([&] { bus.write_byte(0xFF00A8, 0xFB); },
             "Non-command byte strobes inside a partial unlock sequence must remain unsupported");
    bus.write_word(0xF95554, 0x42);
    bus.write_word(0xF9AAAA, 0xA0);
    bus.write_word(0xF90010, 0x1234);
    require(!memory.flash.busy(), "Invalid unlock sequence must not program");
    rejected([&] { unlock(bus, 0xF90000, 0x90); }, "Unestablished protection auto-select must stop");
    rejected([&] { bus.write_word(0xF9AAAA, 0x90); }, "Retry must not silently skip an unsupported command");
    bus.write_word(0xF9AAAA, 0xF0);
    unlock(bus, 0xF90000, 0xA0);
    rejected([&] { bus.write_byte(0xF90010, 0x34); },
             "Program data must remain an aligned word write before the automatic algorithm starts");
    bus.write_word(0xF90010, 0x1234);
    const uint64_t commands_before = memory.flash.command_writes;
    bus.write_byte(0xFF00A8, 0xFB);
    bus.write_byte(0xFF00A9, 0xF0);
    require(memory.flash.busy() && memory.flash.command_writes == commands_before && memory.firmware()[0x10] == 0xFF &&
                memory.firmware()[0x500A8] == 0xFF,
            "Byte strobes during automatic programming must be ignored without accepting a command, reset or new data");
    require(memory.flash.busy() && (memory.peek(0xAE) & 0x50) == 0,
            "Program must start a real busy interval without ready/interrupt flags");
    const uint16_t first = bus.read_word(0xF90010);
    const uint8_t inspected = memory.peek(0xF90010);
    require(memory.peek(0xF90010) == inspected && (first & 0x80) != 0,
            "DQ7 must be inverted while busy and inspection must not toggle status");
    const uint16_t second = bus.read_word(0xF90010);
    require(((first ^ second) & 0x40) != 0 && (second & 0x2C) == 4,
            "DQ6 toggles once per16-bit bus read, DQ2=1 and DQ5/DQ3=0 during program");
    require(memory.firmware()[0x10] == 0xFF, "Program must not commit before its duration");
    memory.advance(319);
    require(memory.flash.busy(), "Nominal16us program must not complete early at20MHz");
    memory.advance(1);
    require(!memory.flash.busy() && bus.read_word(0xF90010) == 0x1234 && memory.flash.programmed_words == 1,
            "Only the requested complete16-bit word must be programmed");
    require((memory.read_byte(0xAE) & 0x50) == 0x40 && memory.flash.interrupt_pending(),
            "RDYINT rises before RDY and asserts a genuine flash interrupt request");
    memory.advance(1);
    require((memory.read_byte(0xAE) & 0x50) == 0x50, "RDY follows RDYINT after one machine cycle");
    memory.write_byte(0xBF, 2);
    require(memory.next_interrupt().vector == 41, "Flash completion must use vector41/ICR15");
    memory.write_byte(0xAE, 0xA0);
    require(!memory.flash.interrupt_pending() && memory.next_interrupt().vector == 0,
            "RDYINT W0C clears the actual interrupt request");
    require(original[0x10] == 0xFF && memory.firmware()[0x11] == 0x12,
            "Guest programming changes the working image, never the caller's source vector");

    unlock(bus, 0xF90000, 0xA0);
    bus.write_word(0xF90010, 0xFFFF);
    memory.advance(320);
    require(memory.flash.busy() && (bus.read_word(0xF90010) & 0x20) != 0 && memory.flash.failed_programs == 1 &&
                memory.firmware()[0x10] == 0x34,
            "Impossible0-to1 programming must fail with DQ5 instead of faking a successful write");
    const uint16_t failure = bus.read_word(0xF90010);
    require(((failure ^ bus.read_word(0xF90010)) & 0x40) != 0, "Failure must retain DQ6 toggling");
    bus.write_word(0xF9AAAA, 0xF0);
    require(!memory.flash.busy() && bus.read_word(0xF90010) == 0x1234, "Read/Reset releases failure without repair");
}

void check_erase_and_reset() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    const std::vector<uint8_t> original(memory.profile.flash_size, 0);
    memory.load(original);
    memory.write_byte(0xAE, 0x20);
    erase(memory, 0xF80000, 0xFB8000);
    memory.advance(999);
    memory.write_word(0xFBA000, 0x30);
    require((memory.read_word(0xFB8000) & 8) == 0, "Each additional sector restarts the50us collection timer");
    memory.advance(999);
    require((memory.read_word(0xFBA000) & 8) == 0, "Erase wait must remain open until its deadline");
    memory.advance(1);
    require((memory.read_word(0xFB8000) & 8) != 0, "DQ3 indicates expiry of the documented erase-selection wait");
    require(memory.firmware()[0x38000] == 0, "Erase collection must not mutate bytes");
    rejected([&] { memory.reset(true); }, "Active hardware reset must not invent undefined target data");
    memory.reset(false);
    require(memory.flash.busy() && (memory.peek(0xAE) & 0xA0) == 0,
            "Software reset resets FMCS enables but must preserve an active flash algorithm");
    require(memory.read_word(0xFFFFDC) == 0xA000 && memory.read_byte(0xFFFFDE) == 0xFB &&
                memory.read_byte(0xFFFFDF) == 0,
            "Hard-wired reset/mode reads remain fixed even while flash polling is active");
    memory.advance(19'999'999);
    require(memory.flash.busy() && memory.firmware()[0x38000] == 0, "Erase must not commit before nominal duration");
    memory.advance(2);
    require(!memory.flash.busy() && memory.flash.erased_sectors == 2 && memory.peek(0xAE) == 0x50,
            "Two selected boot sectors must really erase and complete after warm reset");
    for (size_t index = 0; index < original.size(); ++index) {
        const bool erased = index >= 0x38000 && index < 0x3C000;
        require(memory.firmware()[index] == (erased ? 0xFF : 0), "Erase must respect exact8-KiB sector boundaries");
    }
    require(original[0x38000] == 0, "The original loaded source must remain unchanged after sector erase");
    memory.write_byte(0xAE, 0x20);
    unlock(memory, 0xF80000, 0x80);
    memory.write_word(0xF8AAAA, 0xAA);
    memory.write_word(0xF85554, 0x55);
    memory.write_word(0xF8AAAA, 0x10);
    memory.advance(280'000'001);
    require(std::all_of(memory.firmware().begin(), memory.firmware().end(), [](auto byte) { return byte == 0xFF; }),
            "Chip erase must mutate all mapped sectors rather than only report completion");
}

void check_guest_programming(const char *chip) {
    cluster::Memory memory(cluster::profile_for(chip));
    std::vector<uint8_t> image(memory.profile.flash_size, 0);
    const uint32_t boot = memory.profile.reset_address;
    // This is a wholly synthetic firmware fixture. The guest itself copies its RAM flash driver at boot.
    // It uses real MOVW commands, real FMCS polling, and ordinary data reads to verify the result.
    std::vector<uint8_t> ram_program = {0x42, 0xF9, 0x6F, 0x10, 0x54, 0xAE, 0x20};
    auto word = [&](uint16_t address, uint16_t value) {
        ram_program.insert(ram_program.end(),
                           {0x73, 0xDF, static_cast<uint8_t>(address), static_cast<uint8_t>(address >> 8),
                            static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)});
    };
    auto poll = [&] { ram_program.insert(ram_program.end(), {0x5A, 0xAE, 0x00, 0x34, 0x10, 0xF0, 0xF9}); };
    word(0xAAAA, 0xAA);
    word(0x5554, 0x55);
    word(0xAAAA, 0x80);
    word(0xAAAA, 0xAA);
    word(0x5554, 0x55);
    word(0x0010, 0x30);
    poll();
    word(0xAAAA, 0xAA);
    word(0x5554, 0x55);
    word(0xAAAA, 0xA0);
    word(0x0010, 0x1234);
    poll();
    ram_program.insert(ram_program.end(), {0x5A, 0x10, 0x00, 0x60, 0xFE});
    const std::vector<uint8_t> startup = {
        0xD0, 0x6F, 0x11, 0x4A, 0x00, 0x02, 0x4A, 0x00, 0xA1, 0xA8, static_cast<uint8_t>(ram_program.size()),
        0x00, 0x6E, 0x08, 0x63, 0x00, 0x02, 0x00};
    std::copy(startup.begin(), startup.end(), image.begin() + offset(memory.profile, boot));
    std::copy(ram_program.begin(), ram_program.end(), image.begin() + offset(memory.profile, boot + 0x100));
    memory.load(image);
    memory.flash.machine_hz = 2'000'000; // Explicit test calibration: documented main-clock example4MHz/2.
    cluster::Cpu cpu(memory);
    const uint32_t finished_pc = 0x200 + static_cast<uint32_t>(ram_program.size()) - 2;
    while (cpu.state().instructions < 2'000'000 && cpu.state().pc != finished_pc) {
        require(cpu.run(1), cpu.stop_reason.c_str());
    }
    require(cpu.state().pc == finished_pc && (cpu.state().accumulator & 0xFFFF) == 0x1234,
            "Guest must boot, copy RAM driver, erase, program and verify the actual word through its own CPU");
    require(memory.flash.programmed_words == 1 && memory.flash.erased_sectors == 1 &&
                memory.read_word(0xF90010) == 0x1234 && image[offset(memory.profile, 0xF90010)] == 0,
            "Actual guest erase/program must change only the working image, leaving its loaded source immutable");
}

} // namespace

int main() {
    try {
        check_geometry();
        check_program_and_status();
        check_erase_and_reset();
        check_guest_programming("M90F394H");
        check_guest_programming("M90F395H");
        std::cout
            << "Internal flash: geometry, control/polling, real erase/program, reset and two guest drivers passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
