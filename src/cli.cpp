#include "bitmap.h"
#include "cpu.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>

namespace {

uint32_t parse_number(std::string_view text) {
    const bool hex = text.starts_with("0x") || text.starts_with("0X");
    if (hex) {
        text.remove_prefix(2);
    }
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, hex ? 16 : 10);
    if (error != std::errc{} || end != text.data() + text.size() || text.empty()) {
        throw std::invalid_argument("Invalid number: " + std::string(text));
    }
    return value;
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc < 2 || std::string_view(argv[1]) == "--help") {
            std::cout << "Usage: cluster-cli DUMP [--steps N] [--explore-io] [--vector-reset]\n"
                         "       [--disassemble 0xADDRESS] [--trace FILE.csv] [--serial-trace FILE.csv] [--can-trace "
                         "FILE.csv]\n"
                         "       [--chip M90F394H|M90F395H] [--eeprom FILE.bin]\n"
                         "       [--lcd FILE.pgm] [--lcd-trace FILE.csv]\n"
                         "       [--bitmap FILE.pbm --offset 0xN --width N --height N --layout N]\n"
                         "Layouts: 0=row MSB, 1=row LSB, 2=column MSB, 3=column LSB, 4=page LSB, 5=page MSB\n";
            return argc < 2 ? 2 : 0;
        }
        std::string_view chip = "M90F394H";
        for (int index = 2; index < argc; ++index) {
            if (std::string_view(argv[index]) == "--chip") {
                if (index + 1 >= argc) {
                    throw std::invalid_argument("Missing value for --chip");
                }
                chip = argv[++index];
            }
        }
        cluster::Memory memory(cluster::profile_for(chip));
        memory.load(std::filesystem::path(argv[1]));
        cluster::Cpu cpu(memory);
        cluster::BitmapSettings bitmap;
        uint32_t steps = 0;
        uint32_t disassembly_address = memory.profile.reset_address;
        std::string trace_path;
        std::string serial_trace_path;
        std::string can_trace_path;
        std::string lcd_path;
        std::string lcd_trace_path;
        std::string bitmap_path;
        for (int index = 2; index < argc; ++index) {
            const std::string_view argument(argv[index]);
            if (argument == "--explore-io") {
                memory.strict_io = false;
                continue;
            }
            if (argument == "--vector-reset") {
                cpu.reset(false);
                continue;
            }
            if (index + 1 >= argc) {
                throw std::invalid_argument("Missing value for " + std::string(argument));
            }
            const std::string_view value(argv[++index]);
            if (argument == "--chip") {
                continue;
            } else if (argument == "--steps") {
                steps = parse_number(value);
            } else if (argument == "--disassemble") {
                disassembly_address = parse_number(value);
            } else if (argument == "--trace") {
                trace_path = value;
            } else if (argument == "--serial-trace") {
                serial_trace_path = value;
            } else if (argument == "--can-trace") {
                can_trace_path = value;
            } else if (argument == "--lcd") {
                lcd_path = value;
            } else if (argument == "--lcd-trace") {
                lcd_trace_path = value;
            } else if (argument == "--eeprom") {
                memory.eeprom.load(std::filesystem::path(value));
            } else if (argument == "--bitmap") {
                bitmap_path = value;
            } else if (argument == "--offset") {
                bitmap.offset = parse_number(value);
            } else if (argument == "--width") {
                bitmap.width = static_cast<int>(parse_number(value));
            } else if (argument == "--height") {
                bitmap.height = static_cast<int>(parse_number(value));
            } else if (argument == "--layout") {
                const auto layout = parse_number(value);
                if (layout > 5) {
                    throw std::invalid_argument("Layout must be 0..5");
                }
                bitmap.layout = static_cast<cluster::PixelLayout>(layout);
            } else {
                throw std::invalid_argument("Unknown option: " + std::string(argument));
            }
        }
        std::cout << "Chip: " << memory.profile.chip << "  Flash: " << memory.firmware().size() << " bytes\n";
        for (unsigned index = 0; index < 16; ++index) {
            const auto instruction = cpu.disassemble(disassembly_address);
            std::cout << std::hex << std::uppercase << std::setfill('0') << std::setw(6) << instruction.address << "  "
                      << instruction.text << '\n';
            disassembly_address =
                (disassembly_address & 0xFF0000) | ((disassembly_address + instruction.size) & 0xFFFF);
        }
        bool success = true;
        for (uint32_t remaining = steps; remaining > 0;) {
            const uint32_t batch = std::min<uint32_t>(remaining, 100000);
            success = cpu.run(batch);
            remaining -= batch;
            if (!success) {
                break;
            }
        }
        const auto state = cpu.state();
        std::cout << "PC=0x" << std::hex << state.pc << " A=0x" << state.accumulator << " PS=0x" << state.ps << std::dec
                  << " instructions=" << state.instructions << " cycles~=" << state.cycles
                  << " IO read/write=" << memory.io_reads << '/' << memory.io_writes
                  << " software resets=" << memory.software_resets << " interrupts=" << memory.interrupts
                  << " EI2OS transfers=" << memory.ei2os_transfers << " SPI bytes=" << memory.serial_bytes << '\n';
        std::cout << "LCD index/data writes=" << memory.lcd.command_writes << '/' << memory.lcd.data_writes
                  << " read strobes=" << memory.lcd.read_strobes << " raster=" << memory.lcd.width() << 'x'
                  << memory.lcd.height() << '\n';
        if (!cpu.stop_reason.empty()) {
            std::cout << "Stopped: " << cpu.stop_reason << '\n';
        }
        std::cout << "External EEPROM: " << (memory.eeprom.loaded() ? "loaded (read-only)" : "disconnected")
                  << " reads=" << memory.eeprom.reads << " unsupported=" << memory.eeprom.unsupported_commands
                  << " blocked writes=" << memory.eeprom.blocked_writes << '\n';
        if (!trace_path.empty()) {
            std::ofstream output(trace_path);
            if (!output) {
                throw std::runtime_error("Cannot create trace file");
            }
            output << "pc,address,value,direction\n";
            for (const auto &event: memory.events) {
                output << std::hex << event.pc << ',' << event.address << ',' << static_cast<unsigned>(event.value)
                       << ',' << (event.write ? 'W' : 'R') << '\n';
            }
            if (!output) {
                throw std::runtime_error("Cannot write complete trace");
            }
        }
        if (!bitmap_path.empty()) {
            const auto image = cluster::decode_bitmap(memory.firmware(), bitmap);
            if (image.missing_bytes) {
                throw std::invalid_argument("Bitmap extends beyond firmware");
            }
            cluster::save_pbm(image, bitmap_path);
        }
        if (!serial_trace_path.empty()) {
            std::ofstream output(serial_trace_path);
            if (!output) {
                throw std::runtime_error("Cannot create SPI trace file");
            }
            output << "pc,tx,rx,port_b,direction_b,port_3,direction_3,mode,control,prescaler\n";
            for (const auto &event: memory.serial_events) {
                output << std::hex << event.pc << ',' << static_cast<unsigned>(event.transmitted) << ','
                       << static_cast<unsigned>(event.received) << ',' << static_cast<unsigned>(event.port_b) << ','
                       << static_cast<unsigned>(event.direction_b) << ',' << static_cast<unsigned>(event.port_3) << ','
                       << static_cast<unsigned>(event.direction_3) << ',' << static_cast<unsigned>(event.mode) << ','
                       << static_cast<unsigned>(event.control) << ',' << static_cast<unsigned>(event.prescaler) << '\n';
            }
            if (!output) {
                throw std::runtime_error("Cannot write complete SPI trace");
            }
        }
        if (!can_trace_path.empty()) {
            std::ofstream output(can_trace_path);
            if (!output) {
                throw std::runtime_error("Cannot create CAN trace file");
            }
            output << "controller,cycles,direction,identifier,extended,remote,dlc,data,status,buffer\n";
            for (size_t unit = 0; unit < memory.can.size(); ++unit) {
                for (const auto &event: memory.can[unit].events) {
                    output << std::dec << unit << ',' << event.cycles << ','
                           << (event.status == cluster::CanStatus::TRANSMITTED ? "TX" : "RX") << ',' << std::hex
                           << event.frame.identifier << ',' << event.frame.extended << ',' << event.frame.remote << ','
                           << static_cast<unsigned>(event.frame.length) << ',';
                    if (!event.frame.remote) {
                        for (unsigned index = 0; index < event.frame.length; ++index) {
                            if (index != 0) {
                                output << ' ';
                            }
                            output << std::setfill('0') << std::setw(2)
                                   << static_cast<unsigned>(event.frame.data[index]);
                        }
                    }
                    output << ',' << std::dec << static_cast<unsigned>(event.status) << ','
                           << static_cast<unsigned>(event.buffer) << '\n';
                }
            }
            if (!output) {
                throw std::runtime_error("Cannot write complete CAN trace");
            }
        }
        if (!lcd_path.empty()) {
            std::ofstream output(lcd_path, std::ios::binary);
            const auto pixels = memory.lcd.frame();
            output << "P5\n" << memory.lcd.width() << ' ' << memory.lcd.height() << "\n255\n";
            output.write(reinterpret_cast<const char *>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
            if (!output) {
                throw std::runtime_error("Cannot write complete LCD raster");
            }
        }
        if (!lcd_trace_path.empty()) {
            std::ofstream output(lcd_trace_path);
            output << "pc,cycles,controller,access,index,value\n";
            for (const auto &event: memory.lcd.events) {
                output << std::hex << event.pc << ',' << std::dec << event.cycles << ','
                       << static_cast<unsigned>(event.chip) << ','
                       << (event.write ? (event.data ? "DATA" : "INDEX") : "READ") << ',' << std::hex
                       << static_cast<unsigned>(event.index) << ',' << static_cast<unsigned>(event.value) << '\n';
            }
            if (!output) {
                throw std::runtime_error("Cannot write complete LCD trace");
            }
        }
        return success ? 0 : 1;
    } catch (const std::exception &error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 2;
    }
}
