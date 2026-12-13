#include "cpu.h"

#include "f2mc16.h"
#include "f2mc16d.h"

#include <algorithm>
#include <sstream>

void f2mc16_device::instruction_hook(u32 address) {
    --instruction_budget;
    ++instruction_count;
    static_cast<cluster::Memory *>(m_program)->current_pc = address;
}

u8 f2mc16_device::standard_irq_callback(u8, u16) {
    const auto result = static_cast<cluster::Memory *>(m_program)->acknowledge_interrupt();
    m_icount -= static_cast<int>(result.cycles);
    return result.vector;
}

namespace cluster {

Cpu::Cpu(Memory &memory) : memory(memory) {
    reset();
}

Cpu::~Cpu() = default;

void Cpu::reset(bool hardware_reset) {
    memory.reset();
    core = std::make_unique<f2mc16_device>();
    core->m_program = &memory;
    core->m_irq_level = 7;
    core->device_reset();
    if (hardware_reset) {
        core->m_pcb = memory.profile.reset_address >> 16;
        core->m_pc = memory.profile.reset_address & 0xFFFF;
    }
    stop_reason.clear();
    trace.clear();
    last_pc = state().pc;
}

bool Cpu::run(size_t instruction_limit) {
    if (memory.firmware().empty()) {
        stop_reason = "Load firmware before executing the CPU";
        return false;
    }
    stop_reason.clear();
    instruction_limit = std::min<size_t>(instruction_limit, 100000);
    const auto reset_core = [this](ResetCause cause) {
        memory.reset(cause);
        core->device_reset();
        core->m_irq_level = 7;
        core->m_pcb = memory.profile.reset_address >> 16;
        core->m_pc = memory.profile.reset_address & 0xFFFF;
    };
    for (size_t index = 0; index < instruction_limit; ++index) {
        core->m_icount = 100000;
        if (memory.watchdog.reset_requested) {
            reset_core(ResetCause::WATCHDOG);
        }
        memory.current_pc = state().pc;
        const auto request = memory.next_interrupt();
        if (request.vector != 0 && (core->m_ps & 0x40) != 0 && request.level < (core->m_ps >> 13) &&
            !core->m_irq_inhibit && !core->m_prefix_valid && !core->m_ncc) {
            try {
                const auto result = memory.acknowledge_interrupt();
                if (result.vector != 0) {
                    core->take_irq_vector(result.vector);
                    core->m_ps = static_cast<uint16_t>((core->m_ps & 0x1FFF) | (request.level << 13));
                }
                core->cycle_count += result.cycles;
                memory.advance(result.cycles);
                if (memory.watchdog.reset_requested) {
                    reset_core(ResetCause::WATCHDOG);
                }
            } catch (const std::exception &error) {
                stop_reason = error.what();
                return false;
            }
        }
        last_pc = state().pc;
        if (trace.size() == 512) {
            trace.pop_front();
        }
        trace.push_back(last_pc);
        const auto checkpoint = *core;
        core->m_icount = 100000;
        core->m_irq_level = 7;
        memory.current_pc = last_pc;
        core->instruction_budget = 1;
        const uint64_t before = core->instruction_count;
        try {
            // Prefixes are part of the following instruction, not standalone steps.
            size_t prefix_guard = 0;
            do {
                core->execute_run();
                if (++prefix_guard > 16) {
                    throw std::runtime_error("Invalid instruction prefix chain");
                }
            } while (core->m_prefix_valid || core->m_ncc);
        } catch (const std::exception &error) {
            *core = checkpoint;
            stop_reason = error.what();
            return false;
        }
        if (core->instruction_count == before) {
            stop_reason = "CPU made no instruction progress";
            return false;
        }
        const uint64_t cycles = static_cast<uint64_t>(100000 - core->m_icount);
        core->cycle_count += cycles;
        try {
            memory.advance(cycles);
        } catch (const std::exception &error) {
            stop_reason = error.what();
            return false;
        }
        if (memory.watchdog.reset_requested || memory.software_reset_requested) {
            reset_core(memory.watchdog.reset_requested ? ResetCause::WATCHDOG : ResetCause::SOFTWARE);
        }
    }
    return true;
}

CpuState Cpu::state() const {
    return {(static_cast<uint32_t>(core->m_pcb) << 16) | core->m_pc,
            core->m_acc,
            core->m_ps,
            core->m_ssp,
            core->m_usp,
            core->m_dtb,
            core->m_adb,
            core->m_dpr,
            core->instruction_count,
            core->cycle_count};
}

Instruction Cpu::disassemble(uint32_t address) const {
    f2mc16_disassembler decoder;
    const data_buffer buffer(memory);
    std::ostringstream text;
    const uint32_t result = decoder.disassemble(text, address, buffer, buffer);
    return {address, std::max<uint32_t>(1, result & 0xFFFF), text.str()};
}

} // namespace cluster
