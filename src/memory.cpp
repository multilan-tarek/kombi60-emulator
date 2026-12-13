#include "memory.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace cluster {

static uint8_t reverse_bits(uint8_t value) {
    value = static_cast<uint8_t>(((value & 0x55) << 1) | ((value >> 1) & 0x55));
    value = static_cast<uint8_t>(((value & 0x33) << 2) | ((value >> 2) & 0x33));
    return static_cast<uint8_t>((value << 4) | (value >> 4));
}

static bool can_address(uint32_t address, size_t &unit, uint16_t &offset) {
    if (address >= 0x70 && address <= 0x8F) {
        unit = (address - 0x70) / 16;
        offset = static_cast<uint16_t>(0x200 + (address & 0x0F));
        return true;
    }
    if (address >= 0x3600 && address <= 0x39FF) {
        unit = (address - 0x3600) / 0x200;
        offset = static_cast<uint16_t>((address - 0x3600) & 0x1FF);
        return offset < 0x11C;
    }
    return false;
}

static bool timing_address(uint32_t address) {
    return address == 0x60 || address == 0x61 || (address >= 0x352C && address <= 0x352F) ||
           (address >= 0x353C && address <= 0x353F) || (address >= 0x354A && address <= 0x354F);
}

static bool ppg_address(uint32_t address, size_t &unit, unsigned &offset) {
    if (address >= 0x38 && address <= 0x4E && (address & 3) != 3) {
        unit = (address - 0x38) / 4;
        offset = (address - 0x38) & 3;
        return true;
    }
    if (address >= 0x3500 && address <= 0x3517) {
        unit = (address - 0x3500) / 4;
        offset = 4 + ((address - 0x3500) & 3);
        return true;
    }
    return false;
}

Memory::Memory(const HardwareProfile &profile)
    : lcd(profile.generation), serial_output(profile.generation == 2 ? 7 : 1), flash(profile), profile(profile) {
    if (!profile.supported) {
        throw std::invalid_argument("This chip profile is planned, not implemented");
    }
    reset();
}

void Memory::load(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("Cannot open firmware: " + path.string());
    }
    if (input.tellg() != static_cast<std::streamoff>(profile.flash_size)) {
        throw std::invalid_argument(std::string(profile.chip) + " requires a complete " +
                                    std::to_string(profile.flash_size) + "-byte raw flash dump");
    }
    input.seekg(0);
    std::vector<uint8_t> bytes(profile.flash_size);
    if (!input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Cannot read complete firmware");
    }
    load(std::span<const uint8_t>(bytes));
}

void Memory::load(std::span<const uint8_t> bytes) {
    if (bytes.size() != profile.flash_size) {
        throw std::invalid_argument("Firmware size does not match chip profile");
    }
    if (flash.busy()) {
        throw std::runtime_error("Cannot replace firmware during an internal-flash operation");
    }
    rom.assign(bytes.begin(), bytes.end());
    flash.bind(rom);
    reset();
}

void Memory::reset(bool power_on) {
    reset(power_on ? ResetCause::POWER_ON : ResetCause::SOFTWARE);
}

