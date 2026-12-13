#include "api.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void receive(EmuHandle *handle, uint32_t flags = 0) {
    const std::array<uint8_t, 3> data = {4, 0, 0};
    std::array<uint32_t, 2> result{};
    require(emu_can_receive(handle, 1, 0x130, flags, data.data(), data.size(), result.data(), result.size()) == 0,
            "Inject a valid raw frame through the C API");
    require(result[0] == 2, "An uninitialized CAN controller must report a halted reception attempt");
}

void test_can_event_cursor() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(0), emu_destroy);
    require(handle != nullptr && emu_api_version() == 17, "Create the current native API");
    auto *emu = handle.get();
    require(emu_can_event_count(emu, 1) == 0, "Event numbering starts at zero");
    receive(emu);
    receive(emu, 3);
    receive(emu);
    require(emu_can_event_count(emu, 1) == 3 && emu_can_event_count(emu, 0) == 0,
            "Event counts distinguish identical frames at the same cycle and remain controller-local");
    std::array<uint64_t, 31> output;
    std::array<uint64_t, 4> metadata;
    output.fill(0xA5);
    metadata.fill(0xA5);
    require(emu_can_events_since(emu, 1, 0, output.data(), 15, metadata.data(), 3) == 1 && metadata[0] == 1 &&
                metadata[1] == 0 && metadata[2] == 0 && metadata[3] == 0xA5 && output[15] == 0xA5,
            "A partial query must advance only to its copied event and preserve buffer guards");
    require(output[0] == 1 && output[1] == 0 && output[2] == 0x130 && output[3] == 3 && output[5] == 2 &&
                output[7] == 4,
            "Chronological records must contain sequence, cycle, identifier, DLC, status and raw data");
    require(emu_can_events_since(emu, 1, 1, output.data(), 30, metadata.data(), 3) == 2 && output[0] == 2 &&
                output[4] == 3 && output[15] == 3 && metadata[0] == 3 && output[30] == 0xA5,
            "Subsequent records must preserve extended/remote flags and not repeat the prior event");
    require(emu_can_events_since(emu, 1, 3, output.data(), 30, metadata.data(), 3) == 0 && metadata[0] == 3,
            "Repeated polling without new events must return no duplicate transmissions");
    require(emu_can_events_since(emu, 1, 0, nullptr, 0, metadata.data(), 3) == 0 && metadata[0] == 3,
            "A metadata-only query must snapshot the current boundary without replaying history");
    output.fill(0xA5);
    require(emu_can_events_since(emu, 1, 0, output.data(), 14, metadata.data(), 3) == 0 && metadata[0] == 0 &&
                std::all_of(output.begin(), output.end(), [](auto value) { return value == 0xA5; }),
            "An undersized record buffer must neither write nor advance the caller's cursor");
    metadata.fill(0xA5);
    require(emu_can_events_since(emu, 1, 0, output.data(), 15, metadata.data(), 2) == 0 && metadata[0] == 0xA5 &&
                emu_can_events_since(nullptr, 1, 0, output.data(), 15, metadata.data(), 3) == 0 &&
                emu_can_events_since(emu, 2, 0, output.data(), 15, metadata.data(), 3) == 0 &&
                emu_can_events_since(emu, 1, 0, nullptr, 15, metadata.data(), 3) == 0,
            "Invalid handles, units, metadata and data buffers must fail without accessing memory");
    require(emu_reset(emu) == 0 && emu_can_event_count(emu, 1) == 0, "Power-on reset must clear the event timeline");
    require(emu_can_events_since(emu, 1, 3, output.data(), 15, metadata.data(), 3) == 0 && metadata[0] == 0 &&
                metadata[2] == 1,
            "A stale cursor beyond the reset timeline must be reported and rebased");
    for (size_t index = 0; index < 65538; ++index) {
        receive(emu);
    }
    require(emu_can_events_since(emu, 1, 0, output.data(), 30, metadata.data(), 3) == 2 && output[0] == 3 &&
                output[15] == 4 && metadata[0] == 4 && metadata[1] == 2,
            "History overrun must report the exact missing prefix and resume from the oldest retained event");
    std::array<uint64_t, 20> before{};
    std::array<uint64_t, 20> after{};
    require(emu_state(emu, before.data(), before.size()) == 0, "Read the paused CPU state");
    emu_can_events_since(emu, 1, 65538, output.data(), 30, metadata.data(), 3);
    emu_can_event_count(emu, 1);
    require(emu_state(emu, after.data(), after.size()) == 0 && before == after,
            "CAN history inspection must leave CPU and peripheral activity unchanged");
}

