#include "timers/timers.h"

#include "irq/interrupt_controller.h"

namespace psx {

void Timers::reset() {
    for (auto& t : t_) t = {};
}

u32 Timers::read(u32 off) {
    Timer& t = t_[(off >> 4) & 3];
    switch (off & 0xC) {
    case 0x0: return t.counter;
    case 0x4: {
        const u32 m = t.mode;
        t.mode &= ~((1u << 11) | (1u << 12));
        return m;
    }
    case 0x8: return t.target;
    }
    return 0;
}

void Timers::write(u32 off, u32 v) {
    Timer& t = t_[(off >> 4) & 3];
    switch (off & 0xC) {
    case 0x0: t.counter = v & 0xFFFF; break;
    case 0x4:
        t.mode = (v & 0x3FF) | (1u << 10);
        t.counter = 0;
        t.accum = 0;
        break;
    case 0x8: t.target = v & 0xFFFF; break;
    }
}

void Timers::tick(u32 cycles) {
    for (u32 i = 0; i < 3; ++i) {
        Timer& t = t_[i];
        const u32 src = (t.mode >> 8) & 3;
        u32 div = 1;
        if (i == 0 && (src & 1)) div = 6;
        if (i == 1 && (src & 1)) div = 2172;
        if (i == 2 && (src & 2)) div = 8;
        if (i == 2 && (t.mode & 1)) {
            const u32 sync = (t.mode >> 1) & 3;
            if (sync == 0 || sync == 3) continue;
        }
        t.accum += cycles;
        const u32 ticks = t.accum / div;
        t.accum %= div;
        advance(i, ticks);
    }
}

void Timers::advance(u32 i, u32 ticks) {
    Timer& t = t_[i];
    const Irq line = static_cast<Irq>(static_cast<u32>(Irq::Timer0) + i);
    for (u32 n = 0; n < ticks; ++n) {
        ++t.counter;
        if (t.counter == t.target) {
            t.mode |= 1u << 11;
            if (t.mode & (1u << 4)) irq_.request(line);
        }
        if ((t.mode & (1u << 3)) && t.counter > t.target) t.counter = 0;
        if (t.counter > 0xFFFF) {
            t.counter = 0;
            t.mode |= 1u << 12;
            if (t.mode & (1u << 5)) irq_.request(line);
        }
    }
}

}
