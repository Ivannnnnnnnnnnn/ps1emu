#include "input/pad.h"

namespace psx {

u8 Pad::exchange(u8 tx, bool& ack) {
    ack = false;
    switch (phase_) {
    case 0:
        if (tx == 0x01) {
            phase_ = 1;
            ack = true;
        }
        return 0xFF;
    case 1:
        if (tx == 0x42) {
            phase_ = 2;
            ack = true;
            return 0x41;
        }
        phase_ = 0;
        return 0xFF;
    case 2: phase_ = 3; ack = true; return 0x5A;
    case 3: phase_ = 4; ack = true; return static_cast<u8>(buttons_ & 0xFF);
    default: phase_ = 0; return static_cast<u8>(buttons_ >> 8);
    }
}

}
