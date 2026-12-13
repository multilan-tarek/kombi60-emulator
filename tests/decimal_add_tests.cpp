#include "cpu.h"

#include <algorithm>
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

uint8_t packed_decimal(uint16_t value) {
    return static_cast<uint8_t>((value / 10) * 16 + value % 10);
}

void check_decimal_add(uint16_t left, uint16_t right, bool carry) {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    const uint16_t high_word = static_cast<uint16_t>(0xA500 | packed_decimal(left));
    const uint16_t low_word = static_cast<uint16_t>(0x5A00 | packed_decimal(right));
    uint8_t flag_mask = carry ? 0xFF : 0xFE;
    if ((left & 1) != 0) {
        flag_mask &= 0xDF;
    }
    if ((right & 1) != 0) {
        flag_mask &= 0xEF;
    }
    if ((left & 2) != 0) {
        flag_mask &= 0xBF;
    }
    if ((right & 2) != 0) {
        flag_mask &= 0xFD;
    }
    const std::vector<uint8_t> program = {0x0A,
                                          0x02,
                                          0x1A,
                                          0x07,
                                          0x4A,
                                          static_cast<uint8_t>(high_word),
                                          static_cast<uint8_t>(high_word >> 8),
                                          0x4A,
                                          static_cast<uint8_t>(low_word),
                                          static_cast<uint8_t>(low_word >> 8),
                                          0x25,
                                          0x7F,
                                          0x24,
                                          flag_mask,
                                          0x02,
                                          0x00};
    std::copy(program.begin(), program.end(), image.begin() + 0x5A000);
    memory.load(std::span<const uint8_t>(image));
    cluster::Cpu cpu(memory);
    require(cpu.run(6), "Synthetic decimal-add setup failed");
    const auto before = cpu.state();
    require(cpu.run(1), "Defined opcode 02 must execute ADDDC A");
    const auto after = cpu.state();

    // Independent decimal arithmetic is the oracle; no binary decimal-adjust algorithm is repeated here.
    const uint16_t total = static_cast<uint16_t>(left + right + carry);
    const uint8_t expected = packed_decimal(total % 100);
    const uint16_t expected_flags =
        static_cast<uint16_t>((expected == 0 ? 4 : 0) | ((expected & 0x80) != 0 ? 8 : 0) | (total >= 100 ? 1 : 0));
    require(after.accumulator == (static_cast<uint32_t>(high_word) << 16 | expected),
            "ADDDC must add packed-decimal bytes, clear AL high byte and preserve the complete AH word");
    require((after.ps & 0x0D) == expected_flags, "ADDDC result N/Z/C differs from independent decimal arithmetic");
    // V is undefined in CM44-00201-3E printed p.86; do not constrain it.
    require((after.ps & ~0x0F) == (before.ps & ~0x0F), "ADDDC must preserve I/S/T, RP and ILM");
    require(after.ssp == before.ssp && after.usp == before.usp, "ADDDC must preserve both stack pointers");
    require(after.pc == before.pc + 1 && after.instructions == before.instructions + 1,
            "ADDDC must consume exactly its defined one-byte instruction");
    require(after.cycles == before.cycles + 3, "ADDDC must use its documented three cycles");
}

} // namespace

int main() {
    try {
        for (uint16_t left = 0; left < 100; ++left) {
            for (uint16_t right = 0; right < 100; ++right) {
                check_decimal_add(left, right, false);
                check_decimal_add(left, right, true);
            }
        }
        std::cout << "20000 independent valid-BCD ADDDC cases passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
