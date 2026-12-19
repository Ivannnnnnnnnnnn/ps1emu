#include "cpu/cpu.h"

#include <cstring>

#include "common/log.h"
#include "core/bus.h"
#include "cpu/gte.h"
#include "irq/interrupt_controller.h"

namespace psx {
namespace {

constexpr u32 kBadVAddr = 8, kSr = 12, kCause = 13, kEpc = 14, kPrid = 15;
constexpr u32 kSrIec = 1u << 0;
constexpr u32 kSrIsC = 1u << 16;
constexpr u32 kSrBev = 1u << 22;
constexpr u32 kSrCu2 = 1u << 30;
constexpr u32 kCauseIp2 = 1u << 10;
constexpr u32 kCauseBd = 1u << 31;

enum ExcCode : u32 {
    kInterrupt = 0,
    kAdEL = 4,
    kAdES = 5,
    kSyscall = 8,
    kBreak = 9,
    kReservedInstr = 10,
    kCopUnusable = 11,
    kOverflow = 12,
};

inline bool add_overflows(s32 a, s32 b, s32& r) {
    r = static_cast<s32>(static_cast<u32>(a) + static_cast<u32>(b));
    return ((a ^ r) & (b ^ r)) < 0;
}
inline bool sub_overflows(s32 a, s32 b, s32& r) {
    r = static_cast<s32>(static_cast<u32>(a) - static_cast<u32>(b));
    return ((a ^ b) & (a ^ r)) < 0;
}

inline u32 sext8(u32 v) { return static_cast<u32>(static_cast<s32>(static_cast<s8>(v))); }
inline u32 sext16(u32 v) { return static_cast<u32>(static_cast<s32>(static_cast<s16>(v))); }

}

Cpu::Cpu(Bus& bus, InterruptController& irq, Gte& gte) : bus_(bus), irq_(irq), gte_(gte) {
    reset();
}

void Cpu::reset() {
    std::memset(regs_, 0, sizeof(regs_));
    std::memset(out_regs_, 0, sizeof(out_regs_));
    std::memset(cop0_, 0, sizeof(cop0_));
    hi_ = lo_ = 0;
    cop0_[kSr] = kSrBev;
    cop0_[kPrid] = 0x2;
    pc_ = 0xBFC00000u;
    next_pc_ = pc_ + 4;
    current_pc_ = pc_;
    load_ = {};
    applied_load_reg_ = 0;
    branch_ = delay_slot_ = false;
    last_exception_pc_ = last_exception_code_ = 0xFFFFFFFFu;
    last_instruction_pc_ = last_instruction_ = 0;
}

void Cpu::check_hle_hooks() {
    const u32 p = pc_ & 0x1FFFFFFFu;
    if (p != 0xA0 && p != 0xB0) return;
    const u32 fn = regs_[9];
    if ((p == 0xA0 && fn == 0x3C) || (p == 0xB0 && fn == 0x3D)) {
        tty_(static_cast<char>(regs_[4] & 0xFF));
    } else if ((p == 0xA0 && fn == 0x3E) || (p == 0xB0 && fn == 0x3F)) {
        u32 addr = regs_[4];
        for (int i = 0; i < 4096; ++i) {
            const char c = static_cast<char>(bus_.read<u8>(addr++));
            if (!c) break;
            tty_(c);
        }
    }
}

void Cpu::exception(u32 code, u32 cop) {
    u32& sr = cop0_[kSr];
    u32& cause = cop0_[kCause];
    const u32 handler = (sr & kSrBev) ? 0xBFC00180u : 0x80000080u;

    const u32 mode = sr & 0x3F;
    sr = (sr & ~0x3Fu) | ((mode << 2) & 0x3F);

    cause = (cause & ~((0x1Fu << 2) | (3u << 28))) | (code << 2) | (cop << 28);
    if (delay_slot_) {
        cop0_[kEpc] = current_pc_ - 4;
        cause |= kCauseBd;
    } else {
        cop0_[kEpc] = current_pc_;
        cause &= ~kCauseBd;
    }

    if (code != kInterrupt && code != kSyscall &&
        (last_exception_pc_ != current_pc_ || last_exception_code_ != code)) {
        PSX_LOG(Warn, "CPU exception code=%u cop=%u pc=%08x epc=%08x cause=%08x instr_pc=%08x instr=%08x ra=%08x",
                code, cop, current_pc_, cop0_[kEpc], cause,
                last_instruction_pc_, last_instruction_, regs_[31]);
        last_exception_pc_ = current_pc_;
        last_exception_code_ = code;
    }
    pc_ = handler;
    next_pc_ = handler + 4;
    branch_ = false;
}

void Cpu::schedule_load(u32 index, u32 value) {
    // Keep the result pending so the next instruction still reads the old register.
    if (index == applied_load_reg_) out_regs_[index] = regs_[index];
    load_.reg = index;
    load_.value = value;
}

void Cpu::step() {
    current_pc_ = pc_;
    if (tty_) check_hle_hooks();

    // A branch takes effect after the instruction already at the next PC.
    delay_slot_ = branch_;
    branch_ = false;

    if (irq_.pending())
        cop0_[kCause] |= kCauseIp2;
    else
        cop0_[kCause] &= ~kCauseIp2;

    const u32 sr = cop0_[kSr];
    if ((sr & kSrIec) && (sr & cop0_[kCause] & 0xFF00u)) {
        exception(kInterrupt);
        return;
    }
    if (pc_ & 3) {
        cop0_[kBadVAddr] = pc_;
        exception(kAdEL);
        return;
    }

    const u32 instr = bus_.read<u32>(pc_);
    last_instruction_pc_ = current_pc_;
    last_instruction_ = instr;
    pc_ = next_pc_;
    next_pc_ += 4;

    const PendingLoad ld = load_;
    load_ = {};
    applied_load_reg_ = ld.reg;
    write_reg(ld.reg, ld.value);

    execute(instr);
    std::memcpy(regs_, out_regs_, sizeof(regs_));
}

void Cpu::execute(u32 i) {
    const u32 rs = (i >> 21) & 31, rt = (i >> 16) & 31, rd = (i >> 11) & 31, sh = (i >> 6) & 31;
    const u32 imm = i & 0xFFFF;
    const u32 simm = sext16(imm);
    const u32 a = regs_[rs], b = regs_[rt];

    switch (i >> 26) {
    // SPECIAL covers shifts, jumps, arithmetic and multiply/divide.
    case 0x00:
        switch (i & 0x3F) {
        case 0x00: write_reg(rd, b << sh); break;
        case 0x02: write_reg(rd, b >> sh); break;
        case 0x03: write_reg(rd, static_cast<u32>(static_cast<s32>(b) >> sh)); break;
        case 0x04: write_reg(rd, b << (a & 31)); break;
        case 0x06: write_reg(rd, b >> (a & 31)); break;
        case 0x07: write_reg(rd, static_cast<u32>(static_cast<s32>(b) >> (a & 31))); break;
        case 0x08:
            next_pc_ = a;
            branch_ = true;
            break;
        case 0x09:
            write_reg(rd, next_pc_);
            next_pc_ = a;
            branch_ = true;
            break;
        case 0x0C: exception(kSyscall); break;
        case 0x0D: exception(kBreak); break;
        case 0x10: write_reg(rd, hi_); break;
        case 0x11: hi_ = a; break;
        case 0x12: write_reg(rd, lo_); break;
        case 0x13: lo_ = a; break;
        case 0x18: {
            const s64 p = static_cast<s64>(static_cast<s32>(a)) * static_cast<s64>(static_cast<s32>(b));
            hi_ = static_cast<u32>(static_cast<u64>(p) >> 32);
            lo_ = static_cast<u32>(p);
            break;
        }
        case 0x19: {
            const u64 p = static_cast<u64>(a) * static_cast<u64>(b);
            hi_ = static_cast<u32>(p >> 32);
            lo_ = static_cast<u32>(p);
            break;
        }
        case 0x1A: {
            const s32 n = static_cast<s32>(a), d = static_cast<s32>(b);
            if (d == 0) {
                hi_ = a;
                lo_ = n >= 0 ? 0xFFFFFFFFu : 1u;
            } else if (static_cast<u32>(n) == 0x80000000u && d == -1) {
                hi_ = 0;
                lo_ = 0x80000000u;
            } else {
                hi_ = static_cast<u32>(n % d);
                lo_ = static_cast<u32>(n / d);
            }
            break;
        }
        case 0x1B:
            if (b == 0) {
                hi_ = a;
                lo_ = 0xFFFFFFFFu;
            } else {
                hi_ = a % b;
                lo_ = a / b;
            }
            break;
        case 0x20: {
            s32 r;
            if (add_overflows(static_cast<s32>(a), static_cast<s32>(b), r))
                exception(kOverflow);
            else
                write_reg(rd, static_cast<u32>(r));
            break;
        }
        case 0x21: write_reg(rd, a + b); break;
        case 0x22: {
            s32 r;
            if (sub_overflows(static_cast<s32>(a), static_cast<s32>(b), r))
                exception(kOverflow);
            else
                write_reg(rd, static_cast<u32>(r));
            break;
        }
        case 0x23: write_reg(rd, a - b); break;
        case 0x24: write_reg(rd, a & b); break;
        case 0x25: write_reg(rd, a | b); break;
        case 0x26: write_reg(rd, a ^ b); break;
        case 0x27: write_reg(rd, ~(a | b)); break;
        case 0x2A: write_reg(rd, static_cast<s32>(a) < static_cast<s32>(b)); break;
        case 0x2B: write_reg(rd, a < b); break;
        default: exception(kReservedInstr); break;
        }
        break;

    // Branches and jumps execute one instruction before changing the PC.
    case 0x01: {
        const bool ge = rt & 1;
        const bool link = (rt & 0x1E) == 0x10;
        const bool taken = (static_cast<s32>(a) < 0) ^ ge;
        if (link) write_reg(31, next_pc_);
        if (taken) branch(simm);
        break;
    }
    case 0x02: next_pc_ = (pc_ & 0xF0000000u) | ((i & 0x3FFFFFF) << 2); branch_ = true; break;
    case 0x03:
        write_reg(31, next_pc_);
        next_pc_ = (pc_ & 0xF0000000u) | ((i & 0x3FFFFFF) << 2);
        branch_ = true;
        break;
    case 0x04: if (a == b) branch(simm); break;
    case 0x05: if (a != b) branch(simm); break;
    case 0x06: if (static_cast<s32>(a) <= 0) branch(simm); break;
    case 0x07: if (static_cast<s32>(a) > 0) branch(simm); break;
    // Immediate arithmetic and bitwise operations.
    case 0x08: {
        s32 r;
        if (add_overflows(static_cast<s32>(a), static_cast<s32>(simm), r))
            exception(kOverflow);
        else
            write_reg(rt, static_cast<u32>(r));
        break;
    }
    case 0x09: write_reg(rt, a + simm); break;
    case 0x0A: write_reg(rt, static_cast<s32>(a) < static_cast<s32>(simm)); break;
    case 0x0B: write_reg(rt, a < simm); break;
    case 0x0C: write_reg(rt, a & imm); break;
    case 0x0D: write_reg(rt, a | imm); break;
    case 0x0E: write_reg(rt, a ^ imm); break;
    case 0x0F: write_reg(rt, imm << 16); break;

    // COP0 holds exception state and interrupt controls.
    case 0x10:
        switch (rs) {
        case 0x00: {
            u32 v = 0;
            switch (rd) {
            case 3: case 5: case 6: case 7: case 9: case 11: case 12: case 13: case 14: case 15:
            case 8:
                v = cop0_[rd];
                break;
            default: exception(kReservedInstr); return;
            }
            schedule_load(rt, v);
            break;
        }
        case 0x04:
            switch (rd) {
            case 12: cop0_[kSr] = b; break;
            case 13: cop0_[kCause] = (cop0_[kCause] & ~0x300u) | (b & 0x300u); break;
            default: cop0_[rd] = b; break;
            }
            break;
        case 0x10:
            if ((i & 0x3F) == 0x10) {
                const u32 mode = cop0_[kSr] & 0x3F;
                cop0_[kSr] = (cop0_[kSr] & ~0xFu) | (mode >> 2);
            } else {
                exception(kReservedInstr);
            }
            break;
        default: exception(kReservedInstr); break;
        }
        break;

    // COP1 and COP3 are not present on the base console CPU.
    case 0x11: exception(kCopUnusable, 1); break;
    case 0x13: exception(kCopUnusable, 3); break;
    // COP2 accesses GTE registers or starts a geometry command.
    case 0x12:
        if (!(cop0_[kSr] & kSrCu2)) {
            exception(kCopUnusable, 2);
            break;
        }
        if (rs & 0x10) {
            gte_.command(i & 0x1FFFFFF);
        } else {
            switch (rs) {
            case 0x00: schedule_load(rt, gte_.read_data(rd)); break;
            case 0x02: schedule_load(rt, gte_.read_ctrl(rd)); break;
            case 0x04: gte_.write_data(rd, b); break;
            case 0x06: gte_.write_ctrl(rd, b); break;
            case 0x08: {
                if (rt & 2u) {
                    exception(kReservedInstr);
                } else if (!(rt & 1u)) {
                    branch(simm);
                }
                break;
            }
            default: exception(kReservedInstr); break;
            }
        }
        break;

    // Loads are scheduled separately to preserve the R3000A load delay.
    case 0x20: schedule_load(rt, sext8(bus_.read<u8>(a + simm))); break;
    case 0x24: schedule_load(rt, bus_.read<u8>(a + simm)); break;
    case 0x21: {
        const u32 addr = a + simm;
        if (addr & 1) { cop0_[kBadVAddr] = addr; exception(kAdEL); break; }
        schedule_load(rt, sext16(bus_.read<u16>(addr)));
        break;
    }
    case 0x25: {
        const u32 addr = a + simm;
        if (addr & 1) { cop0_[kBadVAddr] = addr; exception(kAdEL); break; }
        schedule_load(rt, bus_.read<u16>(addr));
        break;
    }
    case 0x23: {
        const u32 addr = a + simm;
        if (addr & 3) { cop0_[kBadVAddr] = addr; exception(kAdEL); break; }
        const u32 value = bus_.read<u32>(addr);
        schedule_load(rt, value);
        break;
    }
    case 0x22: {
        const u32 addr = a + simm;
        const u32 w = bus_.read<u32>(addr & ~3u);
        const u32 cur = out_regs_[rt];
        u32 v = 0;
        switch (addr & 3) {
        case 0: v = (cur & 0x00FFFFFFu) | (w << 24); break;
        case 1: v = (cur & 0x0000FFFFu) | (w << 16); break;
        case 2: v = (cur & 0x000000FFu) | (w << 8); break;
        default: v = w; break;
        }
        schedule_load(rt, v);
        break;
    }
    case 0x26: {
        const u32 addr = a + simm;
        const u32 w = bus_.read<u32>(addr & ~3u);
        const u32 cur = out_regs_[rt];
        u32 v = 0;
        switch (addr & 3) {
        case 0: v = w; break;
        case 1: v = (cur & 0xFF000000u) | (w >> 8); break;
        case 2: v = (cur & 0xFFFF0000u) | (w >> 16); break;
        default: v = (cur & 0xFFFFFF00u) | (w >> 24); break;
        }
        schedule_load(rt, v);
        break;
    }

    // Stores are suppressed while cache isolation is enabled.
    case 0x28: {
        const u32 addr = a + simm;
        if (!(cop0_[kSr] & kSrIsC)) {
            bus_.write<u8>(addr, static_cast<u8>(b));
        }
        break;
    }
    case 0x29: {
        const u32 addr = a + simm;
        if (addr & 1) { cop0_[kBadVAddr] = addr; exception(kAdES); break; }
        if (!(cop0_[kSr] & kSrIsC)) {
            bus_.write<u16>(addr, static_cast<u16>(b));
        }
        break;
    }
    case 0x2B: {
        const u32 addr = a + simm;
        if (addr & 3) { cop0_[kBadVAddr] = addr; exception(kAdES); break; }
        if (!(cop0_[kSr] & kSrIsC)) {
            bus_.write<u32>(addr, b);
        }
        break;
    }
    case 0x2A: {
        if (cop0_[kSr] & kSrIsC) break;
        const u32 addr = a + simm;
        const u32 m = bus_.read<u32>(addr & ~3u);
        u32 v = 0;
        switch (addr & 3) {
        case 0: v = (m & 0xFFFFFF00u) | (b >> 24); break;
        case 1: v = (m & 0xFFFF0000u) | (b >> 16); break;
        case 2: v = (m & 0xFF000000u) | (b >> 8); break;
        default: v = b; break;
        }
        bus_.write<u32>(addr & ~3u, v);
        break;
    }
    case 0x2E: {
        if (cop0_[kSr] & kSrIsC) break;
        const u32 addr = a + simm;
        const u32 m = bus_.read<u32>(addr & ~3u);
        u32 v = 0;
        switch (addr & 3) {
        case 0: v = b; break;
        case 1: v = (m & 0x000000FFu) | (b << 8); break;
        case 2: v = (m & 0x0000FFFFu) | (b << 16); break;
        default: v = (m & 0x00FFFFFFu) | (b << 24); break;
        }
        bus_.write<u32>(addr & ~3u, v);
        break;
    }

    // COP2 load/store instructions transfer words to and from GTE registers.
    case 0x32: {
        const u32 addr = a + simm;
        if (!(cop0_[kSr] & kSrCu2)) { exception(kCopUnusable, 2); break; }
        if (addr & 3) { cop0_[kBadVAddr] = addr; exception(kAdEL); break; }
        gte_.write_data(rt, bus_.read<u32>(addr));
        break;
    }
    case 0x3A: {
        const u32 addr = a + simm;
        if (!(cop0_[kSr] & kSrCu2)) { exception(kCopUnusable, 2); break; }
        if (addr & 3) { cop0_[kBadVAddr] = addr; exception(kAdES); break; }
        if (!(cop0_[kSr] & kSrIsC)) bus_.write<u32>(addr, gte_.read_data(rt));
        break;
    }
    case 0x30: case 0x38: exception(kCopUnusable, 0); break;
    case 0x31: case 0x39: exception(kCopUnusable, 1); break;
    case 0x33: case 0x3B: exception(kCopUnusable, 3); break;

    default: exception(kReservedInstr); break;
    }
}

}