void test_ppg_snapshot_bounds() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(0), emu_destroy);
    require(handle != nullptr, "Create a snapshot fixture");
    std::array<uint64_t, 22> values;
    values.fill(0xA5);
    require(emu_ppg_state(handle.get(), 0, values.data(), 20) == -1 && values[0] == 0xA5 &&
                emu_ppg_state(nullptr, 0, values.data(), 21) == -1 &&
                emu_ppg_state(handle.get(), 6, values.data(), 21) == -1 &&
                emu_ppg_state(handle.get(), 0, nullptr, 21) == -1,
            "Invalid PPG snapshots must reject bad handles, pairs and buffers without writing");
    std::array<uint64_t, 20> before{};
    std::array<uint64_t, 20> after{};
    require(emu_state(handle.get(), before.data(), before.size()) == 0, "Read the paused CPU");
    for (uint32_t pair = 0; pair < 6; ++pair) {
        require(emu_ppg_state(handle.get(), pair, values.data(), 21) == 0 && values[0] == 1 && values[1] == 1 &&
                    values[5] == 0 && values[6] == 0 && values[19] == 0 && values[21] == 0xA5,
                "A bounded PPG snapshot must retain its guard and report disabled reset outputs");
    }
    require(emu_state(handle.get(), after.data(), after.size()) == 0 && before == after,
            "PPG inspection must not advance the guest or create bus events");
}

void test_serial_output_snapshot_bounds() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(0), emu_destroy);
    require(handle != nullptr, "Create a serial-output snapshot fixture");
    std::array<uint64_t, 10> values;
    values.fill(0xA5);
    require(emu_serial_output_state(handle.get(), values.data(), 8) == -1 && values[0] == 0xA5 &&
                emu_serial_output_state(nullptr, values.data(), 9) == -1 &&
                emu_serial_output_state(handle.get(), nullptr, 9) == -1,
            "Serial output snapshots must reject invalid buffers before writing");
    require(emu_serial_output_state(handle.get(), values.data(), 9) == 0 && values[9] == 0xA5 &&
                std::all_of(values.begin(), values.begin() + 9, [](auto value) { return value == 0; }),
            "The reset output snapshot must retain its guard and report no invented output frame");
}

void test_button_api() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(0), emu_destroy);
    require(handle != nullptr, "Create a button fixture");
    std::array<uint64_t, 8> values;
    values.fill(0xA5);
    require(emu_button(nullptr, 0, 1) == -1 && emu_button(handle.get(), 3, 1) == -1 &&
                emu_button(handle.get(), 0, 2) == -1 && emu_button_state(handle.get(), values.data(), 6) == -1 &&
                values[0] == 0xA5 && emu_button_state(nullptr, values.data(), 7) == -1 &&
                emu_button_state(handle.get(), nullptr, 7) == -1,
            "Button API must reject invalid inputs and bounds before mutation");
    require(emu_button(handle.get(), 0, 1) == 0 && emu_button(handle.get(), 1, 1) == 0 &&
                emu_button_state(handle.get(), values.data(), 7) == 0 && values[0] == 1 && values[1] == 1 &&
                values[2] == 0 && values[3] == 1 && values[5] == 0 && values[7] == 0xA5,
            "A bounded switch snapshot must report input levels without executing a frame or overwriting its guard");
}

void test_lcd_controller_snapshot_bounds() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(0), emu_destroy);
    require(handle != nullptr, "Create an LCD snapshot fixture");
    std::array<uint64_t, 25> values;
    values.fill(0xA5);
    require(emu_lcd_controller_state(handle.get(), 0, values.data(), 23) == -1 && values[0] == 0xA5 &&
                emu_lcd_controller_state(nullptr, 0, values.data(), 24) == -1 &&
                emu_lcd_controller_state(handle.get(), 2, values.data(), 24) == -1 &&
                emu_lcd_controller_state(handle.get(), 0, nullptr, 24) == -1,
            "Invalid LCD snapshots must reject bad handles, units and buffers without writing");
    std::array<uint64_t, 20> before{};
    std::array<uint64_t, 20> after{};
    require(emu_state(handle.get(), before.data(), before.size()) == 0, "Read the paused CPU");
    for (uint32_t unit = 0; unit < 2; ++unit) {
        require(emu_lcd_controller_state(handle.get(), unit, values.data(), 24) == 0 && values[0] == 0 &&
                    values[18] == 0 && values[19] == 0 && values[20] == 0 && values[21] == 0xFF && values[22] == 100 &&
                    values[23] == 0 && values[24] == 0xA5,
                "LCD snapshots must report reset counters, duty100 and an undriven bus without touching the guard");
    }
    require(emu_state(handle.get(), after.data(), after.size()) == 0 && before == after,
            "LCD snapshots must leave the CPU, bus counters and peripheral activity unchanged");
}

