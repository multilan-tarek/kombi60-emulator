#ifndef CLUSTER_EMU_LCD_GEN2_H
#define CLUSTER_EMU_LCD_GEN2_H

#include <array>
#include <cstdint>
#include <vector>

namespace cluster {

// Register protocol established from the supplied 395H firmware; physical chip marking is unknown.
class LcdGen2 {
public:
    void reset();

    void write_index(uint8_t value);

    void write_data(uint8_t value);

    void read_strobe(bool data);

    std::vector<uint8_t> frame() const;

    std::array<uint8_t, 32> registers{};
    std::array<uint8_t, 90 * 160> ram{};
    uint8_t index = 0;
    uint8_t x = 0;
    uint8_t y = 0;
    uint8_t read_latch = 0;
    uint8_t output = 0xFF;
    bool gram_written = false;

private:
    void validate_window() const;

    void advance_address();
};

} // namespace cluster

#endif // CLUSTER_EMU_LCD_GEN2_H
