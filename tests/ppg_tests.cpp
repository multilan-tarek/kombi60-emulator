#include "memory.h"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_independent_waveform_and_flags() {
    cluster::PpgPair pair;
    pair.write_reload(0, 1);
    pair.write_reload(1, 2);
    pair.write_control(0, 0xA1);
    require(pair.output(0).running && !pair.output(0).high && pair.output(0).counter == 1,
            "PPG must begin with L+1 low ticks");
    pair.advance(1);
    require(!pair.output(0).high && pair.output(0).counter == 0 && pair.underflows[0] == 0,
            "Zero must count for a complete tick before borrowing");
    pair.advance(1);
    require(pair.output(0).high && pair.output(0).counter == 2 && pair.read_control(0) == 0xA9 &&
                !pair.interrupt_pending(),
            "Borrow must load H+1 high ticks and set PUF even with PIE disabled");
    pair.write_control(0, 0xB9);
    require(pair.interrupt_pending(), "Enabling PIE must expose an already pending PUF");
    pair.write_control(0, 0xB1);
    require(!pair.interrupt_pending() && pair.output(0).counter == 2 && pair.read_control(0, true) == 0xB9,
            "PUF must clear on zero, read one during RMW and leave the waveform undisturbed");
    pair.advance(2);
    require(pair.output(0).high && pair.output(0).counter == 0, "The high phase must last H+1 ticks");
    pair.advance(1);
    require(!pair.output(0).high && pair.underflows[0] == 2, "Every low/high transition must count as a borrow");
    pair.write_control(0, 0x21);
    require(pair.output(0).enabled && !pair.output(0).running && !pair.output(0).high,
            "Enabled pin ownership must remain low when the counter is stopped");
    pair.write_reload(0, 0);
    pair.write_reload(1, 0);
    pair.write_clock(4);
    pair.write_control(0, 0xA1);
    pair.advance(1);
    require(!pair.output(0).high, "Fractional divider ticks must survive an instruction boundary");
    pair.advance(1);
    require(pair.output(0).high, "PCM=1 must divide the peripheral clock by two");
}

void test_paired_reload_and_cycle_latches() {
    cluster::PpgPair pair;
    pair.write_control(1, 7);
    pair.write_reload(0, 1);
    pair.write_reload(1, 3);
    require(pair.read_reload(0) == 0 && pair.read_reload(1) == 0,
            "Paired ch0 reload writes must remain staged until ch1 is written");
    pair.write_reload(2, 0);
    pair.write_reload(3, 0);
    pair.write_control(0, 0xA1);
    pair.write_control(1, 0xA7);
    pair.advance(1);
    pair.write_reload(0, 9);
    pair.write_reload(1, 0);
    pair.write_reload(2, 0);
    pair.write_reload(3, 0);
    require(pair.read_reload(0) == 9 && pair.output(0).low_ticks == 2 && pair.output(0).high_ticks == 4,
            "PRL bus commit must not replace the two widths captured for the current cycle");
    pair.advance(1);
    require(pair.output(0).high && pair.output(1).high && pair.output(0).counter == 3 && pair.underflows[0] == 1 &&
                pair.underflows[1] == 1,
            "Both paired pins and PUF flags must follow the same 16-bit borrow");
    pair.advance(4);
    require(!pair.output(0).high && pair.output(0).counter == 9 && pair.output(0).high_ticks == 1,
            "The next low edge must adopt the new L+1 and H+1 widths together");
    pair.write_clock(0xF0);
    pair.advance(159);
    require(!pair.output(1).high && pair.output(1).counter == 0,
            "Paired mode must use PCM=4 divide-by-16 and ignore reserved PCS=7");
    pair.advance(1);
    require(pair.output(0).high && pair.output(1).high, "Both paired outputs must share the selected clock");
    pair.advance(16);
    require(!pair.output(0).high && pair.output(0).counter == 9, "The one-tick high phase must include its zero count");
    const auto underflows = pair.underflows;
    pair.reset(false);
    require(pair.read_reload(0) == 9 && pair.read_control(0) == 1 && pair.underflows == underflows &&
                !pair.output(0).enabled && !pair.output(1).running,
            "Warm reset must preserve uninitialized PRL and diagnostics while releasing the pins");
    pair.reset();
    require(pair.read_reload(0) == 0 && pair.underflows[0] == 0,
            "Power-on must restore deterministic undefined storage and clear diagnostics");
}

