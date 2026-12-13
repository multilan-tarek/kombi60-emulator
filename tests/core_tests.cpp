#include "bitmap.h"
#include "assets.h"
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

void test_memory() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    image[0] = 0x12;
    image[0x5C000] = 0xA5;
    memory.load(std::span<const uint8_t>(image));
    require(memory.peek(0xF90000) == 0x12, "ROM base mapping");
    require(memory.peek(0xFC0000) == 0xFF && memory.peek(0xFCFFFF) == 0xFF, "FC bank must remain unmapped");
    image[0x10000] = 0x31;
    image[0x20000] = 0x42;
    image[0x30000] = 0x53;
    image[0x40000] = 0x64;
    image[0x50000] = 0x75;
    memory.load(std::span<const uint8_t>(image));
    require(memory.peek(0xFA0000) == 0x31 && memory.peek(0xFB0000) == 0x42, "Lower packed flash banks");
    require(memory.peek(0xFD0000) == 0x53 && memory.peek(0xFE0000) == 0x64 && memory.peek(0xFF0000) == 0x75,
            "Upper packed flash banks must skip the FC hole");
    require(memory.peek(0x00C000) == 0xA5, "ROM mirror");
    memory.write_byte(0xF90000, 0);
    memory.write_byte(0x00C000, 0);
    require(memory.peek(0xF90000) == 0x12 && memory.peek(0x00C000) == 0xA5, "ROM must be immutable");
    memory.write_byte(0x6F, 0);
    require(memory.peek(0x00C000) == 0xFF && memory.peek(0xFFC000) == 0xA5, "ROMM bit 0 disables the mirror only");
    memory.write_byte(0x6F, 3);
    require(memory.peek(0x00C000) == 0xA5 && memory.peek(0x004000) == 0xFF, "ROMM bit 1 selects the 32 KiB mirror");
    memory.reset();
    memory.write_byte(0x100, 0xAB);
    memory.write_byte(0x28FF, 0xCD);
    memory.write_byte(0x2900, 0xEF);
    require(memory.peek(0x100) == 0xAB && memory.peek(0x28FF) == 0xCD, "RAM boundaries");
    require(memory.peek(0x2900) == 0xFF, "Unmapped RAM must not alias storage");
    const uint64_t before = memory.io_reads;
    static_cast<void>(memory.peek(0xA8));
    require(memory.io_reads == before, "Debugger reads must have no I/O side effects");
    bool stopped = false;
    try {
        memory.read_byte(0xAC);
    } catch (const std::runtime_error &) {
        stopped = true;
    }
    require(stopped, "Strict mode must stop at unmodelled peripheral reads");
    require(memory.events.size() == 1, "Peripheral read must be recorded before stopping");
    memory.write_byte(0xA1, 0xB8);
    require((memory.peek(0xA1) & 0x40) != 0, "Clock status is read-only and stays main while PLL stabilizes");
    memory.advance(8191);
    require((memory.peek(0xA1) & 0x40) != 0, "PLL must not stabilize before the documented wait");
    memory.advance(1);
    require((memory.peek(0xA1) & 0x40) == 0, "PLL stabilization status must advance independently of reads");
    bool rejected = false;
    try {
        memory.load(std::span<const uint8_t>(image.data(), image.size() - 1));
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected && memory.peek(0xF90000) == 0x12, "Reject truncated dump without replacing valid ROM");
    for (size_t index = 2; index < cluster::HARDWARE_PROFILES.size(); ++index) {
        rejected = false;
        try {
            cluster::Memory unsupported(cluster::HARDWARE_PROFILES[index]);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        require(rejected, "Planned profiles must not masquerade as working targets");
    }
}

void test_cpu() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    // MOVW A,#0x1234; NOP; PCB prefix + MOVW A,0xC000 (ROM mirror bank explicit).
    const std::vector<uint8_t> program = {0x4A, 0x34, 0x12, 0x00, 0x04, 0x5A, 0x00, 0xC0, 0x00};
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    image[0x5C000] = 0x78;
    image[0x5C001] = 0x56;
    image[0x5FFDC] = 0x34;
    image[0x5FFDD] = 0x12;
    image[0x5FFDE] = 0xFF;
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    require(cpu.state().pc == 0xFFA000, "Chip hardware reset address");
    require(cpu.run(1), "Execute immediate word load");
    require(cpu.state().pc == 0xFFA003 && (cpu.state().accumulator & 0xFFFF) == 0x1234, "MOVW execution");
    require(cpu.run(1) && cpu.state().pc == 0xFFA004, "Single step must execute exactly one instruction");
    require(cpu.run(1) && cpu.state().pc == 0xFFA008, "Prefix must belong to one instruction");
    require((cpu.state().accumulator & 0xFFFF) == 0x5678, "Prefix bank data access");
    require(cpu.state().instructions == 3, "Instruction accounting");
    cpu.reset(false);
    require(cpu.state().pc == 0xFFA000, "Hard-wired internal vector reset is separate from flash hardware reset");
    cpu.reset();
    require(cpu.state().accumulator == 0 && cpu.state().instructions == 0, "Reset must clear all CPU state");
    const auto instruction = cpu.disassemble(0xFFA000);
    require(instruction.size == 3 && instruction.text.find("MOVW") != std::string::npos, "Real disassembly");
    image[0x5A000] = 0x10;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(!cpu.run(1) && !cpu.stop_reason.empty(), "Unimplemented instruction must stop, not hang");

    const std::vector<uint8_t> jump = {0x4B, 0x00, 0xA1, 0xFF, 0x00, 0x71, 0xA0, 0x71, 0x00};
    std::copy(jump.begin(), jump.end(), image.begin() + 0x5A000);
    const std::vector<uint8_t> logic = {0x42, 0x03, 0x75, 0xBF, 0x00, 0x01};
    std::copy(logic.begin(), logic.end(), image.begin() + 0x5A100);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x100, 0x80);
    require(cpu.run(3) && cpu.state().pc == 0xFFA100, "Indirect far jump must load bank and PC from RL0");
    require(cpu.run(2) && memory.peek(0x100) == 0x83, "Absolute byte OR must store its result");
    require((cpu.state().ps & 0x0C) == 0x08, "Byte OR must set N and clear Z from the stored result");

    image[0x5A000] = 0x50;
    image[0x5A001] = 0xAC;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0xAC, 0xA6);
    require(!cpu.run(1) && cpu.state().pc == 0xFFA000 && cpu.state().instructions == 0,
            "A peripheral stop must preserve the CPU state before the instruction");
    memory.strict_io = false;
    require(cpu.run(1) && cpu.state().pc == 0xFFA002 && cpu.state().accumulator == 0xA6,
            "Exploratory resume must execute the stopped instruction once");

    const std::vector<uint8_t> store = {0x4A, 0x96, 0xA5, 0x4A, 0xFF, 0x01, 0x6F, 0x1D};
    std::copy(store.begin(), store.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(2), "Prepare AH data and an unaligned AL destination");
    const auto before_store = cpu.state();
    require(cpu.run(1) && memory.peek(0x1FF) == 0x96 && memory.peek(0x200) == 0xA5,
            "MOVW @AL,AH must store the upper accumulator word in little-endian order");
    require(cpu.state().accumulator == before_store.accumulator &&
                (cpu.state().ps & ~0x0C) == (before_store.ps & ~0x0C) && (cpu.state().ps & 0x0C) == 0x08,
            "Indirect AH stores preserve the accumulator and update N/Z from transferred data");
    require(cpu.disassemble(0xFFA006).text.find("@AL, AH") != std::string::npos,
            "Disassembly must identify the actual destination and source of indirect AH stores");

    const std::vector<uint8_t> indirect_logic = {0xA8, 0x00, 0x01, 0x42, 0x03, 0x75, 0xA8, 0x75, 0x88, 0x75, 0xC8};
    std::copy(indirect_logic.begin(), indirect_logic.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x100, 0x80);
    require(cpu.run(3) && memory.peek(0x100) == 0x83 && (cpu.state().ps & 0x0C) == 8,
            "Indirect OR must use the destination byte for N/Z flags");
    require(cpu.run(1) && memory.peek(0x100) == 3 && (cpu.state().ps & 0x0C) == 0,
            "Indirect AND must store only the shared bits");
    require(cpu.run(1) && memory.peek(0x100) == 0 && (cpu.state().ps & 0x0C) == 4,
            "Indirect XOR must set Z after equal operands");

    const std::vector<uint8_t> long_store = {0xA8, 0xFF, 0x01, 0x4B, 0x78, 0x56, 0x34,
                                             0x92, 0x71, 0xA8, 0xD0, 0x71, 0x88};
    std::copy(long_store.begin(), long_store.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(3) && memory.peek(0x1FF) == 0x78 && memory.peek(0x202) == 0x92,
            "Indirect MOVL stores all four bytes across an unaligned boundary");
    require(cpu.run(2) && cpu.state().accumulator == 0x92345678 && (cpu.state().ps & 0x0C) == 8,
            "Indirect MOVL reloads the full long word and sets N/Z from bit 31");

    const std::vector<uint8_t> word_load = {0xAA, 0xFF, 0x01, 0x7B, 0x8A, 0x8C};
    std::copy(word_load.begin(), word_load.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x1FF, 0x76);
    memory.write_byte(0x200, 0x83);
    require(cpu.run(3) && (cpu.state().accumulator & 0xFFFF) == 0x8376,
            "Register-indirect MOVW into RW4 must use the source register's memory bank");

    const std::array<uint8_t, 8> displaced_word_load = {0xAB, 0x04, 0x02, 0x7B, 0x9B, 0xFB, 0xFF, 0x8C};
    std::copy(displaced_word_load.begin(), displaced_word_load.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x1FF, 0x8376);
    require(cpu.run(3) && (cpu.state().accumulator & 0xFFFF) == 0x8376 && cpu.state().pc == 0xFFA008,
            "Displaced register MOVW must sign-extend a full 16-bit offset and decode its destination independently");

    const std::vector<uint8_t> long_logic = {0x4B, 0x12, 0x34, 0x56, 0xF8, 0x70, 0x9F, 0x00, 0x01,
                                             0x70, 0xBF, 0x00, 0x01, 0x70, 0xDF, 0x00, 0x01};
    std::copy(long_logic.begin(), long_logic.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x100, 0xF00FAA55);
    require(cpu.run(2) && cpu.state().accumulator == 0xF0062010 && (cpu.state().ps & 0x0C) == 8,
            "Absolute ANDL must retain the full long-word mask");
    require(cpu.run(1) && cpu.state().accumulator == 0xF00FAA55, "Absolute ORL must combine all 32 bits");
    require(cpu.run(1) && cpu.state().accumulator == 0 && (cpu.state().ps & 0x0E) == 4,
            "Absolute XORL must set Z and clear N/V on a zero result");

    const std::vector<uint8_t> far_call = {0x4A, 0x00, 0x02, 0x47, 0x4B, 0x00, 0xA1,
                                           0xFE, 0x00, 0x71, 0xA4, 0x71, 0x24};
    std::copy(far_call.begin(), far_call.end(), image.begin() + 0x5A000);
    image[0x4A100] = 0x66;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(5) && cpu.state().pc == 0xFEA100 && cpu.state().ssp == 0x1FC,
            "Far register call must switch banks and push a four-byte return address");
    require(cpu.run(1) && cpu.state().pc == 0xFFA00D && cpu.state().ssp == 0x200,
            "RETP must restore the caller's PC, bank and stack after an indirect far call");

    const std::vector<uint8_t> near_call = {0x4A, 0x00, 0x02, 0x47, 0xAC, 0x00, 0xA1, 0x73, 0x24};
    std::copy(near_call.begin(), near_call.end(), image.begin() + 0x5A000);
    image[0x5A100] = 0x67;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(4) && cpu.state().pc == 0xFFA100 && cpu.state().ssp == 0x1FE,
            "Indirect near calls must retain the bank and push a two-byte return address");
    require(cpu.run(1) && cpu.state().pc == 0xFFA009 && cpu.state().ssp == 0x200,
            "RET must return from a register-indirect near call");
}

