#include "cpu.h"
#include "watchdog.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void check_intervals_and_kicks() {
    constexpr std::array<unsigned, 4> exponents{14, 16, 18, 21};
    for (uint8_t interval = 0; interval < 4; ++interval) {
        for (const uint8_t multiplier: {1, 2, 4, 6, 8, 12, 16}) {
            cluster::Watchdog watchdog;
            watchdog.reset();
            watchdog.advance(std::numeric_limits<uint64_t>::max(), multiplier);
            require(!watchdog.reset_requested, "Power-on must leave the watchdog stopped");
            watchdog.write(interval);
            const uint64_t cycles = (uint64_t{1} << exponents[interval]) * multiplier / 2;
            watchdog.advance(cycles - 1, multiplier);
            require(!watchdog.reset_requested, "Each selected nominal interval must include its last partial cycle");
            watchdog.write(static_cast<uint8_t>(4 | ((interval + 1) & 3)));
            watchdog.advance(1, multiplier);
            require(watchdog.reset_requested && watchdog.expirations == 1,
                    "WTE1 must neither kick nor change the activation interval");
            watchdog.advance(std::numeric_limits<uint64_t>::max(), multiplier);
            require(watchdog.expirations == 1, "A pending reset must not generate repeated expirations");
        }
    }

    cluster::Watchdog watchdog;
    watchdog.reset();
    watchdog.write(0);
    watchdog.advance(8000, 1);
    watchdog.write(3);
    require(watchdog.interval == 0, "Later WT writes cannot change the active interval");
    watchdog.advance(8191, 1);
    require(!watchdog.reset_requested, "WTE0 must restart the full nominal counter budget");
    watchdog.advance(1, 1);
    require(watchdog.reset_requested, "Repeated kicks must retain the activation interval");

    watchdog.reset();
    watchdog.write(0);
    watchdog.advance(1, 16);
    watchdog.advance(49151, 6);
    watchdog.advance(1, 16);
    require(!watchdog.reset_requested, "Clock changes must preserve fractional HCLK time");
    watchdog.advance(1, 16);
    require(watchdog.reset_requested, "Fractional source time must not be discarded at a clock change");

    watchdog.reset();
    watchdog.write(0);
    watchdog.advance(8191, 1);
    watchdog.hold_clear();
    watchdog.advance(8191, 1);
    require(!watchdog.reset_requested, "Standby counter clear must restart the documented nominal interval");
}

void check_causes_and_warm_resets() {
    cluster::Watchdog watchdog;
    watchdog.reset();
    require(watchdog.peek() == 0x87 && watchdog.peek() == 0x87, "Inspection must not acknowledge the power-on cause");
    watchdog.write(0xFF);
    require(watchdog.read() == 0x87 && watchdog.read() == 7,
            "WDTC causes must be read-only and acknowledged by an actual read");
    watchdog.write(1);
    watchdog.advance(100, 1);
    watchdog.reset(cluster::ResetCause::SOFTWARE);
    require(watchdog.running && watchdog.interval == 1 && watchdog.peek() == 0x0F,
            "Software reset must clear the counter while retaining activation and interval");
    watchdog.reset(cluster::ResetCause::EXTERNAL);
    require(watchdog.running && watchdog.interval == 1 && watchdog.peek() == 0x1F,
            "External reset must retain the watchdog and OR-latch its reset cause");
    watchdog.advance(32767, 1);
    require(!watchdog.reset_requested, "A warm reset must clear the retained active counter");
    watchdog.advance(1, 1);
    require(watchdog.reset_requested, "The retained watchdog must expire without any interrupt enable");
    watchdog.reset(cluster::ResetCause::WATCHDOG);
    require(!watchdog.running && watchdog.peek() == 0x3F && watchdog.expirations == 1,
            "Watchdog reset must stop the timer, preserve diagnostics and latch WRST with previous causes");
    watchdog.advance(std::numeric_limits<uint64_t>::max(), 1);
    require(!watchdog.reset_requested && watchdog.read() == 0x3F && watchdog.peek() == 7,
            "A stopped watchdog cannot retrigger and an actual read acknowledges all reset causes");
    watchdog.reset();
    require(!watchdog.running && watchdog.expirations == 0 && watchdog.peek() == 0x87,
            "Power-on starts a new stopped watchdog session");
}

