#include "mdec/mdec.h"

#include <algorithm>
#include <cmath>

#include "common/log.h"

namespace psx {
namespace {

constexpr std::array<u8, 64> kZigZag = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

std::array<s16, 64> make_default_scale_table() {
    std::array<s16, 64> table{};
    constexpr double kPi = 3.14159265358979323846;
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned u = 0; u < 8; ++u) {
            const double normalization = u == 0 ? 0.7071067811865475244 : 1.0;
            const double value = normalization *
                                 std::cos((2.0 * y + 1.0) * u * kPi / 16.0) * 32768.0;
            table[y * 8 + u] = static_cast<s16>(std::lround(value));
        }
    }
    return table;
}

}

Mdec::Mdec() { reset(); }

void Mdec::reset() {
    quant_y_.fill(1);
    quant_uv_.fill(1);
    scale_ = make_default_scale_table();
    input_halfwords_.clear();
    output_words_.clear();
    command_ = Command::None;
    remaining_words_ = 0;
    output_depth_ = 3;
    output_signed_ = false;
    set_bit15_ = false;
    dma_in_enabled_ = false;
    dma_out_enabled_ = false;
}

u32 Mdec::read_data() {
    if (output_words_.empty()) return 0;
    const u32 value = output_words_.front();
    output_words_.pop_front();
    return value;
}

u32 Mdec::read_status() const {
    u32 status = output_words_.empty() ? 1u << 31 : 0;
    if (command_ != Command::None) status |= 1u << 29;
    if (dma_in_enabled_) status |= 1u << 28;
    if (dma_out_enabled_ && !output_words_.empty()) status |= 1u << 27;
    status |= (static_cast<u32>(output_depth_) & 3u) << 25;
    if (output_signed_) status |= 1u << 24;
    if (set_bit15_) status |= 1u << 23;
    status |= std::min<u32>(remaining_words_, 0xFFFFu);
    return status;
}

void Mdec::write_control(u32 value) {
    if (value & (1u << 31)) reset();
    dma_in_enabled_ = (value & (1u << 30)) != 0;
    dma_out_enabled_ = (value & (1u << 29)) != 0;
}

void Mdec::write_data(u32 value) {
    if (command_ == Command::None) {
        begin_command(value);
        return;
    }

    input_halfwords_.push_back(static_cast<u16>(value));
    input_halfwords_.push_back(static_cast<u16>(value >> 16));
    if (remaining_words_ > 0) --remaining_words_;
    if (remaining_words_ == 0) finish_command();
}

void Mdec::begin_command(u32 word) {
    const u32 id = word >> 29;
    command_ = id <= 3 ? static_cast<Command>(id) : Command::Skip;
    output_depth_ = static_cast<u8>((word >> 27) & 3u);
    output_signed_ = (word & (1u << 26)) != 0;
    set_bit15_ = (word & (1u << 25)) != 0;
    input_halfwords_.clear();
    output_words_.clear();

    switch (command_) {
    case Command::Decode: remaining_words_ = word & 0xFFFFu; break;
    case Command::SetQuant: remaining_words_ = 16u + ((word & 1u) ? 16u : 0u); break;
    case Command::SetScale: remaining_words_ = 32; break;
    case Command::None:
    case Command::Skip: remaining_words_ = word & 0xFFFFu; break;
    }
    PSX_LOG(Info, "MDEC command %u depth=%u words=%u", static_cast<unsigned>(command_),
            output_depth_, remaining_words_);
    if (remaining_words_ == 0) finish_command();
}

