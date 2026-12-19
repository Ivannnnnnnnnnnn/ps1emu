#include "gpu/gpu.h"

#include <algorithm>

#include "common/log.h"
#include "irq/interrupt_controller.h"

namespace psx {
namespace {
inline s32 sext11(u32 v) { return static_cast<s32>(v << 21) >> 21; }
constexpr u32 kNtscLines = 263, kPalLines = 314;
constexpr u32 kNtscCyclesPerLine = 2172, kPalCyclesPerLine = 2167;
constexpr u32 kNtscVBlank = 240, kPalVBlank = 256;
inline u32 to_argb(u16 p) {
    const u32 r = (p & 31) << 3, g = ((p >> 5) & 31) << 3, b = ((p >> 10) & 31) << 3;
    return 0xFF000000u | ((r | (r >> 5)) << 16) | ((g | (g >> 5)) << 8) | (b | (b >> 5));
}
}

Gpu::Gpu(InterruptController& irq) : irq_(irq), vram_(kVramWidth * kVramHeight, 0) { reset(); }

void Gpu::reset() {
    std::fill(vram_.begin(), vram_.end(), 0);
    mode_ = Mode::Command;
    fifo_.clear();
    store_active_ = false;
    read_latch_ = 0;
    set_draw_mode(0);
    tw_mask_x_ = tw_mask_y_ = tw_off_x_ = tw_off_y_ = 0;
    clip_x1_ = clip_y1_ = clip_x2_ = clip_y2_ = 0;
    off_x_ = off_y_ = 0;
    set_mask_ = check_mask_ = false;
    display_disabled_ = true;
    gpu_irq_ = false;
    dma_dir_ = 0;
    disp_x_ = disp_y_ = 0;
    hres1_ = hres2_ = 0;
    vres_ = pal_ = depth24_ = vinterlace_ = reverse_ = false;
    line_cycles_ = line_ = field_ = 0;
    frame_ready_ = false;
}

u32 Gpu::read_status() const {
    const bool vblank = line_ >= (pal_ ? kPalVBlank : kNtscVBlank);
    u32 s = 0;
    s |= tp_x_ | (tp_y_ << 4) | (semi_mode_ << 5) | (tex_depth_ << 7);
    s |= (dither_ ? 1u : 0u) << 9;
    s |= (draw_to_display_ ? 1u : 0u) << 10;
    s |= (set_mask_ ? 1u : 0u) << 11;
    s |= (check_mask_ ? 1u : 0u) << 12;
    s |= (vinterlace_ ? field_ : 1u) << 13;
    s |= (reverse_ ? 1u : 0u) << 14;
    s |= (tex_disable_ ? 1u : 0u) << 15;
    s |= hres2_ << 16;
    s |= hres1_ << 17;
    s |= (vres_ ? 1u : 0u) << 19;
    s |= (pal_ ? 1u : 0u) << 20;
    s |= (depth24_ ? 1u : 0u) << 21;
    s |= (vinterlace_ ? 1u : 0u) << 22;
    s |= (display_disabled_ ? 1u : 0u) << 23;
    s |= (gpu_irq_ ? 1u : 0u) << 24;
    s |= (1u << 26) | (1u << 27) | (1u << 28);
    s |= dma_dir_ << 29;

    switch (dma_dir_) {
    case 1: s |= 1u << 25; break;
    case 2: s |= 1u << 25; break;
    case 3: s |= 1u << 25; break;
    default: break;
    }

    if (!vblank) {
        const bool odd = (vres_ && vinterlace_) ? (field_ != 0) : ((line_ & 1) != 0);
        s |= (odd ? 1u : 0u) << 31;
    }
    return s;
}

void Gpu::tick(u32 cycles) {
    line_cycles_ += cycles;
    const u32 per_line = pal_ ? kPalCyclesPerLine : kNtscCyclesPerLine;
    const u32 lines = pal_ ? kPalLines : kNtscLines;
    const u32 vblank = pal_ ? kPalVBlank : kNtscVBlank;
    while (line_cycles_ >= per_line) {
        line_cycles_ -= per_line;
        ++line_;
        if (line_ == vblank) {
            irq_.request(Irq::VBlank);
            frame_ready_ = true;
        }
        if (line_ >= lines) {
            line_ = 0;
            field_ ^= 1;
        }
    }
}

bool Gpu::consume_frame_ready() {
    const bool r = frame_ready_;
    frame_ready_ = false;
    return r;
}

void Gpu::gp1(u32 w) {
    const u32 op = w >> 24;
    switch (op) {
    case 0x00: reset(); break;
    case 0x01:
        fifo_.clear();
        mode_ = Mode::Command;
        break;
    case 0x02: gpu_irq_ = false; break;
    case 0x03: display_disabled_ = w & 1; break;
    case 0x04: dma_dir_ = w & 3; break;
    case 0x05:
        disp_x_ = w & 0x3FF;
        disp_y_ = (w >> 10) & 0x1FF;
        break;
    case 0x06: case 0x07: break;
    case 0x08:
        hres1_ = w & 3;
        vres_ = (w >> 2) & 1;
        pal_ = (w >> 3) & 1;
        depth24_ = (w >> 4) & 1;
        vinterlace_ = (w >> 5) & 1;
        hres2_ = (w >> 6) & 1;
        reverse_ = (w >> 7) & 1;
        break;
    case 0x09: tex_disable_ = w & 1; break;
    case 0x10:
        switch (w & 0xF) {
        case 2: read_latch_ = tw_mask_x_ | (tw_mask_y_ << 5) | (tw_off_x_ << 10) | (tw_off_y_ << 15); break;
        case 3: read_latch_ = static_cast<u32>(clip_x1_) | (static_cast<u32>(clip_y1_) << 10); break;
        case 4: read_latch_ = static_cast<u32>(clip_x2_) | (static_cast<u32>(clip_y2_) << 10); break;
        case 5: read_latch_ = (static_cast<u32>(off_x_) & 0x7FF) | ((static_cast<u32>(off_y_) & 0x7FF) << 11); break;
        case 7: read_latch_ = 2; break;
        default: read_latch_ = 0; break;
        }
        break;
    default: PSX_LOG(Trace, "GP1 %08x ignored", w); break;
    }
}

u32 Gpu::command_length(u32 op) {
    if (op == 0x02) return 3;
    if (op >= 0x20 && op <= 0x3F) {
        const u32 v = (op & 0x08) ? 4 : 3;
        return 1 + v + ((op & 0x04) ? v : 0) + ((op & 0x10) ? v - 1 : 0);
    }
    if (op >= 0x40 && op <= 0x5F) return (op & 0x10) ? 4 : 3;
    if (op >= 0x60 && op <= 0x7F) {
        const u32 size = (op >> 3) & 3;
        return 2 + ((op & 0x04) ? 1 : 0) + (size == 0 ? 1 : 0);
    }
    if (op >= 0x80 && op <= 0x9F) return 4;
    if (op >= 0xA0 && op <= 0xDF) return 3;
    return 1;
}

void Gpu::gp0(u32 w) {
    if (mode_ == Mode::ImageLoad) {
        image_load_word(w);
        return;
    }
    if (fifo_.empty()) {
        const u32 op = w >> 24;
        expected_ = command_length(op);
        polyline_ = op >= 0x40 && op <= 0x5F && (op & 0x08);
    }
    fifo_.push_back(w);

    if (polyline_) {
        const size_t minimum = (fifo_[0] >> 24) & 0x10 ? 4 : 3;
        if (fifo_.size() >= minimum && (w & 0xF000F000u) == 0x50005000u) {
            fifo_.pop_back();
            execute_command();
            fifo_.clear();
        }
        return;
    }
    if (fifo_.size() == expected_) {
        execute_command();
        if (mode_ == Mode::Command) fifo_.clear();
    }
}

void Gpu::set_draw_mode(u32 v) {
    tp_x_ = v & 0xF;
    tp_y_ = (v >> 4) & 1;
    semi_mode_ = (v >> 5) & 3;
    tex_depth_ = (v >> 7) & 3;
    dither_ = (v >> 9) & 1;
    draw_to_display_ = (v >> 10) & 1;
    flip_x_ = (v >> 12) & 1;
    flip_y_ = (v >> 13) & 1;
}

void Gpu::execute_command() {
    const u32 op = fifo_[0] >> 24;
    switch (op >> 5) {
    case 0:
        if (op == 0x02) cmd_fill();
        else if (op == 0x1F) {
            gpu_irq_ = true;
            irq_.request(Irq::Gpu);
        }
        break;
    case 1: cmd_polygon(); break;
    case 2: cmd_line(); break;
    case 3: cmd_rect(); break;
    case 4: cmd_vram_copy(); break;
    case 5: begin_image_load(); break;
    case 6: begin_image_store(); break;
    case 7: {
        const u32 v = fifo_[0];
        switch (op) {
        case 0xE1: set_draw_mode(v); break;
        case 0xE2:
            tw_mask_x_ = v & 0x1F;
            tw_mask_y_ = (v >> 5) & 0x1F;
            tw_off_x_ = (v >> 10) & 0x1F;
            tw_off_y_ = (v >> 15) & 0x1F;
            break;
        case 0xE3: clip_x1_ = v & 0x3FF; clip_y1_ = (v >> 10) & 0x1FF; break;
        case 0xE4: clip_x2_ = v & 0x3FF; clip_y2_ = (v >> 10) & 0x1FF; break;
        case 0xE5: off_x_ = sext11(v & 0x7FF); off_y_ = sext11((v >> 11) & 0x7FF); break;
        case 0xE6: set_mask_ = v & 1; check_mask_ = (v >> 1) & 1; break;
        default: break;
        }
        break;
    }
    }
}

void Gpu::cmd_polygon() {
    const u32 op = fifo_[0] >> 24;
    const bool quad = op & 0x08, tex = op & 0x04, gour = op & 0x10;
    PrimAttr attr;
    attr.textured = tex;
    attr.raw = op & 0x01;
    attr.semi = op & 0x02;

    const u32 nverts = quad ? 4 : 3;
    Vertex v[4];
    u32 color = fifo_[0] & 0xFFFFFF;
    size_t idx = 1;
    for (u32 i = 0; i < nverts; ++i) {
        if (i > 0 && gour) color = fifo_[idx++] & 0xFFFFFF;
        const u32 pos = fifo_[idx++];
        v[i].x = sext11(pos & 0x7FF);
        v[i].y = sext11((pos >> 16) & 0x7FF);
        v[i].r = color & 0xFF;
        v[i].g = (color >> 8) & 0xFF;
        v[i].b = (color >> 16) & 0xFF;
        if (tex) {
            const u32 uv = fifo_[idx++];
            v[i].u = uv & 0xFF;
            v[i].v = (uv >> 8) & 0xFF;
            if (i == 0) {
                attr.clut_x = ((uv >> 16) & 0x3F) * 16;
                attr.clut_y = (uv >> 22) & 0x1FF;
            } else if (i == 1) {
                const u32 page = uv >> 16;
                tp_x_ = page & 0xF;
                tp_y_ = (page >> 4) & 1;
                semi_mode_ = (page >> 5) & 3;
                tex_depth_ = (page >> 7) & 3;
            }
        }
    }
    draw_triangle(v[0], v[1], v[2], attr);
    if (quad) draw_triangle(v[1], v[2], v[3], attr);
}

void Gpu::cmd_line() {
    const u32 op = fifo_[0] >> 24;
    const bool gour = op & 0x10, semi = op & 0x02;
    u32 color = fifo_[0] & 0xFFFFFF;
    size_t idx = 1;
    auto read_vertex = [&](bool first) {
        Vertex v;
        if (!first && gour) color = fifo_[idx++] & 0xFFFFFF;
        const u32 pos = fifo_[idx++];
        v.x = sext11(pos & 0x7FF);
        v.y = sext11((pos >> 16) & 0x7FF);
        v.r = color & 0xFF;
        v.g = (color >> 8) & 0xFF;
        v.b = (color >> 16) & 0xFF;
        return v;
    };
    Vertex prev = read_vertex(true);
    while (idx < fifo_.size()) {
        Vertex next = read_vertex(false);
        draw_line(prev, next, semi);
        prev = next;
    }
}

void Gpu::cmd_rect() {
    const u32 op = fifo_[0] >> 24;
    PrimAttr attr;
    attr.textured = op & 0x04;
    attr.raw = op & 0x01;
    attr.semi = op & 0x02;
    const u32 color = fifo_[0] & 0xFFFFFF;
    const u32 pos = fifo_[1];
    size_t idx = 2;
    u32 u0 = 0, v0 = 0;
    if (attr.textured) {
        const u32 uv = fifo_[idx++];
        u0 = uv & 0xFF;
        v0 = (uv >> 8) & 0xFF;
        attr.clut_x = ((uv >> 16) & 0x3F) * 16;
        attr.clut_y = (uv >> 22) & 0x1FF;
    }
    s32 w = 1, h = 1;
    switch ((op >> 3) & 3) {
    case 0: {
        const u32 wh = fifo_[idx];
        w = wh & 0x3FF;
        h = (wh >> 16) & 0x1FF;
        break;
    }
    case 1: w = h = 1; break;
    case 2: w = h = 8; break;
    default: w = h = 16; break;
    }
    draw_rect(sext11(pos & 0x7FF), sext11((pos >> 16) & 0x7FF), w, h, color, u0, v0, attr);
}

void Gpu::cmd_fill() {
    const u32 color = fifo_[0];
    const u16 c = static_cast<u16>(((color & 0xFF) >> 3) | (((color >> 8) & 0xFF) >> 3 << 5) |
                                   (((color >> 16) & 0xFF) >> 3 << 10));
    const u32 x0 = fifo_[1] & 0x3F0;
    const u32 y0 = (fifo_[1] >> 16) & 0x1FF;
    const u32 w = ((fifo_[2] & 0x3FF) + 0xF) & ~0xFu;
    const u32 h = (fifo_[2] >> 16) & 0x1FF;
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) vram_[((y0 + y) & 511) * kVramWidth + ((x0 + x) & 1023)] = c;
}