void test_source_api_bounds() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(0), emu_destroy);
    auto *emu = handle.get();
    const std::array<uint8_t, 6> payload{138, 138, 0x20, 201, 0, 0};
    std::array<uint64_t, 19> values;
    values.fill(0xA5);
    require(emu_can_source(nullptr, 1, 0, 0x1D0, 0, payload.data(), 6, 1000, 100) == -1 &&
                emu_can_source(emu, 2, 0, 0x1D0, 0, payload.data(), 6, 1000, 100) == -1 &&
                emu_can_source(emu, 1, 16, 0x1D0, 0, payload.data(), 6, 1000, 100) == -1 &&
                emu_can_source(emu, 1, 0, 0x1D0, 8, payload.data(), 6, 1000, 100) == -1 &&
                emu_can_source(emu, 1, 0, 0x1D0, 0, nullptr, 6, 1000, 100) == -1,
            "New source API rejects invalid handles, controllers, indices, flags and buffers");
    require(emu_can_source(emu, 1, 0, 0x1D0, 0, payload.data(), 6, 1000, 100) == 0 &&
                emu_can_source_counter(emu, 1, 0, 0, 4, 0xFFFF, 250, 65535) == 0,
            "A valid phased source accepts a cumulative volume counter");
    require(emu_can_source_state(emu, 1, 0, values.data(), 17) == -1 && values[0] == 0xA5 &&
                emu_can_source_state(nullptr, 1, 0, values.data(), 18) == -1 &&
                emu_can_source_state(emu, 1, 16, values.data(), 18) == -1 &&
                emu_can_source_state(emu, 1, 0, nullptr, 18) == -1,
            "Source snapshots validate all boundaries before writing");
    std::array<uint64_t, 20> before{}, after{};
    emu_state(emu, before.data(), before.size());
    require(emu_can_source_state(emu, 1, 0, values.data(), 18) == 0 && values[0] == 1 && values[1] == 0x1D0 &&
                values[5] == 100 && values[18] == 0xA5,
            "Source snapshot exposes its phase and preserves its trailing guard");
    require(emu_can_source_counter(emu, 1, 0, 2, 4, 0xFFFF, 250, 65535) == -1 &&
                emu_can_source_counter(emu, 1, 0, 0, 7, 0xFFFF, 250, 65535) == -1 &&
                emu_can_source_stop(emu, 2, 0) == -1 && emu_can_source_stop(nullptr, 1, 0) == -1,
            "Counter and stop APIs reject out-of-range arguments");
    emu_state(emu, after.data(), after.size());
    require(before == after, "Configuring and inspecting sources does not execute the CPU");
    require(emu_can_source_counter_fraction(emu, 1, 0, 0, 4, 0xFFFF, 600 * 23587, 360000, 65536) == 0 &&
                emu_can_source_counter_fraction(emu, 1, 0, 0, 4, 0xFFFF, 1, 0, 65536) == -1 &&
                emu_can_source_counter_fraction(nullptr, 1, 0, 0, 4, 0xFFFF, 1, 2, 65536) == -1,
            "Fractional source API validates denominator and handle");
    require(emu_can_source_stop(emu, 1, 0) == 0 && emu_can_source_state(emu, 1, 0, values.data(), 18) == 0 &&
                values[0] == 0,
            "A single source can be stopped without resetting the core");
}