void check_clock_registers() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    require(memory.read_byte(0xA8) == 0x87 && memory.peek(0xA8) == 7, "WDTC is a modelled strict-I/O register");
    memory.write_byte(0xA8, 1);
    memory.write_byte(0xA1, 0xB8);
    memory.advance(8192 + 49151);
    require(!memory.watchdog.reset_requested && (memory.peek(0xA1) & 0x40) == 0,
            "A batch crossing PLL stabilization must split main-clock and PLL watchdog time");
    memory.advance(1);
    require(memory.watchdog.reset_requested, "PLL x1 must use HCLK rather than an arbitrary CPU delay");

    memory.reset();
    memory.write_byte(0x35CF, 1);
    memory.write_byte(0xA1, 0xBA);
    memory.advance(8192);
    memory.write_byte(0xA8, 0);
    memory.advance(98303);
    require(!memory.watchdog.reset_requested, "CS2 and CS1:0 must select the documented PLL x6 source ratio");
    memory.advance(1);
    require(memory.watchdog.reset_requested, "PLL x6 requires six CPU cycles per HCLK source cycle");

    memory.reset();
    memory.write_byte(0xA8, 0);
    memory.advance(1);
    memory.write_byte(0xA1, 0xBA);
    memory.advance(8000);
    memory.write_byte(0xA8, 0);
    memory.advance(8191);
    require(!memory.watchdog.reset_requested, "A kick during PLL stabilization must retain the current clock phase");
    memory.reset(false);
    memory.advance(8191);
    require(!memory.watchdog.reset_requested && memory.watchdog.running,
            "Software reset returns to main clock while retaining an active watchdog");
    memory.advance(1);
    require(memory.watchdog.reset_requested && memory.software_resets == 1,
            "Warm reset must use its restored clock ratio for the next watchdog interval");
}

size_t image_offset(const cluster::HardwareProfile &profile, uint32_t address) {
    for (const auto &region: profile.flash_regions) {
        if (address >= region.address && address - region.address < region.size) {
            return region.file_offset + address - region.address;
        }
    }
    throw std::runtime_error("Invalid synthetic reset address");
}

void check_guest_reset_and_retention() {
    for (const auto chip: {"M90F394H", "M90F395H"}) {
        cluster::Memory memory(cluster::profile_for(chip));
        std::vector<uint8_t> original(memory.profile.flash_size, 0xFF);
        // The guest reads WRST, starts the shortest interval on first boot and waits with I=0.
        // After the hardware reset it takes the WRST branch, records success and waits stopped.
        const std::array<uint8_t, 23> program = {0x50, 0xA8, 0x34, 0x20, 0xF1, 0x0A, 0x54, 0xA8, 0x00, 0x42, 0xA5, 0x53,
                                                 0x00, 0x02, 0x60, 0xFE, 0x42, 0x5A, 0x53, 0x01, 0x02, 0x60, 0xFE};
        const size_t reset_offset = image_offset(memory.profile, memory.profile.reset_address);
        std::copy(program.begin(), program.end(), original.begin() + reset_offset);
        memory.load(original);
        cluster::Cpu cpu(memory);
        std::array<uint8_t, 1024> original_eeprom{};
        original_eeprom.fill(0x96);
        memory.eeprom.load(original_eeprom);
        memory.eeprom.set_writable(true);
        memory.eeprom.select(true);
        memory.eeprom.transfer(0x06);
        memory.eeprom.select(false);
        memory.eeprom.select(true);
        for (const uint8_t byte: {0x02, 0x00, 0x40, 0x69}) {
            memory.eeprom.transfer(byte);
        }
        memory.eeprom.select(false);
        memory.eeprom.advance(100000);

        const uint32_t bank = memory.profile.flash_regions[0].address;
        memory.write_byte(0xAE, 0x20);
        memory.write_word(bank + 0xAAAA, 0xAA);
        memory.write_word(bank + 0x5554, 0x55);
        memory.write_word(bank + 0xAAAA, 0xA0);
        memory.write_word(bank + 0x10, 0x1234);
        memory.advance(320);
        const std::vector<uint8_t> working_flash(memory.firmware().begin(), memory.firmware().end());
        memory.write_byte(0x2800, 0x69);
        if (memory.profile.generation == 2) {
            memory.write_byte(0x4100, 0x5A);
            memory.write_byte(0x800000, 0xA5);
        }
        require(cpu.run(10000), "The synthetic no-kick guest must execute through a watchdog reset");
        require(memory.watchdog.expirations == 1 && !memory.watchdog.running && memory.software_resets == 0 &&
                    memory.peek(0x200) == 0xA5 && memory.peek(0x201) == 0x5A && memory.peek(0x2800) == 0x69,
                "A watchdog reset must restart at the profile reset entry, retain RAM and report WRST to the guest");
        require((cpu.state().ps & 0x40) == 0 && cpu.state().instructions == 10000,
                "Watchdog reset must operate independently of I and preserve execution diagnostics");
        require(std::equal(memory.firmware().begin(), memory.firmware().end(), working_flash.begin()) &&
                    original[0x10] == 0xFF && memory.eeprom.bytes()[0x40] == 0x69 && original_eeprom[0x40] == 0x96 &&
                    memory.eeprom.writable,
                "Reset must retain actual guest-programmed working flash and EEPROM without changing source images");
        if (memory.profile.generation == 2) {
            require(memory.peek(0x4100) == 0x5A && memory.peek(0x800000) == 0xA5,
                    "Watchdog reset must retain all three Gen2 RAM regions");
        }
        require(memory.peek(0xA8) == 7 && memory.read_byte_rmw(0xA8) == 7,
                "The guest's WDTC read must acknowledge WRST without debugger intervention");
    }
}

