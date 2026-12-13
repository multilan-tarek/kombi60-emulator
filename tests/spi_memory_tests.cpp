#include "spi_memory.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void command(cluster::SpiMemory &device, std::span<const uint8_t> bytes) {
    device.select(true);
    for (const uint8_t byte: bytes) {
        device.transfer(byte);
    }
    device.select(false);
}

uint8_t status(cluster::SpiMemory &device) {
    device.select(true);
    device.transfer(0x05);
    const uint8_t result = device.transfer(0);
    device.select(false);
    return result;
}

void check_writes() {
    cluster::SpiMemory device;
    std::array<uint8_t, 1024> original;
    original.fill(0xFF);
    device.load(original);
    const std::array<uint8_t, 1> enable = {0x06};
    const std::array<uint8_t, 1> disable = {0x04};
    const std::array<uint8_t, 6> write = {0x02, 0x00, 0x3F, 0x11, 0x22, 0x33};
    command(device, enable);
    command(device, write);
    device.advance(1'000'000);
    require(std::equal(device.bytes().begin(), device.bytes().end(), original.begin()),
            "Read-only loads must reject SPI writes");
    device.set_writable(true);
    command(device, write);
    device.advance(1'000'000);
    require(device.bytes()[0x3F] == 0xFF, "WRITE without WREN must not change the working image");
    command(device, enable);
    require(status(device) == 2, "WREN must set the write-enable status bit");
    command(device, write);
    require((status(device) & 1) != 0 && device.bytes()[0x3F] == 0xFF,
            "WRITE starts a busy cycle at chip deselection without committing early");
    command(device, write);
    device.advance(99'999);
    require((status(device) & 1) != 0 && device.writes == 0, "Busy writes must not restart or shorten the cycle");
    device.advance(1);
    require(status(device) == 0 && device.writes == 3 && device.bytes()[0x3F] == 0x11 && device.bytes()[0x20] == 0x22 &&
                device.bytes()[0x21] == 0x33 && device.bytes()[0x40] == 0xFF,
            "Page writes must wrap within32 bytes, finish once and clear WEL/WIP");
    require(original[0x3F] == 0xFF, "The caller's loaded image must remain immutable");
    command(device, enable);
    command(device, disable);
    require(status(device) == 0, "WRDI must clear write enable");
    command(device, enable);
    const std::array<uint8_t, 4> protected_write = {0x02, 0x00, 0x1F, 0x00};
    command(device, protected_write);
    const std::array<uint8_t, 5> increment_write = {0x07, 0x00, 0x00, 0x00, 0x00};
    command(device, increment_write);
    device.advance(1'000'000);
    require(
        std::all_of(device.bytes().begin(), device.bytes().begin() + 0x20, [](uint8_t value) { return value == 0xFF; }),
        "Unimplemented incremental registers must remain outside ordinary coding writes");
    device.reset_bus();
    require(device.bytes()[0x3F] == 0x11 && device.writes == 0,
            "MCU bus reset must retain committed external working bytes");
    device.clear();
    require(!device.loaded() && !device.writable, "Disconnect must discard write permission and image");
    device.set_writable(true);
    require(device.loaded() && device.bytes().size() == 1024 && device.bytes()[0x20] == 0xFF,
            "Writing without an input file creates a distinct erased working image");
}

} // namespace

int main() {
    try {
        check_writes();
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