void test_byte_register_indirect_load() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    cluster::Cpu cpu(memory);
    for (uint8_t source = 0; source < 4; ++source) {
        for (uint8_t destination = 0; destination < 8; ++destination) {
            for (const uint8_t value: {0x00, 0x7F, 0x80, 0xFF}) {
                const std::array<uint8_t, 17> program = {0x42,
                                                         0xF9,
                                                         0x6F,
                                                         0x11, // ADB differs from DTB and the stack bank.
                                                         static_cast<uint8_t>(0xA8 + source),
                                                         0x00,
                                                         0x02,
                                                         0x4B,
                                                         0x78,
                                                         0x56,
                                                         0x34,
                                                         0x12,
                                                         0x25,
                                                         0x1F,
                                                         0x7A,
                                                         static_cast<uint8_t>((destination << 5) | 0x08 | source),
                                                         0xD7};
                std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
                image[0x200] = source == 2 ? value : static_cast<uint8_t>(value ^ 0xFF);
                memory.load(std::span<const uint8_t>(image));
                cpu.reset();
                memory.write_byte(0x200, source == 2 ? static_cast<uint8_t>(value ^ 0xFF) : value);
                for (uint8_t reg = 0; reg < 8; ++reg) {
                    memory.write_byte(0x188 + reg, 0x5A);
                }
                require(cpu.run(5), "Prepare distinct banks and condition codes for an indirect byte load");
                const auto before = cpu.state();
                require(cpu.run(1) && cpu.state().pc == 0xFFA010 && memory.peek(0x188 + destination) == value,
                        "Indirect MOV must decode its byte destination independently and use the source register bank");
                for (uint8_t reg = 0; reg < 8; ++reg) {
                    require(reg == destination || memory.peek(0x188 + reg) == 0x5A,
                            "Indirect byte loads must preserve adjacent registers");
                }
                const uint16_t flags = value == 0 ? 4 : (value & 0x80) != 0 ? 8 : 0;
                require(cpu.state().accumulator == before.accumulator &&
                            (cpu.state().ps & ~0x0C) == (before.ps & ~0x0C) && (cpu.state().ps & 0x0C) == flags &&
                            cpu.state().cycles - before.cycles == 6 && memory.peek(0x180 + 2 * source) == 0 &&
                            memory.peek(0x181 + 2 * source) == 2,
                        "Indirect MOV preserves the accumulator, pointer and other flags while updating byte N/Z in "
                        "six cycles");
                require(cpu.run(1) && cpu.state().pc == 0xFFA011 && (cpu.state().accumulator & 0xFFFF) == 7,
                        "Indirect byte loads must not skip the following instruction");
            }
        }
    }

    const std::array<uint8_t, 12> prefixed = {0x42, 0xF9, 0x6F, 0x11, 0xA9, 0x00, 0x02, 0x06, 0x7A, 0x89, 0x7A, 0xA9};
    std::copy(prefixed.begin(), prefixed.end(), image.begin() + 0x5A000);
    image[0x200] = 0;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x200, 0x81);
    require(cpu.run(4) && memory.peek(0x18C) == 0 && (cpu.state().ps & 0x0C) == 4,
            "An explicit ADB prefix must override the indirect source register's default DTB");
    require(cpu.run(1) && memory.peek(0x18D) == 0x81 && (cpu.state().ps & 0x0C) == 8,
            "An indirect byte load must consume its bank prefix exactly once");

    const std::array<uint8_t, 5> peripheral = {0xA9, 0x2D, 0x00, 0x7A, 0x89};
    std::copy(peripheral.begin(), peripheral.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(
        cpu.run(2) && memory.peek(0x18C) == 0x02 && memory.io_reads == 1 && memory.io_writes == 0 &&
            memory.read_counts[0x2D] == 1 && memory.read_counts[0x2E] == 0,
        "Indirect MOV must perform one ordinary MMIO byte read, without an RMW SIR mask or neighboring data access");
}

void test_register_indirect_stores() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    cluster::Cpu cpu(memory);
    for (const bool word: {false, true}) {
        for (uint8_t pointer = 0; pointer < 4; ++pointer) {
            for (uint8_t source = 0; source < 8; ++source) {
                for (const uint16_t pattern: {0x0000, 0x7FFF, 0x8000, 0xFFFF}) {
                    const uint16_t value = word ? pattern : pattern >> 8;
                    std::vector<uint8_t> program = {0x42,
                                                    0x80,
                                                    0x6F,
                                                    0x11,
                                                    static_cast<uint8_t>((word ? 0xA8 : 0xA0) + source),
                                                    static_cast<uint8_t>(value)};
                    if (word) {
                        program.push_back(static_cast<uint8_t>(value >> 8));
                    }
                    const std::array<uint8_t, 13> body = {static_cast<uint8_t>(0xA8 + pointer),
                                                          0x00,
                                                          0x02,
                                                          0x4B,
                                                          0x78,
                                                          0x56,
                                                          0x34,
                                                          0x12,
                                                          0x25,
                                                          0x1F,
                                                          static_cast<uint8_t>(word ? 0x7D : 0x7C),
                                                          static_cast<uint8_t>((source << 5) | 0x08 | pointer),
                                                          0xD7};
                    program.insert(program.end(), body.begin(), body.end());
                    std::copy(program.begin(), program.end(), image.begin() + 0x3A000);
                    memory.load(std::span<const uint8_t>(image));
                    cpu.reset();
                    for (const uint32_t bank: {0x000000, 0x800000}) {
                        for (uint32_t address = 0x1FF; address <= 0x202; ++address) {
                            memory.write_byte(bank + address, 0x5A);
                        }
                    }
                    require(cpu.run(6), "Prepare distinct DTB/ADB RAM banks and an indirect store source");
                    const auto before = cpu.state();
                    const uint32_t bank = pointer == 2 ? 0x800000 : 0;
                    const uint16_t expected = word && source == pointer ? 0x0200 : value;
                    const uint16_t flags = expected == 0 ? 4 : (expected & (word ? 0x8000 : 0x80)) != 0 ? 8 : 0;
                    require(
                        cpu.run(1) && cpu.state().pc == 0xFBA000 + program.size() - 1 &&
                            memory.peek(bank + 0x200) == static_cast<uint8_t>(expected) &&
                            memory.peek(bank + 0x201) == (word ? static_cast<uint8_t>(expected >> 8) : 0x5A),
                        "Indirect stores must select the pointer's bank, source register and actual byte/word width");
                    require(
                        memory.peek(bank + 0x1FF) == 0x5A && memory.peek(bank + 0x202) == 0x5A &&
                            memory.peek((bank ^ 0x800000) + 0x200) == 0x5A &&
                            cpu.state().accumulator == before.accumulator &&
                            (cpu.state().ps & ~0x0C) == (before.ps & ~0x0C) && (cpu.state().ps & 0x0C) == flags &&
                            cpu.state().cycles - before.cycles == 7 && memory.peek(0x180 + 2 * pointer) == 0 &&
                            memory.peek(0x181 + 2 * pointer) == 2,
                        "Indirect stores preserve other bytes, banks, pointers, accumulator and flags in seven cycles");
                    require(cpu.run(1) && cpu.state().pc == 0xFBA000 + program.size() &&
                                (cpu.state().accumulator & 0xFFFF) == 7,
                            "Indirect stores must consume two bytes without skipping the following instruction");
                }
            }
        }
    }

    const std::array<uint8_t, 14> prefixed = {0x42, 0x80, 0x6F, 0x11, 0xA9, 0x00, 0x02,
                                              0xA4, 0x81, 0x06, 0x7C, 0x89, 0x7C, 0x89};
    std::copy(prefixed.begin(), prefixed.end(), image.begin() + 0x3A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(5) && memory.peek(0x800200) == 0x81 && memory.peek(0x200) == 0,
            "An explicit ADB prefix must override the byte-store pointer's default DTB");
    require(cpu.run(1) && memory.peek(0x200) == 0x81,
            "The instruction after a prefixed byte store must return to the default bank");

    const std::array<uint8_t, 15> prefixed_word = {0x42, 0x80, 0x6F, 0x11, 0xA9, 0xFF, 0x01, 0xAC,
                                                   0xA5, 0x80, 0x06, 0x7D, 0x89, 0x7D, 0x89};
    std::copy(prefixed_word.begin(), prefixed_word.end(), image.begin() + 0x3A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(5) && memory.peek(0x8001FF) == 0xA5 && memory.peek(0x800200) == 0x80 && memory.peek(0x1FF) == 0,
            "A prefixed word store must preserve both bytes across an unaligned RAM boundary");
    require(cpu.run(1) && memory.peek(0x1FF) == 0xA5 && memory.peek(0x200) == 0x80,
            "A word store must consume the explicit bank prefix exactly once");

    const std::array<uint8_t, 7> peripheral = {0xA4, 0x12, 0xA9, 0x2D, 0x00, 0x7C, 0x89};
    std::copy(peripheral.begin(), peripheral.end(), image.begin() + 0x3A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(3) && memory.peek(0x2D) == 0x12 && memory.io_reads == 0 && memory.io_writes == 1 &&
                memory.write_counts[0x2D] == 1 && memory.write_counts[0x2E] == 0,
            "An indirect byte store must perform one MMIO write without reading or touching adjacent SIO4 data");

    const std::array<uint8_t, 8> peripheral_word = {0xAC, 0xCD, 0xAB, 0xA9, 0x40, 0x35, 0x7D, 0x89};
    std::copy(peripheral_word.begin(), peripheral_word.end(), image.begin() + 0x3A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(3) && memory.io_reads == 0 && memory.io_writes == 2 && memory.write_counts[0x3540] == 1 &&
                memory.write_counts[0x3541] == 1,
            "An indirect word store must use the word bus interface and write both timer reload bytes without RMW");
    memory.write_byte(0x50, 3);
    require(memory.peek(0x3540) == 0xCD && memory.peek(0x3541) == 0xAB,
            "Starting the timer must load the complete word written to its reload register");

    const std::array<uint8_t, 36> program_word = {
        0x42, 0xFF, 0x6F, 0x10, 0xA8, 0xAA, 0xAA, 0xAC, 0xAA, 0xAA, 0x7D, 0x88, 0xA8, 0x54, 0x55, 0xAC, 0x55, 0x55,
        0x7D, 0x88, 0xA8, 0xAA, 0xAA, 0xAC, 0xA0, 0xA0, 0x7D, 0x88, 0xA8, 0x10, 0x00, 0xAC, 0x34, 0x12, 0x7D, 0x88};
    std::copy(program_word.begin(), program_word.end(), image.begin() + 0x3A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0xAE, 0x20);
    require(cpu.run(14) && memory.flash.busy(),
            "Indirect word stores must issue atomic16-bit flash commands and start a real program operation");
    memory.advance(321);
    require(memory.peek(0xFF0010) == 0x34 && memory.peek(0xFF0011) == 0x12 && memory.flash.programmed_words == 1 &&
                memory.rom_writes == 8 && image[0x70010] == 0xFF,
            "Guest word programming must commit the selected word while preserving the original source vector");
}

