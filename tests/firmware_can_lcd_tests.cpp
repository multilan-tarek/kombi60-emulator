#include "cpu.h"

#include <algorithm>
#include <array>
#include <cstddef>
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

std::vector<uint8_t> read_file(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    require(static_cast<bool>(input), "Cannot open the private firmware fixture");
    const auto size = input.tellg();
    require(size == 0x60000, "This fixture requires the complete 384 KiB M90F394H flash");
    input.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    require(static_cast<bool>(input.read(reinterpret_cast<char *>(bytes.data()), size)),
            "Cannot read the complete private firmware fixture");
    return bytes;
}

uint64_t fingerprint(std::span<const uint8_t> bytes) {
    uint64_t value = 14695981039346656037ULL;
    for (const uint8_t byte: bytes) {
        value = (value ^ byte) * 1099511628211ULL;
    }
    return value;
}

uint16_t peek_word(const cluster::Memory &memory, uint32_t address) {
    return static_cast<uint16_t>(memory.peek(address) | (static_cast<uint16_t>(memory.peek(address + 1)) << 8));
}

uint32_t peek_long(const cluster::Memory &memory, uint32_t address) {
    return static_cast<uint32_t>(peek_word(memory, address)) |
           (static_cast<uint32_t>(peek_word(memory, address + 2)) << 16);
}

size_t rom_offset(const cluster::HardwareProfile &profile, uint32_t address, size_t count) {
    for (const auto &region: profile.flash_regions) {
        if (address >= region.address && address - region.address < region.size &&
            count <= region.size - (address - region.address)) {
            return region.file_offset + address - region.address;
        }
    }
    throw std::runtime_error("Executed font glyph points outside the mapped flash");
}

struct Glyph {
    uint32_t source;
    uint16_t width;
    uint16_t height;
    uint16_t stride;
    int16_t x;
    int16_t y;

    bool operator==(const Glyph &) const = default;
};

// Metadata only: pixels are read from the caller-supplied ROM, never embedded in the test.
constexpr std::array<Glyph, 15> expected_glyphs = {{
    {0xF936C4, 7, 13, 2, 86, 42},  // a
    {0xF93642, 11, 13, 3, 93, 42}, // m
    {0xF93F04, 11, 18, 3, 31, 37}, // --:--
    {0xF93F04, 11, 18, 3, 42, 37},
    {0xF93FCA, 6, 18, 2, 53, 37},
    {0xF93F04, 11, 18, 3, 59, 37},
    {0xF93F04, 11, 18, 3, 70, 37},
    {0xF94276, 11, 18, 3, 32, 12}, // +122
    {0xF9419E, 11, 18, 3, 43, 12},
    {0xF94168, 11, 18, 3, 54, 12},
    {0xF94168, 11, 18, 3, 65, 12},
    {0xF935F0, 6, 13, 2, 79, 17}, // degree sign
    {0xF936F8, 7, 13, 2, 85, 17}, // F
    {0xF936C4, 7, 13, 2, 86, 42}, // repeated am
    {0xF93642, 11, 13, 3, 93, 42},
}};

struct TextPosition {
    uint16_t font;
    int16_t x;
    int16_t y;

    bool operator==(const TextPosition &) const = default;
};

constexpr std::array<TextPosition, 5> expected_text = {{
    {1, 86, 42}, // am
    {3, 31, 37}, // --:--
    {3, 32, 12}, // +122
    {1, 79, 17}, // degree F
    {1, 86, 42}, // repeated am
}};

