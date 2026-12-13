#include "memory.h"

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

uint16_t word(const cluster::Timing &timer, uint32_t address) {
    return static_cast<uint16_t>(timer.read(address) | (timer.read(address + 1) << 8));
}

void reload(cluster::Timing &timer, uint32_t value) {
    timer.write(0x354A, static_cast<uint8_t>(value));
    timer.write(0x354B, static_cast<uint8_t>(value >> 8));
    timer.write(0x354C, static_cast<uint8_t>(value >> 16));
}

void test_free_counter() {
    cluster::Timing timer;
    timer.reset();
    timer.advance(1);
    require(word(timer, 0x352C) == 1 && word(timer, 0x353C) == 1, "Both free-run counters must advance independently");
    timer.write(0x352E, 0x20);
    timer.write(0x352C, 0xFF);
    timer.write(0x352D, 0xFF);
    timer.write(0x352E, 0xC2);
    timer.advance(3);
    require(word(timer, 0x352C) == 0xFFFF, "The /4 prescaler must retain partial cycles");
    timer.advance(1);
    require(word(timer, 0x352C) == 0 && timer.free_interrupt() && timer.free_overflows == 1,
            "Overflow must wrap the counter and raise its enabled request");
    timer.write(0x352E, 0xC2);
    require(timer.free_interrupt(), "Writing one to the overflow flag must preserve it");
    timer.write(0x352E, 0x42);
    require(!timer.free_interrupt() && (timer.read(0x352E, true) & 0x80) != 0,
            "Overflow uses W0C status and a forced-one RMW readback");
    timer.write(0x352E, 0x4A);
    require(word(timer, 0x352C) == 0 && timer.read(0x352E) == 0x42,
            "CLR must clear an operating counter and read zero");
}

void test_watch_carry_and_interrupt() {
    cluster::Memory memory(cluster::profile_for("M90F394H"));
    memory.write_byte(0x35CF, 1);
    memory.write_byte(0xA1, 0xBA);
    memory.advance(8192);
    require((memory.peek(0xA1) & 0x40) == 0 && memory.peek(0x35CF) == 0,
            "PLL selection must stabilize and the write-only PSCCR must not expose its stored selection bit");
    reload(memory.timing, 1);
    memory.write_byte(0xBA, 4);
    memory.write_byte(0x61, 0xAA);
    memory.write_byte(0x354D, 59);
    memory.write_byte(0x354E, 59);
    memory.write_byte(0x354F, 23);
    memory.write_byte(0x60, 1);
    memory.advance(23);
    require(memory.timing.watch_underflows == 0 && memory.next_interrupt().vector == 0,
            "Watch timing must include the main-clock divide-by-two and reload count plus one");
    memory.advance(1);
    require(memory.timing.watch_underflows == 1 && memory.next_interrupt().vector == 32 && memory.peek(0x354D) == 0 &&
                memory.peek(0x354E) == 0 && memory.peek(0x354F) == 0 && memory.peek(0x61) == 0xFF,
            "Watch second/minute/hour/day carry must assert the shared vector 32");
    memory.write_byte(0x61, 0xAA);
    require(memory.next_interrupt().vector == 0 && memory.read_byte_rmw(0x61) == 0xFF,
            "Watch status acknowledgement must release the request and preserve RMW flags");
    memory.write_byte(0x354D, 30);
    memory.write_byte(0x354E, 10);
    memory.write_byte(0x354F, 2);
    memory.write_byte(0x60, 5);
    memory.advance(24);
    require(memory.peek(0x354D) == 30 && memory.peek(0x354E) == 10 && memory.peek(0x354F) == 2 &&
                (memory.peek(0x60) & 4) == 0,
            "UPDT must load the programmed time at the next watch boundary and clear itself");
    memory.reset(false);
    require(memory.timing.watch_underflows == 2 && memory.peek(0x354A) == 1 && memory.peek(0x61) == 0,
            "Warm reset must preserve WTBR and diagnostics while resetting peripheral status");
}

void test_batched_clock_equivalence() {
    cluster::Timing batch;
    batch.watch_clock_divider = 12;
    batch.reset();
    reload(batch, 2);
    batch.write(0x60, 1);
    auto steps = batch;
    batch.advance(1234567);
    for (unsigned index = 0; index < 1234567; ++index) {
        steps.advance(1);
    }
    require(batch.watch_underflows == steps.watch_underflows && batch.free_overflows == steps.free_overflows &&
                batch.read(0x354D) == steps.read(0x354D) && word(batch, 0x352C) == word(steps, 0x352C),
            "Large advances and single-cycle advances must produce identical fractional-clock and counter state");
}

} // namespace

int main() {
    try {
        test_free_counter();
        test_watch_carry_and_interrupt();
        test_batched_clock_equivalence();
        std::cout << "Watch/free-run timer and clock checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
