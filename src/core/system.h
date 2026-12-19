#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "cdrom/cdrom.h"
#include "core/bus.h"
#include "cpu/cpu.h"
#include "disc/disc_image.h"
#include "cpu/gte.h"
#include "dma/dma.h"
#include "gpu/gpu.h"
#include "input/sio0.h"
#include "irq/interrupt_controller.h"
#include "loader/psx_exe.h"
#include "mdec/mdec.h"
#include "spu/spu.h"
#include "timers/timers.h"

namespace psx {

// Owns the emulated devices and advances them with the CPU.
class System {
public:
    static constexpr u32 kCyclesPerInstruction = 2;
    static constexpr u32 kDeviceBatch = 32;
    static constexpr u32 kShellEntry = 0x80030000u;

    System();

    bool load_bios_file(const std::string& path, std::string& error);
    bool load_bios(const std::vector<u8>& image) { return bus_.load_bios(image); }

    bool load_disc(const std::string& path, std::string& error);
    const DiscImage* disc() const { return disc_.get(); }
    void set_cd_speed(u32 multiplier) { cdrom_.set_speed(multiplier); }
    void reset();

    void sideload_exe(PsxExe exe) { pending_exe_ = std::move(exe); }

    void step();
    void run_instructions(u64 count);
    void run_frame();
    std::vector<s16> take_audio_samples();

    Cpu& cpu() { return cpu_; }
    Bus& bus() { return bus_; }
    Gpu& gpu() { return gpu_; }
    Pad& pad() { return sio0_.pad(); }

private:
    void tick_devices(u32 cycles);
    void install_exe(const PsxExe& exe);

    Bus bus_;
    InterruptController irq_;
    Gte gte_;
    Gpu gpu_;
    Spu spu_;
    Mdec mdec_;
    CdRom cdrom_;
    Timers timers_;
    Sio0 sio0_;
    Dma dma_;
    Cpu cpu_;

    std::shared_ptr<DiscImage> disc_;
    std::optional<PsxExe> pending_exe_;
    u32 batch_ = 0;
};

}
