#pragma once
#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "common/types.h"

namespace psx {

class CdRom;
class Dma;
class Gpu;
class InterruptController;
class Mdec;
class Sio0;
class Spu;
class Timers;

struct BusDevices {
    InterruptController* irq = nullptr;
    Dma* dma = nullptr;
    Gpu* gpu = nullptr;
    Timers* timers = nullptr;
    CdRom* cdrom = nullptr;
    Spu* spu = nullptr;
    Mdec* mdec = nullptr;
    Sio0* sio0 = nullptr;
};

class Bus {
public:
    static constexpr u32 kRamSize = 2 * 1024 * 1024;
    static constexpr u32 kBiosSize = 512 * 1024;
    static constexpr u32 kScratchSize = 1024;

    Bus();

    void connect(const BusDevices& devices) { dev_ = devices; }
    bool load_bios_file(const std::string& path, std::string& error);
    bool load_bios(const std::vector<u8>& image);
    bool has_bios() const { return has_bios_; }

    u8* ram() { return ram_.data(); }

    template <typename T>
    T read(u32 vaddr) {
        const u32 addr = vaddr & kRegionMask[vaddr >> 29];
        if (addr < 0x00800000u) {
            T v;
            std::memcpy(&v, &ram_[addr & (kRamSize - 1)], sizeof(T));
            return v;
        }
        if (addr - 0x1FC00000u < kBiosSize) {
            T v;
            std::memcpy(&v, &bios_[addr - 0x1FC00000u], sizeof(T));
            return v;
        }
        if (addr - 0x1F800000u < kScratchSize) {
            T v;
            std::memcpy(&v, &scratch_[addr - 0x1F800000u], sizeof(T));
            return v;
        }
        return static_cast<T>(read_slow(addr, sizeof(T)));
    }

    template <typename T>
    void write(u32 vaddr, T value) {
        const u32 addr = vaddr & kRegionMask[vaddr >> 29];
        if (addr < 0x00800000u) {
            std::memcpy(&ram_[addr & (kRamSize - 1)], &value, sizeof(T));
            return;
        }
        if (addr - 0x1F800000u < kScratchSize) {
            std::memcpy(&scratch_[addr - 0x1F800000u], &value, sizeof(T));
            return;
        }
        write_slow(addr, static_cast<u32>(value), sizeof(T));
    }

private:

    static constexpr u32 kRegionMask[8] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                           0x7FFFFFFFu, 0x1FFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};

    u32 read_slow(u32 addr, u32 size);
    void write_slow(u32 addr, u32 value, u32 size);
    u32 io_read(u32 addr, u32 size);
    void io_write(u32 addr, u32 value, u32 size);

    std::vector<u8> ram_;
    std::vector<u8> bios_;
    std::array<u8, kScratchSize> scratch_{};
    std::array<u32, 0x400> io_shadow_{};
    u32 cache_control_ = 0;
    bool has_bios_ = false;
    BusDevices dev_;
};

}
