#include "cpu.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {

constexpr size_t lcd_width = 130;
constexpr size_t lcd_height = 155;
constexpr size_t pixel_count = lcd_width * lcd_height;
constexpr uint64_t instruction_limit = 5'000'000;

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::vector<uint8_t> read_file(const std::filesystem::path &path, size_t expected_size) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    require(static_cast<bool>(input), "Cannot open a private input fixture");
    require(input.tellg() == static_cast<std::streamoff>(expected_size), "Private fixture has an unexpected size");
    input.seekg(0);
    std::vector<uint8_t> bytes(expected_size);
    require(static_cast<bool>(
                input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))),
            "Cannot read a complete private fixture");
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
    throw std::runtime_error("Executed four-bit font source is outside the mapped original flash");
}

struct Rectangle {
    int left = 0;
    int top = 0;
    int right = -1;
    int bottom = -1;
};

struct Glyph {
    Rectangle rectangle;
    uint32_t source = 0;
    uint16_t descriptor = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t stride = 0;
    uint16_t bits_per_pixel = 0;
    uint16_t palette = 0;
    uint32_t draw_callback = 0;
    bool compare = false;
};

void invalidate(const Rectangle &rectangle, std::vector<int> &owners) {
    const int left = std::max(rectangle.left, 0);
    const int top = std::max(rectangle.top, 0);
    const int right = std::min(rectangle.right, static_cast<int>(lcd_width) - 1);
    const int bottom = std::min(rectangle.bottom, static_cast<int>(lcd_height) - 1);
    for (int y = top; y <= bottom; ++y) {
        for (int x = left; x <= right; ++x) {
            owners[static_cast<size_t>(y) * lcd_width + static_cast<size_t>(x)] = -1;
        }
    }
}