void Memory::reset(ResetCause cause) {
    if (cause == ResetCause::EXTERNAL && flash.busy()) {
        // Manual §28.8 distinguishes external RST from software/watchdog resets.
        throw std::runtime_error("External reset during flash programming/erase leaves unspecified target data");
    }
    const bool power_on = cause == ResetCause::POWER_ON;
    flash.reset(power_on);
    watchdog.reset(cause);
    if (power_on) {
        low.fill(0);
        high_ram.fill(0);
        io_reads = 0;
        io_writes = 0;
        rom_writes = 0;
        software_resets = 0;
        interrupts = 0;
        ei2os_transfers = 0;
        serial_bytes = 0;
        elapsed_cycles = 0;
        read_counts.fill(0);
        write_counts.fill(0);
        events.clear();
        serial_events.clear();
    } else {
        std::fill(low.begin(), low.begin() + 0x100, 0);
        std::fill(low.begin() + 0x3500, low.begin() + 0x4000, 0);
        if (cause == ResetCause::SOFTWARE) {
            ++software_resets;
        }
    }
    mirror_base = profile.mirror_base;
    mirror_enabled = true;
    pll_source_cycles = 0;
    serial_cycles = 0;
    serial_transmit = 0;
    serial_msb_first = true;
    serial_armed = false;
    serial_chip_selected = false;
    eeprom_selected = false;
    interrupt_requests = 0;
    ei2os_channels.fill(0);
    for (auto &timer: reload_timers) {
        const uint64_t underflows = power_on ? 0 : timer.underflows;
        timer.reset();
        timer.underflows = underflows;
    }
    for (auto &controller: can) {
        controller.reset(power_on);
    }
    can_input.reset(power_on, elapsed_cycles);
    buttons.reset(power_on, elapsed_cycles);
    lcd.reset(power_on);
    serial_output.reset(power_on);
    adc.reset(power_on);
    timing.reset(power_on);
    for (auto &pair: ppg) {
        pair.reset(power_on);
    }
    eeprom.reset_bus(power_on);
    software_reset_requested = false;
    // Known reset bits only. Remaining peripheral behaviour is intentionally unmodelled.
    low[0xA0] = 0x18;
    low[0xA1] = 0xFC;
    low[0xA9] = 0x84;
    low[0x6F] = mirror_base == 0x8000 ? 0x03 : 0x01;
    low[0x2D] = 0x02;
    low[0x2E] = 0xFF;
    std::fill(low.begin() + 0xB0, low.begin() + 0xC0, 7);
    current_pc = 0;
}

void Memory::advance(uint64_t cpu_cycles) {
    elapsed_cycles += cpu_cycles;
    flash.advance(cpu_cycles);
    set_interrupt(41, flash.interrupt_pending());
    eeprom.advance(cpu_cycles);
    adc.set_ei2os((low[0xBA] & 8) != 0);
    adc.advance(cpu_cycles);
    set_interrupt(31, adc.interrupt_pending());
    const uint8_t pll_multiplier = static_cast<uint8_t>(((low[0xA1] & 3) + 1) * ((low[0x35CF] & 1) != 0 ? 2 : 1));
    timing.watch_clock_divider = (low[0xA1] & 0x40) != 0 ? 1 : static_cast<uint8_t>(2 * pll_multiplier);
    if (pll_source_cycles != 0) {
        const uint64_t main_cycles = std::min(cpu_cycles, (pll_source_cycles + 1) / 2);
        watchdog.advance(main_cycles, 1);
        watchdog.advance(cpu_cycles - main_cycles, static_cast<uint8_t>(2 * pll_multiplier));
    } else {
        watchdog.advance(cpu_cycles, timing.watch_clock_divider);
    }
    timing.advance(cpu_cycles);
    set_interrupt(32, timing.watch_interrupt() || timing.free_interrupt());
    if (pll_source_cycles != 0) {
        // While PLL stabilizes, the CPU runs from HCLK/2. The CPU core's cycle counts are approximate.
        const uint64_t source_cycles = std::min<uint64_t>(cpu_cycles, 0x10000) * 2;
        if (source_cycles >= pll_source_cycles) {
            pll_source_cycles = 0;
            low[0xA1] &= ~0x40;
        } else {
            pll_source_cycles -= source_cycles;
        }
    }
    if (serial_cycles != 0) {
        if (cpu_cycles >= serial_cycles) {
            serial_cycles = 0;
            const uint8_t received = serial_chip_selected ? eeprom.transfer(serial_transmit) : 0xFF;
            if (serial_events.size() == 65536) {
                serial_events.pop_front();
            }
            pending_serial.received = received;
            serial_events.push_back(pending_serial);
            low[0x2E] = serial_msb_first ? received : reverse_bits(received);
            low[0x2D] = static_cast<uint8_t>((low[0x2D] & ~0x04) | 0x08);
            serial_armed = (low[0x2C] & 0x08) != 0;
            ++serial_bytes;
            update_serial_interrupt();
        } else {
            serial_cycles -= cpu_cycles;
        }
    }
    for (size_t index = 0; index < reload_timers.size(); ++index) {
        reload_timers[index].advance(cpu_cycles);
        set_interrupt(static_cast<uint8_t>(23 + index), reload_timers[index].interrupt_pending());
    }
    for (size_t index = 0; index < ppg.size(); ++index) {
        ppg[index].advance(cpu_cycles);
        set_interrupt(static_cast<uint8_t>(17 + index), ppg[index].interrupt_pending());
    }
    can_input.advance(elapsed_cycles, [this](uint32_t unit, const CanFrame &frame, uint64_t cycle) {
        can[unit].receive(frame, cycle);
        update_can_interrupts(unit);
    });
    can_input.advance_sources(elapsed_cycles, [this](uint32_t unit, const CanFrame &frame, uint64_t cycle) {
        const auto status = can[unit].receive(frame, cycle).status;
        update_can_interrupts(unit);
        return status;
    });
    if (const auto frame = buttons.advance(elapsed_cycles)) {
        buttons.acknowledge(receive_can(profile.input_controller, *frame).status);
    }
    for (size_t index = 0; index < can.size(); ++index) {
        can[index].advance(elapsed_cycles);
        update_can_interrupts(index);
    }
}

