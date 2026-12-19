#pragma once
#include "common/types.h"
#include "input/pad.h"

namespace psx {

class InterruptController;

class Sio0 {
public:
    explicit Sio0(InterruptController& irq) : irq_(irq) {}

    void reset();
    u32 read(u32 offset, u32 size);
    void write(u32 offset, u32 value, u32 size);
    void tick(u32 cpu_cycles);
    Pad& pad() { return pad_; }

private:
    void transmit(u8 byte);

    InterruptController& irq_;
    Pad pad_;
    u16 mode_ = 0, ctrl_ = 0, baud_ = 0;
    u8 rx_ = 0xFF;
    bool rx_valid_ = false;
    bool irq_flag_ = false;
    s32 ack_delay_ = 0;
};

}
