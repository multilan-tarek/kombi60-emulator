#ifndef CLUSTER_EMU_LCD_H
#define CLUSTER_EMU_LCD_H

#include "lcd_gen2.h"

#include <cstddef>
#include <array>
#include <cstdint>
#include <deque>
#include <vector>

namespace cluster {

struct LcdEvent {
    uint32_t pc = 0;
    uint64_t cycles = 0;
    uint8_t chip = 0;
    uint8_t index = 0;
    uint8_t value = 0;
    bool data = false;
    bool write = false;
};

class LcdController {
public:
    LcdController();

    void reset();

    void write_index(uint8_t value);

    void write_data(uint8_t value);

    void read_strobe();

    uint8_t peek_output() const;

    unsigned duty() const;

    uint8_t luminance(unsigned segment, unsigned common) const;

    std::array<uint8_t, 32> registers{};
    // CPU-visible normalized GRAM; the renderer applies the inferred physical COM/SEG board calibration.
    std::array<uint8_t, 4000> ram{};
    uint8_t index = 0;
    uint8_t x = 0;
    uint8_t y = 0;
    uint8_t read_latch = 0;
    uint8_t output = 0xFF;
    bool gram_written = false;

private:
    void advance_address();
};

class Lcd {
public:
    explicit Lcd(uint32_t hardware_generation = 1);

    size_t width() const;

    size_t height() const;

    uint64_t enabled() const;

    void reset(bool power_on = true);

    void write_control(uint8_t previous, uint8_t control, uint8_t data, uint8_t direction, uint32_t pc,
                       uint64_t cycles);

    uint8_t read_bus(uint8_t control) const;

    std::vector<uint8_t> frame() const;

    const uint32_t hardware_generation;
    LcdGen2 gen2;
    std::array<LcdController, 2> controllers;
    uint64_t command_writes = 0;
    uint64_t data_writes = 0;
    uint64_t read_strobes = 0;
    uint64_t generation = 0;
    std::deque<LcdEvent> events;

private:
    void record(const LcdEvent &event);

    void write_gen2(uint8_t previous, uint8_t control, uint8_t data, uint8_t direction, uint32_t pc, uint64_t cycles);
};

} // namespace cluster

#endif // CLUSTER_EMU_LCD_H