void test_flag_prefix() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const std::vector<uint8_t> program = {0xD0, 0x11, 0xD1, 0xD2, 0xD0, 0x11, 0x1A, 0x00, 0xD1};
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    require(cpu.run(2) && cpu.state().pc == 0xFFA003 && cpu.state().instructions == 2 &&
                (cpu.state().accumulator & 0xFFFF) == 1 && (cpu.state().ps & 0x0C) == 4,
            "NCC and its following instruction form one step and retain the prior Z flag");
    require(cpu.run(1) && (cpu.state().ps & 0x0C) == 0, "NCC must not suppress flags on the next ordinary instruction");
    require(cpu.run(2) && cpu.state().pc == 0xFFA009 && (cpu.state().ps & 0x0C) == 4 && (cpu.state().ps & 0xE000) == 0,
            "NCC must survive MOV ILM while allowing the interrupt-level write");

    const std::array<uint8_t, 6> ccr_prefix = {0xD0, 0x11, 0x25, 0x40, 0xD1, 0xD2};
    std::copy(ccr_prefix.begin(), ccr_prefix.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    require(cpu.run(2) && cpu.state().pc == 0xFFA005 && (cpu.state().ps & 0x4C) == 0x44,
            "NCC permits an explicit CCR write and remains active for the following instruction");
    require(cpu.run(1) && (cpu.state().ps & 0x4C) == 0x40,
            "The instruction after an NCC sequence must resume normal flag updates");
}

