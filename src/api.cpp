#include "api.h"

#include "bitmap.h"
#include "assets.h"
#include "cpu.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <new>
#include <string>
#include <vector>

struct EmuHandle {
    explicit EmuHandle(const cluster::HardwareProfile &profile) : memory(profile), cpu(memory) {}

    cluster::Memory memory;
    cluster::Cpu cpu;
    std::string error;
    std::vector<cluster::FirmwareAsset> assets;
};

uint32_t emu_api_version() {
    return 17;
}

EmuHandle *emu_create(uint32_t profile_index) {
    if (profile_index >= cluster::HARDWARE_PROFILES.size()) {
        return nullptr;
    }
    try {
        return new EmuHandle(cluster::HARDWARE_PROFILES[profile_index]);
    } catch (...) {
        return nullptr;
    }
}

void emu_destroy(EmuHandle *handle) {
    delete handle;
}

const char *emu_error(const EmuHandle *handle) {
    return handle ? handle->error.c_str() : "Invalid emulator handle";
}

int emu_load(EmuHandle *handle, const char *path) {
    if (!handle || !path) {
        return -1;
    }
    try {
        handle->memory.load(std::filesystem::path(path));
        handle->cpu.reset();
        handle->assets = cluster::find_firmware_assets(handle->memory.firmware(), handle->memory.profile);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_reset(EmuHandle *handle) {
    if (!handle) {
        return -1;
    }
    try {
        handle->cpu.reset();
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_eeprom_load(EmuHandle *handle, const char *path) {
    if (!handle) {
        return -1;
    }
    try {
        if (path) {
            handle->memory.eeprom.load(std::filesystem::path(path));
        } else {
            handle->memory.eeprom.clear();
        }
        handle->cpu.reset();
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_eeprom_state(const EmuHandle *handle, uint64_t *values, size_t count) {
    if (!handle || !values || count < 4) {
        return -1;
    }
    const auto &eeprom = handle->memory.eeprom;
    values[0] = eeprom.loaded();
    values[1] = eeprom.reads;
    values[2] = eeprom.unsupported_commands;
    values[3] = eeprom.blocked_writes;
    if (count >= 5) {
        values[4] = eeprom.writable;
    }
    return 0;
}

int emu_eeprom_writable(EmuHandle *handle, uint32_t enabled) {
    if (!handle || enabled > 1) {
        return -1;
    }
    try {
        handle->memory.eeprom.set_writable(enabled != 0);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_eeprom_copy(const EmuHandle *handle, uint8_t *bytes, size_t count) {
    if (!handle || !bytes || count != 1024 || !handle->memory.eeprom.loaded()) {
        return -1;
    }
    const auto source = handle->memory.eeprom.bytes();
    std::copy(source.begin(), source.end(), bytes);
    return 0;
}

int emu_run(EmuHandle *handle, uint32_t instructions, int exploratory_io) {
    if (!handle) {
        return -1;
    }
    try {
        handle->memory.strict_io = exploratory_io == 0;
        const bool success = handle->cpu.run(instructions);
        handle->error = handle->cpu.stop_reason;
        return success ? 1 : 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_state(const EmuHandle *handle, uint64_t *values, size_t count) {
    if (!handle || !values || count < 20) {
        return -1;
    }
    const auto state = handle->cpu.state();
    const std::array<uint64_t, 20> snapshot = {state.pc,
                                               state.accumulator,
                                               state.ps,
                                               state.ssp,
                                               state.usp,
                                               state.dtb,
                                               state.adb,
                                               state.dpr,
                                               state.instructions,
                                               state.cycles,
                                               handle->memory.io_reads,
                                               handle->memory.io_writes,
                                               handle->memory.rom_writes,
                                               handle->cpu.last_pc,
                                               handle->memory.software_resets,
                                               handle->memory.interrupts,
                                               handle->memory.ei2os_transfers,
                                               handle->memory.serial_bytes,
                                               handle->memory.reload_timers[0].underflows,
                                               handle->memory.reload_timers[1].underflows};
    std::copy(snapshot.begin(), snapshot.end(), values);
    return 0;
}

uint32_t emu_disassemble(EmuHandle *handle, uint32_t address, char *text, size_t capacity) {
    if (!handle || !text || capacity == 0) {
        return 0;
    }
    try {
        const auto instruction = handle->cpu.disassemble(address);
        std::snprintf(text, capacity, "%s", instruction.text.c_str());
        return instruction.size;
    } catch (const std::exception &error) {
        handle->error = error.what();
        text[0] = 0;
        return 0;
    }
}

int emu_read_memory(const EmuHandle *handle, uint32_t address, uint8_t *bytes, size_t count) {
    if (!handle || !bytes || address > 0xFFFFFF || count > 0x10000 || count > 0x1000000 - address) {
        return -1;
    }
    for (size_t index = 0; index < count; ++index) {
        bytes[index] = handle->memory.peek(address + static_cast<uint32_t>(index));
    }
    return 0;
}

int emu_can_receive(EmuHandle *handle, uint32_t unit, uint32_t identifier, uint32_t flags, const uint8_t *data,
                    size_t length, uint32_t *result, size_t capacity) {
    if (!handle || !result || capacity < 2 || length > 8 || (!data && length != 0) || flags > 3) {
        return -1;
    }
    try {
        cluster::CanFrame frame;
        frame.identifier = identifier;
        frame.length = static_cast<uint8_t>(length);
        frame.extended = (flags & 1) != 0;
        frame.remote = (flags & 2) != 0;
        if (length != 0) {
            std::copy_n(data, length, frame.data.begin());
        }
        const auto event = handle->memory.receive_can(unit, frame);
        result[0] = static_cast<uint32_t>(event.status);
        result[1] = event.buffer;
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_can_repeat(EmuHandle *handle, uint32_t unit, uint32_t identifier, uint32_t flags, const uint8_t *data,
                   size_t length, uint64_t interval) {
    if (!handle || length > 8 || (!data && length != 0) || flags > 3) {
        return -1;
    }
    try {
        cluster::CanFrame frame;
        frame.identifier = identifier;
        frame.length = static_cast<uint8_t>(length);
        frame.extended = (flags & 1) != 0;
        frame.remote = (flags & 2) != 0;
        if (length != 0) {
            std::copy_n(data, length, frame.data.begin());
        }
        handle->memory.can_input.set(unit, frame, interval, handle->memory.elapsed_cycles);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_can_repeat_stop(EmuHandle *handle, uint32_t unit) {
    if (!handle) {
        return -1;
    }
    try {
        handle->memory.can_input.stop(unit);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_can_repeat_state(const EmuHandle *handle, uint32_t unit, uint64_t *values, size_t count) {
    if (!handle || unit > 1 || !values || count < 16) {
        return -1;
    }
    const auto &repeat = handle->memory.can_input.repeats[unit];
    values[0] = repeat.enabled;
    values[1] = repeat.frame.identifier;
    values[2] = repeat.frame.length;
    values[3] = repeat.frame.extended | (repeat.frame.remote << 1);
    values[4] = repeat.interval;
    values[5] = repeat.next_cycle;
    values[6] = repeat.emitted;
    values[7] = repeat.skipped;
    std::copy(repeat.frame.data.begin(), repeat.frame.data.end(), values + 8);
    return 0;
}

int emu_can_source(EmuHandle *handle, uint32_t unit, uint32_t source, uint32_t identifier, uint32_t flags,
                   const uint8_t *data, size_t length, uint64_t interval, uint64_t delay) {
    if (!handle || length > 8 || (!data && length != 0) || flags > 7) {
        return -1;
    }
    try {
        cluster::CanFrame frame;
        frame.identifier = identifier;
        frame.length = static_cast<uint8_t>(length);
        frame.extended = (flags & 1) != 0;
        frame.remote = (flags & 2) != 0;
        if (length != 0) {
            std::copy_n(data, length, frame.data.begin());
        }
        handle->memory.can_input.set_source(unit, source, frame, interval, handle->memory.elapsed_cycles, delay,
                                            (flags & 4) != 0);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_can_source_stop(EmuHandle *handle, uint32_t unit, uint32_t source) {
    if (!handle) {
        return -1;
    }
    try {
        handle->memory.can_input.stop_source(unit, source);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_can_source_counter(EmuHandle *handle, uint32_t unit, uint32_t source, uint32_t counter, uint32_t offset,
                           uint32_t mask, uint32_t step, uint32_t modulus) {
    if (!handle) {
        return -1;
    }
    try {
        handle->memory.can_input.set_counter(unit, source, counter, offset, mask, step, modulus);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_can_source_counter_fraction(EmuHandle *handle, uint32_t unit, uint32_t source, uint32_t counter,
                                    uint32_t offset, uint32_t mask, uint32_t numerator, uint32_t denominator,
                                    uint32_t modulus) {
    if (!handle) {
        return -1;
    }
    try {
        handle->memory.can_input.set_counter_fraction(unit, source, counter, offset, mask, numerator, denominator,
                                                      modulus);
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_can_source_state(const EmuHandle *handle, uint32_t unit, uint32_t source, uint64_t *values, size_t count) {
    if (!handle || unit > 1 || source >= cluster::CanInput::max_sources || !values || count < 18) {
        return -1;
    }
    const auto &input = handle->memory.can_input.sources[unit][source];
    const auto &repeat = input.repeat;
    values[0] = repeat.enabled;
    values[1] = repeat.frame.identifier;
    values[2] = repeat.frame.length;
    values[3] = repeat.frame.extended | (repeat.frame.remote << 1) | (input.stop_on_receive << 2);
    values[4] = repeat.interval;
    values[5] = repeat.next_cycle;
    values[6] = repeat.emitted;
    values[7] = repeat.skipped;
    std::copy(repeat.frame.data.begin(), repeat.frame.data.end(), values + 8);
    values[16] = input.accepted;
    values[17] = static_cast<uint8_t>(input.last_status);
    return 0;
}

size_t emu_can_events(const EmuHandle *handle, uint32_t unit, uint64_t *values, size_t capacity) {
    if (!handle || unit > 1 || !values) {
        return 0;
    }
    const auto &events = handle->memory.can[unit].events;
    const size_t count = std::min(capacity / 14, events.size());
    for (size_t index = 0; index < count; ++index) {
        const auto &event = events[events.size() - index - 1];
        uint64_t *output = values + index * 14;
        output[0] = event.cycles;
        output[1] = event.frame.identifier;
        output[2] = event.frame.length;
        output[3] = event.frame.extended | (event.frame.remote << 1);
        output[4] = static_cast<uint8_t>(event.status);
        output[5] = event.buffer;
        std::copy(event.frame.data.begin(), event.frame.data.end(), output + 6);
    }
    return count;
}

uint64_t emu_can_event_count(const EmuHandle *handle, uint32_t unit) {
    return handle && unit < 2 ? handle->memory.can[unit].event_count : 0;
}

size_t emu_can_events_since(const EmuHandle *handle, uint32_t unit, uint64_t after, uint64_t *values, size_t capacity,
                            uint64_t *metadata, size_t count) {
    if (!handle || unit > 1 || !metadata || count < 3 || (capacity != 0 && !values)) {
        return 0;
    }
    const auto &controller = handle->memory.can[unit];
    const auto total = controller.event_count;
    metadata[0] = after;
    metadata[1] = 0;
    metadata[2] = after > total;
    if (capacity == 0) {
        metadata[0] = total;
        return 0;
    }
    if (capacity < 15) {
        return 0;
    }
    if (after > total) {
        after = 0;
    }
    const auto retained = static_cast<uint64_t>(controller.events.size());
    const uint64_t discarded = total - retained;
    const uint64_t start = std::max(after, discarded);
    metadata[1] = after < discarded ? discarded - after : 0;
    const size_t available = static_cast<size_t>(total - start);
    const size_t copied = std::min(capacity / 15, available);
    const size_t offset = static_cast<size_t>(start - discarded);
    for (size_t index = 0; index < copied; ++index) {
        const auto &event = controller.events[offset + index];
        auto *output = values + index * 15;
        output[0] = start + index + 1;
        output[1] = event.cycles;
        output[2] = event.frame.identifier;
        output[3] = event.frame.length;
        output[4] = event.frame.extended | (event.frame.remote << 1);
        output[5] = static_cast<uint8_t>(event.status);
        output[6] = event.buffer;
        std::copy(event.frame.data.begin(), event.frame.data.end(), output + 7);
    }
    metadata[0] = start + copied;
    return copied;
}

int emu_lcd_frame(const EmuHandle *handle, uint8_t *pixels, size_t capacity, uint64_t *values, size_t count) {
    if (!handle || !values || count < 7 || (!pixels && capacity != 0)) {
        return -1;
    }
    try {
        const auto &lcd = handle->memory.lcd;
        if (pixels) {
            if (capacity < lcd.width() * lcd.height()) {
                return -1;
            }
            const auto frame = lcd.frame();
            std::copy(frame.begin(), frame.end(), pixels);
        }
        const std::array<uint64_t, 7> state = {lcd.width(),      lcd.height(),  lcd.command_writes, lcd.data_writes,
                                               lcd.read_strobes, lcd.enabled(), lcd.generation};
        std::copy(state.begin(), state.end(), values);
        return 0;
    } catch (...) {
        return -1;
    }
}

int emu_lcd_controller_state(const EmuHandle *handle, uint32_t unit, uint64_t *values, size_t count) {
    if (!handle || unit >= handle->memory.lcd.controllers.size() || !values || count < 24) {
        return -1;
    }
    if (handle->memory.profile.generation == 2) {
        if (unit != 0 || count < 38) {
            return -1;
        }
        const auto &controller = handle->memory.lcd.gen2;
        std::copy(controller.registers.begin(), controller.registers.end(), values);
        values[32] = controller.x;
        values[33] = controller.y;
        values[34] = controller.read_latch;
        values[35] = controller.output;
        values[36] = 160;
        values[37] = controller.gram_written;
        return 0;
    }
    const auto &controller = handle->memory.lcd.controllers[unit];
    std::copy_n(controller.registers.begin(), 18, values);
    values[18] = controller.x;
    values[19] = controller.y;
    values[20] = controller.read_latch;
    values[21] = controller.output;
    values[22] = controller.duty();
    values[23] = controller.gram_written;
    return 0;
}

int emu_serial_output_state(const EmuHandle *handle, uint64_t *values, size_t count) {
    if (!handle || !values || count < 9) {
        return -1;
    }
    const auto &bus = handle->memory.serial_output;
    const std::array<uint64_t, 9> state = {bus.frame.data,  bus.frame.bits,   bus.frame.known,
                                           bus.shift_data,  bus.pending_bits, bus.clock_edges,
                                           bus.latch_edges, bus.frame.pc,     bus.frame.cycles};
    std::copy(state.begin(), state.end(), values);
    return 0;
}

int emu_button(EmuHandle *handle, uint32_t button, uint32_t pressed) {
    if (!handle || button >= 3 || pressed > 1) {
        return -1;
    }
    handle->memory.buttons.set_button(button, pressed != 0, handle->memory.elapsed_cycles);
    return 0;
}

int emu_button_state(const EmuHandle *handle, uint64_t *values, size_t count) {
    if (!handle || !values || count < 7) {
        return -1;
    }
    const auto &buttons = handle->memory.buttons;
    const std::array<uint64_t, 7> state = {buttons.pressed[0], buttons.pressed[1], buttons.pressed[2],
                                           buttons.can_active, buttons.deadline,   buttons.emitted,
                                           buttons.coalesced};
    std::copy(state.begin(), state.end(), values);
    return 0;
}

int emu_adc_input(EmuHandle *handle, uint32_t channel, uint32_t value) {
    if (!handle || channel >= 15 || value > 1023) {
        return -1;
    }
    try {
        handle->memory.adc.set_input(static_cast<uint8_t>(channel), static_cast<uint16_t>(value));
        handle->error.clear();
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

int emu_adc_state(const EmuHandle *handle, uint64_t *values, size_t count) {
    if (!handle || !values || count < 19) {
        return -1;
    }
    const auto &adc = handle->memory.adc;
    values[0] = adc.conversions;
    values[1] = adc.read(0x34) | (static_cast<uint64_t>(adc.read(0x35)) << 8);
    values[2] = adc.read(0x36) | (static_cast<uint64_t>(adc.read(0x37)) << 8);
    values[3] = adc.read(0x0C) | (static_cast<uint64_t>(adc.read(0x0D)) << 8);
    std::copy(adc.inputs.begin(), adc.inputs.end(), values + 4);
    return 0;
}

int emu_ppg_state(const EmuHandle *handle, uint32_t pair, uint64_t *values, size_t count) {
    if (!handle || pair >= handle->memory.ppg.size() || !values || count < 21) {
        return -1;
    }
    const auto &ppg = handle->memory.ppg[pair];
    values[0] = ppg.read_control(0);
    values[1] = ppg.read_control(1);
    values[2] = ppg.read_clock();
    values[3] = ppg.read_reload(0) | (static_cast<uint64_t>(ppg.read_reload(1)) << 8);
    values[4] = ppg.read_reload(2) | (static_cast<uint64_t>(ppg.read_reload(3)) << 8);
    for (unsigned channel = 0; channel < 2; ++channel) {
        const auto output = ppg.output(channel);
        const std::array<uint64_t, 7> record = {output.enabled,   output.running,    output.high,   output.counter,
                                                output.low_ticks, output.high_ticks, output.divider};
        std::copy(record.begin(), record.end(), values + 5 + channel * 7);
        values[19 + channel] = ppg.underflows[channel];
    }
    return 0;
}

size_t emu_source_size(const EmuHandle *handle, uint32_t source) {
    if (!handle || source > 1) {
        return 0;
    }
    return source == 0 ? handle->memory.firmware().size() : handle->memory.profile.ram_size;
}

int emu_bitmap(EmuHandle *handle, uint32_t source, uint32_t offset, uint32_t width, uint32_t height, uint32_t stride,
               uint32_t layout, uint32_t flags, uint32_t bits_per_pixel, uint8_t *pixels, size_t capacity,
               uint64_t *missing_bytes) {
    if (!handle || !pixels || !missing_bytes || source > 1 || width < 1 || width > 2048 || height < 1 ||
        height > 2048 || capacity < static_cast<size_t>(width) * height || layout > 5) {
        return -1;
    }
    try {
        std::vector<uint8_t> ram;
        auto bytes = handle->memory.firmware();
        if (source == 1) {
            ram = handle->memory.ram_snapshot();
            bytes = ram;
        }
        cluster::BitmapSettings settings{offset,
                                         static_cast<int>(width),
                                         static_cast<int>(height),
                                         stride,
                                         static_cast<cluster::PixelLayout>(layout),
                                         (flags & 1) != 0,
                                         (flags & 2) != 0,
                                         (flags & 4) != 0};
        if (bits_per_pixel != 1 && bits_per_pixel != 2) {
            throw std::invalid_argument("Bitmap depth must be 1 or 2 bits per pixel");
        }
        settings.bits_per_pixel = static_cast<uint8_t>(bits_per_pixel);
        const auto bitmap = cluster::decode_bitmap(bytes, settings);
        std::copy(bitmap.pixels.begin(), bitmap.pixels.end(), pixels);
        *missing_bytes = bitmap.missing_bytes;
        return 0;
    } catch (const std::exception &error) {
        handle->error = error.what();
        return -1;
    }
}

size_t emu_events(const EmuHandle *handle, uint32_t *values, size_t capacity) {
    if (!handle || !values) {
        return 0;
    }
    const size_t count = std::min(capacity / 4, handle->memory.events.size());
    for (size_t index = 0; index < count; ++index) {
        const auto &event = handle->memory.events[handle->memory.events.size() - 1 - index];
        values[index * 4] = event.pc;
        values[index * 4 + 1] = event.address;
        values[index * 4 + 2] = event.value;
        values[index * 4 + 3] = event.write;
    }
    return count;
}

size_t emu_assets(const EmuHandle *handle, uint32_t *values, size_t capacity) {
    if (!handle) {
        return 0;
    }
    if (!values) {
        return handle->assets.size();
    }
    const size_t count = std::min(capacity / 10, handle->assets.size());
    for (size_t index = 0; index < count; ++index) {
        const auto &asset = handle->assets[index];
        const std::array<uint32_t, 10> record = {asset.descriptor_address,
                                                 asset.pixel_address,
                                                 asset.file_offset,
                                                 asset.width,
                                                 asset.height,
                                                 asset.stride,
                                                 asset.bits_per_pixel,
                                                 asset.canvas_height,
                                                 asset.top_padding,
                                                 asset.bottom_padding};
        std::copy(record.begin(), record.end(), values + index * 10);
    }
    return count;
}

size_t emu_profile_count() {
    return cluster::HARDWARE_PROFILES.size();
}

const char *emu_profile_chip(size_t index) {
    return index < cluster::HARDWARE_PROFILES.size() ? cluster::HARDWARE_PROFILES[index].chip.data() : "";
}

int emu_profile_supported(size_t index) {
    return index < cluster::HARDWARE_PROFILES.size() && cluster::HARDWARE_PROFILES[index].supported;
}