void test_eeprom_working_copy_api() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(0), emu_destroy);
    auto *emu = handle.get();
    std::array<uint8_t, 1025> bytes;
    bytes.fill(0xA5);
    std::array<uint64_t, 20> before{}, after{};
    emu_state(emu, before.data(), before.size());
    require(emu_eeprom_writable(nullptr, 1) == -1 && emu_eeprom_writable(emu, 2) == -1 &&
                emu_eeprom_copy(emu, bytes.data(), 1024) == -1 && bytes[0] == 0xA5,
            "Invalid or absent EEPROM requests must preserve caller memory");
    require(emu_eeprom_writable(emu, 1) == 0 && emu_eeprom_copy(emu, bytes.data(), 1024) == 0 && bytes[0] == 0xFF &&
                bytes[1023] == 0xFF && bytes[1024] == 0xA5,
            "Write permission creates an erased working image and snapshots respect bounds");
    std::array<uint64_t, 6> eeprom_state{};
    eeprom_state.fill(0xA5);
    require(emu_eeprom_state(emu, eeprom_state.data(), 4) == 0 && eeprom_state[4] == 0xA5,
            "Legacy EEPROM state reads retain their four-entry boundary");
    require(emu_eeprom_state(emu, eeprom_state.data(), 5) == 0 && eeprom_state[4] == 1 && eeprom_state[5] == 0xA5,
            "Extended EEPROM state exposes actual writability without overrunning the caller");
    bytes.fill(0xA5);
    require(emu_eeprom_copy(nullptr, bytes.data(), 1024) == -1 && emu_eeprom_copy(emu, nullptr, 1024) == -1 &&
                emu_eeprom_copy(emu, bytes.data(), 1023) == -1 && emu_eeprom_copy(emu, bytes.data(), 1025) == -1 &&
                bytes[0] == 0xA5 && emu_eeprom_writable(emu, 0) == 0,
            "EEPROM snapshots reject null buffers and incorrect lengths without partial writes");
    require(emu_eeprom_state(emu, eeprom_state.data(), 5) == 0 && eeprom_state[4] == 0,
            "Disabling EEPROM writes is visible without bus access");
    emu_state(emu, after.data(), after.size());
    require(before == after, "EEPROM configuration and inspection must not execute the CPU or the SPI bus");
}

void test_gen2_display_bounds() {
    std::unique_ptr<EmuHandle, decltype(&emu_destroy)> handle(emu_create(1), emu_destroy);
    require(handle != nullptr && emu_create(2) == nullptr, "Gen2 must be available while HA remains disabled");
    std::array<uint64_t, 8> values;
    values.fill(0xA5);
    require(emu_lcd_frame(handle.get(), nullptr, 0, values.data(), 7) == 0 && values[0] == 130 && values[1] == 155 &&
                values[7] == 0xA5,
            "A geometry query must expose the current profile raster with bounded metadata");
    std::vector<uint8_t> pixels(130 * 155 + 1, 0xA5);
    values.fill(0xA5);
    require(emu_lcd_frame(handle.get(), pixels.data(), 130 * 155 - 1, values.data(), 7) == -1 && pixels[0] == 0xA5 &&
                values[0] == 0xA5 && emu_lcd_frame(handle.get(), nullptr, 1, values.data(), 7) == -1 &&
                emu_lcd_frame(nullptr, nullptr, 0, values.data(), 7) == -1,
            "Invalid or Gen1-sized buffers must not be partially overwritten by Gen2 output");
    require(emu_lcd_frame(handle.get(), pixels.data(), 130 * 155, values.data(), 7) == 0 && pixels[130 * 155] == 0xA5 &&
                pixels[0] == 0 && values[7] == 0xA5,
            "Gen2 frame copy must fill only its declared pixel area");
    std::array<uint64_t, 39> controller;
    controller.fill(0xA5);
    require(emu_lcd_controller_state(handle.get(), 0, controller.data(), 37) == -1 && controller[0] == 0xA5 &&
                emu_lcd_controller_state(handle.get(), 1, controller.data(), 38) == -1 &&
                emu_lcd_controller_state(handle.get(), 0, controller.data(), 38) == 0 && controller[38] == 0xA5 &&
                controller[35] == 0xFF && controller[36] == 160,
            "The single Gen2 controller snapshot requires its complete 32-register layout");
    require(emu_source_size(handle.get(), 1) == 0x7800, "The native RAM source must contain all split regions");
}

} // namespace

int main() {
    try {
        test_gen2_display_bounds();
        test_can_event_cursor();
        test_ppg_snapshot_bounds();
        test_lcd_controller_snapshot_bounds();
        test_serial_output_snapshot_bounds();
        test_button_api();
        test_source_api_bounds();
        test_eeprom_working_copy_api();
        std::cout << "Native CAN event cursors, bounds, reset and overrun checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
