#include "cpu.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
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

uint64_t fingerprint(std::span<const uint8_t> bytes) {
    uint64_t value = 14695981039346656037ULL;
    for (const uint8_t byte: bytes) {
        value = (value ^ byte) * 1099511628211ULL;
    }
    return value;
}

void run(cluster::Cpu &cpu, uint32_t instructions) {
    if (!cpu.run(instructions)) {
        throw std::runtime_error(cpu.stop_reason);
    }
}

std::vector<uint8_t> read_response(cluster::Memory &memory, cluster::Cpu &cpu, std::span<const uint8_t> request) {
    require(request.size() > 0 && request.size() <= 6, "This fixture sends only single-frame read requests");
    cluster::CanFrame frame{0x6F1, 8, false, false, {}};
    frame.data.fill(0xFF);
    frame.data[0] = 0x60;
    frame.data[1] = static_cast<uint8_t>(request.size());
    std::copy(request.begin(), request.end(), frame.data.begin() + 2);
    require(memory.receive_can(1, frame).status == cluster::CanStatus::RECEIVED,
            "Diagnostic request must enter the firmware CAN1 mailbox");
    uint64_t cursor = memory.can[1].event_count;
    const uint64_t deadline = memory.elapsed_cycles + 10'000'000;
    uint64_t flow_control_at = 0;
    size_t expected_length = 0;
    uint8_t next_sequence = 1;
    std::vector<uint8_t> response;

    while (memory.elapsed_cycles < deadline) {
        run(cpu, 1000);
        const auto &controller = memory.can[1];
        const uint64_t count = controller.event_count;
        const uint64_t delta = count - cursor;
        require(delta <= controller.events.size(), "Diagnostic capture must not lose CAN events");
        const size_t first = controller.events.size() - static_cast<size_t>(delta);
        for (size_t index = first; index < controller.events.size(); ++index) {
            const auto &event = controller.events[index];
            if (event.status != cluster::CanStatus::TRANSMITTED || event.frame.identifier != 0x660) {
                continue;
            }
            const auto &data = event.frame.data;
            require(event.frame.length == 8 && data[0] == 0xF1,
                    "Firmware diagnostic replies must address the tester in byte zero");
            const uint8_t kind = data[1] >> 4;
            if (kind == 0) {
                require(expected_length == 0 && data[1] > 0 && data[1] <= 6,
                        "Single-frame reply must fit six service bytes");
                return {data.begin() + 2, data.begin() + 2 + data[1]};
            }
            if (kind == 1) {
                require(expected_length == 0, "Only one segmented reply may be active");
                expected_length = (static_cast<size_t>(data[1] & 0x0F) << 8) | data[2];
                require(expected_length > 6 && expected_length <= 0x100,
                        "Coding read reply must have a bounded segmented length");
                response.assign(data.begin() + 3, data.end());
                // Allow the firmware's transmit completion before receiving flow control.
                flow_control_at = memory.elapsed_cycles + 10'000;
            } else if (kind == 2) {
                require(expected_length != 0 && flow_control_at == 0 && (data[1] & 0x0F) == next_sequence,
                        "Consecutive replies must follow flow control and preserve sequence numbers");
                next_sequence = static_cast<uint8_t>((next_sequence + 1) & 0x0F);
                const size_t length = std::min<size_t>(6, expected_length - response.size());
                response.insert(response.end(), data.begin() + 2, data.begin() + 2 + length);
                if (response.size() == expected_length) {
                    return response;
                }
            } else {
                throw std::runtime_error("Unexpected diagnostic reply frame type");
            }
        }
        cursor = count;
        if (flow_control_at != 0 && memory.elapsed_cycles >= flow_control_at) {
            const cluster::CanFrame flow_control{
                0x6F1, 8, false, false, {0x60, 0x30, 0x00, 0x02, 0xFF, 0xFF, 0xFF, 0xFF}};
            require(memory.receive_can(1, flow_control).status == cluster::CanStatus::RECEIVED,
                    "Flow control must enter the actual firmware receive path");
            cursor = memory.can[1].event_count;
            flow_control_at = 0;
        }
    }
    throw std::runtime_error("Firmware diagnostic read timed out");
}

void check_reads(const std::filesystem::path &path, bool attach_synthetic_eeprom) {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.load(path);
    const std::vector<uint8_t> original(memory.firmware().begin(), memory.firmware().end());
    require(fingerprint(original) == 0x40D450A508B5AD15ULL, "This fixture requires the supplied M90F394H flash");
    std::array<uint8_t, 1024> image;
    image.fill(0xFF);
    if (attach_synthetic_eeprom) {
        // Distinct raw data proves the read uses the SPI image, even when boot rejects its checksum.
        for (size_t offset = 0; offset < 18; ++offset) {
            image[0x20 + offset] = static_cast<uint8_t>(0xA0 + offset);
        }
        memory.eeprom.load(image);
    }
    cluster::Cpu cpu(memory);
    memory.strict_io = false;
    memory.can_input.set(1, {0x130, 3, false, false, {0x05, 0x00, 0x00}}, 50'000, memory.elapsed_cycles);
    for (size_t batch = 0; batch < 30; ++batch) {
        run(cpu, 100'000);
    }
    const std::array<uint8_t, 2> index_request = {0x1A, 0x9B};
    require(read_response(memory, cpu, index_request) == std::vector<uint8_t>({0x5A, 0x9B, 0x06}),
            "Normal firmware identification must confirm coding index06 for the matching C06 catalog");
    const std::array<uint8_t, 2> terminal_request = {0x21, 0x0E};
    require(read_response(memory, cpu, terminal_request) == std::vector<uint8_t>({0x61, 0x0E, 0x03}),
            "Normal firmware must report KL_R and KL15 through its diagnostic read handler");
    const uint64_t before_reads = memory.eeprom.reads;
    const std::array<uint8_t, 3> coding_request = {0x22, 0x30, 0x00};
    std::vector<uint8_t> expected = {0x62, 0x30, 0x00};
    expected.insert(expected.end(), image.begin() + 0x20, image.begin() + 0x32);
    require(read_response(memory, cpu, coding_request) == expected,
            "DID3000 must return all18 raw EEPROM bytes through segmented CAN, including its checksum byte");
    require(memory.eeprom.reads >= before_reads + 18, "Coding diagnostics must perform real SPI reads");
    require(memory.rom_writes == 0 && memory.firmware().size() == original.size() &&
                std::equal(original.begin(), original.end(), memory.firmware().begin()),
            "Diagnostic reads must leave the entire firmware unchanged");
    std::cout << (attach_synthetic_eeprom ? "Synthetic EEPROM" : "No EEPROM")
              << ": terminal and segmented DID3000 reads passed\n";
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) {
        std::cerr << "Usage: cluster-firmware-coding-tests M90F394H_DUMP\n";
        return 2;
    }
    try {
        check_reads(argv[1], false);
        check_reads(argv[1], true);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