void reconstruct_glyph(const Glyph &glyph, std::span<const uint8_t> original, const cluster::HardwareProfile &profile,
                       std::vector<uint8_t> &expected) {
    require(glyph.width > 0 && glyph.height > 0 && glyph.stride == (glyph.width * 2 + 7) / 8,
            "Executed font descriptor has invalid 2-bpp dimensions");
    require(glyph.x >= 0 && glyph.y >= 0 && glyph.x + glyph.width <= 128 && glyph.y + glyph.height <= 155,
            "Executed text glyph is outside the native canvas");
    const size_t count = static_cast<size_t>(glyph.stride) * glyph.height;
    const size_t offset = rom_offset(profile, glyph.source, count);
    require(offset <= original.size() && count <= original.size() - offset, "Font glyph exceeds the host ROM bounds");
    // Independent row/MSB 2-bpp decoding and the observed programmable palette, without the LCD decoder.
    constexpr std::array<uint8_t, 4> luminance = {0, 106, 148, 255};
    for (size_t row = 0; row < glyph.height; ++row) {
        for (size_t column = 0; column < glyph.width; ++column) {
            const uint8_t packed = original[offset + row * glyph.stride + column / 4];
            const uint8_t level = static_cast<uint8_t>((packed >> (6 - 2 * (column % 4))) & 3);
            const size_t x = static_cast<size_t>(glyph.x) + column;
            const size_t y = static_cast<size_t>(glyph.y) + row;
            expected[y * 128 + x] = luminance[level];
        }
    }
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: cluster-firmware-can-lcd-tests M90F394H_DUMP [OUTPUT.pgm]\n";
        return 2;
    }
    try {
        const std::filesystem::path path(argv[1]);
        const auto original = read_file(path);
        // FNV-1a identifies this optional private fixture; byte equality below verifies immutability.
        // Its recorded SHA-256 is 5c46be0e17d54a6bf37751730096236fd6ebdef3c69e1f733ee088882a6e9f55.
        constexpr uint64_t fixture_fingerprint = 0x40D450A508B5AD15ULL;
        require(fingerprint(original) == fixture_fingerprint, "This fixture requires the supplied M90F394H flash");

        cluster::Memory memory(cluster::profile_for("M90F394H"));
        memory.load(path);
        cluster::Cpu cpu(memory);
        memory.strict_io = false;
        require(!memory.eeprom.loaded(), "The normal startup fixture must have no external EEPROM");
        require(std::equal(original.begin(), original.end(), memory.firmware().begin(), memory.firmware().end()),
                "Loaded ROM differs from the original host fixture");

        std::vector<uint8_t> expected(128 * 155, 0);
        size_t glyph_count = 0;
        size_t text_count = 0;
        size_t text_renderer_calls = 0;
        size_t symbol_calls = 0;
        size_t aggregate_calls = 0;
        size_t update_calls = 0;
        size_t received_frames = 0;
        for (uint32_t step = 0; step < 3000000; ++step) {
            if (step >= 800000 && step % 10000 == 0) {
                // Deliberate instruction-count lab input, not a measured period or a vehicle ignition preset.
                const auto event = memory.receive_can(1, cluster::CanFrame{0x130, 3, false, false, {4, 0, 0}});
                received_frames += event.status == cluster::CanStatus::RECEIVED ? 1 : 0;
            }
            if (!cpu.run(1)) {
                throw std::runtime_error("Normal firmware startup stopped: " + cpu.stop_reason);
            }

            // An interrupt can replace the pre-step PC. Inspect only the instruction actually executed.
            const auto state = cpu.state();
            const uint16_t frame = (state.ps & 0x20) != 0 ? state.ssp : state.usp;
            if (cpu.last_pc == 0xFE9658) {
                require(state.pc == 0xFE965A, "Glyph capture must follow the executed LINK #0 instruction");
                require(glyph_count < expected_glyphs.size(), "Unexpected additional original-ROM glyph call");
                // LINK #0 has pushed the frame pointer: descriptor/x/y are now at active SP+6/+8/+10.
                const uint16_t descriptor = peek_word(memory, static_cast<uint16_t>(frame + 6));
                require(descriptor == 0x1D2A && peek_word(memory, descriptor + 6) == 2 &&
                            peek_word(memory, descriptor + 12) == 0x1D3C && peek_long(memory, descriptor + 14) == 0,
                        "Executed font descriptor changed its observed 2-bpp raster path");
                const Glyph glyph = {
                    peek_long(memory, descriptor + 8),
                    peek_word(memory, descriptor),
                    peek_word(memory, descriptor + 2),
                    peek_word(memory, descriptor + 4),
                    static_cast<int16_t>(peek_word(memory, static_cast<uint16_t>(frame + 8))),
                    static_cast<int16_t>(peek_word(memory, static_cast<uint16_t>(frame + 10))),
                };
                require(glyph == expected_glyphs[glyph_count], "Original text glyph, position or order changed");
                reconstruct_glyph(glyph, original, memory.profile, expected);
                ++glyph_count;
            } else if (cpu.last_pc == 0xFE39B4) {
                require(state.pc == 0xFE39B6 && text_count < expected_text.size(), "Unexpected text wrapper call");
                const TextPosition position = {
                    peek_word(memory, static_cast<uint16_t>(frame + 8)),
                    static_cast<int16_t>(peek_word(memory, 0x0D70)),
                    static_cast<int16_t>(peek_word(memory, 0x0D72)),
                };
                require(position == expected_text[text_count], "Original clock/temperature text layout changed");
                ++text_count;
            } else if (cpu.last_pc == 0xFE9DD2) {
                ++text_renderer_calls;
            } else if (cpu.last_pc == 0xFE39DB) {
                ++symbol_calls;
            } else if (cpu.last_pc == 0xFD927E) {
                ++aggregate_calls;
            } else if (cpu.last_pc == 0xFE5FC1) {
                ++update_calls;
            }
        }

        require(received_frames > 0 && memory.peek(0x171) == 4, "Synthetic CAN input did not reach firmware state4");
        require(aggregate_calls > 0 && update_calls > 1, "The scheduler did not progress beyond GPIO scanning");
        require(peek_word(memory, 0x1D16) == 2 && peek_word(memory, 0x1D18) == 2 && memory.peek(0x1D22) == 0,
                "Unexpected original startup request flags or display coding branch");
        require(glyph_count == expected_glyphs.size() && text_count == expected_text.size() &&
                    text_renderer_calls == expected_text.size() && symbol_calls == 0,
                "Normal startup did not execute the observed original text-producing paths");
        // Independent nominal periods from the firmware's driver table at F91A32.
        constexpr std::array<uint32_t, 6> ppg_periods = {0x70, 0x1FF, 0x1FF, 0x1FF, 0x1FF, 0x3F0};
        for (size_t pair = 0; pair < memory.ppg.size(); ++pair) {
            const auto &ppg = memory.ppg[pair];
            const auto output = ppg.output(1);
            require((ppg.read_control(1) & 6) == 6 && !ppg.output(0).enabled && !ppg.interrupt_pending(),
                    "Firmware must configure paired PPG with only the odd pin and no PIE");
            if (output.running) {
                require(output.low_ticks + output.high_ticks == ppg_periods[pair] &&
                            output.divider == (pair == 0 || pair == 5 ? 1U : 16U) &&
                            ppg.underflows[0] == ppg.underflows[1] && ppg.underflows[0] > 0,
                        "Executed PPG reloads must reconstruct the original driver's period, clock and paired borrows");
            }
        }
        require(memory.ppg[0].output(1).running && memory.ppg[5].output(1).running,
                "Original startup must activate its two initial PWM outputs");
        for (const auto &controller: memory.lcd.controllers) {
            require((controller.registers[0] & 0x64) == 0x40 && (controller.registers[1] & 0x10) == 0,
                    "LCD is not displaying the observed programmable-palette mode");
            require(controller.registers[12] == 0 && controller.registers[13] == 13 && controller.registers[14] == 18 &&
                        controller.registers[15] == 31,
                    "Original startup gray palette changed");
        }
        const auto actual = memory.lcd.frame();
        require(actual.size() == 19840 && actual == expected,
                "Automatic CPU/CAN/GPIO LCD output differs from independently decoded original ROM glyphs");
        require(std::count_if(actual.begin(), actual.end(), [](uint8_t pixel) { return pixel != 0; }) == 414,
                "Unexpected normal startup LCD pixel count");
        require(!memory.eeprom.loaded() &&
                    std::equal(original.begin(), original.end(), memory.firmware().begin(), memory.firmware().end()) &&
                    fingerprint(memory.firmware()) == fixture_fingerprint && read_file(path) == original,
                "Normal startup changed the ROM, host firmware or external EEPROM attachment");

        if (argc == 3) {
            require(!std::filesystem::exists(argv[2]) || !std::filesystem::equivalent(path, argv[2]),
                    "LCD output must not overwrite the original firmware fixture");
            std::ofstream output(argv[2], std::ios::binary);
            output << "P5\n128 155\n255\n";
            output.write(reinterpret_cast<const char *>(actual.data()), static_cast<std::streamsize>(actual.size()));
            require(static_cast<bool>(output), "Cannot export the normal startup LCD raster");
        }
        std::cout << "Normal CPU/CAN startup: 15 ROM glyphs, 19840 matching pixels, 414 lit; +122 F and --:-- am\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
