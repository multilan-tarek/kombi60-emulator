#include "cpu.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void check_direct_add(uint8_t left, uint8_t right, uint8_t variant) {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const bool rom_source = variant == 1 || variant == 3;
    const uint8_t ram_value = rom_source ? static_cast<uint8_t>(right ^ 0xA5) : right;
    const uint8_t rom_value = rom_source ? right : static_cast<uint8_t>(right ^ 0xA5);
    const uint8_t data_bank = variant == 1 || variant == 2 ? 0xFF : 0;
    const std::vector<uint8_t> setup = {0x42, ram_value, 0x53, 0x21, 0x08, 0x42, 0x08, 0x6F, 0x14,
                                        0x42, data_bank, 0x6F, 0x10, 0x42, 0x00, 0x6F, 0x11, 0x4A,
                                        0xEF, 0xBE,      0x4A, left, 0x9C, 0x25, 0x7F, 0x24, 0x7F};
    std::vector<uint8_t> program = setup;
    if (variant == 2) {
        program.push_back(0x06); // ADB overrides DTB=FF with bank zero.
    } else if (variant == 3) {
        program.push_back(0x04); // PCB overrides DTB=00 with bank FF.
    } else if (variant == 4) {
        program.push_back(0x11); // NCC must inhibit this instruction's flag updates.
    }
    program.insert(program.end(), {0x20, 0x21, 0x20, 0x21});
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    image[0x50821] = rom_value;
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    require(cpu.run(12), "Synthetic direct-add setup failed");
    const auto before = cpu.state();
    require(before.dpr == 8 && before.dtb == data_bank, "Direct-add fixture bank setup failed");
    require(cpu.run(1), "Defined opcode 20 must execute ADD A,dir");
    const auto after = cpu.state();
    const unsigned total = static_cast<unsigned>(left) + right;
    const uint8_t expected = static_cast<uint8_t>(total);
    const int signed_total = (left < 128 ? left : left - 256) + (right < 128 ? right : right - 256);
    const uint16_t flags =
        static_cast<uint16_t>((expected == 0 ? 4 : 0) | ((expected & 0x80) != 0 ? 8 : 0) |
                              (signed_total < -128 || signed_total > 127 ? 2 : 0) | (total > 255 ? 1 : 0));
    require(after.accumulator == (0xBEEF0000U | expected),
            "Direct byte ADD must read the selected bank/page, clear AL high byte and preserve AH");
    if (variant == 4) {
        require(after.ps == before.ps, "NCC direct ADD must preserve all flags");
    } else {
        require((after.ps & 0x0F) == flags, "Direct ADD arithmetic flags differ from independent arithmetic");
        require((after.ps & ~0x0F) == (before.ps & ~0x0F), "Direct ADD changed flags outside N/Z/V/C");
    }
    require(after.ssp == before.ssp && after.usp == before.usp, "Direct ADD changed a stack pointer");
    require(after.pc == before.pc + (variant < 2 ? 2 : 3) && after.instructions == before.instructions + 1,
            "Direct ADD must consume the prefix and exactly two instruction bytes in a single step");
    if (variant < 2) {
        require(after.cycles == before.cycles + 3, "Unprefixed direct ADD must use three cycles");
    }
    require(cpu.run(1), "Direct ADD after a prefix failed");
    const uint8_t ordinary_value = data_bank == 0 ? ram_value : rom_value;
    require(cpu.state().accumulator == (0xBEEF0000U | static_cast<uint8_t>(expected + ordinary_value)),
            "The bank prefix must apply to one direct operand only");
}

} // namespace

int main() {
    try {
        constexpr std::array<std::array<uint8_t, 2>, 10> operands = {{{0, 0},
                                                                      {1, 0},
                                                                      {0xFF, 1},
                                                                      {0x7F, 1},
                                                                      {0x80, 0x80},
                                                                      {0x7F, 0x7F},
                                                                      {0xFF, 0xFF},
                                                                      {0x80, 0x7F},
                                                                      {0xFA, 5},
                                                                      {0x23, 0x45}}};
        for (const auto &pair: operands) {
            for (uint8_t variant = 0; variant < 5; ++variant) {
                check_direct_add(pair[0], pair[1], variant);
            }
        }
        std::cout << "50 independent direct-ADD arithmetic/bank/prefix cases passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
