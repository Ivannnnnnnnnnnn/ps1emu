#include "dma/dma.h"

#include <cstring>

#include "cdrom/cdrom.h"
#include "common/log.h"
#include "core/bus.h"
#include "gpu/gpu.h"
#include "irq/interrupt_controller.h"
#include "mdec/mdec.h"
#include "spu/spu.h"

namespace psx {
namespace {
enum Port : u32 { kMdecIn, kMdecOut, kGpu, kCdRom, kSpu, kPio, kOtc };
constexpr u32 kRamMask = 0x1FFFFC;
}

Dma::Dma(Bus& bus, Gpu& gpu, CdRom& cdrom, Spu& spu, Mdec& mdec, InterruptController& irq)
    : bus_(bus), gpu_(gpu), cdrom_(cdrom), spu_(spu), mdec_(mdec), irq_(irq) {}

void Dma::reset() {
    for (auto& c : ch_) c = {};
    dpcr_ = 0x07654321;
    dicr_ = 0;
    irq_active_ = false;
}

u32 Dma::dicr_value() const {
    const bool force = dicr_ & (1u << 15);
    const u32 enable = (dicr_ >> 16) & 0x7F;
    const bool master = dicr_ & (1u << 23);
    const u32 flags = (dicr_ >> 24) & 0x7F;
    const bool irq = force || (master && (enable & flags));
    return (dicr_ & 0x7FFFFFFFu) | (irq ? 0x80000000u : 0);
}

u32 Dma::read(u32 off) const {
    if (off < 0x70) {
        const Channel& c = ch_[off >> 4];
        switch (off & 0xC) {
        case 0x0: return c.madr;
        case 0x4: return c.bcr;
        case 0x8: return c.chcr;
        }
        return 0;
    }
    if (off == 0x70) return dpcr_;
    if (off == 0x74) return dicr_value();
    return 0;
}

void Dma::write(u32 off, u32 v) {
    if (off < 0x70) {
        const u32 idx = off >> 4;
        Channel& c = ch_[idx];
        switch (off & 0xC) {
        case 0x0: c.madr = v & 0xFFFFFF; break;
        case 0x4: c.bcr = v; break;
        case 0x8:
            c.chcr = (idx == kOtc) ? (v & 0x51000002u) : (v & 0x71770703u);
            maybe_start(idx);
            break;
        }
    } else if (off == 0x70) {
        dpcr_ = v;
    } else if (off == 0x74) {
        const u32 flags = (dicr_ & 0x7F000000u) & ~(v & 0x7F000000u);
        dicr_ = (v & 0x00FF803Fu) | flags;
        update_irq();
    }
}

void Dma::maybe_start(u32 ch) {
    const u32 chcr = ch_[ch].chcr;
    if (!(chcr & (1u << 24))) return;
    if (!((dpcr_ >> (ch * 4 + 3)) & 1)) return;
    if (((chcr >> 9) & 3) == 0 && !(chcr & (1u << 28))) return;
    if (ch == kMdecOut && !mdec_.has_output()) return;
    run(ch);
    finish(ch);
    if (ch == kMdecIn) maybe_start(kMdecOut);
}

void Dma::finish(u32 ch) {
    ch_[ch].chcr &= ~((1u << 24) | (1u << 28));
    if (dicr_ & (1u << (16 + ch))) dicr_ |= 1u << (24 + ch);
    update_irq();
}

void Dma::update_irq() {
    const bool active = (dicr_value() & 0x80000000u) != 0;
    if (active && !irq_active_) irq_.request(Irq::Dma);
    irq_active_ = active;
}

void Dma::run(u32 ch) {
    Channel& c = ch_[ch];
    u8* ram = bus_.ram();
    auto rd = [&](u32 a) {
        u32 v;
        std::memcpy(&v, ram + (a & kRamMask), 4);
        return v;
    };
    auto wr = [&](u32 a, u32 v) { std::memcpy(ram + (a & kRamMask), &v, 4); };

    const bool from_ram = c.chcr & 1;
    const s32 step = (c.chcr & 2) ? -4 : 4;
    const u32 sync = (c.chcr >> 9) & 3;
    u32 addr = c.madr & kRamMask;

    u32 words = 0;
    if (sync == 0) {
        words = c.bcr & 0xFFFF;
        if (!words) words = 0x10000;
    } else if (sync == 1) {
        words = (c.bcr & 0xFFFF) * (c.bcr >> 16);
    }

    switch (ch) {
    case kMdecIn:
        for (u32 i = 0; i < words; ++i, addr = (addr + step) & kRamMask) {
            if (from_ram)
                mdec_.dma_write(rd(addr));
            else
                wr(addr, mdec_.dma_read());
        }
        break;
    case kMdecOut:
        for (u32 i = 0; i < words; ++i, addr = (addr + step) & kRamMask) {
            if (from_ram)
                mdec_.dma_write(rd(addr));
            else
                wr(addr, mdec_.dma_read());
        }
        break;
    case kOtc: {
        // Each ordering-table entry links to the previous word in RAM.
        u32 n = c.bcr & 0xFFFF;
        if (!n) n = 0x10000;
        for (; n > 0; --n) {
            const u32 next = (addr - 4) & 0x1FFFFF;
            wr(addr, n == 1 ? 0xFFFFFFu : next);
            addr = next;
        }
        break;
    }
    case kGpu:
        if (sync == 2) {

            for (int guard = 0; guard < 0x40000; ++guard) {
                const u32 header = rd(addr);
                const u32 count = header >> 24;
                for (u32 i = 0; i < count; ++i) gpu_.gp0(rd(addr + 4 + 4 * i));
                if (header & 0x800000) break;
                addr = header & kRamMask;
            }
        } else if (from_ram) {
            for (u32 i = 0; i < words; ++i, addr = (addr + step) & kRamMask) gpu_.gp0(rd(addr));
        } else {
            for (u32 i = 0; i < words; ++i, addr = (addr + step) & kRamMask) wr(addr, gpu_.read_data());
        }
        break;
    case kCdRom:
        for (u32 i = 0; i < words; ++i, addr = (addr + step) & kRamMask) wr(addr, cdrom_.dma_read());
        break;
    case kSpu:
        for (u32 i = 0; i < words; ++i, addr = (addr + step) & kRamMask) {
            if (from_ram)
                spu_.dma_write(rd(addr));
            else
                wr(addr, spu_.dma_read());
        }
        break;
    default:
        PSX_LOG(Trace, "DMA channel %u not implemented", ch);
        break;
    }
}

}
