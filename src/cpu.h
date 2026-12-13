#ifndef CLUSTER_EMU_CPU_H
#define CLUSTER_EMU_CPU_H

#include "memory.h"

#include <cstddef>
#include <deque>
#include <memory>
#include <string>

class f2mc16_device;

namespace cluster {

struct CpuState {
    uint32_t pc;
    uint32_t accumulator;
    uint16_t ps;
    uint16_t ssp;
    uint16_t usp;
    uint8_t dtb;
    uint8_t adb;
    uint8_t dpr;
    uint64_t instructions;
    uint64_t cycles;
};

struct Instruction {
    uint32_t address;
    uint32_t size;
    std::string text;
};

class Cpu {
public:
    explicit Cpu(Memory &memory);

    ~Cpu();

    void reset(bool hardware_reset = true);

    bool run(size_t instruction_limit);

    CpuState state() const;

    Instruction disassemble(uint32_t address) const;

    Memory &memory;
    std::string stop_reason;
    std::deque<uint32_t> trace;
    uint32_t last_pc = 0;

private:
    std::unique_ptr<f2mc16_device> core;
};

} // namespace cluster

#endif // CLUSTER_EMU_CPU_H
