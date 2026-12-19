#pragma once
#include "common/types.h"

namespace psx {

class Bus;
class CdRom;
class Gpu;
class InterruptController;
class Mdec;
class Spu;

// Routes memory transfers between RAM and the hardware devices.
class Dma {
public:
    Dma(Bus& bus, Gpu& gpu, CdRom& cdrom, Spu& spu, Mdec& mdec, InterruptController& irq);

    void reset();
    u32 read(u32 offset) const;
    void write(u32 offset, u32 value);

private:
    struct Channel {
        u32 madr = 0, bcr = 0, chcr = 0;
    };

    void maybe_start(u32 ch);
    void run(u32 ch);
    void finish(u32 ch);
    void update_irq();
    u32 dicr_value() const;

    Bus& bus_;
    Gpu& gpu_;
    CdRom& cdrom_;
    Spu& spu_;
    Mdec& mdec_;
    InterruptController& irq_;

    Channel ch_[7];
    u32 dpcr_ = 0x07654321;
    u32 dicr_ = 0;
    bool irq_active_ = false;
};

}