void test_large_batches_and_cascade() {
    cluster::PpgPair pair;
    pair.write_control(0, 0xA1);
    pair.advance(std::numeric_limits<uint64_t>::max());
    require(pair.output(0).high && pair.output(0).counter == 0 &&
                pair.underflows[0] == std::numeric_limits<uint64_t>::max(),
            "A maximum-size cycle batch must retain phase and exact borrows without looping or arithmetic overflow");
    pair.reset();
    pair.write_control(1, 7);
    for (unsigned byte = 0; byte < 4; ++byte) {
        pair.write_reload(byte, 0xFF);
    }
    pair.write_control(0, 0xA1);
    pair.write_control(1, 0xA7);
    pair.advance(65535);
    require(!pair.output(0).high && pair.output(0).counter == 0, "FFFF must encode a full 65536-tick phase");
    pair.advance(1);
    require(pair.output(1).high && pair.output(1).counter == 0xFFFF,
            "The 16-bit high phase must be composed from PRLH0 and PRLH1");

    pair.reset();
    pair.write_control(1, 3);
    pair.write_reload(0, 1);
    pair.write_reload(1, 1);
    pair.write_reload(2, 1);
    pair.write_reload(3, 2);
    pair.write_control(0, 0xA1);
    pair.write_control(1, 0xA3);
    pair.advance(4);
    require(pair.output(1).high && pair.output(1).counter == 2 && pair.output(1).divider == 0 &&
                pair.underflows[0] == 2 && pair.underflows[1] == 1,
            "Cascaded channel one must count every channel-zero borrow, not its peripheral clock or full period");
    pair.advance(6);
    require(!pair.output(1).high && pair.output(1).counter == 1 && pair.underflows[1] == 2,
            "The cascaded high phase must span exactly its programmed number of borrow events");

    uint32_t random = 0x39412345;
    for (unsigned mode: {0U, 1U, 3U}) {
        for (unsigned trial = 0; trial < 30; ++trial) {
            cluster::PpgPair whole;
            whole.write_control(1, static_cast<uint8_t>(1 | (mode << 1)));
            for (unsigned byte = 0; byte < 4; ++byte) {
                random = random * 1664525 + 1013904223;
                whole.write_reload(byte, static_cast<uint8_t>(random >> 24));
            }
            whole.write_clock(static_cast<uint8_t>(((trial % 5) << 2) | (((trial + 2) % 5) << 5)));
            whole.write_control(0, 0xA1);
            whole.write_control(1, static_cast<uint8_t>(0xA1 | (mode << 1)));
            auto split = whole;
            whole.advance(1000003);
            split.advance(1);
            split.advance(999);
            split.advance(400001);
            split.advance(599002);
            for (unsigned channel = 0; channel < 2; ++channel) {
                require(
                    whole.output(channel).counter == split.output(channel).counter &&
                        whole.output(channel).high == split.output(channel).high &&
                        whole.underflows[channel] == split.underflows[channel],
                    "Waveform phase and borrows must be invariant under CPU instruction batching in all three modes");
            }
        }
    }
}