void Mdec::finish_command() {
    const Command completed = command_;
    const size_t input_halfwords = input_halfwords_.size();
    switch (command_) {
    case Command::Decode:
        decode_stream();
        break;
    case Command::SetQuant: {
        const size_t byte_count = input_halfwords_.size() * 2;
        const size_t luma_bytes = std::min<size_t>(64, byte_count);
        for (size_t i = 0; i < luma_bytes; ++i) {
            const u16 half = input_halfwords_[i / 2];
            quant_y_[i] = static_cast<u8>(half >> ((i & 1u) * 8));
        }
        if (byte_count >= 128) {
            for (size_t i = 0; i < 64; ++i) {
                const u16 half = input_halfwords_[32 + i / 2];
                quant_uv_[i] = static_cast<u8>(half >> ((i & 1u) * 8));
            }
        }
        break;
    }
    case Command::SetScale:
        for (size_t i = 0; i < std::min<size_t>(64, input_halfwords_.size()); ++i)
            scale_[i] = static_cast<s16>(input_halfwords_[i]);
        break;
    case Command::None:
    case Command::Skip:
        break;
    }
    if (completed == Command::Decode)
        PSX_LOG(Info, "MDEC decode done: input=%u halfwords output=%u words",
                static_cast<unsigned>(input_halfwords), static_cast<unsigned>(output_words_.size()));
    input_halfwords_.clear();
    remaining_words_ = 0;
    command_ = Command::None;
}

s32 Mdec::sign_extend_10(u16 value) {
    const s32 v = value & 0x3FF;
    return (v & 0x200) ? v - 0x400 : v;
}

s32 Mdec::arithmetic_shift(s64 value, unsigned shift) {
    if (!shift) return static_cast<s32>(value);
    if (value >= 0) return static_cast<s32>(value >> shift);
    return static_cast<s32>(-(((-value) + ((s64{1} << shift) - 1)) >> shift));
}

s32 Mdec::clamp_sample(s32 value) { return std::clamp(value, -0x400, 0x3FF); }

bool Mdec::decode_block(std::array<s16, 64>& block, const std::array<u8, 64>& quant,
                        size_t& input_pos) {
    while (input_pos < input_halfwords_.size() && input_halfwords_[input_pos] == 0xFE00)
        ++input_pos;
    if (input_pos >= input_halfwords_.size()) return false;

    block.fill(0);
    const u16 dc_word = input_halfwords_[input_pos++];
    const unsigned q_scale = (dc_word >> 10) & 0x3F;
    const s32 dc = sign_extend_10(dc_word);
    const s32 dc_value = q_scale == 0 ? dc * 2 : dc * quant[0];
    block[kZigZag[0]] = static_cast<s16>(clamp_sample(dc_value));

    unsigned coefficient = 0;
    while (coefficient < 63) {
        if (input_pos >= input_halfwords_.size()) return false;
        const u16 run_level = input_halfwords_[input_pos++];
        if (run_level == 0xFE00) return true;

        coefficient += ((run_level >> 10) & 0x3F) + 1;
        if (coefficient >= 64) return true;

        const s32 ac = sign_extend_10(run_level);
        s32 value = q_scale == 0
                        ? ac * 2
                        : arithmetic_shift(static_cast<s64>(ac) * quant[coefficient] * q_scale + 4, 3);
        block[kZigZag[coefficient]] = static_cast<s16>(clamp_sample(value));
    }
    return true;
}

void Mdec::idct(std::array<s16, 64>& block) const {
    std::array<s64, 64> temp{};
    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            s64 sum = 0;
            for (unsigned u = 0; u < 8; ++u)
                sum += static_cast<s64>(block[y * 8 + u]) * scale_[x * 8 + u];
            temp[y * 8 + x] = sum;
        }
    }

    for (unsigned y = 0; y < 8; ++y) {
        for (unsigned x = 0; x < 8; ++x) {
            s64 sum = 0;
            for (unsigned v = 0; v < 8; ++v)
                sum += temp[v * 8 + x] * scale_[y * 8 + v];
            s64 value = arithmetic_shift(sum, 32);
            if ((static_cast<u64>(sum) >> 31) & 1u) ++value;
            s32 signed9 = static_cast<s32>(value) & 0x1FF;
            if (signed9 & 0x100) signed9 -= 0x200;
            block[y * 8 + x] = static_cast<s16>(std::clamp(signed9, -128, 127));
        }
    }
}