void Memory::update_can_interrupts(size_t unit) {
    set_interrupt(static_cast<uint8_t>(13 + unit * 2), can[unit].receive_interrupt());
    set_interrupt(static_cast<uint8_t>(14 + unit * 2), can[unit].transmit_interrupt());
}

CanEvent Memory::receive_can(uint32_t unit, const CanFrame &frame) {
    if (unit >= can.size()) {
        throw std::invalid_argument("CAN controller must be zero or one");
    }
    const auto event = can[unit].receive(frame, elapsed_cycles);
    update_can_interrupts(unit);
    return event;
}

void Memory::start_serial_transfer() {
    if (serial_cycles != 0) {
        return;
    }
    const uint8_t mode = low[0x2D] >> 5;
    static constexpr std::array<uint32_t, 8> clock_dividers = {2, 4, 16, 32, 64, 0, 8, 128};
    if (clock_dividers[mode] == 0 || (low[0x2C] & 0x01) == 0) {
        throw std::runtime_error("Serial I/O 4 requires an internal clock and enabled clock output");
    }
    const uint32_t prescaler = (low[0x2F] & 0x80) ? (low[0x2F] & 0x0F) + 1 : 1;
    serial_cycles = 8 * prescaler * clock_dividers[mode];
    serial_msb_first = (low[0x2C] & 0x04) != 0;
    serial_armed = true;
    serial_chip_selected = eeprom_selected;
    if ((low[0x2C] & 2) != 0) {
        serial_transmit = serial_msb_first ? low[0x2E] : reverse_bits(low[0x2E]);
    } else {
        // SOT4 shares PB6; when SOE=0 its GPIO output, or a floating high input, remains on the wire.
        serial_transmit = (low[0x1B] & 0x40) != 0 && (low[0x0B] & 0x40) == 0 ? 0 : 0xFF;
    }
    pending_serial = {current_pc, serial_transmit, 0,         low[0x0B], low[0x1B],
                      low[0x03],  low[0x13],       low[0x2C], low[0x2D], low[0x2F]};
    low[0x2D] |= 0x04;
}

void Memory::update_serial_interrupt() {
    set_interrupt(33, (low[0x2D] & 0x18) == 0x18);
}

void Memory::set_interrupt(uint8_t vector, bool asserted) {
    if (vector < 11 || vector > 42) {
        throw std::invalid_argument("Peripheral interrupt vector must be 11..42");
    }
    const uint32_t mask = uint32_t{1} << (vector - 11);
    if (asserted) {
        interrupt_requests |= mask;
    } else {
        interrupt_requests &= ~mask;
    }
}

InterruptRequest Memory::next_interrupt() const {
    InterruptRequest selected;
    for (uint8_t index = 0; index < 32; ++index) {
        if ((interrupt_requests & (uint32_t{1} << index)) != 0) {
            const uint8_t level = low[0xB0 + index / 2] & 7;
            if (level < selected.level) {
                selected = {static_cast<uint8_t>(index + 11), level};
            }
        }
    }
    return selected;
}

