#include "cpu/gte.h"

#include <algorithm>
#include <array>
#include <cstdint>

#include "common/log.h"

namespace psx {
namespace {

s32 signed16(u32 value) {
    const u32 low = value & 0xFFFFu;
    return (low & 0x8000u) ? static_cast<s32>(low) - 0x10000 : static_cast<s32>(low);
}

s64 signed32(u32 value) {
    return (value & 0x80000000u) ? static_cast<s64>(value) - 0x100000000ll
                                 : static_cast<s64>(value);
}

s64 sar(s64 value, unsigned amount) {
    if (!amount) return value;
    if (value >= 0) return value >> amount;
    return -(((-value) + ((s64{1} << amount) - 1)) >> amount);
}

u32 low32(s64 value) { return static_cast<u32>(static_cast<u64>(value)); }

s32 matrix_element(const u32* ctrl, unsigned base, unsigned row, unsigned col) {
    const unsigned element = row * 3 + col;
    const u32 packed = ctrl[base + element / 2];
    return signed16(packed >> ((element & 1) * 16));
}

}

u32 Gte::read_data(u32 reg) const {
    reg &= 31;
    if (reg == 15) return data_[14];
    if (reg == 28 || reg == 29) {
        const auto channel = [this](unsigned index) {
            const s32 ir = signed16(data_[9 + index]);
            return static_cast<u32>(std::clamp(ir / 0x80, 0, 31));
        };
        return channel(0) | (channel(1) << 5) | (channel(2) << 10);
    }
    return data_[reg];
}

void Gte::write_data(u32 reg, u32 value) {
    reg &= 31;
    switch (reg) {
    case 1: case 3: case 5: case 8: case 9: case 10: case 11:
        data_[reg] = static_cast<u32>(signed16(value));
        break;
    case 7:
        data_[reg] = value & 0xFFFFu;
        break;
    case 15:
        data_[12] = data_[13];
        data_[13] = data_[14];
        data_[14] = value;
        break;
    case 16: case 17: case 18: case 19:
        data_[reg] = value & 0xFFFFu;
        break;
    case 28:
        data_[9] = ((value & 0x1Fu) << 7);
        data_[10] = (((value >> 5) & 0x1Fu) << 7);
        data_[11] = (((value >> 10) & 0x1Fu) << 7);
        break;
    case 30: {
        data_[30] = value;
        u32 bits = (value & 0x80000000u) ? ~value : value;
        u32 count = 0;
        while (count < 32 && (bits & 0x80000000u) == 0) {
            ++count;
            bits <<= 1;
        }
        data_[31] = count;
        break;
    }
    case 31:
        break;
    default:
        data_[reg] = value;
        break;
    }
}

u32 Gte::read_ctrl(u32 reg) const {
    reg &= 31;
    if (reg == 4 || reg == 12 || reg == 20 || reg == 27 || reg == 29 || reg == 30)
        return static_cast<u32>(signed16(ctrl_[reg]));
    if (reg == 26) return static_cast<u32>(signed16(ctrl_[reg]));
    return ctrl_[reg];
}

void Gte::write_ctrl(u32 reg, u32 value) {
    reg &= 31;
    switch (reg) {
    case 4: case 12: case 20: case 27: case 29: case 30:
        ctrl_[reg] = static_cast<u32>(signed16(value));
        break;
    case 31:
        ctrl_[31] = value & 0x7FFFF000u;
        if (ctrl_[31] & 0x7F87E000u) ctrl_[31] |= 0x80000000u;
        break;
    default:
        ctrl_[reg] = value;
        break;
    }
}

void Gte::command(u32 command_word) {
    const unsigned opcode = command_word & 0x3Fu;
    const unsigned shift = ((command_word >> 19) & 1u) ? 12u : 0u;
    const bool lm = ((command_word >> 10) & 1u) != 0;
    u32 flags = 0;

    const auto set_flag = [&flags](unsigned bit) { flags |= 1u << bit; };
    const auto store_mac = [this, &set_flag](unsigned index, s64 value, unsigned right_shift) {
        const s64 limit = s64{1} << 43;
        if (value >= limit) set_flag(31 - index);
        if (value < -limit) set_flag(28 - index);
        const s64 result = sar(value, right_shift);
        data_[24 + index] = low32(result);
        return result;
    };
    const auto store_mac0 = [this, &set_flag](s64 value) {
        if (value > INT32_MAX) set_flag(16);
        if (value < INT32_MIN) set_flag(15);
        data_[24] = low32(value);
        return signed32(data_[24]);
    };
    const auto store_ir = [this, &set_flag](unsigned index, s64 value, bool lm_value,
                                             bool flag_lm, bool check_flag = true) {
        const s64 minimum = lm_value ? 0 : -0x8000;
        const s64 flag_minimum = flag_lm ? 0 : -0x8000;
        const bool flag_saturated = value < flag_minimum || value > 0x7FFF;
        if (check_flag && flag_saturated) set_flag(25 - index);
        const s64 clamped = std::clamp(value, minimum, s64{0x7FFF});
        data_[8 + index] = low32(clamped);
        return clamped;
    };
    const auto store_ir0 = [this, &set_flag](s64 value) {
        if (value < 0 || value > 0x1000) set_flag(12);
        const s64 result = std::clamp(value, s64{0}, s64{0x1000});
        data_[8] = low32(result);
        return result;
    };
    const auto store_sz = [this, &set_flag](s64 value) {
        if (value < 0 || value > 0xFFFF) set_flag(18);
        const u32 result = static_cast<u32>(std::clamp(value, s64{0}, s64{0xFFFF}));
        data_[16] = data_[17];
        data_[17] = data_[18];
        data_[18] = data_[19];
        data_[19] = result;
        return result;
    };
    const auto store_sxy = [this, &set_flag](s64 x, s64 y) {
        if (x < -0x400 || x > 0x3FF) set_flag(14);
        if (y < -0x400 || y > 0x3FF) set_flag(13);
        const s32 sx = static_cast<s32>(std::clamp(x, s64{-0x400}, s64{0x3FF}));
        const s32 sy = static_cast<s32>(std::clamp(y, s64{-0x400}, s64{0x3FF}));
        data_[12] = data_[13];
        data_[13] = data_[14];
        data_[14] = (static_cast<u32>(sx) & 0xFFFFu) |
                    ((static_cast<u32>(sy) & 0xFFFFu) << 16);
    };
    const auto store_otz = [this, &set_flag](s64 value) {
        if (value < 0 || value > 0xFFFF) set_flag(18);
        data_[7] = static_cast<u32>(std::clamp(value, s64{0}, s64{0xFFFF}));
    };
    const auto store_color_component = [&set_flag](s64 value, unsigned channel) {
        if (value < 0 || value > 0xFF) set_flag(21 - channel);
        return static_cast<u32>(std::clamp(value, s64{0}, s64{0xFF}));
    };
    const auto push_color = [this, &store_color_component](s64 r, s64 g, s64 b) {
        const u32 code = data_[6] & 0xFF000000u;
        const u32 red = store_color_component(sar(r, 4), 0);
        const u32 green = store_color_component(sar(g, 4), 1);
        const u32 blue = store_color_component(sar(b, 4), 2);
        data_[20] = data_[21];
        data_[21] = data_[22];
        data_[22] = code | red | (green << 8) | (blue << 16);
    };
    const auto ir_vector = [this]() {
        return std::array<s64, 3>{signed16(data_[9]), signed16(data_[10]), signed16(data_[11])};
    };
    const auto vertex = [this, &ir_vector](unsigned index) {
        if (index == 3) return ir_vector();
        const unsigned base = (index & 3u) * 2;
        return std::array<s64, 3>{signed16(data_[base]), signed16(data_[base] >> 16),
                                  signed16(data_[base + 1])};
    };
    const auto transform_matrix = [this, &store_mac, &store_ir, &set_flag](unsigned matrix,
            const std::array<s64, 3>& vector, const std::array<s64, 3>& translation,
            unsigned right_shift, bool limit_mode, bool omit_first_column = false,
            bool rtps_ir3 = false) {
        std::array<s64, 3> result{};
        const unsigned base = matrix * 8;
        for (unsigned row = 0; row < 3; ++row) {
            s64 accumulator = translation[row] * 0x1000;
            for (unsigned col = omit_first_column ? 1u : 0u; col < 3; ++col)
                accumulator += static_cast<s64>(matrix_element(ctrl_, base, row, col)) * vector[col];
            result[row] = store_mac(row + 1, accumulator, right_shift);
            const bool special_ir3 = rtps_ir3 && row == 2;
            const s64 flag_value = special_ir3 ? sar(accumulator, 12) : result[row];
            store_ir(row + 1, result[row], limit_mode,
                     special_ir3 ? false : limit_mode, !special_ir3);
            if (special_ir3 && (flag_value < -0x8000 || flag_value > 0x7FFF))
                set_flag(22);
        }
        return result;
    };
    const auto ctrl_vector = [this](unsigned base) {
        return std::array<s64, 3>{signed32(ctrl_[base]), signed32(ctrl_[base + 1]),
                                  signed32(ctrl_[base + 2])};
    };
    const auto current_color = [this]() {
        return std::array<s64, 3>{static_cast<s64>(data_[6] & 0xFFu),
                                  static_cast<s64>((data_[6] >> 8) & 0xFFu),
                                  static_cast<s64>((data_[6] >> 16) & 0xFFu)};
    };
    const auto color_modulate = [this, shift, lm, &store_mac, &store_ir, &push_color,
                                 &set_flag, &current_color, &ctrl_vector](bool depth_cue) {
        const auto rgb = current_color();
        const auto fc = ctrl_vector(21);
        const s64 ir0 = signed16(data_[8]);
        std::array<s64, 3> final{};
        for (unsigned i = 0; i < 3; ++i) {
            const s64 input_ir = signed16(data_[9 + i]);
            const s64 base = rgb[i] * input_ir * 16;
            s64 result = base;
            if (depth_cue) {
                store_mac(i + 1, base, 0);
                const s64 difference = sar(fc[i] * 0x1000 - base, shift);
                const s64 factor = std::clamp(difference, s64{-0x8000}, s64{0x7FFF});
                if (difference < -0x8000 || difference > 0x7FFF) set_flag(25 - (i + 1));
                data_[8 + i + 1] = low32(factor);
                result += factor * ir0;
            }
            final[i] = store_mac(i + 1, result, shift);
            store_ir(i + 1, final[i], lm, lm);
        }
        push_color(final[0], final[1], final[2]);
    };
    const auto depth_cue_color = [this, shift, lm, &store_mac, &store_ir, &push_color,
                                  &set_flag, &ctrl_vector](const std::array<s64, 3>& base) {
        const auto fc = ctrl_vector(21);
        const s64 ir0 = signed16(data_[8]);
        std::array<s64, 3> final{};
        for (unsigned i = 0; i < 3; ++i) {
            store_mac(i + 1, base[i], 0);
            const s64 difference = sar(fc[i] * 0x1000 - base[i], shift);
            const s64 factor = std::clamp(difference, s64{-0x8000}, s64{0x7FFF});
            if (difference < -0x8000 || difference > 0x7FFF) set_flag(25 - (i + 1));
            data_[9 + i] = low32(factor);
            final[i] = store_mac(i + 1, base[i] + factor * ir0, shift);
            store_ir(i + 1, final[i], lm, lm);
        }
        push_color(final[0], final[1], final[2]);
    };
    const auto process_color = [this, shift, lm, &vertex, &ir_vector, &ctrl_vector, &transform_matrix,
                                &color_modulate, &push_color](unsigned vector_index,
                                bool light_stage, bool modulate, bool depth_cue) {
        if (light_stage) {
            transform_matrix(1, vertex(vector_index), {0, 0, 0}, shift, lm);
        }
        transform_matrix(2, ir_vector(), ctrl_vector(13), shift, lm);
        if (modulate) {
            color_modulate(depth_cue);
        } else {
            push_color(signed32(data_[25]), signed32(data_[26]), signed32(data_[27]));
        }
    };

    // Each command starts with clear error flags; result helpers set them as needed.
    ctrl_[31] = 0;

    switch (opcode) {
    case 0x01:
    case 0x30: {
        const unsigned count = opcode == 0x30 ? 3u : 1u;
        const u32 h = ctrl_[26] & 0xFFFFu;
        for (unsigned v = 0; v < count; ++v) {
            const auto transformed = transform_matrix(0, vertex(v), ctrl_vector(5), shift, lm,
                                                       false, true);
            const s64 depth = sar(transformed[2], shift ? 0 : 12);
            const u32 sz = store_sz(depth);
            u32 quotient = 0x1FFFFu;
            if (sz == 0 || static_cast<u64>(h) >= static_cast<u64>(sz) * 2) {
                set_flag(17);
            } else {
                const u64 numerator = static_cast<u64>(h) * 0x20000u;
                quotient = static_cast<u32>(((numerator / sz) + 1) / 2);
                quotient = std::min(quotient, 0x1FFFFu);
            }
            const s64 x_mac = store_mac0(static_cast<s64>(quotient) * signed16(data_[9]) +
                                          signed32(ctrl_[24]));
            const s64 y_mac = store_mac0(static_cast<s64>(quotient) * signed16(data_[10]) +
                                          signed32(ctrl_[25]));
            store_sxy(sar(x_mac, 16), sar(y_mac, 16));
            const s64 depth_mac = store_mac0(static_cast<s64>(signed16(ctrl_[27])) * quotient +
                                              signed32(ctrl_[28]));
            store_ir0(sar(depth_mac, 12));
        }
        break;
    }
    case 0x06: {
        const auto x = [this](unsigned i) { return signed16(data_[12 + i]); };
        const auto y = [this](unsigned i) { return signed16(data_[12 + i] >> 16); };
        const s64 area = static_cast<s64>(x(0)) * y(1) + static_cast<s64>(x(1)) * y(2) +
                         static_cast<s64>(x(2)) * y(0) - static_cast<s64>(x(0)) * y(2) -
                         static_cast<s64>(x(1)) * y(0) - static_cast<s64>(x(2)) * y(1);
        store_mac0(area);
        break;
    }
    case 0x0C: {
        const s64 ir1 = signed16(data_[9]), ir2 = signed16(data_[10]), ir3 = signed16(data_[11]);
        const s64 d1 = matrix_element(ctrl_, 0, 0, 0);
        const s64 d2 = matrix_element(ctrl_, 0, 1, 1);
        const s64 d3 = matrix_element(ctrl_, 0, 2, 2);
        const std::array<s64, 3> values{ir3 * d2 - ir2 * d3,
                                        ir1 * d3 - ir3 * d1,
                                        ir2 * d1 - ir1 * d2};
        for (unsigned i = 0; i < 3; ++i)
            store_ir(i + 1, store_mac(i + 1, values[i], shift), lm, lm);
        break;
    }
    case 0x10:
    case 0x11: {
        std::array<s64, 3> base{};
        if (opcode == 0x10) {
            const auto rgb = current_color();
            for (unsigned i = 0; i < 3; ++i) base[i] = rgb[i] << 16;
        } else {
            for (unsigned i = 0; i < 3; ++i) base[i] = signed16(data_[9 + i]) << 12;
        }
        depth_cue_color(base);
        break;
    }
    case 0x12: {
        const unsigned matrix = (command_word >> 17) & 3u;
        const unsigned vector_index = (command_word >> 15) & 3u;
        const unsigned translation_index = (command_word >> 13) & 3u;
        const auto input = vertex(vector_index);
        const auto translation = translation_index == 0 ? ctrl_vector(5)
                                : translation_index == 1 ? ctrl_vector(13)
                                : translation_index == 2 ? ctrl_vector(21)
                                                         : std::array<s64, 3>{0, 0, 0};
        if (matrix != 3) {
            const auto effective_translation = translation_index == 2
                                                   ? std::array<s64, 3>{0, 0, 0}
                                                   : translation;
            transform_matrix(matrix, input, effective_translation, shift, lm,
                              translation_index == 2);
        } else {
            const s64 red = data_[6] & 0xFFu;
            const s64 ir0 = signed16(data_[8]);
            const s64 rt13 = matrix_element(ctrl_, 0, 0, 2);
            const s64 rt22 = matrix_element(ctrl_, 0, 1, 1);
            const s64 garbage[3][3] = {{-red * 16, red * 16, ir0},
                                       {rt13, rt13, rt13}, {rt22, rt22, rt22}};
            for (unsigned row = 0; row < 3; ++row) {
                s64 value = (translation_index == 2 ? 0 : translation[row]) * 0x1000;
                for (unsigned col = 0; col < 3; ++col)
                    value += garbage[row][col] * input[col];
                store_ir(row + 1, store_mac(row + 1, value, shift), lm, lm);
            }
        }
        break;
    }
    case 0x13: case 0x16: case 0x1B: case 0x1E: case 0x20: case 0x3F: {
        const unsigned count = (opcode == 0x16 || opcode == 0x20 || opcode == 0x3F) ? 3u : 1u;
        const bool light = opcode == 0x13 || opcode == 0x16 || opcode == 0x1B ||
                           opcode == 0x1E || opcode == 0x20 || opcode == 0x3F;
        const bool modulate = opcode == 0x13 || opcode == 0x16 || opcode == 0x1B ||
                              opcode == 0x20 || opcode == 0x3F;
        const bool depth = opcode == 0x13 || opcode == 0x16;
        for (unsigned i = 0; i < count; ++i)
            process_color(i, light, modulate, depth);
        break;
    }
    case 0x14: case 0x1C: {
        process_color(0, false, true, opcode == 0x14);
        break;
    }
    case 0x28: {
        for (unsigned i = 0; i < 3; ++i) {
            const s64 ir = signed16(data_[9 + i]);
            store_ir(i + 1, store_mac(i + 1, ir * ir, shift), lm, lm);
        }
        break;
    }
    case 0x29: {
        const auto rgb = current_color();
        std::array<s64, 3> base{};
        for (unsigned i = 0; i < 3; ++i) base[i] = rgb[i] * signed16(data_[9 + i]) * 16;
        depth_cue_color(base);
        break;
    }
    case 0x2A: {
        for (unsigned n = 0; n < 3; ++n) {
            const u32 rgb_fifo = data_[20];
            const std::array<s64, 3> base{static_cast<s64>(rgb_fifo & 0xFFu) << 16,
                                          static_cast<s64>((rgb_fifo >> 8) & 0xFFu) << 16,
                                          static_cast<s64>((rgb_fifo >> 16) & 0xFFu) << 16};
            depth_cue_color(base);
        }
        break;
    }
    case 0x2D: case 0x2E: {
        const unsigned first = opcode == 0x2D ? 17u : 16u;
        const unsigned count = opcode == 0x2D ? 3u : 4u;
        s64 sum = 0;
        for (unsigned i = 0; i < count; ++i) sum += data_[first + i] & 0xFFFFu;
        const s64 scale = signed16(ctrl_[opcode == 0x2D ? 29 : 30]);
        store_otz(sar(store_mac0(sum * scale), 12));
        break;
    }
    case 0x3D: case 0x3E: {
        for (unsigned i = 0; i < 3; ++i) {
            const s64 base = opcode == 0x3D ? 0 : signed32(data_[25 + i]) * (shift ? 0x1000 : 1);
            const s64 product = signed16(data_[9 + i]) * signed16(data_[8]);
            store_ir(i + 1, store_mac(i + 1, base + product, shift), lm, lm);
        }
        push_color(signed32(data_[25]), signed32(data_[26]), signed32(data_[27]));
        break;
    }
    default:
        if (!warned_) {
            PSX_LOG(Warn, "GTE command %02x is not implemented", opcode);
            warned_ = true;
        }
        break;
    }

    // FLAG.31 summarizes the documented error bits.
    if (flags & 0x7F87E000u) flags |= 0x80000000u;
    ctrl_[31] = flags;
}

}