void test_memory_arithmetic() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    cluster::Cpu cpu(memory);
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const std::vector<uint8_t> program = {0x42, 0x01, 0x75, 0x1F, 0x00, 0x01, 0x74, 0xFF, 0x01, 0x01, 0xFB};
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x100, 0xFF);
    memory.write_byte(0x101, 2);
    require(cpu.run(2) && memory.peek(0x100) == 0 && (cpu.state().ps & 0x0F) == 5,
            "Memory ADD must distinguish unsigned carry from signed overflow");
    require(cpu.run(1) && memory.peek(0x101) == 1 && cpu.state().pc == 0xFFA006 && (cpu.state().ps & 1) == 1,
            "DBNZ takes a signed backward branch for a nonzero result and preserves carry");
    require(cpu.run(1) && memory.peek(0x101) == 0 && cpu.state().pc == 0xFFA00B && (cpu.state().ps & 0x0F) == 5,
            "DBNZ falls through and sets Z when the counter reaches zero");
    cpu.reset();
    memory.write_byte(0x100, 0x7F);
    require(cpu.run(2) && memory.peek(0x100) == 0x80 && (cpu.state().ps & 0x0F) == 0x0A,
            "Memory ADD must set N/V on signed overflow without unsigned carry");

    const std::vector<uint8_t> bit_load = {0x4B, 0x78, 0x56, 0x34, 0x12, 0x6C, 0x18,
                                           0x00, 0x01, 0x6C, 0x19, 0x00, 0x01};
    std::copy(bit_load.begin(), bit_load.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x100, 1);
    require(cpu.run(2) && cpu.state().accumulator == 0x123400FF && (cpu.state().ps & 0x0C) == 8,
            "MOVB must turn a set memory bit into a true byte and retain AH");
    require(cpu.run(1) && cpu.state().accumulator == 0x12340000 && (cpu.state().ps & 0x0C) == 4,
            "MOVB must produce zero and set Z for a clear memory bit");

    const std::vector<uint8_t> long_add = {0xA9, 0xFF, 0x01, 0x4B, 0x01, 0x00, 0x00, 0x00, 0x70, 0x09};
    std::copy(long_add.begin(), long_add.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x1FF, 0xFFFFFFFF);
    require(cpu.run(3) && cpu.state().accumulator == 0 && (cpu.state().ps & 0x0F) == 5,
            "Indirect ADDL must propagate carry across all four source bytes");
    cpu.reset();
    memory.write_dword(0x1FF, 0x7FFFFFFF);
    require(cpu.run(3) && cpu.state().accumulator == 0x80000000 && (cpu.state().ps & 0x0F) == 0x0A,
            "Indirect ADDL must distinguish signed overflow from unsigned carry");

    const std::array<uint8_t, 15> prefixed_subtract = {0x42, 0xF9, 0x6F, 0x11, 0xAA, 0x01, 0x02, 0x4B,
                                                       0x00, 0x00, 0x00, 0x00, 0x05, 0x70, 0x2A};
    std::copy(prefixed_subtract.begin(), prefixed_subtract.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x201, 1);
    require(cpu.run(5) && cpu.state().accumulator == 0xFFFFFFFF && cpu.state().adb == 0xF9 &&
                (cpu.state().ps & 0x0F) == 9,
            "Indirect SUBL must apply the DTB prefix ahead of RW2's default ADB and propagate a 32-bit borrow");
    image[0x5A00B] = 0x80;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x201, 1);
    require(cpu.run(5) && cpu.state().accumulator == 0x7FFFFFFF && (cpu.state().ps & 0x0F) == 2,
            "Indirect SUBL must set signed overflow at the negative long-word boundary without unsigned borrow");

    const std::array<uint8_t, 10> compare_long = {0xA8, 0x01, 0x02, 0x4B, 0x20, 0x00, 0x00, 0x00, 0x70, 0x68};
    std::copy(compare_long.begin(), compare_long.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x201, 0x10000);
    require(cpu.run(3) && cpu.state().accumulator == 0x20 && memory.peek(0x203) == 1 && (cpu.state().ps & 0x0F) == 9,
            "Indirect CMPL must compare all 32 source bits without changing either operand");
    cpu.reset();
    memory.write_dword(0x201, 0x20);
    require(cpu.run(3) && (cpu.state().ps & 0x0F) == 4,
            "Indirect CMPL must clear N/V/C and set Z when full long words match");

    const std::array<uint8_t, 7> increment = {0xA9, 0x01, 0x02, 0x25, 0x01, 0x71, 0x49};
    std::copy(increment.begin(), increment.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x201, 0xFFFFFFFF);
    require(cpu.run(3) && memory.peek(0x201) == 0 && memory.peek(0x204) == 0 && (cpu.state().ps & 0x0F) == 5,
            "Indirect INCL must wrap a full long word and preserve carry");
    cpu.reset();
    memory.write_dword(0x201, 0x7FFFFFFF);
    require(cpu.run(3) && memory.peek(0x204) == 0x80 && (cpu.state().ps & 0x0F) == 0x0B,
            "Indirect INCL must set signed overflow at the positive long-word boundary");

    const std::array<uint8_t, 7> word_add = {0x4A, 0x01, 0x00, 0x77, 0x1F, 0x01, 0x02};
    std::copy(word_add.begin(), word_add.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0xFFFF);
    require(cpu.run(2) && memory.peek(0x201) == 0 && memory.peek(0x202) == 0 && (cpu.state().ps & 0x0F) == 5,
            "Memory ADDW must propagate carry over the word boundary");

    const std::array<uint8_t, 9> word_subtract = {0x4B, 0x01, 0x00, 0x34, 0x12, 0x77, 0x3F, 0x01, 0x02};
    std::copy(word_subtract.begin(), word_subtract.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0);
    require(cpu.run(2) && memory.peek(0x201) == 0xFF && memory.peek(0x202) == 0xFF &&
                cpu.state().accumulator == 0x12340001 && (cpu.state().ps & 0x0F) == 9,
            "Memory SUBW must wrap a word on borrow and leave the accumulator unchanged");
    cpu.reset();
    memory.write_word(0x201, 0x8000);
    require(cpu.run(2) && memory.peek(0x201) == 0xFF && memory.peek(0x202) == 0x7F && (cpu.state().ps & 0x0F) == 2,
            "Memory SUBW must distinguish signed overflow from unsigned borrow");
    image[0x5A005] = 0x75;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0xA500);
    require(cpu.run(2) && memory.peek(0x201) == 0xFF && memory.peek(0x202) == 0xA5 &&
                cpu.state().accumulator == 0x12340001 && (cpu.state().ps & 0x0F) == 9,
            "Memory SUB must affect only its byte destination and preserve the accumulator");
    cpu.reset();
    memory.write_word(0x201, 0xA580);
    require(cpu.run(2) && memory.peek(0x201) == 0x7F && memory.peek(0x202) == 0xA5 && (cpu.state().ps & 0x0F) == 2,
            "Memory SUB must derive overflow from bit 7 rather than the neighboring byte");

    const std::array<uint8_t, 10> bit_store = {0xD1, 0x6C, 0x38, 0x00, 0x01, 0xD0, 0x6C, 0x3F, 0x00, 0x01};
    std::copy(bit_store.begin(), bit_store.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x100, 0xAA);
    require(cpu.run(2) && memory.peek(0x100) == 0xAB, "MOVB must set only the selected destination bit");
    require(cpu.run(2) && memory.peek(0x100) == 0x2B && (cpu.state().ps & 0x0C) == 4,
            "MOVB with a false accumulator clears the selected bit and sets Z");

    const std::array<uint8_t, 9> displaced_add = {0xAB, 0x04, 0x02, 0x4A, 0x01, 0x00, 0x77, 0x13, 0xFC};
    std::copy(displaced_add.begin(), displaced_add.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x200, 0xFFFF);
    require(cpu.run(3) && memory.peek(0x200) == 0 && memory.peek(0x201) == 0 && (cpu.state().ps & 0x0F) == 5,
            "Displaced ADDW must sign-extend its offset and store a word-sized result");
    image[0x5A007] = 0x33;
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x200, 0);
    require(cpu.run(3) && memory.peek(0x200) == 0xFF && memory.peek(0x201) == 0xFF && (cpu.state().ps & 0x0F) == 9,
            "Displaced SUBW must sign-extend its offset and subtract AL from the destination word");

    const std::array<uint8_t, 17> word_logic = {0x4B, 0xFF, 0x00, 0x34, 0x12, 0x76, 0x9F, 0x01, 0x02,
                                                0x76, 0xBF, 0x01, 0x02, 0x76, 0xDF, 0x01, 0x02};
    std::copy(word_logic.begin(), word_logic.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0x800F);
    require(cpu.run(2) && cpu.state().accumulator == 0x1234000F, "Absolute ANDW must operate on AL and retain AH");
    require(cpu.run(1) && cpu.state().accumulator == 0x1234800F && (cpu.state().ps & 0x0E) == 8,
            "Absolute ORW must set N from bit 15 and clear V");
    require(cpu.run(1) && cpu.state().accumulator == 0x12340000 && (cpu.state().ps & 0x0E) == 4,
            "Absolute XORW must set Z from AL even when AH is nonzero");

    const std::array<uint8_t, 19> store_word_logic = {0x4B, 0x01, 0x80, 0x34, 0x12, 0x25, 0x01, 0x77, 0x9F, 0x01,
                                                      0x02, 0x77, 0xBF, 0x01, 0x02, 0x77, 0xDF, 0x01, 0x02};
    std::copy(store_word_logic.begin(), store_word_logic.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0xFFFF);
    require(cpu.run(3) && memory.peek(0x201) == 1 && memory.peek(0x202) == 0x80 &&
                cpu.state().accumulator == 0x12348001 && (cpu.state().ps & 0x0F) == 9,
            "Memory ANDW must store the result, preserve the accumulator/carry and derive N from the word");
    require(cpu.run(1) && memory.peek(0x201) == 1 && memory.peek(0x202) == 0x80,
            "Memory ORW must preserve bits already shared with AL");
    require(cpu.run(1) && memory.peek(0x201) == 0 && memory.peek(0x202) == 0 && (cpu.state().ps & 0x0F) == 5,
            "Memory XORW must set Z and preserve carry when both source words match");

    const std::array<uint8_t, 7> decrement_word = {0x25, 0x01, 0x77, 0x7F, 0x01, 0x02, 0xFB};
    std::copy(decrement_word.begin(), decrement_word.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 2);
    require(cpu.run(2) && cpu.state().pc == 0xFFA002 && memory.peek(0x201) == 1,
            "Absolute DWBNZ must branch backward using the end of its five-byte instruction");
    require(cpu.run(1) && cpu.state().pc == 0xFFA007 && memory.peek(0x201) == 0 && (cpu.state().ps & 0x0F) == 5,
            "Absolute DWBNZ must fall through at zero and retain carry");

    for (uint8_t index = 0; index < 4; ++index) {
        const std::array<uint8_t, 8> indirect_decrement = {
            static_cast<uint8_t>(0xA8 + index), 0x01, 0x02, 0x25, 0x01, 0x76, static_cast<uint8_t>(0xE8 + index), 0xFD};
        std::copy(indirect_decrement.begin(), indirect_decrement.end(), image.begin() + 0x5A000);
        memory.load(std::span<const uint8_t>(image));
        cpu.reset();
        memory.write_word(0x201, 2);
        require(cpu.run(2), "Prepare indirect DWBNZ pointer and carry");
        const uint64_t before_branch = cpu.state().cycles;
        require(cpu.run(1) && cpu.state().pc == 0xFFA005 && memory.peek(0x201) == 1 &&
                    cpu.state().cycles - before_branch == 10,
                "Indirect DWBNZ must decrement the addressed word and branch from its three-byte end");
        const uint64_t before_fallthrough = cpu.state().cycles;
        require(cpu.run(1) && cpu.state().pc == 0xFFA008 && memory.peek(0x201) == 0 && (cpu.state().ps & 0x0F) == 5 &&
                    cpu.state().cycles - before_fallthrough == 9,
                "Indirect DWBNZ must retain its pointer and carry, set Z and fall through at zero");
        cpu.reset();
        memory.write_word(0x201, 0);
        require(cpu.run(3) && cpu.state().pc == 0xFFA005 && memory.peek(0x201) == 0xFF && memory.peek(0x202) == 0xFF &&
                    (cpu.state().ps & 0x0F) == 9,
                "Indirect DWBNZ must wrap zero to FFFF and derive N from the word result");
        cpu.reset();
        memory.write_word(0x201, 0x8000);
        require(cpu.run(3) && memory.peek(0x201) == 0xFF && memory.peek(0x202) == 0x7F && (cpu.state().ps & 0x0F) == 3,
                "Indirect DWBNZ must set signed overflow at 8000 without changing carry");
    }

    const std::array<uint8_t, 10> compare_word = {0xAB, 0x01, 0x02, 0x4B, 0x00, 0x80, 0x34, 0x12, 0x76, 0x6B};
    std::copy(compare_word.begin(), compare_word.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0x8000);
    require(cpu.run(3) && cpu.state().accumulator == 0x12348000 && (cpu.state().ps & 0x0F) == 4 &&
                memory.peek(0x202) == 0x80,
            "Indirect CMPW must compare a full word without changing either operand");
    cpu.reset();
    memory.write_word(0x201, 1);
    require(cpu.run(3) && (cpu.state().ps & 0x0F) == 2,
            "Indirect CMPW must distinguish signed overflow from unsigned borrow");

    const std::array<uint8_t, 6> absolute_complement = {0x25, 0x0F, 0x75, 0xFF, 0x01, 0x02};
    std::copy(absolute_complement.begin(), absolute_complement.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0xA5FF);
    require(cpu.run(1), "Prepare absolute NOT flags");
    const auto before_not = cpu.state();
    require(cpu.run(1) && memory.peek(0x201) == 0 && memory.peek(0x202) == 0xA5 && (cpu.state().ps & 0x0F) == 5 &&
                cpu.state().cycles - before_not.cycles == 7 && cpu.state().accumulator == before_not.accumulator,
            "Absolute NOT must complement only its byte, set Z, clear V and preserve carry/accumulator");
    cpu.reset();
    memory.write_word(0x201, 0xA500);
    require(cpu.run(2) && memory.peek(0x201) == 0xFF && memory.peek(0x202) == 0xA5 && (cpu.state().ps & 0x0F) == 9,
            "Absolute NOT must derive N from the complemented byte and retain the neighboring byte");

    const std::array<uint8_t, 9> complement = {0xA9, 0x01, 0x02, 0x25, 0x03, 0x75, 0xE9, 0x75, 0xE9};
    std::copy(complement.begin(), complement.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_byte(0x201, 0xFF);
    memory.write_byte(0x202, 0x12);
    require(cpu.run(3) && memory.peek(0x201) == 0 && memory.peek(0x202) == 0x12 && (cpu.state().ps & 0x0F) == 5,
            "Indirect NOT must complement only one byte, retain carry and clear overflow");
    require(cpu.run(1) && memory.peek(0x201) == 0xFF && (cpu.state().ps & 0x0F) == 9,
            "Indirect NOT must set N from the complemented byte");

    const std::array<uint8_t, 18> displaced_logic = {0xAC, 0x04, 0x02, 0x4A, 0x0F, 0x00, 0x77, 0x94, 0xFC,
                                                     0x4A, 0x0F, 0x80, 0x77, 0xB4, 0xFC, 0x77, 0xD4, 0xFC};
    std::copy(displaced_logic.begin(), displaced_logic.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x200, 0xFFFF);
    require(cpu.run(3) && memory.peek(0x200) == 0x0F && memory.peek(0x201) == 0,
            "Displaced ANDW must use a signed byte offset and store a word-sized mask result");
    require(cpu.run(2) && memory.peek(0x201) == 0x80 && (cpu.state().ps & 0x0E) == 8,
            "Displaced ORW must derive N/V from the destination word");
    require(cpu.run(1) && memory.peek(0x200) == 0 && memory.peek(0x201) == 0 && (cpu.state().ps & 0x0E) == 4,
            "Displaced XORW must set Z from the resulting destination word");
}

void test_memory_unsigned_multiply() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const std::array<uint8_t, 11> program = {0x4B, 0xFF, 0xFF, 0x34, 0x12, 0x25, 0x03, 0x78, 0x3F, 0x01, 0x02};
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    memory.write_dword(0x201, 0x5AA5FFFF);
    require(cpu.run(2), "Initialize unsigned multiply operands and flags");
    const auto flags = cpu.state().ps;
    require(cpu.run(1) && cpu.state().pc == 0xFFA00B && cpu.state().accumulator == 0xFFFE0001 &&
                cpu.state().ps == flags && memory.peek(0x203) == 0xA5,
            "Memory MULUW must produce the full unsigned 32-bit result without changing flags or source memory");
    cpu.reset();
    memory.write_word(0x201, 0);
    require(cpu.run(3) && cpu.state().accumulator == 0 && (cpu.state().ps & 0x0F) == (flags & 0x0F),
            "Memory MULUW by zero must clear both accumulator words while retaining CCR");

    const std::array<uint8_t, 13> prefixed = {0x42, 0xF9, 0x6F, 0x10, 0x4A, 0x10, 0x00,
                                              0x07, 0x78, 0x3F, 0x01, 0x02, 0xD7};
    std::copy(prefixed.begin(), prefixed.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_word(0x201, 0x8001);
    require(cpu.run(4) && cpu.state().accumulator == 0x80010 && cpu.state().pc == 0xFFA00C,
            "Memory MULUW must honor a bank prefix ahead of DTB and multiply an unaligned word");
    require(cpu.run(1) && (cpu.state().accumulator & 0xFFFF) == 7,
            "A prefixed absolute MULUW must leave the following instruction executable");
}

