#include "assets.h"
#include "bitmap.h"
#include "cpu.h"
#include "f2mc16.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void call_guest(cluster::Memory &memory, f2mc16_device &core, uint32_t address, std::span<const uint16_t> arguments) {
    for (auto argument = arguments.rbegin(); argument != arguments.rend(); ++argument) {
        core.push_16(*argument);
    }
    core.push_16(0xFF);
    core.push_16(0xA100);
    core.m_pcb = address >> 16;
    core.m_pc = address & 0xFFFF;
    for (size_t count = 0; count < 1000000; ++count) {
        if (core.m_pcb == 0xFF && core.m_pc == 0xA100) {
            for (size_t count = 0; count < arguments.size(); ++count) {
                static_cast<void>(core.pull_16());
            }
            return;
        }
        core.m_icount = 100000;
        core.instruction_budget = 1;
        size_t prefixes = 0;
        do {
            core.execute_run();
            require(++prefixes <= 16, "Invalid renderer prefix chain");
        } while (core.m_prefix_valid || core.m_ncc);
        memory.advance(static_cast<uint64_t>(100000 - core.m_icount));
    }
    throw std::runtime_error("Original LCD renderer did not return within its diagnostic instruction limit");
}

void draw_guest_abs(cluster::Memory &memory, const cluster::CpuState &state) {
    // Diagnostic guest calls after normal boot. The ROM and host dump stay unchanged.
    f2mc16_device core{};
    core.m_program = &memory;
    core.m_irq_level = 7;
    core.device_reset();
    core.m_ps = state.ps & ~f2mc16_device::F_I;
    core.m_ssp = state.ssp;
    core.m_usp = state.usp;
    core.m_dtb = state.dtb;
    core.m_adb = state.adb;
    core.m_dpr = state.dpr;
    core.m_acc = state.accumulator;
    // Normal display tasks now select smaller viewports; explicitly select the original upper warning rectangle.
    const std::array<uint16_t, 1> viewport = {0x6356};
    call_guest(memory, core, 0xFE3B03, viewport);
    const std::array<uint16_t, 2> position = {36, 0};
    call_guest(memory, core, 0xFE9B3B, position);
    const std::array<uint16_t, 1> raster_mode = {4};
    call_guest(memory, core, 0xFEB04B, raster_mode);
    const std::array<uint16_t, 4> symbol = {2, 12, 0, 0};
    call_guest(memory, core, 0xFE39DB, symbol);
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "Usage: cluster-firmware-lcd-tests M90F394H_DUMP [OUTPUT.pgm]\n";
        return 2;
    }
    try {
        cluster::Memory memory(cluster::profile_for("M90F394H"));
        memory.load(std::filesystem::path(argv[1]));
        const auto assets = cluster::find_firmware_assets(memory.firmware(), memory.profile);
        const auto asset = std::find_if(assets.begin(), assets.end(), [](const auto &entry) {
            return entry.descriptor_address == 0xFF74D6 && entry.pixel_address == 0xFA8960 && entry.width == 56 &&
                   entry.height == 35 && entry.stride == 14 && entry.bits_per_pixel == 2;
        });
        require(asset != assets.end() && memory.peek(0xFF6D8C) == 0xD2 && memory.peek(0xFF6D8D) == 0x74,
                "This fixture requires the supplied M90F394H firmware layout");
        cluster::Cpu boot(memory);
        memory.strict_io = false;
        for (size_t batch = 0; batch < 25; ++batch) {
            if (!boot.run(100000)) {
                throw std::runtime_error(boot.stop_reason);
            }
        }
        draw_guest_abs(memory, boot.state());

        cluster::BitmapSettings settings;
        settings.offset = asset->file_offset;
        settings.width = 56;
        settings.height = 35;
        settings.stride = 14;
        settings.bits_per_pixel = 2;
        settings.invert = true;
        const auto symbol = cluster::decode_bitmap(memory.firmware(), settings);
        std::vector<uint8_t> expected(128 * 155, 0);
        for (size_t row = 0; row < 35; ++row) {
            for (size_t column = 0; column < 56; ++column) {
                const size_t x = column + 36;
                const size_t y = row + 11;
                const auto &controller = memory.lcd.controllers[x < 64 ? 0 : 1];
                const uint8_t level = symbol.pixels[row * 56 + column];
                expected[y * 128 + x] = static_cast<uint8_t>((controller.registers[0x0C + level] & 31) * 255 / 31);
            }
        }
        const auto actual = memory.lcd.frame();
        if (actual != expected) {
            const auto mismatch = std::mismatch(actual.begin(), actual.end(), expected.begin());
            const auto offset = static_cast<size_t>(mismatch.first - actual.begin());
            std::cerr << "LCD mismatch at " << offset % 128 << ',' << offset / 128
                      << ": actual=" << static_cast<unsigned>(*mismatch.first)
                      << " expected=" << static_cast<unsigned>(*mismatch.second)
                      << " lit=" << std::count_if(actual.begin(), actual.end(), [](auto value) { return value != 0; })
                      << '\n';
        }
        require(actual == expected,
                "Original CPU renderer -> parallel GPIO -> controller GRAM does not match the native ABS bitmap");
        const auto lit = std::count_if(actual.begin(), actual.end(), [](uint8_t pixel) { return pixel != 0; });
        require(lit == 918, "Unexpected ABS pixel count");
        if (argc == 3) {
            const std::filesystem::path destination(argv[2]);
            require(std::filesystem::weakly_canonical(destination) != std::filesystem::weakly_canonical(argv[1]) &&
                        (!std::filesystem::exists(destination) || !std::filesystem::equivalent(destination, argv[1])),
                    "LCD output must not overwrite the firmware fixture");
            std::ofstream output(argv[2], std::ios::binary);
            output << "P5\n128 155\n255\n";
            output.write(reinterpret_cast<const char *>(actual.data()), static_cast<std::streamsize>(actual.size()));
            require(static_cast<bool>(output), "Cannot export LCD diagnostic raster");
        }
        std::cout << "Original renderer: 1960 symbol pixels and the complete 128x155 raster match; 918 lit pixels\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
