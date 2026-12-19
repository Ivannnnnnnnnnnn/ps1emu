#include "core/system.h"

#include <algorithm>
#include <cstring>

#include "common/log.h"

namespace psx {

System::System()
    : gpu_(irq_),
      cdrom_(irq_),
      timers_(irq_),
      sio0_(irq_),
      dma_(bus_, gpu_, cdrom_, spu_, mdec_, irq_),
      cpu_(bus_, irq_, gte_) {
    BusDevices d;
    d.irq = &irq_;
    d.dma = &dma_;
    d.gpu = &gpu_;
    d.timers = &timers_;
    d.cdrom = &cdrom_;
    d.spu = &spu_;
    d.mdec = &mdec_;
    d.sio0 = &sio0_;
    bus_.connect(d);
}

bool System::load_bios_file(const std::string& path, std::string& error) {
    return bus_.load_bios_file(path, error);
}

bool System::load_disc(const std::string& path, std::string& error) {
    auto disc = std::make_shared<DiscImage>();
    if (!disc->load(path, error)) return false;
    disc_ = disc;
    cdrom_.insert_disc(disc_);
    return true;
}

void System::reset() {
    irq_.reset();
    gpu_.reset();
    spu_.reset();
    mdec_.reset();
    cdrom_.reset();
    timers_.reset();
    sio0_.reset();
    dma_.reset();
    cpu_.reset();
    batch_ = 0;
}

void System::tick_devices(u32 cycles) {
    gpu_.tick(cycles);
    timers_.tick(cycles);
    cdrom_.tick(cycles);
    sio0_.tick(cycles);
    spu_.tick(cycles);
}

void System::step() {
    if (pending_exe_ && cpu_.pc() == kShellEntry) {
        install_exe(*pending_exe_);
        pending_exe_.reset();
    }
    cpu_.step();
    if (++batch_ >= kDeviceBatch) {
        batch_ = 0;
        tick_devices(kDeviceBatch * kCyclesPerInstruction);
    }
}

void System::run_instructions(u64 count) {
    for (u64 i = 0; i < count; ++i) step();
}

void System::run_frame() {
    while (!gpu_.consume_frame_ready()) step();
}

std::vector<s16> System::take_audio_samples() { return spu_.take_audio_samples(); }

void System::install_exe(const PsxExe& exe) {
    u8* ram = bus_.ram();
    const u32 dest = exe.dest & 0x1FFFFF;
    const size_t n = std::min<size_t>(exe.text.size(), Bus::kRamSize - dest);
    std::memcpy(ram + dest, exe.text.data(), n);
    cpu_.set_reg(28, exe.gp);
    if (exe.sp_base) {
        cpu_.set_reg(29, exe.sp_base + exe.sp_offset);
        cpu_.set_reg(30, exe.sp_base + exe.sp_offset);
    }
    cpu_.set_pc(exe.pc);
    PSX_LOG(Info, "sideloaded EXE: pc=%08x gp=%08x size=%u", exe.pc, exe.gp, static_cast<unsigned>(exe.text.size()));
}

}