void test_memory_far_calls() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const std::array<uint8_t, 9> absolute = {0x4A, 0x80, 0x02, 0x47, 0x71, 0x3F, 0x01, 0x02, 0xD7};
    std::copy(absolute.begin(), absolute.end(), image.begin() + 0x5A000);
    image[0x4A100] = 0x66;
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    memory.write_dword(0x201, 0xA5FEA100);
    require(cpu.run(2), "Initialize the far-call stack");
    const auto flags = cpu.state().ps;
    require(cpu.run(1) && cpu.state().pc == 0xFEA100 && cpu.state().ssp == 0x27C && cpu.state().ps == flags &&
                memory.peek(0x27C) == 8 && memory.peek(0x27D) == 0xA0 && memory.peek(0x27E) == 0xFF,
            "Memory-indirect CALLP must load its 24-bit target and push the complete return address without flags");
    require(cpu.run(2) && cpu.state().pc == 0xFFA009 && cpu.state().ssp == 0x280 &&
                (cpu.state().accumulator & 0xFFFF) == 7,
            "Memory-indirect RETP must return to the instruction immediately after the four-byte call");

    const std::array<uint8_t, 11> displaced = {0x4A, 0x80, 0x02, 0x47, 0xAC, 0x05, 0x02, 0x71, 0x34, 0xFC, 0xD7};
    std::copy(displaced.begin(), displaced.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x201, 0xFEA100);
    require(cpu.run(4) && cpu.state().pc == 0xFEA100 && memory.peek(0x27C) == 0x0A,
            "Displaced CALLP must sign-extend its offset and push a three-byte instruction return address");
    require(cpu.run(2) && cpu.state().pc == 0xFFA00B && cpu.state().ssp == 0x280 &&
                (cpu.state().accumulator & 0xFFFF) == 7,
            "Displaced CALLP must not skip the following instruction after returning");

    const std::array<uint8_t, 14> prefixed = {0x4A, 0x80, 0x02, 0x47, 0x42, 0xF9, 0x6F,
                                              0x10, 0x07, 0x71, 0x3F, 0x01, 0x02, 0xD7};
    std::copy(prefixed.begin(), prefixed.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cpu.reset();
    memory.write_dword(0x201, 0xFEA100);
    require(cpu.run(5) && cpu.state().pc == 0xFEA100 && cpu.state().dtb == 0xF9,
            "The stack-bank prefix must select the indirect call pointer ahead of DTB");
    require(cpu.run(1) && cpu.state().pc == 0xFFA00D && cpu.state().ssp == 0x280,
            "A prefixed far call must consume the prefix and restore the caller's bank");
}

void test_byte_xor_displacement() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    // The input scanner reloads its loop counter immediately after XOR @RW4+4,A.
    const std::array<uint8_t, 18> scanner_loop = {0xA8, 0x00, 0x00, 0xAC, 0x00, 0x02, 0xD0, 0x75, 0xD4,
                                                  0x04, 0x88, 0x30, 0x01, 0x98, 0xD4, 0x2B, 0xFA, 0xF4};
    std::copy(scanner_loop.begin(), scanner_loop.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    require(cpu.run(34) && cpu.state().pc == 0xFFA012 && memory.peek(0x180) == 4,
            "Byte XOR with disp8 must not skip the following counter reload and trap the input scanner");

    for (uint8_t reg = 0; reg < 8; ++reg) {
        const std::array<uint8_t, 12> program = {
            static_cast<uint8_t>(0xA8 + reg), 0x08, 0x02, 0x4B, 0x81, 0x00, 0x34, 0x12, 0x25, 0x03, 0x75,
            static_cast<uint8_t>(0xD0 + reg)};
        std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
        image[0x5A00C] = 0xFC;
        image[0x5A00D] = 0xD7;
        memory.load(std::span<const uint8_t>(image));
        cpu.reset();
        memory.write_byte(0x204, 0x81);
        memory.write_byte(0x205, 0x5A);
        require(cpu.run(4) && cpu.state().pc == 0xFFA00D && cpu.state().accumulator == 0x12340081 &&
                    memory.peek(0x204) == 0 && memory.peek(0x205) == 0x5A && (cpu.state().ps & 0x0F) == 5,
                "Displaced byte XOR must retain the accumulator/carry, set Z and consume three bytes");
        require(cpu.run(1) && cpu.state().pc == 0xFFA00E && (cpu.state().accumulator & 0xFFFF) == 7,
                "The instruction immediately following a displaced byte XOR must execute");
    }
}

void test_software_reset() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.strict_io = false;
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const std::vector<uint8_t> program = {0x4A, 0xAA, 0x55, 0x5B, 0x74, 0x01, 0x42, 0x08, 0x51, 0xA0};
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    require(memory.peek(0xA8) == 0x87 && memory.peek(0xA8) == 0x87,
            "Power-on cause must be visible without debugger reads acknowledging it");
    require(memory.read_byte(0xA8) == 0x87 && memory.read_byte(0xA8) == 7,
            "CPU reads acknowledge reset causes exactly once");
    memory.write_byte(0xA8, 0xFF);
    require(memory.peek(0xA8) == 7, "Writes cannot manufacture reset causes");
    memory.write_byte(0x28FF, 0x96);
    memory.write_byte(0x3500, 0xAB);
    memory.write_byte(0xA1, 0xB8);
    memory.advance(8192);
    require(cpu.run(4) && cpu.state().pc == 0xFFA000 && cpu.state().instructions == 4,
            "LPMCR RST=0 restarts at the chip reset entry after completing the instruction");
    require(memory.peek(0x174) == 0xAA && memory.peek(0x175) == 0x55 && memory.peek(0x28FF) == 0x96,
            "Software reset retains RAM, including the firmware's startup handshake");
    require(memory.peek(0x3500) == 0xAB && memory.peek(0xA0) == 0x18 && memory.peek(0xA8) == 0x0F &&
                memory.peek(0xA1) == 0xFC && memory.software_resets == 1,
            "Software reset retains undefined PPG reloads while resetting controls and recording the reset cause");
    cpu.reset();
    require(memory.peek(0x174) == 0 && memory.peek(0x28FF) == 0 && memory.software_resets == 0,
            "A new power-on session clears RAM and diagnostics");
}

void test_signed_division() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    cluster::Cpu cpu(memory);

    struct DivisionCase {
        int32_t dividend;
        int16_t divisor;
        int16_t quotient;
        int16_t remainder;
        uint16_t flags;
    };

    const std::array cases = {DivisionCase{1200, 4, 300, 0, 0},
                              DivisionCase{-7, 3, -2, -1, 0},
                              DivisionCase{7, -3, -2, 1, 0},
                              DivisionCase{-7, -3, 2, -1, 0},
                              DivisionCase{0, -1, 0, 0, 0},
                              DivisionCase{32768, 1, 0, 0, 2},
                              DivisionCase{-2147483647 - 1, -1, 0, 0, 2},
                              DivisionCase{123, 0, 0, 0, 3}};
    for (const auto &entry: cases) {
        const uint32_t dividend = static_cast<uint32_t>(entry.dividend);
        const uint16_t divisor = static_cast<uint16_t>(entry.divisor);
        std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
        const std::vector<uint8_t> program = {0xAD,
                                              static_cast<uint8_t>(divisor),
                                              static_cast<uint8_t>(divisor >> 8),
                                              0x4B,
                                              static_cast<uint8_t>(dividend),
                                              static_cast<uint8_t>(dividend >> 8),
                                              static_cast<uint8_t>(dividend >> 16),
                                              static_cast<uint8_t>(dividend >> 24),
                                              0x78,
                                              0xE5,
                                              0x8D};
        std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
        memory.load(std::span<const uint8_t>(image));
        cpu.reset();
        require(cpu.run(2), "Prepare signed division operands");
        const auto before = cpu.state();
        require(cpu.run(1) && (cpu.state().ps & 3) == entry.flags && (cpu.state().ps & ~3) == (before.ps & ~3),
                "Signed division must set V/C correctly and preserve other flags");
        if (entry.flags == 0) {
            require((cpu.state().accumulator & 0xFFFF) == static_cast<uint16_t>(entry.quotient) &&
                        (cpu.state().accumulator & 0xFFFF0000) == (dividend & 0xFFFF0000),
                    "Signed division must put the truncated quotient in AL and retain AH");
            require(cpu.run(1) && (cpu.state().accumulator & 0xFFFF) == static_cast<uint16_t>(entry.remainder),
                    "Signed remainder must retain the dividend's sign");
        } else {
            require(cpu.state().accumulator == dividend, "Exceptional division must not invoke host integer overflow");
        }
    }
}