InterruptResult Memory::acknowledge_interrupt() {
    const auto request = next_interrupt();
    if (request.vector == 0) {
        return {};
    }
    const uint32_t icr = 0xB0 + (request.vector - 11) / 2;
    uint64_t cycles = 21;
    if (request.vector == 41 && (low[icr] & 8) != 0) {
        throw std::runtime_error("Internal flash does not support EI2OS transfers");
    }
    if ((low[icr] & 8) != 0) {
        const uint32_t descriptor = 0x100 + ei2os_channels[icr - 0xB0] * 8;
        const uint8_t control = peek(descriptor + 3);
        const uint32_t buffer = peek(descriptor) | (static_cast<uint32_t>(peek(descriptor + 1)) << 8) |
                                (static_cast<uint32_t>(peek(descriptor + 2)) << 16);
        const uint16_t io_address = peek(descriptor + 4) | (static_cast<uint16_t>(peek(descriptor + 5)) << 8);
        const uint16_t count = peek(descriptor + 6) | (static_cast<uint16_t>(peek(descriptor + 7)) << 8);
        const uint8_t width = (control & 8) != 0 ? 2 : 1;
        if ((control & 0xE0) != 0) {
            throw std::runtime_error("EI2OS descriptor has reserved status bits set");
        }
        if (request.vector == 33 && width != 1) {
            throw std::runtime_error("Serial I/O 4 EI2OS requires byte transfers");
        }
        const uint32_t source = (control & 2) != 0 ? buffer : io_address;
        const uint32_t destination = (control & 2) != 0 ? io_address : buffer;
        const uint16_t value = width == 2 ? read_word(source) : read_byte(source);
        if (width == 2) {
            write_word(destination, value);
        } else {
            write_byte(destination, static_cast<uint8_t>(value));
        }
        cycles += 32 + ((control & 1) != 0 ? 1 : 0);
        if ((control & 4) == 0) {
            write_word(descriptor, static_cast<uint16_t>(buffer + width));
            cycles += 2;
        }
        if ((control & 0x10) == 0) {
            write_word(descriptor + 4, static_cast<uint16_t>(io_address + width));
            cycles += 2;
        }
        if (width == 2) {
            cycles += (source & 1) != 0 ? 2 : 0;
            cycles += (destination & 1) != 0 ? 2 : 0;
        }
        write_word(descriptor + 6, static_cast<uint16_t>(count - 1));
        low[icr] &= ~0x30;
        ++ei2os_transfers;
        if (request.vector == 33) {
            low[0x2D] &= ~0x08;
            update_serial_interrupt();
        } else if (request.vector == 31) {
            adc.acknowledge_ei2os();
            set_interrupt(31, adc.interrupt_pending());
        } else if (request.vector == 23 || request.vector == 24) {
            reload_timers[request.vector - 23].clear_underflow();
            set_interrupt(request.vector, false);
        }
        if (count != 1) {
            return {0, cycles - 21};
        }
        low[icr] = static_cast<uint8_t>((low[icr] & ~8) | 0x10);
    }
    ++interrupts;
    return {request.vector, cycles};
}

bool Memory::is_io(uint32_t address) const {
    return address < 0xC0 || (address >= 0x3500 && address <= 0x3FFF);
}

bool Memory::is_ram(uint32_t address) const {
    return std::any_of(profile.ram_regions.begin(), profile.ram_regions.end(), [address](const auto &region) {
        return address >= region.address && address - region.address < region.size;
    });
}

