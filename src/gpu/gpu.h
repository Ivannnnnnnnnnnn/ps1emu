#pragma once
#include <vector>

#include "common/types.h"

namespace psx {

class InterruptController;

// GP0/GP1 command processing, VRAM and display timing.
class Gpu {
public:
    static constexpr u32 kVramWidth = 1024;
    static constexpr u32 kVramHeight = 512;

    struct Frame {
        int width = 0, height = 0;
        std::vector<u32> pixels;
    };

    explicit Gpu(InterruptController& irq);

    void reset();
    void gp0(u32 word);
    void gp1(u32 word);
    u32 read_data();
    u32 read_status() const;

    void tick(u32 cpu_cycles);
    bool consume_frame_ready();
    void render_frame(Frame& out) const;
    void render_vram(Frame& out) const;
    const std::vector<u16>& vram() const { return vram_; }

private:
    struct Vertex {
        s32 x = 0, y = 0;
        u32 r = 0, g = 0, b = 0;
        u32 u = 0, v = 0;
    };
    struct PrimAttr {
        bool textured = false, raw = false, semi = false;
        u32 clut_x = 0, clut_y = 0;
    };
    enum class Mode { Command, ImageLoad };

    static u32 command_length(u32 opcode);
    void execute_command();
    void cmd_polygon();
    void cmd_line();
    void cmd_rect();
    void cmd_fill();
    void cmd_vram_copy();
    void begin_image_load();
    void begin_image_store();
    void image_load_word(u32 word);
    void set_draw_mode(u32 value);

    void draw_triangle(Vertex a, Vertex b, Vertex c, const PrimAttr& attr);
    void draw_rect(s32 x, s32 y, s32 w, s32 h, u32 color, u32 u0, u32 v0, const PrimAttr& attr);
    void draw_line(Vertex a, Vertex b, bool semi);
    void put_pixel(s32 x, s32 y, u16 color, bool blend);
    u16 fetch_texel(u32 u, u32 v, const PrimAttr& attr) const;
    u16 modulate(u16 texel, u32 r, u32 g, u32 b) const;

    InterruptController& irq_;
    std::vector<u16> vram_;

    Mode mode_ = Mode::Command;
    std::vector<u32> fifo_;
    u32 expected_ = 0;
    bool polyline_ = false;
    u32 xfer_x_ = 0, xfer_y_ = 0, xfer_w_ = 0, xfer_h_ = 0, xfer_pos_ = 0, xfer_total_ = 0;
    bool store_active_ = false;
    u32 read_latch_ = 0;

    u32 tp_x_ = 0, tp_y_ = 0, semi_mode_ = 0, tex_depth_ = 0;
    bool dither_ = false, draw_to_display_ = false, flip_x_ = false, flip_y_ = false;
    bool tex_disable_ = false;
    u32 tw_mask_x_ = 0, tw_mask_y_ = 0, tw_off_x_ = 0, tw_off_y_ = 0;
    s32 clip_x1_ = 0, clip_y1_ = 0, clip_x2_ = 0, clip_y2_ = 0;
    s32 off_x_ = 0, off_y_ = 0;
    bool set_mask_ = false, check_mask_ = false;

    bool display_disabled_ = true;
    bool gpu_irq_ = false;
    u32 dma_dir_ = 0;
    u32 disp_x_ = 0, disp_y_ = 0;
    u32 hres1_ = 0, hres2_ = 0;
    bool vres_ = false, pal_ = false, depth24_ = false, vinterlace_ = false, reverse_ = false;

    u32 line_cycles_ = 0, line_ = 0, field_ = 0;
    bool frame_ready_ = false;
};

}
