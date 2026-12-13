#include "cpu.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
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

uint16_t peek_word(const cluster::Memory &memory, uint32_t address) {
    return memory.peek(address) | (static_cast<uint16_t>(memory.peek(address + 1)) << 8);
}

uint64_t fingerprint(std::span<const uint8_t> bytes) {
    uint64_t value = 14695981039346656037ULL;
    for (const uint8_t byte: bytes) {
        value = (value ^ byte) * 1099511628211ULL;
    }
    return value;
}

std::vector<uint8_t> read_file(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    require(static_cast<bool>(input) && input.tellg() == 0x60000,
            "This fixture requires the complete supplied 384 KiB M90F394H flash");
    input.seekg(0);
    std::vector<uint8_t> bytes(0x60000);
    require(static_cast<bool>(input.read(reinterpret_cast<char *>(bytes.data()), bytes.size())),
            "Cannot read the complete private flash fixture");
    return bytes;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: cluster-firmware-warning-lcd-tests M90F394H_DUMP [OUTPUT.pgm]\n";
        return 2;
    }
    try {
        const std::filesystem::path path(argv[1]);
        const auto original = read_file(path);
        constexpr uint64_t fixture_fingerprint = 0x40D450A508B5AD15ULL;
        require(fingerprint(original) == fixture_fingerprint, "Unexpected private firmware fixture");
        cluster::Memory memory(cluster::profile_for("M90F394H"));
        memory.load(original);
        memory.strict_io = false;
        cluster::Cpu cpu(memory);
        size_t requests = 0;
        size_t colour_requests = 0;
        size_t draws = 0;
        size_t glyphs = 0;
        for (uint32_t step = 0; step < 27000000; ++step) {
            if (step >= 800000 && step % 10000 == 0) {
                // Deliberate lab timing and raw inputs, not a measured vehicle period or ignition preset.
                memory.receive_can(1, cluster::CanFrame{0x130, 3, false, false, {4, 0, 0}});
            }
            if (step == 3000000) {
                require(memory.peek(0x171) == 4 && memory.peek(0x0CC4) == 0xFF,
                        "Normal startup must precede the warning input");
                const auto event =
                    memory.receive_can(1, cluster::CanFrame{0x5C0, 8, false, false, {0x40, 0x2A, 0, 0x29, 0, 0, 0, 0}});
                require(event.status == cluster::CanStatus::RECEIVED, "Warning input did not enter the CAN mailbox");
            }
            require(cpu.run(1), "Original firmware stopped during the normal CAN warning fixture");
            if (cpu.last_pc != 0xFE73F8 && cpu.last_pc != 0xF9C762 && cpu.last_pc != 0xFE39DB &&
                cpu.last_pc != 0xFE9658) {
                continue;
            }
            const auto state = cpu.state();
            const uint16_t stack = (state.ps & 0x20) != 0 ? state.ssp : state.usp;
            const uint32_t locals = cpu.last_pc == 0xFE39DB ? 4 : 0;
            const auto argument = [&](uint32_t index) {
                return peek_word(memory, static_cast<uint16_t>(stack + locals + 6 + index * 2));
            };
            // Capture the actual LINK instruction after IRQ dispatch, including FE39DB's four local bytes.
            require(state.pc == cpu.last_pc + 2, "Unexpected captured firmware function prologue");
            if (cpu.last_pc == 0xFE73F8 && argument(0) == 42) {
                constexpr std::array<uint16_t, 6> expected = {42, 1, 12, 2, 1, 0};
                for (uint32_t index = 0; index < expected.size(); ++index) {
                    require(argument(index) == expected[index], "Original warning request metadata changed");
                }
                ++requests;
            } else if (cpu.last_pc == 0xF9C762 && argument(0) == 2 && argument(1) == 0xFE) {
                ++colour_requests;
            } else if (cpu.last_pc == 0xFE39DB && argument(0) == 2 && argument(1) == 12) {
                require(argument(2) == 1 && argument(3) == 0, "Normal ABS draw flags changed");
                ++draws;
            } else if (cpu.last_pc == 0xFE9658 && argument(0) == 0x74D6) {
                require(argument(1) == 36 && argument(2) == 15 && peek_word(memory, 0x74D6) == 56 &&
                            peek_word(memory, 0x74D8) == 35 && peek_word(memory, 0x74DA) == 14 &&
                            peek_word(memory, 0x74DC) == 2 && peek_word(memory, 0x74DE) == 0x8960 &&
                            peek_word(memory, 0x74E0) == 0x00FA,
                        "Normal ABS renderer position or mirrored original descriptor changed");
                ++glyphs;
            }
        }
        require(requests > 0 && colour_requests > 0 && draws > 0 && glyphs > 0 && peek_word(memory, 0x259C) == 42 &&
                    memory.peek(0x0CC4) == 12,
                "CAN did not activate the unchanged original warning, colour and renderer paths");
        const auto &output = memory.serial_output;
        require(output.frame.known && output.frame.bits == 32 && (output.frame.data & 0x001F0000) == 0x00010000 &&
                    output.frame.pc == 0xFD53BB && output.latch_edges > 0,
                "The actual GPIO serial transaction did not latch the warning's upper output request");

        const auto actual = memory.lcd.frame();
        std::vector<uint8_t> upper(128 * 65, 0);
        constexpr std::array<uint8_t, 4> luminance = {0, 106, 148, 255};
        // Independent row/MSB 2-bpp decoding, including the original renderer's inverse raster operation.
        for (size_t row = 0; row < 35; ++row) {
            for (size_t column = 0; column < 56; ++column) {
                const uint8_t packed = original[0x18960 + row * 14 + column / 4];
                const uint8_t level = static_cast<uint8_t>(3 - ((packed >> (6 - 2 * (column % 4))) & 3));
                upper[(row + 15) * 128 + column + 36] = luminance[level];
            }
        }
        require(actual.size() == 19840 && std::equal(upper.begin(), upper.end(), actual.begin()) &&
                    std::count_if(upper.begin(), upper.end(), [](auto value) { return value != 0; }) == 918,
                "The normal upper warning viewport differs from all independently decoded ABS pixels");
        require(!memory.eeprom.loaded() &&
                    std::equal(original.begin(), original.end(), memory.firmware().begin(), memory.firmware().end()) &&
                    read_file(path) == original,
                "The warning fixture changed the flash or attached an external EEPROM");
        if (argc == 3) {
            require(!std::filesystem::exists(argv[2]) || !std::filesystem::equivalent(path, argv[2]),
                    "LCD output must not overwrite the original flash");
            std::ofstream output_file(argv[2], std::ios::binary);
            output_file << "P5\n128 155\n255\n";
            output_file.write(reinterpret_cast<const char *>(actual.data()),
                              static_cast<std::streamsize>(actual.size()));
            require(static_cast<bool>(output_file), "Cannot export the normal warning raster");
        }
        std::cout << "Normal CAN warning: original ABS at 36/15, 1960 decoded pixels, 918 lit; "
                  << "32-bit GPIO output 0x" << std::hex << output.frame.data << '\n';
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