uint8_t Memory::peek(uint32_t address) const {
    address &= 0xFFFFFF;
    if (mirror_enabled && address >= mirror_base && address <= 0xFFFF) {
        address |= 0xFF0000;
    }
    if (address >= 0xFFFFDC && address <= 0xFFFFDF) {
        // Manual28.9: internal-vector reads use hard-wired reset/mode data, even while flash is busy.
        const uint32_t vector = profile.reset_address;
        return static_cast<uint8_t>(vector >> ((address - 0xFFFFDC) * 8));
    }
    if (flash.contains(address)) {
        return rom.empty() ? 0xFF : flash.peek_byte(address);
    }
    if (is_ram(address) && address >= 0x800000) {
        return high_ram[address - 0x800000];
    }
    if (is_io(address) || is_ram(address)) {
        if (address == 0xAE) {
            return flash.read_control();
        }
        if (address == 0x0C || address == 0x0D || (address >= 0x34 && address <= 0x37)) {
            return adc.read(address);
        }
        if (address == 0x35CF) {
            return 0;
        }
        if (address == 0xA8) {
            return watchdog.peek();
        }
        if (timing_address(address)) {
            return timing.read(address);
        }
        if (address == 4) {
            return (low[4] & low[0x14]) | (lcd.read_bus(low[9]) & static_cast<uint8_t>(~low[0x14]));
        }
        if (address == 2 && (low[0x12] & 0x20) == 0) {
            return static_cast<uint8_t>((low[2] & 0xDF) | (buttons.pressed[0] ? 0 : 0x20));
        }
        if (address == 5 || address == 0x0B) {
            uint8_t value = low[address];
            for (size_t index = 0; index < ppg.size(); ++index) {
                for (unsigned channel = 0; channel < 2; ++channel) {
                    const unsigned port = channel == 1 || index < 2 ? 5 : 0x0B;
                    const unsigned bit = channel == 1 ? index : index < 2 ? index + 6 : index - 2;
                    const auto output = ppg[index].output(channel);
                    if (port == address && output.enabled) {
                        value = static_cast<uint8_t>((value & ~(1U << bit)) | (output.high ? 1U << bit : 0));
                    }
                }
            }
            return value;
        }
        size_t unit = 0;
        unsigned ppg_offset = 0;
        if (ppg_address(address, unit, ppg_offset)) {
            if (ppg_offset < 2) {
                return ppg[unit].read_control(ppg_offset);
            }
            return ppg_offset == 2 ? ppg[unit].read_clock() : ppg[unit].read_reload(ppg_offset - 4);
        }
        uint16_t offset = 0;
        if (can_address(address, unit, offset)) {
            return can[unit].read(offset);
        }
        if (address >= 0x50 && address <= 0x53) {
            return reload_timers[(address - 0x50) / 2].read_control(address & 1);
        }
        if (address >= 0x3540 && address <= 0x3543) {
            return static_cast<uint8_t>(reload_timers[(address - 0x3540) / 2].counter >> ((address & 1) * 8));
        }
        return address >= 0xB0 && address < 0xC0 ? low[address] | 0xC0 : low[address];
    }
    return 0xFF;
}

void Memory::record(uint32_t address, uint8_t value, bool write) {
    if (events.size() == 4096) {
        events.pop_front();
    }
    events.push_back({current_pc, address, value, write});
    if (write) {
        ++io_writes;
        ++write_counts[address];
    } else {
        ++io_reads;
        ++read_counts[address];
    }
}

uint8_t Memory::read_byte(uint32_t address) {
    return read_data(address, false);
}

uint8_t Memory::read_byte_rmw(uint32_t address) {
    return read_data(address, true);
}

uint8_t Memory::read_data(uint32_t address, bool rmw) {
    address &= 0xFFFFFF;
    uint32_t mapped = address;
    if (mirror_enabled && mapped >= mirror_base && mapped <= 0xFFFF) {
        mapped |= 0xFF0000;
    }
    if (!rom.empty() && flash.contains(mapped) && !(mapped >= 0xFFFFDC && mapped <= 0xFFFFDF)) {
        return flash.read_byte(mapped);
    }
    uint8_t value = address == 0xAE ? flash.read_control(rmw) : peek(address);
    size_t can_unit = 0;
    uint16_t can_offset = 0;
    const bool is_can = can_address(address, can_unit, can_offset);
    const bool is_adc = address == 0x0C || address == 0x0D || (address >= 0x34 && address <= 0x37);
    size_t ppg_unit = 0;
    unsigned ppg_offset = 0;
    const bool is_ppg = ppg_address(address, ppg_unit, ppg_offset);
    if (is_ppg && ppg_offset < 2 && rmw) {
        value = ppg[ppg_unit].read_control(ppg_offset, true);
    }
    if (is_adc && rmw) {
        value = adc.read(address, true);
    }
    const bool is_timing = timing_address(address);
    if (is_timing && rmw) {
        value = timing.read(address, true);
    }
    if (address == 4 && rmw) {
        value = low[4];
    }
    if (address == 2 && rmw) {
        value = low[2];
    }
    if (is_can && rmw) {
        value = can[can_unit].read(can_offset, true);
    }
    if (address == 0x2D && rmw) {
        value |= 0x08;
    }
    if (address >= 0x50 && address <= 0x53 && rmw) {
        value = reload_timers[(address - 0x50) / 2].read_control(address & 1, true);
    }
    if (is_io(address)) {
        record(address, value, false);
        if (address == 0x2E && serial_cycles != 0) {
            throw std::runtime_error("Serial I/O 4 data read while a transfer is active");
        }
        const bool modelled = (address >= 0x2C && address <= 0x2F) || (address >= 0xB0 && address < 0xC0) ||
                              (address >= 0x50 && address <= 0x53) || (address >= 0x3540 && address <= 0x3543) ||
                              address == 0x9F || address == 4 || address == 9 || address == 0x14 || address == 0x19 ||
                              is_can || is_adc || is_timing || is_ppg || address == 5 || address == 0x0B ||
                              address == 0x15 || address == 0x1B || address == 0xAE || address == 0xA8;
        if (strict_io && !modelled) {
            std::ostringstream message;
            message << "Unmodelled peripheral read at 0x" << std::hex << std::uppercase << address
                    << "; use exploratory I/O mode to continue with register latches";
            throw std::runtime_error(message.str());
        }
        if (address == 0xA8) {
            watchdog.read();
        }
        if (address == 0x2E && serial_armed && (low[0x2C] & 8) != 0) {
            start_serial_transfer();
            low[0x2D] &= ~0x08;
            update_serial_interrupt();
        }
    }
    return value;
}