void complete_glyph(const Glyph &glyph, std::span<const uint8_t> original, const cluster::HardwareProfile &profile,
                    std::vector<Glyph> &glyphs, std::vector<int> &owners, std::vector<uint8_t> &expected_levels) {
    // Later symbols have their own firmware palette conversion. Exclude their footprint instead of guessing it.
    invalidate(glyph.rectangle, owners);
    if (!glyph.compare) {
        return;
    }
    const size_t offset = rom_offset(profile, glyph.source, static_cast<size_t>(glyph.stride) * glyph.height);
    require(offset <= original.size() && static_cast<size_t>(glyph.stride) * glyph.height <= original.size() - offset,
            "Executed font bitmap exceeds original host-file bounds");
    require(glyphs.size() < static_cast<size_t>(std::numeric_limits<int>::max()), "Too many captured glyphs");
    const int owner = static_cast<int>(glyphs.size());
    glyphs.push_back(glyph);
    // Independent row/MSB four-bit font decoding. No controller RAM layout or LcdGen2 projection is used here.
    for (size_t y = 0; y < glyph.height; ++y) {
        for (size_t x = 0; x < glyph.width; ++x) {
            const int target_x = glyph.rectangle.left + static_cast<int>(x);
            const int target_y = glyph.rectangle.top + static_cast<int>(y);
            if (target_x < 0 || target_x >= static_cast<int>(lcd_width) || target_y < 0 ||
                target_y >= static_cast<int>(lcd_height)) {
                continue;
            }
            const uint8_t packed = original[offset + y * glyph.stride + x / 2];
            const uint8_t level = static_cast<uint8_t>((packed >> (x % 2 == 0 ? 4 : 0)) & 15);
            const size_t target = static_cast<size_t>(target_y) * lcd_width + static_cast<size_t>(target_x);
            expected_levels[target] = level;
            owners[target] = owner;
        }
    }
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 3) {
        std::cerr << "Usage: cluster-firmware-gen2-lcd-tests M90F395H_DUMP EEPROM_BIN\n";
        return 2;
    }
    try {
        const std::filesystem::path flash_path(argv[1]);
        const std::filesystem::path eeprom_path(argv[2]);
        const auto original = read_file(flash_path, 0x80000);
        const auto original_eeprom = read_file(eeprom_path, 1024);
        // Metadata only; SHA256 is 92f88e4c93179747da706d2b90164211aa9f69d0096c48135ecf5436c3461ad8.
        require(fingerprint(original) == 0xEFD392CFA23119EAULL,
                "This optional fixture requires the supplied original M90F395H Gen2 flash");

        cluster::Memory memory(cluster::profile_for("M90F395H"));
        memory.load(std::span<const uint8_t>(original));
        memory.eeprom.load(std::span<const uint8_t>(original_eeprom));
        memory.eeprom.set_writable(false);
        cluster::Cpu cpu(memory);
        memory.strict_io = false;
        require(memory.lcd.hardware_generation == 2 && memory.lcd.width() == lcd_width &&
                    memory.lcd.height() == lcd_height,
                "M90F395H did not select its own 130x155 LCD device");
        require(memory.eeprom.loaded() && !memory.eeprom.writable, "The selected EEPROM must be attached read-only");
        // Laboratory sender period in emulated CPU cycles; not a measured physical vehicle period.
        memory.can_input.set(1, cluster::CanFrame{0x130, 3, false, false, {5, 0, 0}}, 50'000, memory.elapsed_cycles);

        std::vector<Glyph> pending_glyphs;
        std::vector<Glyph> glyphs;
        std::vector<int> owners(pixel_count, -1);
        std::vector<uint8_t> expected_levels(pixel_count, 0);
        size_t bitmap_calls = 0;
        size_t rectangle_calls = 0;
        for (uint64_t step = 0; step < instruction_limit; ++step) {
            if (!cpu.run(1)) {
                throw std::runtime_error("Normal Gen2 CPU/CAN execution stopped: " + cpu.stop_reason);
            }
            // Interrupt entry can change the pre-step PC. Capture only instructions actually executed.
            const auto state = cpu.state();
            const uint16_t stack = (state.ps & 0x20) != 0 ? state.ssp : state.usp;
            if (cpu.last_pc == 0xFCECEC) {
                require(state.pc == 0xFCECEE, "Bitmap capture must follow original LINK #0");
                ++bitmap_calls;
                const uint16_t descriptor = peek_word(memory, static_cast<uint16_t>(stack + 6));
                Glyph glyph;
                glyph.descriptor = descriptor;
                glyph.width = peek_word(memory, descriptor);
                glyph.height = peek_word(memory, descriptor + 2);
                glyph.stride = peek_word(memory, descriptor + 4);
                glyph.bits_per_pixel = peek_word(memory, descriptor + 6);
                glyph.source = peek_long(memory, descriptor + 8);
                glyph.palette = peek_word(memory, descriptor + 12);
                glyph.draw_callback = peek_long(memory, descriptor + 14);
                glyph.rectangle.left = static_cast<int16_t>(peek_word(memory, static_cast<uint16_t>(stack + 8)));
                glyph.rectangle.top = static_cast<int16_t>(peek_word(memory, static_cast<uint16_t>(stack + 10)));
                glyph.rectangle.right = glyph.rectangle.left + glyph.width - 1;
                glyph.rectangle.bottom = glyph.rectangle.top + glyph.height - 1;
                if (glyph.bits_per_pixel == 4 && glyph.draw_callback == 0) {
                    require(glyph.width > 0 && glyph.height > 0 && glyph.width <= lcd_width &&
                                glyph.height <= lcd_height && glyph.stride == (glyph.width + 1) / 2,
                            "Executed four-bit font descriptor has unexpected dimensions or packing");
                    static_cast<void>(
                        rom_offset(memory.profile, glyph.source, static_cast<size_t>(glyph.stride) * glyph.height));
                    glyph.compare = true;
                }
                // Snapshot the descriptor now: later characters reuse and overwrite the same guest scratch structure.
                pending_glyphs.push_back(glyph);
            } else if (cpu.last_pc == 0xFCED3A) {
                require(!pending_glyphs.empty(), "Original bitmap return has no captured call");
                const auto glyph = pending_glyphs.back();
                pending_glyphs.pop_back();
                complete_glyph(glyph, original, memory.profile, glyphs, owners, expected_levels);
            } else if ((cpu.last_pc == 0xFCEDCA || cpu.last_pc == 0xFCFC7B) && pending_glyphs.empty()) {
                const uint16_t first_argument = static_cast<uint16_t>(stack + (cpu.last_pc == 0xFCFC7B ? 14 : 6));
                const Rectangle rectangle = {
                    static_cast<int16_t>(peek_word(memory, first_argument)),
                    static_cast<int16_t>(peek_word(memory, static_cast<uint16_t>(first_argument + 2))),
                    static_cast<int16_t>(peek_word(memory, static_cast<uint16_t>(first_argument + 4))),
                    static_cast<int16_t>(peek_word(memory, static_cast<uint16_t>(first_argument + 6))),
                };
                // A later original fill/clear invalidates earlier font expectations, including when values are retained
                // in RAM.
                invalidate(rectangle, owners);
                ++rectangle_calls;
            }
        }

        require(memory.peek(0x171) == 4 && memory.can_input.repeats[1].emitted > 0 && memory.peek(0x31A) == 5 &&
                    memory.peek(0x31B) == 0 && memory.peek(0x31C) == 0,
                "The real CAN receive path did not bring the Gen2 application to its normal On state");
        require(memory.lcd.width() == lcd_width && memory.lcd.height() == lcd_height && memory.lcd.enabled() != 0 &&
                    memory.lcd.command_writes > 0 && memory.lcd.data_writes > 0,
                "Original firmware did not enable and write its Gen2 LCD device");
        const auto actual = memory.lcd.frame();
        require(actual.size() == pixel_count, "Gen2 LCD raster must contain 20150 native pixels");
        require(memory.lcd.gen2.registers[15] == 1, "Original Gen2 display-enable register is not On");

        std::vector<size_t> visible_pixels(glyphs.size(), 0);
        size_t compared_pixels = 0;
        size_t nonzero_pixels = 0;
        for (size_t index = 0; index < pixel_count; ++index) {
            if (owners[index] < 0) {
                continue;
            }
            const auto &glyph = glyphs[static_cast<size_t>(owners[index])];
            const uint8_t palette = memory.lcd.gen2.registers[16 + expected_levels[index]];
            require(palette <= 31, "Gen2 gray palette exceeds the original firmware's five-bit range");
            const uint8_t expected = static_cast<uint8_t>(static_cast<unsigned>(palette) * 255 / 31);
            if (actual[index] != expected) {
                std::ostringstream error;
                error << "Original Gen2 font pixel mismatch at (" << index % lcd_width << ',' << index / lcd_width
                      << "), descriptor 0x" << std::hex << glyph.descriptor << ", source 0x" << glyph.source << std::dec
                      << ": expected " << unsigned(expected) << ", received " << unsigned(actual[index]);
                throw std::runtime_error(error.str());
            }
            ++visible_pixels[static_cast<size_t>(owners[index])];
            ++compared_pixels;
            nonzero_pixels += expected != 0 ? 1 : 0;
        }
        size_t complete_glyphs = 0;
        for (size_t index = 0; index < glyphs.size(); ++index) {
            complete_glyphs +=
                visible_pixels[index] == static_cast<size_t>(glyphs[index].width) * glyphs[index].height ? 1 : 0;
        }
        require(complete_glyphs >= 10 && compared_pixels >= 1000 && nonzero_pixels >= 100,
                "This EEPROM/startup did not leave at least 10 complete four-bit glyphs and 1000 comparable pixels "
                "within 5M instructions");
        require(!memory.eeprom.writable && memory.eeprom.writes == 0 && memory.rom_writes == 0 &&
                    std::equal(original.begin(), original.end(), memory.firmware().begin(), memory.firmware().end()) &&
                    std::equal(original_eeprom.begin(), original_eeprom.end(), memory.eeprom.bytes().begin(),
                               memory.eeprom.bytes().end()) &&
                    read_file(flash_path, original.size()) == original &&
                    read_file(eeprom_path, original_eeprom.size()) == original_eeprom,
                "Normal LCD execution changed its original flash, read-only EEPROM or input files");

        std::cout << "Normal Gen2 CPU/CAN LCD: " << complete_glyphs << " complete ROM glyphs, " << compared_pixels
                  << " matching pixels, " << nonzero_pixels << " nonzero; " << bitmap_calls << " bitmap calls, "
                  << rectangle_calls << " outer fills/clears; 130x155, read-only EEPROM, unchanged inputs\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
