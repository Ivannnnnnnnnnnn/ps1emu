#include "core/bus.h"

#include <fstream>
#include <iterator>

#include "cdrom/cdrom.h"
#include "common/log.h"
#include "dma/dma.h"
#include "gpu/gpu.h"
#include "input/sio0.h"
#include "irq/interrupt_controller.h"
#include "mdec/mdec.h"
#include "spu/spu.h"
#include "timers/timers.h"

namespace psx {

Bus::Bus() : ram_(kRamSize, 0), bios_(kBiosSize, 0) {}

bool Bus::load_bios_file(const std::string& path, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        error = "cannot open BIOS file: " + path;
        return false;
    }
    std::vector<u8> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() != kBiosSize) {
        error = "BIOS image must be exactly 512 KiB (got " + std::to_string(data.size()) + " bytes)";
        return false;
    }
    return load_bios(data);
}

bool Bus::load_bios(const std::vector<u8>& image) {
    if (image.size() != kBiosSize) return false;
    bios_ = image;
    has_bios_ = true;
    return true;
}

u32 Bus::read_slow(u32 addr, u32 size) {
    if (addr - 0x1F801000u < 0x1000u) return io_read(addr, size);
    if (addr - 0x1F000000u < 0x800000u) return 0xFFFFFFFFu;
    if (addr - 0x1F802000u < 0x2000u) return 0;
    if (addr == 0xFFFE0130u) return cache_control_;
    PSX_LOG(Warn, "unmapped read%u @ %08x", size * 8, addr);
    return 0;
}

void Bus::write_slow(u32 addr, u32 value, u32 size) {
    if (addr - 0x1F801000u < 0x1000u) {
        io_write(addr, value, size);
        return;
    }
    if (addr - 0x1F000000u < 0x800000u) return;
    if (addr - 0x1F802000u < 0x2000u) return;
    if (addr == 0xFFFE0130u) {
        cache_control_ = value;
        return;
    }
    PSX_LOG(Warn, "unmapped write%u @ %08x = %08x", size * 8, addr, value);
}

u32 Bus::io_read(u32 addr, u32 size) {
    const u32 off = addr - 0x1F801000u;

    if (off >= 0x040 && off < 0x050) return dev_.sio0->read(off - 0x40, size);
    if (off >= 0x800 && off < 0x804) {
        if (off == 0x802 && size > 1) return dev_.cdrom->read_data(size);
        return dev_.cdrom->read(off - 0x800);
    }
    if (off >= 0xC00) {
        const u32 a = off - 0xC00;
        if (size == 2) return dev_.spu->read16(a);
        if (size == 1) return (dev_.spu->read16(a & ~1u) >> ((a & 1) * 8)) & 0xFF;
        return dev_.spu->read16(a) | (static_cast<u32>(dev_.spu->read16(a + 2)) << 16);
    }

    const u32 aligned = off & ~3u;
    const u32 shift = (off & 3) * 8;
    u32 reg;
    if (aligned == 0x070 || aligned == 0x074)
        reg = dev_.irq->read(aligned - 0x70);
    else if (off >= 0x080 && off < 0x100)
        reg = dev_.dma->read(aligned - 0x80);
    else if (off >= 0x100 && off < 0x130)
        reg = dev_.timers->read(aligned - 0x100);
    else if (aligned == 0x810)
        reg = dev_.gpu->read_data();
    else if (aligned == 0x814)
        reg = dev_.gpu->read_status();
    else if (aligned == 0x820)
        reg = dev_.mdec->read_data();
    else if (aligned == 0x824)
        reg = dev_.mdec->read_status();
    else
        reg = io_shadow_[aligned >> 2];
    return reg >> shift;
}

void Bus::io_write(u32 addr, u32 value, u32 size) {
    const u32 off = addr - 0x1F801000u;

    if (off >= 0x040 && off < 0x050) {
        dev_.sio0->write(off - 0x40, value, size);
        return;
    }
    if (off >= 0x800 && off < 0x804) {
        dev_.cdrom->write(off - 0x800, static_cast<u8>(value));
        return;
    }
    if (off >= 0xC00) {
        const u32 a = off - 0xC00;
        if (size == 2) {
            dev_.spu->write16(a, static_cast<u16>(value));
        } else if (size == 4) {
            dev_.spu->write16(a, static_cast<u16>(value));
            dev_.spu->write16(a + 2, static_cast<u16>(value >> 16));
        } else {
            u16 cur = dev_.spu->read16(a & ~1u);
            const u32 sh = (a & 1) * 8;
            cur = static_cast<u16>((cur & ~(0xFFu << sh)) | ((value & 0xFF) << sh));
            dev_.spu->write16(a & ~1u, cur);
        }
        return;
    }

    const u32 aligned = off & ~3u;
    const u32 shift = (off & 3) * 8;
    const u32 v = size == 4 ? value : (value & ((1u << (size * 8)) - 1)) << shift;
    if (aligned == 0x070 || aligned == 0x074)
        dev_.irq->write(aligned - 0x70, v);
    else if (off >= 0x080 && off < 0x100)
        dev_.dma->write(aligned - 0x80, v);
    else if (off >= 0x100 && off < 0x130)
        dev_.timers->write(aligned - 0x100, v);
    else if (aligned == 0x810)
        dev_.gpu->gp0(value);
    else if (aligned == 0x814)
        dev_.gpu->gp1(value);
    else if (aligned == 0x820)
        dev_.mdec->write_data(v);
    else if (aligned == 0x824)
        dev_.mdec->write_control(v);
    else {
        const u32 mask = size == 4 ? 0xFFFFFFFFu : (((1u << (size * 8)) - 1) << shift);
        io_shadow_[aligned >> 2] = (io_shadow_[aligned >> 2] & ~mask) | (v & mask);
        PSX_LOG(Trace, "unhandled IO write%u @ %08x = %08x", size * 8, addr, value);
    }
}

}
