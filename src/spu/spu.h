#pragma once

#include <array>
#include <vector>

#include "common/types.h"

namespace psx {

// SPU voices, sample RAM and stereo output.
class Spu {
public:
    static constexpr u32 kOutputRate = 44100;

    Spu();
    void reset();
    u16 read16(u32 offset) const;
    void write16(u32 offset, u16 value);
    void tick(u32 cpu_cycles);
    std::vector<s16> take_audio_samples();
    void dma_write(u32 value);
    u32 dma_read();

private:
    enum class EnvelopeStage : u8 { Off, Attack, Decay, Sustain, Release };

    struct Voice {
        u32 address = 0;
        u32 repeat_address = 0;
        u32 phase = 0;
        u32 sample_index = 28;
        s32 predictor_old = 0;
        s32 predictor_older = 0;
        s16 decoded[28] = {};
        u8 block_flags = 0;
        s32 envelope = 0;
        u16 envelope_counter = 0;
        EnvelopeStage envelope_stage = EnvelopeStage::Off;
        s32 volume_left = 0;
        s32 volume_right = 0;
    };

    void write_ram16(u16 value);
    u16 read_ram16() const;
    void key_on(unsigned voice);
    void decode_block(unsigned voice);
    void advance_voice(unsigned voice);
    void update_envelope(unsigned voice);
    void render_sample();
    s32 render_voice(unsigned voice, s32 pitch_modulation);
    static s32 direct_volume(u16 value);
    static s64 arithmetic_shift(s64 value, unsigned shift);

    static constexpr u32 kRamSize = 512 * 1024;
    static constexpr u32 kRamMask = kRamSize - 1;
    std::array<u16, 0x200> regs_{};
    std::array<Voice, 24> voices_{};
    std::vector<u8> ram_;
    std::vector<s16> audio_samples_;
    u32 cpu_cycle_remainder_ = 0;
    mutable u32 transfer_address_ = 0;
    u32 endx_ = 0;
    u32 noise_lfsr_ = 1;
    s32 noise_sample_ = 0;
    s32 main_volume_left_ = 0;
    s32 main_volume_right_ = 0;
};

}
