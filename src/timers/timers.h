#pragma once
#include "common/types.h"

namespace psx {

class InterruptController;

class Timers {
public:
    explicit Timers(InterruptController& irq) : irq_(irq) {}

    void reset();
    u32 read(u32 offset);
    void write(u32 offset, u32 value);
    void tick(u32 cpu_cycles);

private:
    struct Timer {
        u32 counter = 0, mode = 0, target = 0;
        u32 accum = 0;
    };
    void advance(u32 index, u32 ticks);

    InterruptController& irq_;
    Timer t_[3];
};

}
