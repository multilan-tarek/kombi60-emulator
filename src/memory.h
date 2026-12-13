#ifndef CLUSTER_EMU_MEMORY_H
#define CLUSTER_EMU_MEMORY_H

#include "mame_compat.h"
#include "profile.h"
#include "spi_memory.h"
#include "reload_timer.h"
#include "can.h"
#include "can_input.h"
#include "lcd.h"
#include "adc.h"
#include "timing.h"
#include "ppg.h"
#include "serial_output.h"
#include "buttons.h"
#include "internal_flash.h"
#include "watchdog.h"

#include <array>
#include <deque>
#include <filesystem>
#include <span>

namespace cluster {

struct BusEvent {
    uint32_t pc;
    uint32_t address;
    uint8_t value;
    bool write;
};

struct InterruptRequest {
    uint8_t vector = 0;
    uint8_t level = 7;
};

struct InterruptResult {
    uint8_t vector = 0;
    uint64_t cycles = 0;
};

struct SerialEvent {
    uint32_t pc;
    uint8_t transmitted;
    uint8_t received;
    uint8_t port_b;
    uint8_t direction_b;
    uint8_t port_3;
    uint8_t direction_3;
    uint8_t mode;
    uint8_t control;
    uint8_t prescaler;
};

class Memory final : public address_space {
public:
    explicit Memory(const HardwareProfile &profile);

    void load(const std::filesystem::path &path);

    void load(std::span<const uint8_t> bytes);

    void reset(bool power_on = true);

    void reset(ResetCause cause);

    void advance(uint64_t cpu_cycles);

    void set_interrupt(uint8_t vector, bool asserted);

    InterruptRequest next_interrupt() const;

    InterruptResult acknowledge_interrupt();

    CanEvent receive_can(uint32_t unit, const CanFrame &frame);

    uint8_t read_byte(uint32_t address) override;

    uint8_t read_byte_rmw(uint32_t address) override;

    uint16_t read_word(uint32_t address) override;

    uint16_t read_word_rmw(uint32_t address) override;

    void write_byte(uint32_t address, uint8_t value) override;

    void write_word(uint32_t address, uint16_t value) override;

    uint8_t peek(uint32_t address) const override;

    bool is_io(uint32_t address) const;

    std::span<const uint8_t> firmware() const;

    std::vector<uint8_t> ram_snapshot() const;

    SpiMemory eeprom;
    std::array<ReloadTimer, 2> reload_timers;
    std::array<CanController, 2> can;
    CanInput can_input;
    Lcd lcd;
    Adc adc;
    Timing timing;
    std::array<PpgPair, 6> ppg;
    SerialOutputBus serial_output;
    ButtonInputs buttons;
    InternalFlash flash;
    Watchdog watchdog;
    uint64_t elapsed_cycles = 0;

    const HardwareProfile &profile;
    uint32_t current_pc = 0;
    bool strict_io = true;
    uint64_t io_reads = 0;
    uint64_t io_writes = 0;
    uint64_t rom_writes = 0;
    uint64_t software_resets = 0;
    uint64_t interrupts = 0;
    uint64_t ei2os_transfers = 0;
    uint64_t serial_bytes = 0;
    bool software_reset_requested = false;
    std::deque<BusEvent> events;
    std::deque<SerialEvent> serial_events;
    std::array<uint64_t, 0x4000> read_counts{};
    std::array<uint64_t, 0x4000> write_counts{};

private:
    bool is_ram(uint32_t address) const;

    void record(uint32_t address, uint8_t value, bool write);

    uint8_t read_data(uint32_t address, bool rmw);

    void start_serial_transfer();

    void update_serial_interrupt();

    void update_can_interrupts(size_t unit);

    std::vector<uint8_t> rom;
    std::array<uint8_t, 0x8000> low{};
    std::array<uint8_t, 0x1800> high_ram{};
    uint32_t mirror_base = 0x4000;
    bool mirror_enabled = true;
    uint64_t pll_source_cycles = 0;
    uint64_t serial_cycles = 0;
    uint8_t serial_transmit = 0;
    bool serial_msb_first = true;
    bool serial_armed = false;
    bool serial_chip_selected = false;
    bool eeprom_selected = false;
    uint32_t interrupt_requests = 0;
    std::array<uint8_t, 16> ei2os_channels{};
    SerialEvent pending_serial{};
};

} // namespace cluster

#endif // CLUSTER_EMU_MEMORY_H
