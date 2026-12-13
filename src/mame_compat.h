#ifndef CLUSTER_EMU_MAME_COMPAT_H
#define CLUSTER_EMU_MAME_COMPAT_H

#include <cstdint>
#include <cstdio>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;
using offs_t = uint32_t;

class address_space {
public:
    virtual ~address_space() = default;

    virtual uint8_t read_byte(uint32_t address) = 0;

    virtual uint8_t read_byte_rmw(uint32_t address) {
        return read_byte(address);
    }

    virtual void write_byte(uint32_t address, uint8_t value) = 0;

    virtual uint8_t peek(uint32_t address) const = 0;

    virtual uint16_t read_word(uint32_t address) {
        const uint16_t low = read_byte(address);
        return low | (static_cast<uint16_t>(read_byte(address + 1)) << 8);
    }

    uint32_t read_dword(uint32_t address) {
        const uint32_t low = read_word(address);
        return low | (static_cast<uint32_t>(read_word(address + 2)) << 16);
    }

    virtual uint16_t read_word_rmw(uint32_t address) {
        const uint16_t low = read_byte_rmw(address);
        return low | (static_cast<uint16_t>(read_byte_rmw(address + 1)) << 8);
    }

    uint32_t read_dword_rmw(uint32_t address) {
        const uint32_t low = read_word_rmw(address);
        return low | (static_cast<uint32_t>(read_word_rmw(address + 2)) << 16);
    }

    virtual void write_word(uint32_t address, uint16_t value) {
        write_byte(address, value & 0xFF);
        write_byte(address + 1, value >> 8);
    }

    void write_dword(uint32_t address, uint32_t value) {
        write_word(address, value & 0xFFFF);
        write_word(address + 2, value >> 16);
    }
};

class data_buffer {
public:
    explicit data_buffer(const address_space &memory) : memory(memory) {}

    uint8_t r8(uint32_t address) const {
        return memory.peek(address);
    }

    uint16_t r16(uint32_t address) const {
        return r8(address) | (static_cast<uint16_t>(r8(address + 1)) << 8);
    }

    uint32_t r32(uint32_t address) const {
        return r16(address) | (static_cast<uint32_t>(r16(address + 2)) << 16);
    }

private:
    const address_space &memory;
};

constexpr uint32_t SUPPORTED = 0x80000000;
constexpr uint32_t STEP_OUT = 0x40000000;
constexpr uint32_t STEP_OVER = 0x20000000;
constexpr uint32_t STEP_COND = 0x10000000;
constexpr uint32_t PAGED = 1;

constexpr uint16_t swapendian_int16(uint16_t value) {
    return static_cast<uint16_t>((value << 8) | (value >> 8));
}

template <typename T> constexpr auto BIT(T value, unsigned shift, unsigned count = 1) {
    return static_cast<unsigned>((value >> shift) & ((uint64_t{1} << count) - 1));
}

namespace util {

inline const char *format_arg(std::string_view value) {
    return value.data();
}

inline const char *format_arg(const std::string &value) {
    return value.c_str();
}

template <typename T> T format_arg(T value) {
    return value;
}

template <typename... Args> void stream_format(std::ostream &stream, const char *format, Args... args) {
    const int size = std::snprintf(nullptr, 0, format, format_arg(args)...);
    if (size < 0) {
        throw std::runtime_error("Cannot format disassembly");
    }
    std::vector<char> buffer(static_cast<size_t>(size) + 1);
    std::snprintf(buffer.data(), buffer.size(), format, format_arg(args)...);
    stream << buffer.data();
}

} // namespace util

template <typename... Args> [[noreturn]] void fatalerror(const char *format, Args... args) {
    char buffer[512];
    if constexpr (sizeof...(args) == 0) {
        std::snprintf(buffer, sizeof(buffer), "%s", format);
    } else {
        std::snprintf(buffer, sizeof(buffer), format, args...);
    }
    throw std::runtime_error(buffer);
}

#endif // CLUSTER_EMU_MAME_COMPAT_H
