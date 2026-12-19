#pragma once
#include <functional>
#include <utility>

#include "common/types.h"

namespace psx {

class Bus;
class Gte;
class InterruptController;

// Models the R3000A branch slots and delayed register writes.
class Cpu {
public:
    Cpu(Bus& bus, InterruptController& irq, Gte& gte);

    void reset();
    void step();

    u32 pc() const { return pc_; }
    void set_pc(u32 pc) {
        pc_ = pc;
        next_pc_ = pc + 4;
        branch_ = false;
    }
    u32 reg(u32 index) const { return regs_[index & 31]; }
    void set_reg(u32 index, u32 value) {
        index &= 31;
        regs_[index] = out_regs_[index] = index ? value : 0;
    }
    u32 hi() const { return hi_; }
    u32 lo() const { return lo_; }
    u32 cop0(u32 index) const { return cop0_[index & 31]; }

    void set_tty_callback(std::function<void(char)> cb) { tty_ = std::move(cb); }

private:
    void execute(u32 instr);
    void exception(u32 code, u32 cop = 0);
    void branch(u32 simm) {
        next_pc_ = pc_ + (simm << 2);
        branch_ = true;
    }
    void write_reg(u32 index, u32 value) {
        out_regs_[index] = value;
        out_regs_[0] = 0;
    }
    void schedule_load(u32 index, u32 value);
    void check_hle_hooks();

    Bus& bus_;
    InterruptController& irq_;
    Gte& gte_;

    u32 regs_[32] = {};      // Values read by the current instruction.
    u32 out_regs_[32] = {};  // Register writes staged until the instruction finishes.
    u32 hi_ = 0, lo_ = 0;
    u32 pc_ = 0, next_pc_ = 0, current_pc_ = 0;
    u32 cop0_[32] = {};

    struct PendingLoad {
        u32 reg = 0;
        u32 value = 0;
    } load_;
    u32 applied_load_reg_ = 0;
    bool branch_ = false;
    bool delay_slot_ = false;

    u32 last_exception_pc_ = 0xFFFFFFFFu, last_exception_code_ = 0xFFFFFFFFu;
    u32 last_instruction_pc_ = 0, last_instruction_ = 0;

    std::function<void(char)> tty_;
};

}