void test_spi_memory() {
    cluster::SpiMemory device;
    std::array<uint8_t, 1024> image{};
    image[0x3DE] = 0xA6;
    image[0x3FF] = 0x57;
    image[0] = 0x91;
    device.load(image);
    require(device.loaded() && device.transfer(0x03) == 0xFF && device.reads == 0,
            "An EEPROM image must not answer until chip select is active");
    const auto select_address = [&device](uint16_t address) {
        device.select(false);
        device.select(true);
        device.transfer(0x03);
        device.transfer(static_cast<uint8_t>(address >> 8));
        device.transfer(static_cast<uint8_t>(address));
    };
    select_address(0x3DE);
    require(device.transfer(0) == 0xA6 && device.reads == 1, "Read command must use both address bytes");
    select_address(0x3FF);
    require(device.transfer(0) == 0x57 && device.transfer(0) == 0x91, "Sequential reads wrap at the 1 KiB boundary");
    device.select(false);
    device.select(true);
    device.transfer(0x02);
    device.transfer(0);
    device.transfer(0);
    device.transfer(0x12);
    require(device.blocked_writes == 1, "Unsupported writes must be counted once per transaction");
    select_address(0);
    require(device.transfer(0) == 0x91, "EEPROM writes must never change loaded bytes");
    device.select(false);
    device.select(true);
    device.transfer(0x9F);
    device.transfer(0x9F);
    require(device.unsupported_commands == 1, "Unknown commands must not accidentally become reads");
    bool rejected = false;
    try {
        device.load(std::span<const uint8_t>(image.data(), image.size() - 1));
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    select_address(0x3DE);
    require(rejected && device.transfer(0) == 0xA6, "A malformed image must preserve the attached EEPROM");
    device.reset_bus();
    require(device.loaded() && device.reads == 0 && device.blocked_writes == 0,
            "Bus reset retains the image and clears transaction counters");
    device.clear();
    select_address(0x3DE);
    require(!device.loaded() && device.transfer(0) == 0xFF, "An absent device must leave input high");
}

void test_serial_io() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.strict_io = false;
    std::array<uint8_t, 1024> image{};
    image[0] = 0x96;
    memory.eeprom.load(image);
    require(memory.peek(0x2D) == 0x02, "Serial reset sets STOP and clears START, BUSY and SIR");
    require(memory.read_byte_rmw(0x2D) == 0x0A && memory.read_byte(0x2D) == 0x02,
            "SMCS SIR reads as one only during an RMW instruction");
    memory.write_byte(0x2D, 0x04);
    require(memory.peek(0x2D) == 0, "BUSY cannot be set by a register write");
    memory.write_byte(0x2C, 0x07);
    memory.write_byte(0x2F, 0x83);
    const auto transfer = [&memory](uint8_t byte) {
        memory.write_byte(0x2E, byte);
        memory.write_byte(0x2D, 0x41);
        require((memory.peek(0x2D) & 0x05) == 0x04, "START self-clears and BUSY is set during transfer");
        const uint64_t before = memory.eeprom.reads;
        static_cast<void>(memory.peek(0x2E));
        require(memory.eeprom.reads == before, "Debugger reads must not exchange SPI bytes");
        memory.advance(511);
        require((memory.peek(0x2D) & 0x04) != 0, "Prescaler and SMD must determine transfer duration");
        memory.advance(1);
        require((memory.peek(0x2D) & 0x0D) == 0x08, "Completion clears BUSY and sets SIR");
        return memory.read_byte(0x2E);
    };
    require(transfer(0x03) == 0xFF, "Input-direction chip select must not select a device");
    memory.write_byte(0x1B, 0x08);
    transfer(0x03);
    transfer(0);
    transfer(0);
    require(transfer(0) == 0x96 && memory.eeprom.reads == 1, "Serial data must be supplied by the selected image");
    memory.write_byte(0x2D, 0x48);
    require((memory.peek(0x2D) & 8) != 0, "Writing SIR=1 retains the completion status");
    memory.write_byte(0x2D, 0x40);
    require((memory.peek(0x2D) & 8) == 0, "Writing SIR=0 clears completion in explicit-start mode");
    memory.write_byte(0x2D, 0x41);
    memory.write_byte(0x2D, 0x42);
    memory.advance(512);
    require(memory.eeprom.reads == 1 && memory.peek(0x2D) == 0x42, "STOP aborts a pending byte and clears SIR");

    memory.write_byte(0x0B, 8);
    memory.write_byte(0x0B, 0);
    memory.write_byte(0x2C, 0x03);
    transfer(0xC0); // LSB-first representation of wire command 03.
    transfer(0);
    transfer(0);
    require(transfer(0) == 0x69, "LSB-first transfers must reverse both transmit and receive order");
    memory.write_byte(0x2D, 0x41);
    memory.write_byte(0x0B, 8);
    memory.write_byte(0x0B, 0);
    memory.advance(512);
    require(memory.eeprom.reads == 2 && memory.peek(0x2E) == 0xFF,
            "A chip-select edge during a byte must invalidate that byte");
    memory.write_byte(0x2C, 0x07);
    const uint8_t before = memory.peek(0x2D);
    bool rejected = false;
    try {
        memory.write_byte(0x2D, 0xA1);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected && memory.peek(0x2D) == before, "External-clock serial mode must stop without a fake transfer");
    memory.reset();
    require(memory.eeprom.loaded() && memory.eeprom.reads == 0 && memory.peek(0x2D) == 2,
            "Hardware reset must preserve the external image and reset the serial peripheral");

    std::vector<uint8_t> firmware(memory.profile.flash_size, 0xFF);
    firmware[0x5A000] = 0x6C;
    firmware[0x5A001] = 0x60;
    firmware[0x5A002] = 0x2D;
    memory.load(std::span<const uint8_t>(firmware));
    cluster::Cpu cpu(memory);
    memory.write_byte(0x2C, 7);
    memory.write_byte(0x2D, 0);
    require(cpu.run(1) && (memory.peek(0x2D) & 0x0C) == 4,
            "CPU bit instructions must propagate RMW access without manufacturing SIR=1");
    const uint64_t before_busy = memory.io_reads;
    static_cast<void>(memory.peek(0x2E));
    require(memory.io_reads == before_busy, "Busy serial data remains visible to a side-effect-free debugger");
    bool busy_rejected = false;
    try {
        memory.write_byte(0x2E, 0x12);
    } catch (const std::runtime_error &) {
        busy_rejected = true;
    }
    require(busy_rejected && memory.peek(0x2E) == 0xFF, "CPU data writes during BUSY must not corrupt the shift byte");
}

void test_automatic_serial_and_ei2os() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::array<uint8_t, 1024> image{};
    image[0] = 0x96;
    memory.eeprom.load(image);
    memory.write_byte(0x1B, 8);
    memory.write_byte(0x0B, 0);
    memory.write_byte(0x2C, 0x0F);
    memory.write_byte(0x2F, 0x80);
    memory.write_word(0x100, 0x200);
    memory.write_byte(0x102, 0);
    memory.write_byte(0x103, 0x12);
    memory.write_word(0x104, 0x2E);
    memory.write_word(0x106, 3);
    memory.write_byte(0x200, 0);
    memory.write_byte(0x201, 0);
    memory.write_byte(0x202, 0);
    memory.write_byte(0xBB, 0x0A);
    require(memory.peek(0xBB) == 0xCA, "ICR reads level/status separately from the written channel number");
    memory.write_byte(0x2E, 3);
    memory.write_byte(0x2D, 0x11);
    for (unsigned index = 0; index < 3; ++index) {
        require((memory.peek(0x2D) & 4) != 0, "Automatic SPI must clock the initially loaded byte too");
        memory.advance(16);
        const auto request = memory.next_interrupt();
        require(request.vector == 33 && request.level == 2, "SPI SIE/SIR must raise the configured interrupt");
        const auto result = memory.acknowledge_interrupt();
        require(result.vector == (index == 2 ? 33 : 0), "EI2OS must branch to the handler only at count completion");
        require(memory.peek(0x106) == 2 - index && memory.peek(0x100) == 1 + index && memory.peek(0x101) == 2,
                "Each EI2OS transaction advances the real descriptor and decrements its count");
        require(memory.next_interrupt().vector == 0, "EI2OS clears the source request while starting the next byte");
    }
    require(memory.ei2os_transfers == 3 && memory.interrupts == 1 && memory.peek(0xBB) == 0xD2,
            "Final EI2OS transfer clears ISE and publishes count-completion status");
    require(memory.eeprom.reads == 0 && (memory.peek(0x2D) & 4) != 0,
            "Count completion can occur while the final SPI byte is still shifting");
    memory.advance(16);
    require(memory.peek(0x2E) == 0x96 && memory.eeprom.reads == 1 && memory.serial_bytes == 4,
            "Automatic transfers must reach the same EEPROM protocol as explicit transfers");
    require(memory.serial_events.size() == 4 && memory.serial_events.front().transmitted == 3 &&
                memory.serial_events.back().received == 0x96,
            "Wire traces must record normalized transmitted and received bytes");
    memory.write_byte(0x2D, 0x10);
    require(memory.next_interrupt().vector == 33, "Writing SIR=0 does not acknowledge automatic-mode completion");
    const uint64_t before = memory.serial_bytes;
    static_cast<void>(memory.peek(0x2E));
    require(memory.serial_bytes == before && (memory.peek(0x2D) & 4) == 0,
            "Debugger inspection must not restart automatic SPI");
    require(memory.read_byte(0x2E) == 0x96 && (memory.peek(0x2D) & 0x0C) == 4,
            "A CPU data read acknowledges automatic completion and starts the next shift");
    memory.write_byte(0x2D, 0x12);
    memory.advance(16);
    require(memory.serial_bytes == before && memory.next_interrupt().vector == 0,
            "STOP must abort automatic mode without delivering a partial byte");

    memory.write_byte(0x2C, 0x0D);
    memory.write_byte(0x1B, 0x48);
    memory.write_word(0x100, 0x210);
    memory.write_byte(0x103, 0x11);
    memory.write_word(0x106, 1);
    memory.write_byte(0xBB, 0x0A);
    memory.write_byte(0x2D, 0x11);
    memory.advance(16);
    require(memory.acknowledge_interrupt().vector == 33 && memory.peek(0x210) == 0 && memory.peek(0x100) == 0x11 &&
                memory.peek(0x101) == 2,
            "Receive-only EI2OS must copy SDR into the destination buffer and advance BAP");
    require(memory.serial_events.back().transmitted == 0 && memory.serial_events.back().received == 0,
            "When SOE=0 the trace must reflect PB6's GPIO level rather than the shift register");
}

void test_interrupt_controller() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.set_interrupt(33, true);
    require(memory.next_interrupt().vector == 0, "Reset priority level seven masks a peripheral interrupt");
    memory.write_byte(0xBB, 2);
    require(memory.next_interrupt().vector == 33 && memory.next_interrupt().level == 2,
            "A pending level-triggered request becomes visible when its priority is enabled");
    memory.write_byte(0xB1, 1);
    memory.set_interrupt(13, true);
    require(memory.next_interrupt().vector == 13, "A stronger interrupt priority must win arbitration");
    memory.write_byte(0xBB, 1);
    require(memory.next_interrupt().vector == 13, "Equal-priority requests use the lower vector number");
    memory.set_interrupt(13, false);
    require(memory.next_interrupt().vector == 33, "Clearing one source must retain other pending sources");
    memory.reset();

    std::vector<uint8_t> firmware(memory.profile.flash_size, 0xFF);
    firmware[0xFFFF] = 0x34;
    firmware[0x10000] = 0x12;
    memory.load(std::span<const uint8_t>(firmware));
    memory.write_word(0x110, 0xFFFF);
    memory.write_byte(0x112, 0xF9);
    memory.write_byte(0x113, 0x1A);
    memory.write_word(0x114, 0x220);
    memory.write_word(0x116, 0);
    memory.write_byte(0xB1, 0x2A);
    memory.set_interrupt(13, true);
    const auto continued = memory.acknowledge_interrupt();
    require(continued.vector == 0 && memory.peek(0x220) == 0x34 && memory.peek(0x221) == 0x12 &&
                memory.peek(0x110) == 1 && memory.peek(0x111) == 0 && memory.peek(0x112) == 0xF9 &&
                memory.peek(0x116) == 0xFF && memory.peek(0x117) == 0xFF,
            "Word EI2OS must preserve the BAP bank at low-word wrap and treat count zero as 65536");
    memory.set_interrupt(13, false);
    memory.write_word(0x110, 0xFFFF);
    memory.write_byte(0x113, 0x0E);
    memory.write_word(0x116, 1);
    memory.set_interrupt(13, true);
    require(memory.acknowledge_interrupt().vector == 13 && memory.peek(0x110) == 0xFF && memory.peek(0x111) == 0xFF &&
                memory.peek(0x114) == 0x22 && memory.peek(0x115) == 2 && memory.peek(0xB1) == 0xD2,
            "Fixed-buffer EI2OS must increment IOA by word size and select the written channel");
}

