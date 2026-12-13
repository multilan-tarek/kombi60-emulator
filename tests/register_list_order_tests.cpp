#include "cpu.h"

#include <algorithm>
#include <array>
#include <bit>
#include <iostream>
#include <span>
#include <string_view>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

uint16_t peek_word(const cluster::Memory &memory, uint16_t address) {
    return static_cast<uint16_t>(memory.peek(address) | (memory.peek(address + 1) << 8));
}

void append_word(std::vector<uint8_t> &program, uint16_t value) {
    program.push_back(static_cast<uint8_t>(value));
    program.push_back(static_cast<uint8_t>(value >> 8));
}

void check_order(uint8_t bank, bool system, uint8_t mask, bool verify_push) {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const uint16_t stack = system ? 0x2400 : 0x2200;
    const uint16_t registers = static_cast<uint16_t>(0x180 + 16 * bank);
    std::vector<uint8_t> program = {0x0A, bank, static_cast<uint8_t>(system ? 0x25 : 0x24),
                                    static_cast<uint8_t>(system ? 0x20 : 0xDF), 0x4A};
    append_word(program, stack);
    program.push_back(0x47);
    std::array<uint16_t, 8> values{};
    for (uint8_t reg = 0; reg < 8; ++reg) {
        values[reg] = static_cast<uint16_t>(0x1201 + 0x101 * reg);
        program.push_back(static_cast<uint8_t>(0xA8 + reg));
        append_word(program, values[reg]);
    }
    program.insert(program.end(), {0x4F, mask});
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu push_cpu(memory);
    require(push_cpu.run(12), "Synthetic PUSHW setup failed");
    const auto push_before = push_cpu.state();
    require(push_cpu.run(1), "PUSHW register list failed");
    const auto push_after = push_cpu.state();
    const uint16_t bottom = static_cast<uint16_t>(stack - 2 * std::popcount(mask));
    require((system ? push_after.ssp : push_after.usp) == bottom, "PUSHW selected stack length");
    require((system ? push_after.usp : push_after.ssp) == (system ? push_before.usp : push_before.ssp),
            "PUSHW changed the unselected stack pointer");
    require(push_after.ps == push_before.ps, "PUSHW must preserve PS");
    uint16_t address = bottom;
    for (uint8_t reg = 0; reg < 8; ++reg) {
        if ((mask & (1 << reg)) != 0) {
            // CM44-00201-3E printed p.247: lowest selected RW occupies the lowest address.
            if (verify_push) {
                require(peek_word(memory, address) == values[reg],
                        "PUSHW manual stack image has reversed register order");
            }
            address += 2;
        }
        require(peek_word(memory, registers + 2 * reg) == values[reg], "PUSHW changed a register");
    }

    // Independent POP fixture: literal words are written by synthetic guest MOVW instructions,
    // without calling PUSHW. A mutually reversed pair cannot satisfy this fixture.
    program.resize(program.size() - 2);
    std::array<uint16_t, 8> literals{};
    for (uint8_t index = 0; index < 8; ++index) {
        literals[index] = static_cast<uint16_t>(0xA001 + 0x111 * index);
        program.push_back(0x4A);
        append_word(program, literals[index]);
        program.push_back(0x5B);
        append_word(program, static_cast<uint16_t>(stack + 2 * index));
    }
    program.insert(program.end(), {0x5F, mask});
    std::fill(image.begin(), image.end(), 0xFF);
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu pop_cpu(memory);
    require(pop_cpu.run(28), "Synthetic POPW setup failed");
    const auto pop_before = pop_cpu.state();
    require(pop_cpu.run(1), "POPW register list failed");
    const auto pop_after = pop_cpu.state();
    require((system ? pop_after.ssp : pop_after.usp) == stack + 2 * std::popcount(mask), "POPW selected stack length");
    require((system ? pop_after.usp : pop_after.ssp) == (system ? pop_before.usp : pop_before.ssp),
            "POPW changed the unselected stack pointer");
    require(pop_after.ps == pop_before.ps, "POPW must preserve PS");
    uint8_t index = 0;
    for (uint8_t reg = 0; reg < 8; ++reg) {
        const uint16_t expected = (mask & (1 << reg)) != 0 ? literals[index++] : values[reg];
        // CM44-00201-3E printed p.243: the first literal word goes to the lowest selected RW.
        require(peek_word(memory, registers + 2 * reg) == expected,
                "POPW manual stack image has reversed register order");
    }
}

} // namespace

int main(int argc, char **argv) {
    try {
        const bool verify_push = argc == 1 || std::string_view(argv[1]) != "--pop-only";
        for (const uint8_t bank: {0, 2, 8}) {
            for (const bool system: {false, true}) {
                for (uint16_t mask = 0; mask <= 0xFF; ++mask) {
                    check_order(bank, system, static_cast<uint8_t>(mask), verify_push);
                }
            }
        }
        std::cout << "1536 independent PUSHW/POPW stack-image cases passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
