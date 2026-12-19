#include "spu/spu.h"

#include <algorithm>
#include <cstring>

namespace psx {
namespace {

constexpr u32 kMainVolumeLeft = 0x180;
constexpr u32 kMainVolumeRight = 0x182;
constexpr u32 kKeyOn0 = 0x188;
constexpr u32 kKeyOn1 = 0x18A;
constexpr u32 kKeyOff0 = 0x18C;
constexpr u32 kKeyOff1 = 0x18E;
constexpr u32 kPitchModulation0 = 0x190;
constexpr u32 kPitchModulation1 = 0x192;
constexpr u32 kSpuTransferAddress = 0x1A6;
constexpr u32 kSpuTransferData = 0x1A8;
constexpr u32 kSpuControl = 0x1AA;
constexpr u32 kSpuStatus = 0x1AE;
constexpr u32 kEndx0 = 0x19C;

constexpr s32 kAdpcmPositive[5] = {0, 60, 115, 98, 122};
constexpr s32 kAdpcmNegative[5] = {0, 0, -52, -55, -60};

s32 signed_nibble(u8 value) {
    value &= 0x0F;
    return (value & 8) ? static_cast<s32>(value) - 16 : static_cast<s32>(value);
}

s32 clip16(s64 value) {
    return static_cast<s32>(std::clamp(value, s64{-32768}, s64{32767}));
}

}

Spu::Spu() : ram_(kRamSize, 0) { reset(); }

void Spu::reset() {
    regs_.fill(0);
    voices_.fill({});
    std::fill(ram_.begin(), ram_.end(), 0);
    audio_samples_.clear();
    audio_samples_.reserve(2048);
    cpu_cycle_remainder_ = 0;
    transfer_address_ = 0;
    endx_ = 0;
    noise_lfsr_ = 1;
    noise_sample_ = 0;
    main_volume_left_ = main_volume_right_ = 0;
}

s32 Spu::direct_volume(u16 value) {
    const u32 volume = value & 0x7FFFu;
    const s32 signed_value = (volume & 0x4000u) ? static_cast<s32>(volume) - 0x8000
                                                : static_cast<s32>(volume);
    return signed_value * 2;
}

s64 Spu::arithmetic_shift(s64 value, unsigned shift) {
    if (!shift) return value;
    if (value >= 0) return value >> shift;
    return -(((-value) + ((s64{1} << shift) - 1)) >> shift);
}

u16 Spu::read16(u32 offset) const {
    offset &= 0x3FE;
    if (offset == kSpuStatus) {
        const u16 control = regs_[kSpuControl / 2];
        const u16 mode = control & 0x3Fu;
        u16 status = mode;
        if (mode & 0x20) status |= 1u << 7;
        if (((mode >> 4) & 3u) == 2) status |= 1u << 8;
        if (((mode >> 4) & 3u) == 3) status |= 1u << 9;
        return status;
    }
    if (offset == kSpuTransferData) return read_ram16();
    if (offset == kEndx0) return static_cast<u16>(endx_);
    if (offset == kEndx0 + 2) return static_cast<u16>(endx_ >> 16);
    return regs_[offset / 2];
}

void Spu::write_ram16(u16 value) {
    ram_[transfer_address_ & kRamMask] = static_cast<u8>(value);
    ram_[(transfer_address_ + 1) & kRamMask] = static_cast<u8>(value >> 8);
    transfer_address_ = (transfer_address_ + 2) & kRamMask;
}

u16 Spu::read_ram16() const {
    const u16 value = static_cast<u16>(ram_[transfer_address_ & kRamMask]) |
                      (static_cast<u16>(ram_[(transfer_address_ + 1) & kRamMask]) << 8);
    transfer_address_ = (transfer_address_ + 2) & kRamMask;
    return value;
}

void Spu::key_on(unsigned voice_index) {
    Voice& voice = voices_[voice_index];
    const u32 base = voice_index * 0x10;
    voice.address = (static_cast<u32>(regs_[base / 2 + 3]) << 3) & kRamMask;
    voice.repeat_address = (static_cast<u32>(regs_[base / 2 + 7]) << 3) & kRamMask;
    voice.phase = 0;
    voice.sample_index = 28;
    voice.predictor_old = voice.predictor_older = 0;
    voice.envelope = 0;
    voice.envelope_counter = 0;
    voice.envelope_stage = EnvelopeStage::Attack;
    endx_ &= ~(1u << voice_index);
}

void Spu::write16(u32 offset, u16 value) {
    offset &= 0x3FE;
    if (offset == kSpuStatus || offset == kEndx0 || offset == kEndx0 + 2) return;
    if (offset == kSpuTransferData) {
        write_ram16(value);
        return;
    }
    if (offset == kSpuTransferAddress) {
        regs_[offset / 2] = value;
        transfer_address_ = (static_cast<u32>(value) << 3) & kRamMask;
        return;
    }

    regs_[offset / 2] = value;
    if (offset < 0x180) {
        const unsigned voice_index = offset / 0x10;
        const unsigned reg = (offset & 0x0F) / 2;
        Voice& voice = voices_[voice_index];
        switch (reg) {
        case 0: voice.volume_left = (value & 0x8000u) ? voice.volume_left : direct_volume(value); break;
        case 1: voice.volume_right = (value & 0x8000u) ? voice.volume_right : direct_volume(value); break;
        case 6: voice.envelope = static_cast<s16>(value); break;
        case 7: voice.repeat_address = (static_cast<u32>(value) << 3) & kRamMask; break;
        default: break;
        }
        return;
    }

    if (offset == kMainVolumeLeft) {
        if (!(value & 0x8000u)) main_volume_left_ = direct_volume(value);
    } else if (offset == kMainVolumeRight) {
        if (!(value & 0x8000u)) main_volume_right_ = direct_volume(value);
    } else if (offset == kKeyOn0 || offset == kKeyOn1) {
        const unsigned first = offset == kKeyOn0 ? 0u : 16u;
        const unsigned count = offset == kKeyOn0 ? 16u : 8u;
        for (unsigned bit = 0; bit < count; ++bit)
            if (value & (1u << bit)) key_on(first + bit);
    } else if (offset == kKeyOff0 || offset == kKeyOff1) {
        const unsigned first = offset == kKeyOff0 ? 0u : 16u;
        const unsigned count = offset == kKeyOff0 ? 16u : 8u;
        for (unsigned bit = 0; bit < count; ++bit) {
            if (value & (1u << bit)) voices_[first + bit].envelope_stage = EnvelopeStage::Release;
        }
    }
}

void Spu::dma_write(u32 value) {
    write_ram16(static_cast<u16>(value));
    write_ram16(static_cast<u16>(value >> 16));
}

u32 Spu::dma_read() {
    const u32 low = read_ram16();
    return low | (static_cast<u32>(read_ram16()) << 16);
}

void Spu::decode_block(unsigned voice_index) {
    Voice& voice = voices_[voice_index];
    const u32 address = voice.address & kRamMask & ~15u;
    const u8 header = ram_[address];
    const u8 range_field = header >> 4;
    const unsigned shift = range_field > 12 ? 9u : range_field;
    const unsigned filter = std::min<unsigned>(header & 0x0Fu, 4u);
    voice.block_flags = ram_[(address + 1) & kRamMask];
    if (voice.block_flags & 0x04) {
        voice.repeat_address = address;
        regs_[(voice_index * 0x10 + 0x0E) / 2] = static_cast<u16>(address >> 3);
    }

    for (unsigned i = 0; i < 28; ++i) {
        const u8 packed = ram_[(address + 2 + i / 2) & kRamMask];
        const s32 nibble = signed_nibble((i & 1) ? packed >> 4 : packed);
        const s64 residual = arithmetic_shift(static_cast<s64>(nibble) * 4096, shift);
        const s64 prediction = arithmetic_shift(
            static_cast<s64>(voice.predictor_old) * kAdpcmPositive[filter] +
                static_cast<s64>(voice.predictor_older) * kAdpcmNegative[filter] + 32,
            6);
        const s32 sample = clip16(residual + prediction);
        voice.decoded[i] = static_cast<s16>(sample);
        voice.predictor_older = voice.predictor_old;
        voice.predictor_old = sample;
    }
    voice.address = (address + 16) & kRamMask;
    voice.sample_index = 0;
}

void Spu::advance_voice(unsigned voice_index) {
    Voice& voice = voices_[voice_index];
    ++voice.sample_index;
    if (voice.sample_index < 28) return;

    if (voice.block_flags & 0x01) {
        endx_ |= 1u << voice_index;
        if (!(voice.block_flags & 0x02)) {
            voice.envelope = 0;
            voice.envelope_stage = EnvelopeStage::Off;
        }
        voice.address = voice.repeat_address;
    }
    decode_block(voice_index);
}

void Spu::update_envelope(unsigned voice_index) {
    Voice& voice = voices_[voice_index];
    if (voice.envelope_stage == EnvelopeStage::Off) return;

    const u32 base = voice_index * 0x10;
    const u16 adsr1 = regs_[base / 2 + 4];
    const u16 adsr2 = regs_[base / 2 + 5];
    unsigned shift = 0;
    unsigned step_value = 0;
    bool increasing = false;
    bool exponential = false;

    switch (voice.envelope_stage) {
    case EnvelopeStage::Off: return;
    case EnvelopeStage::Attack:
        shift = (adsr1 >> 10) & 0x1F;
        step_value = (adsr1 >> 8) & 3;
        increasing = true;
        exponential = (adsr1 & 0x8000) != 0;
        break;
    case EnvelopeStage::Decay:
        shift = (adsr1 >> 4) & 0x0F;
        step_value = 0;
        exponential = true;
        break;
    case EnvelopeStage::Sustain:
        shift = (adsr2 >> 8) & 0x1F;
        step_value = (adsr2 >> 6) & 3;
        increasing = (adsr2 & 0x4000) == 0;
        exponential = (adsr2 & 0x8000) != 0;
        break;
    case EnvelopeStage::Release:
        shift = adsr2 & 0x1F;
        step_value = 0;
        exponential = (adsr2 & 0x2000) != 0;
        break;
    }

    s32 step = static_cast<s32>(7 - step_value);
    if (!increasing) step = ~step;
    const unsigned step_shift = shift < 11 ? 11 - shift : 0;
    step *= static_cast<s32>(1u << step_shift);
    u32 counter_increment = shift > 11 ? (0x8000u >> (shift - 11)) : 0x8000u;
    if (counter_increment == 0) counter_increment = 1;

    if (exponential && increasing && voice.envelope > 0x6000) {
        if (shift < 10) step /= 4;
        else if (shift >= 11) counter_increment = std::max<u32>(1, counter_increment / 4);
        else {
            step /= 2;
            counter_increment = std::max<u32>(1, counter_increment / 2);
        }
    } else if (exponential && !increasing) {
        step = static_cast<s32>((static_cast<s64>(step) * voice.envelope) / 0x8000);
    }

    const u32 counter = static_cast<u32>(voice.envelope_counter) + counter_increment;
    if (counter < 0x8000) {
        voice.envelope_counter = static_cast<u16>(counter);
        return;
    }
    voice.envelope_counter = static_cast<u16>(counter - 0x8000);
    voice.envelope = std::clamp(voice.envelope + step, 0, 0x7FFF);

    if (voice.envelope_stage == EnvelopeStage::Attack && voice.envelope >= 0x7FFF) {
        voice.envelope = 0x7FFF;
        voice.envelope_stage = EnvelopeStage::Decay;
        voice.envelope_counter = 0;
    } else if (voice.envelope_stage == EnvelopeStage::Decay) {
        const s32 sustain_level = static_cast<s32>(((adsr1 & 0x0F) + 1) * 0x800);
        if (voice.envelope <= sustain_level) {
            voice.envelope = sustain_level;
            voice.envelope_stage = EnvelopeStage::Sustain;
            voice.envelope_counter = 0;
        }
    } else if (voice.envelope_stage == EnvelopeStage::Release && voice.envelope == 0) {
        voice.envelope_stage = EnvelopeStage::Off;
    }
    regs_[base / 2 + 6] = static_cast<u16>(voice.envelope);
}

s32 Spu::render_voice(unsigned voice_index, s32 pitch_modulation) {
    Voice& voice = voices_[voice_index];
    const u32 base = voice_index * 0x10;
    const u16 pitch = regs_[base / 2 + 2];
    if (pitch == 0 || voice.envelope_stage == EnvelopeStage::Off) return 0;
    if (voice.sample_index >= 28) decode_block(voice_index);

    const s32 current = voice.decoded[voice.sample_index];
    const s32 next = voice.sample_index + 1 < 28 ? voice.decoded[voice.sample_index + 1] : current;
    const s64 interpolated = static_cast<s64>(current) * (0x1000 - voice.phase) +
                             static_cast<s64>(next) * voice.phase;
    const s32 sample = clip16(arithmetic_shift(interpolated, 12));
    const s32 output = clip16(arithmetic_shift(static_cast<s64>(sample) * voice.envelope, 15));

    s64 step = pitch;
    const u32 pmon = regs_[kPitchModulation0 / 2] |
                     (static_cast<u32>(regs_[kPitchModulation1 / 2]) << 16);
    if (voice_index > 0 && (pmon & (1u << voice_index))) {
        const s32 factor = std::clamp(pitch_modulation + 0x8000, 0, 0xFFFF);
        const s32 signed_pitch = static_cast<s16>(pitch);
        step = arithmetic_shift(static_cast<s64>(signed_pitch) * factor, 15) & 0xFFFF;
    }
    step = std::min<s64>(step, 0x4000);
    voice.phase += static_cast<u32>(step);
    while (voice.phase >= 0x1000) {
        voice.phase -= 0x1000;
        advance_voice(voice_index);
    }
    return output;
}

void Spu::render_sample() {
    s64 mixed_left = 0;
    s64 mixed_right = 0;
    std::array<s32, 24> previous_voice_output{};

    for (unsigned i = 0; i < voices_.size(); ++i) {
        const s32 output = render_voice(i, i ? previous_voice_output[i - 1] : 0);
        previous_voice_output[i] = output;
        const Voice& voice = voices_[i];

        // Per-voice volume registers control output; EON only selects reverb sends.
        mixed_left += arithmetic_shift(static_cast<s64>(output) * voice.volume_left, 15);
        mixed_right += arithmetic_shift(static_cast<s64>(output) * voice.volume_right, 15);
        update_envelope(i);
    }

    const u16 control = regs_[kSpuControl / 2];
    if ((control & 0xC000u) != 0xC000u) {
        mixed_left = mixed_right = 0;
    } else {
        mixed_left = arithmetic_shift(mixed_left * main_volume_left_, 15);
        mixed_right = arithmetic_shift(mixed_right * main_volume_right_, 15);
    }

    constexpr size_t kMaxBufferedSamples = kOutputRate * 2;
    if (audio_samples_.size() + 2 <= kMaxBufferedSamples) {
        audio_samples_.push_back(static_cast<s16>(std::clamp<s64>(mixed_left, -32768, 32767)));
        audio_samples_.push_back(static_cast<s16>(std::clamp<s64>(mixed_right, -32768, 32767)));
    }
}

void Spu::tick(u32 cpu_cycles) {
    cpu_cycle_remainder_ += cpu_cycles;
    while (cpu_cycle_remainder_ >= 768) {
        cpu_cycle_remainder_ -= 768;
        render_sample();
    }
}

std::vector<s16> Spu::take_audio_samples() {
    std::vector<s16> samples;
    samples.swap(audio_samples_);
    audio_samples_.reserve(2048);
    return samples;
}

}