void test_cpu_interrupts() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> firmware(memory.profile.flash_size, 0);
    const std::array<uint8_t, 10> program = {0x4A, 0x00, 0x02, 0x47, 0x1A, 0x07, 0x25, 0x40, 0xD1, 0xD2};
    std::copy(program.begin(), program.end(), firmware.begin() + 0x5A000);
    firmware[0x4A100] = 0xD3;
    firmware[0x4A101] = 0x6B;
    firmware[0x5FF78] = 0x00;
    firmware[0x5FF79] = 0xA1;
    firmware[0x5FF7A] = 0xFE;
    memory.load(std::span<const uint8_t>(firmware));
    cluster::Cpu cpu(memory);
    memory.write_byte(0xBB, 2);
    memory.set_interrupt(33, true);
    require(cpu.run(4) && cpu.state().pc == 0xFFA008 && memory.interrupts == 0,
            "A peripheral request must remain masked until I is set");
    require(cpu.run(1) && cpu.state().pc == 0xFFA009 && memory.interrupts == 0,
            "CCR control instructions defer a pending interrupt through the following ordinary instruction");
    const auto before = cpu.state();
    require(cpu.run(1) && cpu.state().pc == 0xFEA101 && cpu.state().ssp == 0x1F4 && (cpu.state().ps >> 13) == 2 &&
                memory.interrupts == 1,
            "Interrupt entry must save a twelve-byte frame, select the vector bank and update ILM");
    memory.set_interrupt(33, false);
    require(cpu.run(1) && cpu.state().pc == before.pc && cpu.state().ps == before.ps &&
                cpu.state().accumulator == before.accumulator && cpu.state().ssp == before.ssp,
            "RETI must restore the interrupted accumulator, status, PC, bank and stack");
    require(cpu.run(1) && cpu.state().pc == 0xFFA00A, "Execution must resume at the interrupted instruction");

    firmware[0x4A100] = 0x50;
    firmware[0x4A101] = 0xAC;
    firmware[0x4A102] = 0x6B;
    memory.load(std::span<const uint8_t>(firmware));
    cpu.reset();
    memory.write_byte(0xBB, 2);
    memory.set_interrupt(33, true);
    require(cpu.run(5), "Reach an interruptible instruction after enabling I");
    require(!cpu.run(1) && cpu.state().pc == 0xFEA100 && cpu.state().ssp == 0x1F4 && memory.interrupts == 1,
            "Stopping inside an IRQ handler must retain the committed interrupt entry and its stack frame");
    memory.strict_io = false;
    memory.set_interrupt(33, false);
    require(cpu.run(2) && cpu.state().pc == 0xFFA009 && cpu.state().ssp == 0x200 && memory.interrupts == 1,
            "Resuming a handler must not acknowledge the interrupt twice or lose its return context");
}

void test_reload_timers() {
    cluster::ReloadTimer timer;
    timer.write_reload(0, 3);
    timer.write_control(0, 0x1A);
    timer.advance(100);
    require(timer.counter == 0 && timer.underflows == 0,
            "CNTE alone waits for a trigger instead of starting the timer");
    timer.write_control(0, 0x1B);
    require(timer.counter == 3 && timer.read_control(0) == 0x1A && timer.read_control(0, true) == 0x1E,
            "TRG reads zero and RMW reads UF as one without setting the underflow flag");
    timer.advance(7);
    require(timer.counter == 0 && !timer.interrupt_pending(), "A timer underflows only when zero decrements to FFFF");
    timer.advance(1);
    require(timer.counter == 3 && timer.underflows == 1 && timer.interrupt_pending(),
            "Reload mode raises UF and reloads after the documented count plus one");
    timer.write_control(0, 0x1E);
    require(timer.interrupt_pending(), "Writing UF=1 must preserve an existing timer request");
    timer.write_control(0, 0x1A);
    require(!timer.interrupt_pending(), "Writing UF=0 acknowledges the underflow without stopping the timer");
    timer.advance(32);
    require(timer.counter == 3 && timer.underflows == 5 && timer.interrupt_pending(),
            "A large cycle batch must retain the exact number and phase of timer underflows");
    timer.reset();
    timer.write_control(0, 0x0B);
    timer.advance(1);
    require(timer.underflows == 0, "The timer clock prescaler must accumulate fractional instruction cycles");
    timer.advance(1);
    timer.advance(100);
    require(timer.counter == 0xFFFF && timer.underflows == 1 && timer.interrupt_pending(),
            "One-shot mode stops at FFFF after a single underflow");
    timer.clear_underflow();
    require(!timer.interrupt_pending(), "EI2OS can acknowledge a timer's resource flag");
    timer.reset();
    timer.write_control(1, 8);
    timer.write_control(0, 0x1B);
    timer.advance(31);
    require(timer.underflows == 0, "CSL=2 selects the divide-by-32 timer clock");
    timer.advance(1);
    require(timer.underflows == 1, "A zero reload value produces one timer tick per period");

    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.write_word(0x3542, 1);
    memory.write_byte(0xB6, 3);
    memory.write_word(0x52, 0x001B);
    memory.advance(4);
    require(memory.peek(0x3542) == 1 && memory.next_interrupt().vector == 24 && memory.next_interrupt().level == 3,
            "Timer 1 must use its own counter, reload address and shared ICR06 priority");
    memory.write_byte(0x52, 0x1A);
    require(memory.next_interrupt().vector == 0 && (memory.peek(0x52) & 4) == 0 &&
                (memory.read_byte_rmw(0x52) & 4) != 0,
            "Memory-mapped timer acknowledgement and debugger reads must preserve RMW semantics");
    memory.write_byte(0xBF, 2);
    memory.write_byte(0x9F, 1);
    require(memory.next_interrupt().vector == 42, "DIRR must request the delayed interrupt at vector 42");
    memory.write_byte(0x9F, 0);
    require(memory.next_interrupt().vector == 0, "Clearing DIRR must release its pending level request");
}

void test_can_controller() {
    cluster::CanController can;
    can.reset();
    cluster::CanFrame frame{0x130, 3, false, false, {0x11, 0x22, 0x33}};
    require(can.receive(frame, 0).status == cluster::CanStatus::HALTED,
            "A halted CAN controller must not deliver received frames to a mailbox");
    can.write(0x24, 0x26);
    can.write(0x25, 0);
    can.write(0x200, 2);
    can.write(0x20E, 2);
    can.write(0x100, 0x80);
    const auto received = can.receive(frame, 10);
    require(received.status == cluster::CanStatus::RECEIVED && received.buffer == 1 && can.read(0x62) == 3 &&
                can.read(0x88) == 0x11 && can.read(0x8A) == 0x33 && can.receive_interrupt(),
            "A matching 0x130 frame must populate CAN mailbox 1, its DLC and the reception interrupt");
    frame.data[0] = 0xAA;
    require(can.receive(frame, 20).status == cluster::CanStatus::OVERRUN && can.read(0x20C) == 2 &&
                can.read(0x88) == 0xAA && can.read(0x208, true) == 0xFF,
            "Exact-match mailboxes overwrite pending data and publish overrun with RMW-safe status flags");
    can.write(0x208, 0xFD);
    can.write(0x20C, 0xFD);
    require(!can.receive_interrupt() && can.read(0x20C) == 0,
            "Reception and overrun flags clear only on written zeroes");
    frame.identifier = 0x131;
    require(can.receive(frame, 30).status == cluster::CanStatus::FILTERED,
            "CAN filters must compare identifier bits rather than accepting every frame");
    frame.identifier = 0x130;
    frame.extended = true;
    require(can.receive(frame, 40).status == cluster::CanStatus::FILTERED,
            "An extended frame must not match a standard mailbox with the same numeric identifier");

    can.reset();
    can.write(0x100, 0x80);
    can.write(0x200, 6);
    can.write(0x110, 0x14);
    frame.extended = false;
    require(can.receive(frame, 1).buffer == 1 && can.receive(frame, 2).buffer == 2 &&
                can.receive(frame, 3).status == cluster::CanStatus::OVERRUN,
            "Masked multi-level CAN mailboxes must prefer empty buffers, then overwrite the lowest match");

    can.reset();
    can.write(0x100, 0x80);
    can.write(0x200, 2);
    can.write(0x24, 0x26);
    can.write(0x25, 0);
    can.write(0x110, 8);
    can.write(0x114, 1);
    can.write(0x115, 0xE0);
    frame.identifier = 0x13F;
    require(can.receive(frame, 50).buffer == 1, "AMR0 one-bits must mask selected identifier bits");
    frame.identifier = 0x140;
    require(can.receive(frame, 60).status == cluster::CanStatus::FILTERED,
            "Unmasked AMR0 bits must continue rejecting a different identifier");

    can.reset();
    can.write(0x20, 0x36);
    can.write(0x21, 0x80);
    can.write(0x60, 8);
    for (uint16_t index = 0; index < 8; ++index) {
        can.write(0x80 + index, static_cast<uint8_t>(index));
    }
    can.write(0x200, 1);
    can.write(0x10E, 1);
    can.write(0x100, 0x80);
    can.write(0x202, 1);
    can.write(0x202, 0);
    require(can.read(0x202) == 1 && can.read(0x202, true) == 0,
            "CAN transmit requests are set-only and read as zero during RMW");
    can.advance(100);
    require(can.events.back().status == cluster::CanStatus::TRANSMITTED &&
                can.events.back().frame.identifier == 0x1B4 && can.events.back().frame.data[7] == 7 &&
                can.read(0x202) == 0 && can.read(0x206) == 1 && can.transmit_interrupt(),
            "The virtual CAN peer must complete requested firmware transmissions and raise TCR/TIER");
    can.write(0x206, 0xFE);
    require(!can.transmit_interrupt(), "Clearing CAN transmit completion must release its interrupt");
    can.write(0x202, 1);
    can.write(0x10C, 1);
    can.advance(110);
    require(can.read(0x202) == 1, "A remote-wait transmit buffer must wait for a matching request");
    frame.identifier = 0x1B4;
    frame.remote = true;
    can.receive(frame, 120);
    can.advance(130);
    require(can.read(0x202) == 0 && can.events.back().status == cluster::CanStatus::TRANSMITTED,
            "A matching remote request must release a waiting data transmission");

    can.reset();
    const uint32_t extended_identifier = 0x1ABCDEFA;
    const uint32_t identifier_bits = extended_identifier << 3;
    for (unsigned index = 0; index < 4; ++index) {
        can.write(static_cast<uint16_t>(0x20 + index), static_cast<uint8_t>(identifier_bits >> (24 - index * 8)));
    }
    can.write(0x108, 1);
    can.write(0x200, 1);
    can.write(0x100, 0x80);
    cluster::CanFrame extended_frame{extended_identifier, 8, true, false, {0, 1, 2, 3, 4, 5, 6, 7}};
    require(can.receive(extended_frame, 140).status == cluster::CanStatus::RECEIVED && can.read(0x87) == 7,
            "Extended CAN reception must compare and preserve all 29 identifier bits");
    can.write(0x202, 1);
    can.advance(150);
    require(can.events.back().frame.identifier == extended_identifier && can.events.back().frame.extended &&
                can.events.back().frame.data[7] == 7,
            "Extended CAN transmission must decode the IDR layout without losing low identifier bits");

    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.write_word(0x3824, 0x0026);
    memory.write_word(0x80, 2);
    memory.write_word(0x8E, 2);
    memory.write_word(0x3900, 0x80);
    memory.write_byte(0xB2, 2);
    frame.identifier = 0x130;
    frame.remote = false;
    memory.receive_can(1, frame);
    require(memory.peek(0x3888) == 0xAA && memory.next_interrupt().vector == 15 && memory.peek(0x78) == 0 &&
                memory.can[0].events.empty(),
            "CAN1 must use its real message map and RX vector without leaking frames into CAN0");
    memory.write_word(0x88, 0xFFFD);
    require(memory.next_interrupt().vector == 0, "Firmware acknowledgement of CAN1 RCR must clear its request");
}

