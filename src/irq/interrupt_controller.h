#pragma once
#include "common/types.h"

namespace psx {

enum class Irq : u32 {
    VBlank = 0,
    Gpu = 1,
    CdRom = 2,
    Dma = 3,
    Timer0 = 4,
    Timer1 = 5,
    Timer2 = 6,
    Controller = 7,
    Sio = 8,
    Spu = 9,
    Lightpen = 10,
};

class InterruptController {
public:
    void reset() { stat_ = mask_ = 0; }
    void request(Irq irq) { stat_ |= 1u << static_cast<u32>(irq); }
    bool pending() const { return (stat_ & mask_) != 0; }

    u32 read(u32 offset) const { return offset == 0 ? stat_ : mask_; }
    void write(u32 offset, u32 value) {
        if (offset == 0)
            stat_ &= value;
        else
            mask_ = value & 0x7FF;
    }

private:
    u32 stat_ = 0;
    u32 mask_ = 0;
};

}