void Gpu::cmd_vram_copy() {
    const u32 sx = fifo_[1] & 0x3FF, sy = (fifo_[1] >> 16) & 0x1FF;
    const u32 dx = fifo_[2] & 0x3FF, dy = (fifo_[2] >> 16) & 0x1FF;
    u32 w = fifo_[3] & 0x3FF, h = (fifo_[3] >> 16) & 0x1FF;
    if (!w) w = 1024;
    if (!h) h = 512;
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) {
            const u16 src = vram_[((sy + y) & 511) * kVramWidth + ((sx + x) & 1023)];
            u16& dst = vram_[((dy + y) & 511) * kVramWidth + ((dx + x) & 1023)];
            if (check_mask_ && (dst & 0x8000)) continue;
            dst = src | (set_mask_ ? 0x8000 : 0);
        }
}

void Gpu::begin_image_load() {
    xfer_x_ = fifo_[1] & 0x3FF;
    xfer_y_ = (fifo_[1] >> 16) & 0x1FF;
    xfer_w_ = ((fifo_[2] & 0x3FF) - 1) % 1024 + 1;
    xfer_h_ = (((fifo_[2] >> 16) & 0x1FF) - 1) % 512 + 1;
    xfer_pos_ = 0;
    xfer_total_ = xfer_w_ * xfer_h_;
    fifo_.clear();
    mode_ = Mode::ImageLoad;
}