void test_independent_clock_updates() {
    for (unsigned mode: {0U, 1U, 3U}) {
        cluster::PpgPair pair;
        pair.write_control(1, static_cast<uint8_t>(1 | (mode << 1)));
        pair.write_clock(4);
        pair.write_control(0, 0xA1);
        pair.write_control(1, static_cast<uint8_t>(0xA1 | (mode << 1)));
        pair.advance(1);
        pair.write_clock(0x24);
        pair.advance(1);
        require(pair.output(0).high && pair.underflows[0] == 1,
                "A PCS-only change must preserve the even prescaler fraction in all three modes");
    }
    cluster::PpgPair pair;
    pair.write_clock(0x20);
    pair.write_control(0, 0xA1);
    pair.write_control(1, 0xA1);
    pair.advance(1);
    pair.write_clock(0x24);
    pair.advance(1);
    require(pair.output(1).high && pair.underflows[1] == 1,
            "An independent PCM-only change must preserve the odd prescaler fraction");
}

void test_mapped_pins_interrupts_and_reset() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    for (uint32_t pair = 0; pair < 6; ++pair) {
        memory.write_word(0x38 + pair * 4, 0x07B1);
        memory.write_dword(0x3500 + pair * 4, 0);
        memory.write_word(0x38 + pair * 4, 0xA7B1);
    }
    memory.write_byte(0xB3, 4);
    memory.write_byte(0xB4, 4);
    memory.write_byte(0xB5, 4);
    memory.advance(1);
    require(memory.peek(5) == 0xFF && memory.peek(0x0B) == 0x0F && memory.peek(0x15) == 0 &&
                memory.read_byte_rmw(5) == 0xFF && memory.read_byte(0x0B) == 0x0F,
            "All twelve PPG pin routes must supersede DDR and be visible on ordinary and RMW port reads");
    require(memory.next_interrupt().vector == 17, "Paired PPG requests must use vectors 17..22 and ICR priority");
    memory.write_word(0x100, 0x300);
    memory.write_byte(0x102, 0);
    memory.write_byte(0x103, 0x10);
    memory.write_word(0x104, 0x38);
    memory.write_word(0x106, 1);
    memory.write_byte(0xB3, 0x0C);
    const auto interrupt = memory.acknowledge_interrupt();
    require(interrupt.vector == 17 && memory.peek(0x300) == 0xB9 && memory.next_interrupt().vector == 17,
            "PPG EI2OS service must copy the register without auto-clearing software-only PUF flags");
    memory.write_word(0x38, 0xA7B1);
    require(memory.next_interrupt().vector == 18, "Software W0C must release just the acknowledged pair");
    memory.write_byte(0x15, 0xFF);
    memory.write_byte(5, 0x41);
    memory.write_word(0x38, 0x0701);
    require((memory.peek(5) & 0x41) == 0x41, "Disabling PPG pin output must restore the GPIO latch");
    memory.reset(false);
    require(memory.next_interrupt().vector == 0 && memory.peek(0x38) == 1 && memory.peek(0x39) == 1,
            "MCU reset must release all PPG requests and pin ownership");
}

void test_unsupported_modes() {
    for (uint8_t clock: {0x14, 0x18, 0x1C}) {
        cluster::PpgPair pair;
        pair.write_clock(clock);
        pair.write_control(0, 0x81);
        bool stopped = false;
        try {
            pair.advance(1);
        } catch (const std::runtime_error &) {
            stopped = true;
        }
        require(stopped, "Timebase and reserved clock selections must stop explicitly when active");
    }
    for (uint8_t control: {0x85, 0x87, 0x83}) {
        cluster::PpgPair pair;
        pair.write_control(1, control);
        bool stopped = false;
        try {
            pair.advance(1);
        } catch (const std::runtime_error &) {
            stopped = true;
        }
        require(stopped, "Reserved, partially enabled paired and disconnected cascade modes must stop explicitly");
    }
}

} // namespace

int main() {
    try {
        test_independent_waveform_and_flags();
        test_paired_reload_and_cycle_latches();
        test_large_batches_and_cascade();
        test_independent_clock_updates();
        test_mapped_pins_interrupts_and_reset();
        test_unsupported_modes();
        std::cout << "PPG widths, staging, clocks, pins, interrupts and reset checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