uint16_t Memory::read_word(uint32_t address) {
    address &= 0xFFFFFF;
    if (address == 0xAE) {
        // Manual28.10 polls FMCS with MOVW; its reserved AF high byte is deterministically zero.
        return read_byte(address);
    }
    uint32_t mapped = address;
    if (mirror_enabled && mapped >= mirror_base && mapped <= 0xFFFF) {
        mapped |= 0xFF0000;
    }
    if ((mapped & 1) == 0 && !rom.empty() && flash.contains(mapped) && !(mapped >= 0xFFFFDC && mapped <= 0xFFFFDF)) {
        return flash.read_word(mapped);
    }
    return address_space::read_word(address);
}

uint16_t Memory::read_word_rmw(uint32_t address) {
    if ((address & 0xFFFFFF) == 0xAE) {
        return read_byte_rmw(0xAE);
    }
    uint32_t mapped = address & 0xFFFFFF;
    if (mirror_enabled && mapped >= mirror_base && mapped <= 0xFFFF) {
        mapped |= 0xFF0000;
    }
    if ((mapped & 1) == 0 && flash.contains(mapped)) {
        return read_word(address);
    }
    return address_space::read_word_rmw(address);
}

void Memory::write_word(uint32_t address, uint16_t value) {
    address &= 0xFFFFFF;
    if (flash.contains(address)) {
        rom_writes += 2;
        flash.write_word(address, value);
        set_interrupt(41, flash.interrupt_pending());
        return;
    }
    address_space::write_word(address, value);
}