void Gpu::image_load_word(u32 word) {
    for (int i = 0; i < 2 && xfer_pos_ < xfer_total_; ++i, ++xfer_pos_, word >>= 16) {
        const u32 x = (xfer_x_ + xfer_pos_ % xfer_w_) & 1023;
        const u32 y = (xfer_y_ + xfer_pos_ / xfer_w_) & 511;
        u16& dst = vram_[y * kVramWidth + x];
        if (check_mask_ && (dst & 0x8000)) continue;
        dst = static_cast<u16>(word & 0xFFFF) | (set_mask_ ? 0x8000 : 0);
    }
    if (xfer_pos_ >= xfer_total_) mode_ = Mode::Command;
}

void Gpu::begin_image_store() {
    xfer_x_ = fifo_[1] & 0x3FF;
    xfer_y_ = (fifo_[1] >> 16) & 0x1FF;
    xfer_w_ = ((fifo_[2] & 0x3FF) - 1) % 1024 + 1;
    xfer_h_ = (((fifo_[2] >> 16) & 0x1FF) - 1) % 512 + 1;
    xfer_pos_ = 0;
    xfer_total_ = xfer_w_ * xfer_h_;
    store_active_ = true;
}

u32 Gpu::read_data() {
    if (!store_active_) return read_latch_;
    u32 word = 0;
    for (int i = 0; i < 2; ++i) {
        if (xfer_pos_ < xfer_total_) {
            const u32 x = (xfer_x_ + xfer_pos_ % xfer_w_) & 1023;
            const u32 y = (xfer_y_ + xfer_pos_ / xfer_w_) & 511;
            word |= static_cast<u32>(vram_[y * kVramWidth + x]) << (16 * i);
            ++xfer_pos_;
        }
    }
    if (xfer_pos_ >= xfer_total_) store_active_ = false;
    read_latch_ = word;
    return word;
}

