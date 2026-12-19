#pragma once

#include <array>
#include <deque>
#include <vector>

#include "common/types.h"

namespace psx {

// Decodes macroblocks and exposes the MDEC command and data ports.
class Mdec {
public:
    Mdec();

    void reset();
    u32 read_data();
    u32 read_status() const;
    void write_data(u32 value);
    void write_control(u32 value);
    void dma_write(u32 value) { write_data(value); }
    u32 dma_read() { return read_data(); }
    bool has_output() const { return !output_words_.empty(); }

private:
    enum class Command : u8 { None = 0, Decode = 1, SetQuant = 2, SetScale = 3, Skip = 4 };

    void begin_command(u32 word);
    void finish_command();
    void decode_stream();
    bool decode_block(std::array<s16, 64>& block, const std::array<u8, 64>& quant,
                      size_t& input_pos);
    void idct(std::array<s16, 64>& block) const;
    void output_colored(const std::array<std::array<s16, 64>, 6>& blocks);
    void output_mono(const std::array<s16, 64>& block);
    s32 output_bias() const { return output_signed_ ? 0 : 128; }
    static s32 sign_extend_10(u16 value);
    static s32 arithmetic_shift(s64 value, unsigned shift);
    static s32 clamp_sample(s32 value);

    std::array<u8, 64> quant_y_{};
    std::array<u8, 64> quant_uv_{};
    std::array<s16, 64> scale_{};
    std::vector<u16> input_halfwords_;
    std::deque<u32> output_words_;
    Command command_ = Command::None;
    u32 remaining_words_ = 0;
    u8 output_depth_ = 3;
    bool output_signed_ = false;
    bool set_bit15_ = false;
    bool dma_in_enabled_ = false;
    bool dma_out_enabled_ = false;
};

}