void Mdec::decode_stream() {
    size_t input_pos = 0;
    while (input_pos < input_halfwords_.size()) {
        while (input_pos < input_halfwords_.size() && input_halfwords_[input_pos] == 0xFE00)
            ++input_pos;
        if (input_pos >= input_halfwords_.size()) break;

        if (output_depth_ <= 1) {
            std::array<s16, 64> block{};
            if (!decode_block(block, quant_y_, input_pos)) break;
            idct(block);
            output_mono(block);
            continue;
        }

        std::array<std::array<s16, 64>, 6> blocks{};
        bool complete = true;
        for (unsigned i = 0; i < blocks.size(); ++i) {
            const auto& quant = i < 2 ? quant_uv_ : quant_y_;
            if (!decode_block(blocks[i], quant, input_pos)) {
                complete = false;
                break;
            }
            idct(blocks[i]);
        }
        if (!complete) break;
        output_colored(blocks);
    }
}

void Mdec::output_colored(const std::array<std::array<s16, 64>, 6>& blocks) {
    std::array<u8, 16 * 16 * 3> rgb{};
    const s32 bias = output_bias();
    for (unsigned y = 0; y < 16; ++y) {
        for (unsigned x = 0; x < 16; ++x) {
            const unsigned block = 2 + (y >= 8 ? 2 : 0) + (x >= 8 ? 1 : 0);
            const s32 yy = blocks[block][(y & 7) * 8 + (x & 7)];
            const unsigned chroma = (y >> 1) * 8 + (x >> 1);
            const s32 cr = blocks[0][chroma];
            const s32 cb = blocks[1][chroma];
            const s32 r = std::clamp(yy + static_cast<s32>(1.402f * cr), -128, 127) + bias;
            const s32 g = std::clamp(yy - static_cast<s32>(0.3437f * cb) -
                                              static_cast<s32>(0.7143f * cr),
                                     -128, 127) + bias;
            const s32 b = std::clamp(yy + static_cast<s32>(1.772f * cb), -128, 127) + bias;
            const size_t pixel = (y * 16 + x) * 3;
            rgb[pixel] = static_cast<u8>(r);
            rgb[pixel + 1] = static_cast<u8>(g);
            rgb[pixel + 2] = static_cast<u8>(b);
        }
    }

    if (output_depth_ == 2) {
        for (size_t i = 0; i < rgb.size(); i += 4) {
            const u32 word = static_cast<u32>(rgb[i]) |
                             (static_cast<u32>(rgb[i + 1]) << 8) |
                             (static_cast<u32>(rgb[i + 2]) << 16) |
                             (static_cast<u32>(rgb[i + 3]) << 24);
            output_words_.push_back(word);
        }
    } else {
        for (size_t i = 0; i < rgb.size(); i += 3) {
            const u16 pixel = static_cast<u16>((rgb[i] >> 3) | ((rgb[i + 1] >> 3) << 5) |
                                               ((rgb[i + 2] >> 3) << 10) |
                                               (set_bit15_ ? 0x8000 : 0));
            if (((i / 3) & 1u) == 0)
                output_words_.push_back(pixel);
            else
                output_words_.back() |= static_cast<u32>(pixel) << 16;
        }
    }
}

void Mdec::output_mono(const std::array<s16, 64>& block) {
    std::array<u8, 64> pixels{};
    const s32 bias = output_bias();
    for (size_t i = 0; i < pixels.size(); ++i)
        pixels[i] = static_cast<u8>(std::clamp<s32>(block[i] + bias, 0, 255));

    if (output_depth_ == 1) {
        for (size_t i = 0; i < pixels.size(); i += 4) {
            output_words_.push_back(static_cast<u32>(pixels[i]) |
                                    (static_cast<u32>(pixels[i + 1]) << 8) |
                                    (static_cast<u32>(pixels[i + 2]) << 16) |
                                    (static_cast<u32>(pixels[i + 3]) << 24));
        }
    } else {
        for (size_t i = 0; i < pixels.size(); i += 8) {
            u32 word = 0;
            for (unsigned n = 0; n < 8; ++n)
                word |= static_cast<u32>(pixels[i + n] >> 4) << (n * 4);
            output_words_.push_back(word);
        }
    }
}

}
