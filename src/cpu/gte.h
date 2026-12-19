#pragma once

#include "common/types.h"

namespace psx {

// COP2 registers and geometry commands used by the CPU.
class Gte {
public:
    u32 read_data(u32 reg) const;
    void write_data(u32 reg, u32 value);
    u32 read_ctrl(u32 reg) const;
    void write_ctrl(u32 reg, u32 value);
    void command(u32 command_word);

private:
    u32 data_[32] = {};
    u32 ctrl_[32] = {};
    bool warned_ = false;
};

}
