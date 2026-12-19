#pragma once
#include "common/types.h"

namespace psx {

enum class PadButton : u32 {
    Select = 0, L3, R3, Start, Up, Right, Down, Left,
    L2, R2, L1, R1, Triangle, Circle, Cross, Square,
};

class Pad {
public:
    void set_button(PadButton b, bool pressed) {
        const u16 bit = static_cast<u16>(1u << static_cast<u32>(b));
        if (pressed)
            buttons_ &= static_cast<u16>(~bit);
        else
            buttons_ |= bit;
    }

    void set_pressed_mask(u16 pressed) { buttons_ = static_cast<u16>(~pressed); }
    void reset_transfer() { phase_ = 0; }

    u8 exchange(u8 tx, bool& ack);

private:
    u16 buttons_ = 0xFFFF;
    u32 phase_ = 0;
};

}