void test_can_event_timeline() {
    cluster::CanController controller;
    controller.reset();
    controller.receive({0x130, 1, false, false, {4}}, 0);
    controller.receive({0x130, 1, false, false, {4}}, 0);
    require(controller.event_count == 2 && controller.events.size() == 2,
            "Diagnostic sequence numbers must distinguish identical CAN packets at the same cycle");
    controller.reset(false);
    require(controller.event_count == 2 && controller.events.size() == 2,
            "A software MCU reset must preserve the CAN event timeline");
    controller.event_count = UINT64_MAX;
    controller.receive({0x130, 0, false, true, {}}, 1);
    require(controller.event_count == 1 && controller.events.size() == 1 && controller.read(0x100) == 1,
            "Sequence exhaustion must restart only diagnostic history without corrupting controller state");
    controller.reset();
    require(controller.event_count == 0 && controller.events.empty(), "Power-on reset must clear the CAN timeline");
}

void test_periodic_can_bus() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.write_word(0x3824, 0x0026);
    memory.write_word(0x80, 2);
    memory.write_word(0x8E, 2);
    memory.write_word(0x3900, 0x80);
    memory.write_byte(0xB2, 2);
    const cluster::CanFrame frame{0x130, 3, false, false, {4, 0, 0}};
    memory.can_input.set(1, frame, 1000, memory.elapsed_cycles);
    require(memory.can[1].events.empty(), "Arming a repeated CAN input must not advance or access the bus");
    memory.advance(1);
    require(memory.peek(0x3888) == 4 && memory.next_interrupt().vector == 15 &&
                memory.can[1].events.back().cycles == 0 && memory.can[0].events.empty(),
            "Scheduled CAN1 input must use the real mailbox, filter and interrupt path at its deadline");
    memory.write_word(0x88, 0xFFFD);
    memory.advance(999);
    require(memory.can[1].events.size() == 2 && memory.can[1].events.back().cycles == 1000 &&
                memory.can[1].events.back().status == cluster::CanStatus::RECEIVED,
            "Acknowledged periodic frames must arrive independently on their emulated cycle deadlines");
    memory.reset(false);
    require(memory.can_input.repeats[1].enabled && memory.can_input.repeats[1].next_cycle == 2000,
            "A software MCU reset must retain the external CAN source and elapsed-cycle timeline");
    memory.advance(1000);
    require(memory.can[1].events.back().cycles == 2000 &&
                memory.can[1].events.back().status == cluster::CanStatus::HALTED &&
                memory.can_input.repeats[1].emitted == 3,
            "An external source must continue while a software-reset CAN controller is halted");
    memory.reset();
    memory.advance(1000);
    require(!memory.can_input.repeats[1].enabled && memory.can[1].events.empty(),
            "Power-on reset must clear scheduled inputs and their bus history");
}

void test_bitmaps() {
    const std::vector<uint8_t> bytes = {0x80, 0x01};
    cluster::BitmapSettings settings;
    settings.width = 8;
    settings.height = 2;
    auto image = cluster::decode_bitmap(bytes, settings);
    require(image.pixels[0] && image.pixels[15] && !image.pixels[7], "Row MSB packing");
    settings.layout = cluster::PixelLayout::ROW_LSB;
    image = cluster::decode_bitmap(bytes, settings);
    require(image.pixels[7] && image.pixels[8], "Row LSB packing");
    settings.width = 2;
    settings.height = 8;
    settings.layout = cluster::PixelLayout::PAGE_LSB;
    image = cluster::decode_bitmap(bytes, settings);
    require(image.pixels[14] && image.pixels[1], "Page packing");
    settings.layout = cluster::PixelLayout::COLUMN_MSB;
    image = cluster::decode_bitmap(bytes, settings);
    require(image.pixels[0] && image.pixels[15], "Column packing");
    settings.flip_x = true;
    settings.flip_y = true;
    image = cluster::decode_bitmap(bytes, settings);
    require(image.pixels[0] && image.pixels[15], "Axis flips");
    settings.offset = bytes.size();
    settings.invert = true;
    image = cluster::decode_bitmap(bytes, settings);
    require(image.missing_bytes == 2, "Out-of-bounds bytes must be counted");
    require(std::none_of(image.pixels.begin(), image.pixels.end(), [](auto pixel) { return pixel != 0; }),
            "Missing bytes must stay blank even when inverted");
    settings.width = 9;
    settings.height = 1;
    settings.layout = cluster::PixelLayout::ROW_MSB;
    require(cluster::bitmap_byte_count(settings) == 2, "Unaligned widths must round up");

    settings = {};
    settings.width = 5;
    settings.height = 2;
    settings.bits_per_pixel = 2;
    const std::vector<uint8_t> levels = {0x1B, 0xC0, 0xE4, 0x00};
    image = cluster::decode_bitmap(levels, settings);
    require(image.max_value == 3 && image.pixels == std::vector<uint8_t>({0, 1, 2, 3, 3, 3, 2, 1, 0, 0}),
            "2-bit pixels must preserve four levels and skip row padding");
    require(cluster::bitmap_byte_count(settings) == 4, "2-bit unaligned width must round each row separately");
    settings.invert = true;
    settings.flip_x = true;
    image = cluster::decode_bitmap(levels, settings);
    require(image.pixels == std::vector<uint8_t>({0, 0, 1, 2, 3, 3, 3, 2, 1, 0}),
            "2-bit inversion and reflection must use the full level range");
    settings.offset = levels.size();
    image = cluster::decode_bitmap(levels, settings);
    require(image.missing_bytes == 4 &&
                std::all_of(image.pixels.begin(), image.pixels.end(), [](auto value) { return value == 0; }),
            "Missing 2-bit source bytes remain dark after inversion");
    settings.layout = cluster::PixelLayout::PAGE_LSB;
    bool rejected = false;
    try {
        cluster::decode_bitmap(levels, settings);
    } catch (const std::invalid_argument &) {
        rejected = true;
    }
    require(rejected, "Incompatible page packing must not silently corrupt 2-bit pixels");
}

void test_assets() {
    const auto &profile = cluster::profile_for("M90F394H");
    std::vector<uint8_t> image(profile.flash_size, 0xFF);
    const auto write_descriptor = [&image](size_t offset, uint32_t address, uint16_t stride) {
        const std::array<uint16_t, 4> fields = {5, 2, stride, 2};
        for (size_t index = 0; index < fields.size(); ++index) {
            image[offset + index * 2] = static_cast<uint8_t>(fields[index]);
            image[offset + index * 2 + 1] = static_cast<uint8_t>(fields[index] >> 8);
        }
        for (size_t index = 0; index < 4; ++index) {
            image[offset + 8 + index] = static_cast<uint8_t>(address >> (index * 8));
        }
    };
    write_descriptor(0x500, 0xFA0000, 2);
    write_descriptor(0x520, 0xFBFFFE, 2);
    write_descriptor(0x540, 0xFC0000, 2);
    write_descriptor(0x560, 0xFA0000, 1);
    const auto assets = cluster::find_firmware_assets(image, profile);
    require(assets.size() == 1, "Reject malformed, unmapped and cross-bank-hole bitmap records");
    const auto &asset = assets.front();
    require(asset.descriptor_address == 0xF90500 && asset.pixel_address == 0xFA0000 && asset.file_offset == 0x10000,
            "Bitmap descriptor addresses must use the MCU's non-contiguous flash mapping");
    require(asset.width == 5 && asset.height == 2 && asset.stride == 2 && asset.bits_per_pixel == 2,
            "Bitmap dimensions and depth must come from the firmware descriptor");
    image[0x5FC] = 0;
    image[0x5FD] = 6;
    image[0x5FE] = 11;
    image[0x5FF] = 10;
    const std::array<uint8_t, 12> wrapped = {56, 0, 35, 0, 14, 0, 2, 0, 0x20, 0, 0xFA, 0};
    std::copy(wrapped.begin(), wrapped.end(), image.begin() + 0x600);
    const auto wrapped_assets = cluster::find_firmware_assets(image, profile);
    require(wrapped_assets.size() == 2 && wrapped_assets[1].canvas_height == 56 &&
                wrapped_assets[1].top_padding == 11 && wrapped_assets[1].bottom_padding == 10,
            "Native icon cell padding must be taken from its validated wrapper");
    require(cluster::find_firmware_assets(std::span<const uint8_t>(image.data(), 11), profile).empty(),
            "Short input must not be read beyond its end");
}

} // namespace

int main() {
    try {
        test_memory();
        test_cpu();
        test_software_reset();
        test_byte_register_indirect_load();
        test_register_indirect_stores();
        test_flag_prefix();
        test_memory_arithmetic();
        test_memory_unsigned_multiply();
        test_memory_far_calls();
        test_byte_xor_displacement();
        test_signed_division();
        test_spi_memory();
        test_serial_io();
        test_automatic_serial_and_ei2os();
        test_interrupt_controller();
        test_cpu_interrupts();
        test_reload_timers();
        test_can_controller();
        test_can_event_timeline();
        test_periodic_can_bus();
        test_bitmaps();
        test_assets();
        std::cout << "Memory, CPU and bitmap checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