void Gpu::render_frame(Frame& out) const {
    static const int widths[4] = {256, 320, 512, 640};
    const int w = hres2_ ? 368 : widths[hres1_];
    const int h = vres_ ? 480 : 240;
    out.width = w;
    out.height = h;
    out.pixels.assign(static_cast<size_t>(w) * h, 0xFF000000u);
    if (display_disabled_) return;

    for (int y = 0; y < h; ++y) {
        const u32 vy = (disp_y_ + y) & 511;
        u32* dst = &out.pixels[static_cast<size_t>(y) * w];
        if (!depth24_) {
            for (int x = 0; x < w; ++x) {
                dst[x] = to_argb(vram_[vy * kVramWidth + ((disp_x_ + x) & 1023)]);
            }
        } else {
            const u8* row = reinterpret_cast<const u8*>(&vram_[vy * kVramWidth]);
            for (int x = 0; x < w; ++x) {
                const u32 o = (disp_x_ * 2 + x * 3) & 2047;
                dst[x] = 0xFF000000u | (static_cast<u32>(row[o]) << 16) |
                         (static_cast<u32>(row[(o + 1) & 2047]) << 8) | row[(o + 2) & 2047];
            }
        }
    }
}

void Gpu::render_vram(Frame& out) const {
    out.width = kVramWidth;
    out.height = kVramHeight;
    out.pixels.resize(static_cast<size_t>(kVramWidth) * kVramHeight);
    for (size_t i = 0; i < vram_.size(); ++i) out.pixels[i] = to_argb(vram_[i]);
}

}
