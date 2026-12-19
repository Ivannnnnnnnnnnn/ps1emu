#include <cstdio>
#include <vector>

#include "core/system.h"

using namespace psx;

namespace {

int g_failures = 0;
#define CHECK_EQ(actual, expected)                                                              \
    do {                                                                                        \
        const u32 a_ = static_cast<u32>(actual), e_ = static_cast<u32>(expected);               \
        if (a_ != e_) {                                                                         \
            std::printf("  FAIL %s:%d  %s = %08x, expected %08x\n", __FILE__, __LINE__, #actual, a_, e_); \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

u32 R(u32 fn, u32 rs, u32 rt, u32 rd, u32 sh = 0) { return (rs << 21) | (rt << 16) | (rd << 11) | (sh << 6) | fn; }
u32 I(u32 op, u32 rs, u32 rt, u32 imm) { return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF); }
u32 J(u32 addr) { return (2u << 26) | ((addr >> 2) & 0x3FFFFFF); }
u32 ADDIU(u32 rt, u32 rs, s32 imm) { return I(0x09, rs, rt, static_cast<u32>(imm)); }
u32 ADDI(u32 rt, u32 rs, s32 imm) { return I(0x08, rs, rt, static_cast<u32>(imm)); }
u32 ORI(u32 rt, u32 rs, u32 imm) { return I(0x0D, rs, rt, imm); }
u32 LUI(u32 rt, u32 imm) { return I(0x0F, 0, rt, imm); }
u32 ADDU(u32 rd, u32 rs, u32 rt) { return R(0x21, rs, rt, rd); }
u32 SW(u32 rt, s32 off, u32 base) { return I(0x2B, base, rt, static_cast<u32>(off)); }
u32 LW(u32 rt, s32 off, u32 base) { return I(0x23, base, rt, static_cast<u32>(off)); }
u32 LWL(u32 rt, s32 off, u32 base) { return I(0x22, base, rt, static_cast<u32>(off)); }
u32 LWR(u32 rt, s32 off, u32 base) { return I(0x26, base, rt, static_cast<u32>(off)); }
u32 BEQ(u32 rs, u32 rt, s32 off) { return I(0x04, rs, rt, static_cast<u32>(off)); }
u32 MFC0(u32 rt, u32 rd) { return (0x10u << 26) | (rt << 16) | (rd << 11); }
constexpr u32 NOP = 0;
constexpr u32 BIOS_BASE = 0xBFC00000u;

// A synthetic BIOS keeps CPU tests independent of proprietary firmware.
std::vector<u8> make_bios(std::vector<u32> main, std::vector<u32> handler = {}) {
    main.push_back(J(BIOS_BASE + static_cast<u32>(main.size()) * 4));
    main.push_back(NOP);
    handler.push_back(J(BIOS_BASE + 0x180 + static_cast<u32>(handler.size()) * 4));
    handler.push_back(NOP);
    std::vector<u8> image(Bus::kBiosSize, 0);
    auto put = [&](size_t off, const std::vector<u32>& words) {
        for (size_t i = 0; i < words.size(); ++i)
            for (int b = 0; b < 4; ++b) image[off + i * 4 + b] = static_cast<u8>(words[i] >> (8 * b));
    };
    put(0, main);
    put(0x180, handler);
    return image;
}

const std::vector<u32> kHandler = {ADDIU(9, 0, 0x77), MFC0(10, 13), MFC0(11, 14), NOP, NOP};

void run(System& sys, const std::vector<u8>& bios, u64 steps = 200) {
    sys.load_bios(bios);
    sys.reset();
    sys.run_instructions(steps);
}

void test_alu_branch_loaddelay() {
    std::puts("alu / branch delay / load delay");
    System sys;
    run(sys, make_bios({
        ADDIU(1, 0, 5), ADDIU(2, 0, 7), ADDU(3, 1, 2),
        BEQ(0, 0, 2), ADDIU(4, 0, 1), ADDIU(4, 4, 100),
        LUI(5, 0xA000), ADDIU(6, 0, 0x55), ADDIU(8, 0, 0x1234),
        SW(8, 0x100, 5), LW(6, 0x100, 5),
        ADDU(7, 6, 0),
        ADDU(9, 6, 0),
    }));
    CHECK_EQ(sys.cpu().reg(3), 12);
    CHECK_EQ(sys.cpu().reg(4), 1);
    CHECK_EQ(sys.cpu().reg(7), 0x55);
    CHECK_EQ(sys.cpu().reg(9), 0x1234);
}

void test_mul_div() {
    std::puts("mult / div / shifts / compares");
    System sys;
    run(sys, make_bios({
        ADDIU(1, 0, -7), ADDIU(2, 0, 2),
        R(0x1A, 1, 2, 0), R(0x12, 0, 0, 3), R(0x10, 0, 0, 4),
        R(0x18, 1, 2, 0), R(0x12, 0, 0, 5), R(0x10, 0, 0, 6),
        R(0x2A, 1, 2, 7), R(0x2B, 1, 2, 8),
        R(0x03, 0, 1, 10, 1),
    }));
    CHECK_EQ(sys.cpu().reg(3), static_cast<u32>(-3));
    CHECK_EQ(sys.cpu().reg(4), static_cast<u32>(-1));
    CHECK_EQ(sys.cpu().reg(5), static_cast<u32>(-14));
    CHECK_EQ(sys.cpu().reg(6), 0xFFFFFFFFu);
    CHECK_EQ(sys.cpu().reg(7), 1);
    CHECK_EQ(sys.cpu().reg(8), 0);
    CHECK_EQ(sys.cpu().reg(10), static_cast<u32>(-4));
}

void test_syscall() {
    std::puts("syscall exception");
    System sys;
    run(sys, make_bios({ADDIU(1, 0, 1), R(0x0C, 0, 0, 0)}, kHandler));
    CHECK_EQ(sys.cpu().reg(9), 0x77);
    CHECK_EQ((sys.cpu().reg(10) >> 2) & 31, 8);
    CHECK_EQ(sys.cpu().reg(11), BIOS_BASE + 4);
}

void test_overflow() {
    std::puts("ADDI overflow exception");
    System sys;
    run(sys, make_bios({LUI(1, 0x7FFF), ORI(1, 1, 0xFFFF), ADDI(2, 1, 1)}, kHandler));
    CHECK_EQ(sys.cpu().reg(2), 0);
    CHECK_EQ((sys.cpu().reg(10) >> 2) & 31, 12);
}

void test_delay_slot_exception() {
    std::puts("exception in a branch delay slot");
    System sys;
    run(sys, make_bios({BEQ(0, 0, 4), R(0x0C, 0, 0, 0)}, kHandler));
    CHECK_EQ(sys.cpu().reg(11), BIOS_BASE);
    CHECK_EQ(sys.cpu().reg(10) >> 31, 1);
}

void test_unaligned_loads() {
    std::puts("LWL / LWR");
    System sys;
    run(sys, make_bios({
        LUI(5, 0xA000), ADDIU(5, 5, 0x200),
        LUI(8, 0x4433), ORI(8, 8, 0x2211), SW(8, 0, 5),
        LUI(8, 0x8877), ORI(8, 8, 0x6655), SW(8, 4, 5),
        LWR(6, 1, 5), LWL(6, 4, 5), NOP, ADDU(7, 6, 0),
    }));
    CHECK_EQ(sys.cpu().reg(7), 0x55443322);
}

void test_gpu_fill_and_display() {
    std::puts("GPU fill rectangle");
    System sys;
    sys.gpu().gp0(0x02FF0000u);
    sys.gpu().gp0(0x00000000u);
    sys.gpu().gp0((8u << 16) | 16u);
    CHECK_EQ(sys.gpu().vram()[0], 0x7C00);
    CHECK_EQ(sys.gpu().vram()[7 * 1024 + 15], 0x7C00);
    CHECK_EQ(sys.gpu().vram()[16], 0);
}

void test_gpu_triangle() {
    std::puts("GPU flat triangle");
    System sys;
    sys.gpu().gp0(0xE3000000u);
    sys.gpu().gp0(0xE4000000u | (100u << 10) | 100u);
    sys.gpu().gp0(0x200000FFu);
    sys.gpu().gp0((0u << 16) | 0u);
    sys.gpu().gp0((0u << 16) | 40u);
    sys.gpu().gp0((40u << 16) | 0u);
    CHECK_EQ(sys.gpu().vram()[5 * 1024 + 5], 0x001F);
    CHECK_EQ(sys.gpu().vram()[35 * 1024 + 35], 0);
}

void test_pad_protocol() {
    std::puts("pad poll protocol / button mask");
    Pad pad;
    pad.set_pressed_mask((1u << static_cast<u32>(PadButton::Cross)) | (1u << static_cast<u32>(PadButton::Up)));
    bool ack = false;
    CHECK_EQ(pad.exchange(0x01, ack), 0xFF);
    CHECK_EQ(pad.exchange(0x42, ack), 0x41);
    CHECK_EQ(pad.exchange(0x00, ack), 0x5A);
    CHECK_EQ(pad.exchange(0x00, ack), 0xEF);
    CHECK_EQ(pad.exchange(0x00, ack), 0xBF);
}

}

int run_cpu_tests() {
    test_alu_branch_loaddelay();
    test_mul_div();
    test_syscall();
    test_overflow();
    test_delay_slot_exception();
    test_unaligned_loads();
    test_gpu_fill_and_display();
    test_gpu_triangle();
    test_pad_protocol();
    return g_failures;
}
