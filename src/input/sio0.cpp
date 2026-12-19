#include "input/sio0.h"

#include "irq/interrupt_controller.h"

namespace psx {

void Sio0::reset() {
    mode_ = ctrl_ = baud_ = 0;
    rx_ = 0xFF;
    rx_valid_ = irq_flag_ = false;
    ack_delay_ = 0;
    pad_.reset_transfer();
}

u32 Sio0::read(u32 off, u32 size) {
    (void)size;
    switch (off & ~3u) {
    case 0x0: {
        const u32 v = rx_;
        rx_valid_ = false;
        return v | 0xFFFFFF00u;
    }
    case 0x4: return 0x5u | (rx_valid_ ? 2u : 0u) | (irq_flag_ ? 0x200u : 0u);
    case 0x8: return (mode_ | (static_cast<u32>(ctrl_) << 16)) >> ((off & 2) * 8);
    case 0xC: return static_cast<u32>(baud_) << 16 >> ((off & 2) * 8);
    }
    return 0;
}

void Sio0::write(u32 off, u32 v, u32 size) {
    switch (off) {
    case 0x0: transmit(static_cast<u8>(v)); break;
    case 0x8:
        mode_ = static_cast<u16>(v);
        if (size == 4) ctrl_ = static_cast<u16>(v >> 16);
        break;
    case 0xA:
    case 0xC: {
        if (off == 0xC && size != 4) break;
        const u16 c = static_cast<u16>(v);
        if (c & 0x40) {
            reset();
            break;
        }
        if (c & 0x10) irq_flag_ = false;
        if (!(c & 0x02)) pad_.reset_transfer();
        ctrl_ = static_cast<u16>(c & ~0x10u);
        break;
    }
    case 0xE: baud_ = static_cast<u16>(v); break;
    default: break;
    }
}

void Sio0::transmit(u8 byte) {
    if (!(ctrl_ & 1)) return;
    bool ack = false;
    u8 resp = 0xFF;
    if (!(ctrl_ & 0x2000))
        resp = pad_.exchange(byte, ack);
    rx_ = resp;
    rx_valid_ = true;
    if (ack) ack_delay_ = 500;
}

void Sio0::tick(u32 cycles) {
    if (ack_delay_ <= 0) return;
    ack_delay_ -= static_cast<s32>(cycles);
    if (ack_delay_ <= 0) {
        irq_flag_ = true;
        if (ctrl_ & 0x1000) irq_.request(Irq::Controller);
    }
}

}