void Memory::write_byte(uint32_t address, uint8_t value) {
    address &= 0xFFFFFF;
    if (flash.contains(address)) {
        ++rom_writes;
        flash.write_byte(address, value);
        return;
    }
    if (mirror_enabled && address >= mirror_base && address <= 0xFFFF) {
        ++rom_writes;
        if ((flash.read_control() & 0x20) != 0) {
            throw std::runtime_error("Flash writes through the bank00 ROM mirror are not established");
        }
        return;
    }
    if (is_io(address)) {
        record(address, value, true);
        if (address == 0xAE) {
            flash.write_control(value);
            set_interrupt(41, flash.interrupt_pending());
            return;
        }
        if (address == 0x0C || address == 0x0D || (address >= 0x34 && address <= 0x37)) {
            adc.write(address, value);
            set_interrupt(31, adc.interrupt_pending());
            return;
        }
        if (timing_address(address)) {
            timing.write(address, value);
            set_interrupt(32, timing.watch_interrupt() || timing.free_interrupt());
            return;
        }
        if (address == 0x35CF) {
            low[address] = value & 1;
            return;
        }
        size_t unit = 0;
        unsigned ppg_offset = 0;
        if (ppg_address(address, unit, ppg_offset)) {
            if (ppg_offset < 2) {
                ppg[unit].write_control(ppg_offset, value);
                set_interrupt(static_cast<uint8_t>(17 + unit), ppg[unit].interrupt_pending());
            } else if (ppg_offset == 2) {
                ppg[unit].write_clock(value);
            } else {
                ppg[unit].write_reload(ppg_offset - 4, value);
            }
            return;
        }
        uint16_t offset = 0;
        if (can_address(address, unit, offset)) {
            can[unit].write(offset, value);
            update_can_interrupts(unit);
            return;
        }
        if (address >= 0x50 && address <= 0x53) {
            const size_t index = (address - 0x50) / 2;
            reload_timers[index].write_control(address & 1, value);
            set_interrupt(static_cast<uint8_t>(23 + index), reload_timers[index].interrupt_pending());
            return;
        }
        if (address >= 0x3540 && address <= 0x3543) {
            reload_timers[(address - 0x3540) / 2].write_reload(address & 1, value);
            return;
        }
        if (address == 0x9F) {
            low[address] = value & 1;
            set_interrupt(42, (value & 1) != 0);
            return;
        }
        if (address == 0x2D) {
            const uint8_t previous = low[address];
            if (serial_cycles != 0 && (value & 0xE0) != (previous & 0xE0)) {
                throw std::runtime_error("Serial I/O 4 clock mode changed during a transfer");
            }
            low[address] = static_cast<uint8_t>((value & 0xF2) | (previous & 0x0C));
            if (((low[0x2C] & 8) == 0 && (value & 0x08) == 0) || (value & 0x02) != 0) {
                low[address] &= ~0x08;
            }
            if (value & 0x02) {
                serial_cycles = 0;
                serial_armed = false;
                low[address] &= ~0x04;
            } else if ((value & 0x01) != 0 && (!serial_armed || (low[0x2C] & 8) == 0)) {
                try {
                    start_serial_transfer();
                } catch (...) {
                    low[address] = previous;
                    throw;
                }
            }
            update_serial_interrupt();
            return;
        }
        if (address == 0x2E && serial_cycles != 0) {
            throw std::runtime_error("Serial I/O 4 data written while a transfer is active");
        }
        if (serial_cycles != 0 && (address == 0x2C || address == 0x2F) && value != low[address]) {
            throw std::runtime_error("Serial I/O 4 configuration changed during a transfer");
        }
        if (address >= 0xB0 && address < 0xC0) {
            ei2os_channels[address - 0xB0] = value >> 4;
            low[address] = static_cast<uint8_t>((low[address] & 0x30) | (value & 0x0F));
            return;
        }
        if (address == 0xA0) {
            if ((value & 0x10) != 0 && ((value & 0xC6) != 0 || (value & 8) == 0)) {
                throw std::runtime_error("CPU standby and intermittent-clock modes are not implemented");
            }
            low[address] = static_cast<uint8_t>((value & 0x2F) | 0x18);
            if ((value & 0x10) == 0) {
                software_reset_requested = true;
            }
            return;
        }
        if (address == 0xA8) {
            watchdog.write(value);
            return;
        }
        if (address == 0xA1) {
            const uint8_t previous = low[address];
            low[address] = (value & 0x37) | (previous & 0x40) | 0x88;
            if (value & 0x04) {
                low[address] |= 0x40;
                pll_source_cycles = 0;
            } else if (previous & 0x04) {
                pll_source_cycles = uint64_t{1} << 14;
            }
            return;
        }
        if (address == 9) {
            lcd.write_control(low[9], value, low[4], low[0x14], current_pc, elapsed_cycles);
        }
        if (address == 3) {
            serial_output.write_port(low[3], value, low[0x13], current_pc, elapsed_cycles);
        }
        if (address == 0x6F && !profile.mirror_selectable) {
            value |= 2;
        }
        low[address] = value;
        if (address == 0x2E && serial_armed && (low[0x2C] & 8) != 0) {
            start_serial_transfer();
            low[0x2D] &= ~0x08;
            update_serial_interrupt();
        }
        if (address == 0x0B || address == 0x1B) {
            const bool selected = (low[0x1B] & 0x08) != 0 && (low[0x0B] & 0x08) == 0;
            if (selected != eeprom_selected) {
                serial_chip_selected = false;
            }
            eeprom_selected = selected;
            eeprom.select(selected);
        }
        if (address == 0x6F) {
            mirror_enabled = (value & 1) != 0;
            mirror_base = (value & 2) ? 0x8000 : 0x4000;
        }
        return;
    }
    if (is_ram(address)) {
        if (address >= 0x800000) {
            high_ram[address - 0x800000] = value;
        } else {
            low[address] = value;
        }
    }
}

std::span<const uint8_t> Memory::firmware() const {
    return rom;
}

std::vector<uint8_t> Memory::ram_snapshot() const {
    std::vector<uint8_t> bytes;
    bytes.reserve(profile.ram_size);
    for (const auto &region: profile.ram_regions) {
        for (uint32_t offset = 0; offset < region.size; ++offset) {
            bytes.push_back(peek(region.address + offset));
        }
    }
    return bytes;
}

} // namespace cluster