void check_unsupported_low_power_modes() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    memory.write_byte(0xA8, 0);
    for (const uint8_t value: {0x98, 0x58, 0x10, 0x1A, 0x1C}) {
        bool rejected = false;
        try {
            memory.write_byte(0xA0, value);
        } catch (const std::exception &) {
            rejected = true;
        }
        require(rejected && memory.peek(0xA0) == 0x18 && memory.watchdog.running && !memory.software_reset_requested,
                "Unsupported standby/intermittent clocks must stop before creating incorrect watchdog timing");
    }
    memory.write_byte(0xA0, 0x08);
    require(memory.software_reset_requested, "The ordinary RST0 software-reset request must remain supported");
}

void check_reset_during_flash_algorithm() {
    cluster::Memory memory(cluster::profile_for("M90F395H"));
    std::vector<uint8_t> image(memory.profile.flash_size, 0xFF);
    memory.load(image);
    memory.read_byte(0xA8);
    memory.write_byte(0x200, 0x69);
    memory.write_byte(0xA8, 0);
    memory.advance(8191);
    memory.write_byte(0xAE, 0x20);
    memory.write_word(0xF8AAAA, 0xAA);
    memory.write_word(0xF85554, 0x55);
    memory.write_word(0xF8AAAA, 0xA0);
    memory.write_word(0xF80010, 0x1234);
    const uint8_t before = memory.peek(0xAE);
    bool rejected = false;
    try {
        memory.reset(cluster::ResetCause::EXTERNAL);
    } catch (const std::exception &) {
        rejected = true;
    }
    require(rejected && memory.flash.busy() && memory.watchdog.running && memory.peek(0xA8) == 7 &&
                memory.peek(0xAE) == before && memory.peek(0x200) == 0x69,
            "External RST during a flash algorithm must stop before mutating unspecified target or reset state");
    memory.advance(1);
    require(memory.watchdog.reset_requested && memory.flash.busy(),
            "A watchdog can expire while an independently clocked flash algorithm remains active");
    memory.reset(cluster::ResetCause::WATCHDOG);
    require(memory.flash.busy() && !memory.watchdog.running && memory.peek(0xA8) == 0x27 &&
                memory.peek(0x200) == 0x69 && memory.software_resets == 0,
            "Manual §28.8 software/watchdog reset must retain an active flash algorithm and latch WRST");
    memory.advance(319);
    require(!memory.flash.busy() && memory.read_word(0xF80010) == 0x1234,
            "Watchdog reset must not replace real automatic flash programming with invented target data");
    memory.reset(cluster::ResetCause::EXTERNAL);
    require(memory.peek(0xA8) == 0x37 && memory.peek(0x200) == 0x69,
            "An idle external reset must OR-latch ERST and retain committed RAM and flash");
}

} // namespace

int main() {
    try {
        check_intervals_and_kicks();
        check_causes_and_warm_resets();
        check_clock_registers();
        check_guest_reset_and_retention();
        check_reset_during_flash_algorithm();
        check_unsupported_low_power_modes();
        std::cout << "Watchdog source-clock, reset-cause and guest-retention checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
