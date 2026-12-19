#include <algorithm>
#include <cstdlib>

#include "gpu/gpu.h"

namespace psx {
namespace {

inline s64 edge(const s32 ax, const s32 ay, const s32 bx, const s32 by, const s32 px, const s32 py) {
    return static_cast<s64>(bx - ax) * (py - ay) - static_cast<s64>(by - ay) * (px - ax);
}

// Shared edges belong to one triangle, preventing seams and double-drawn pixels.
inline bool top_left(s32 ax, s32 ay, s32 bx, s32 by) {
    const s32 dx = bx - ax, dy = by - ay;
    return dy < 0 || (dy == 0 && dx > 0);
}
inline u16 pack555(u32 r, u32 g, u32 b) {
    return static_cast<u16>((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
}

}

void Gpu::put_pixel(s32 x, s32 y, u16 color, bool blend) {
    u16& dst = vram_[(static_cast<u32>(y) & 511) * kVramWidth + (static_cast<u32>(x) & 1023)];
    if (check_mask_ && (dst & 0x8000)) return;
    if (blend) {
        const s32 br = dst & 31, bg = (dst >> 5) & 31, bb = (dst >> 10) & 31;
        const s32 fr = color & 31, fg = (color >> 5) & 31, fb = (color >> 10) & 31;
        s32 r, g, b;
        switch (semi_mode_) {
        case 0: r = (br + fr) >> 1; g = (bg + fg) >> 1; b = (bb + fb) >> 1; break;
        case 1: r = br + fr; g = bg + fg; b = bb + fb; break;
        case 2: r = br - fr; g = bg - fg; b = bb - fb; break;
        default: r = br + (fr >> 2); g = bg + (fg >> 2); b = bb + (fb >> 2); break;
        }
        r = std::clamp(r, 0, 31);
        g = std::clamp(g, 0, 31);
        b = std::clamp(b, 0, 31);
        color = static_cast<u16>(r | (g << 5) | (b << 10));
    }
    dst = (color & 0x7FFF) | (set_mask_ ? 0x8000 : 0);
}

u16 Gpu::fetch_texel(u32 u, u32 v, const PrimAttr& a) const {
    u = (u & ~(tw_mask_x_ * 8)) | ((tw_off_x_ & tw_mask_x_) * 8);
    v = (v & ~(tw_mask_y_ * 8)) | ((tw_off_y_ & tw_mask_y_) * 8);
    const u32 base_x = tp_x_ * 64, base_y = tp_y_ * 256;
    const u32 row = ((base_y + v) & 511) * kVramWidth;
    switch (tex_depth_) {
    case 0: {
        const u16 w = vram_[row + ((base_x + u / 4) & 1023)];
        const u32 idx = (w >> ((u & 3) * 4)) & 0xF;
        return vram_[(a.clut_y & 511) * kVramWidth + ((a.clut_x + idx) & 1023)];
    }
    case 1: {
        const u16 w = vram_[row + ((base_x + u / 2) & 1023)];
        const u32 idx = (w >> ((u & 1) * 8)) & 0xFF;
        return vram_[(a.clut_y & 511) * kVramWidth + ((a.clut_x + idx) & 1023)];
    }
    default: return vram_[row + ((base_x + u) & 1023)];
    }
}

u16 Gpu::modulate(u16 texel, u32 r, u32 g, u32 b) const {
    const u32 tr = std::min<u32>(255, (((texel & 31) << 3) * r) >> 7);
    const u32 tg = std::min<u32>(255, ((((texel >> 5) & 31) << 3) * g) >> 7);
    const u32 tb = std::min<u32>(255, ((((texel >> 10) & 31) << 3) * b) >> 7);
    return static_cast<u16>(pack555(tr, tg, tb) | (texel & 0x8000));
}

void Gpu::draw_triangle(Vertex v0, Vertex v1, Vertex v2, const PrimAttr& a) {
    for (Vertex* v : {&v0, &v1, &v2}) {
        v->x += off_x_;
        v->y += off_y_;
    }
    const s32 minx = std::min({v0.x, v1.x, v2.x}), maxx = std::max({v0.x, v1.x, v2.x});
    const s32 miny = std::min({v0.y, v1.y, v2.y}), maxy = std::max({v0.y, v1.y, v2.y});
    if (maxx - minx > 1023 || maxy - miny > 511) return;

    s64 area = edge(v0.x, v0.y, v1.x, v1.y, v2.x, v2.y);
    if (area == 0) return;
    if (area < 0) {
        std::swap(v1, v2);
        area = -area;
    }
    const s32 x0 = std::max(minx, clip_x1_), x1 = std::min(maxx, clip_x2_);
    const s32 y0 = std::max(miny, clip_y1_), y1 = std::min(maxy, clip_y2_);
    if (x0 > x1 || y0 > y1) return;

    const s64 bias0 = top_left(v1.x, v1.y, v2.x, v2.y) ? 0 : -1;
    const s64 bias1 = top_left(v2.x, v2.y, v0.x, v0.y) ? 0 : -1;
    const s64 bias2 = top_left(v0.x, v0.y, v1.x, v1.y) ? 0 : -1;

    for (s32 y = y0; y <= y1; ++y) {
        for (s32 x = x0; x <= x1; ++x) {
            const s64 w0 = edge(v1.x, v1.y, v2.x, v2.y, x, y);
            const s64 w1 = edge(v2.x, v2.y, v0.x, v0.y, x, y);
            const s64 w2 = edge(v0.x, v0.y, v1.x, v1.y, x, y);
            if (w0 + bias0 < 0 || w1 + bias1 < 0 || w2 + bias2 < 0) continue;

            const u32 r = static_cast<u32>((w0 * v0.r + w1 * v1.r + w2 * v2.r) / area);
            const u32 g = static_cast<u32>((w0 * v0.g + w1 * v1.g + w2 * v2.g) / area);
            const u32 b = static_cast<u32>((w0 * v0.b + w1 * v1.b + w2 * v2.b) / area);
            if (!a.textured) {
                put_pixel(x, y, pack555(r, g, b), a.semi);
                continue;
            }
            const u32 u = static_cast<u32>((w0 * v0.u + w1 * v1.u + w2 * v2.u) / area);
            const u32 v = static_cast<u32>((w0 * v0.v + w1 * v1.v + w2 * v2.v) / area);
            u16 texel = fetch_texel(u, v, a);
            if (texel == 0) continue;
            const bool blend = a.semi && (texel & 0x8000);
            if (!a.raw) texel = modulate(texel, r, g, b);
            put_pixel(x, y, texel, blend);
        }
    }
}

void Gpu::draw_rect(s32 x, s32 y, s32 w, s32 h, u32 color, u32 u0, u32 v0, const PrimAttr& a) {
    x += off_x_;
    y += off_y_;
    const u32 cr = color & 0xFF, cg = (color >> 8) & 0xFF, cb = (color >> 16) & 0xFF;
    for (s32 dy = 0; dy < h; ++dy) {
        const s32 py = y + dy;
        if (py < clip_y1_ || py > clip_y2_) continue;
        for (s32 dx = 0; dx < w; ++dx) {
            const s32 px = x + dx;
            if (px < clip_x1_ || px > clip_x2_) continue;
            if (!a.textured) {
                put_pixel(px, py, pack555(cr, cg, cb), a.semi);
                continue;
            }
            const u32 u = (flip_x_ ? u0 - dx : u0 + dx) & 0xFF;
            const u32 v = (flip_y_ ? v0 - dy : v0 + dy) & 0xFF;
            u16 texel = fetch_texel(u, v, a);
            if (texel == 0) continue;
            const bool blend = a.semi && (texel & 0x8000);
            if (!a.raw) texel = modulate(texel, cr, cg, cb);
            put_pixel(px, py, texel, blend);
        }
    }
}

void Gpu::draw_line(Vertex a, Vertex b, bool semi) {
    a.x += off_x_; a.y += off_y_;
    b.x += off_x_; b.y += off_y_;
    const s32 dx = b.x - a.x, dy = b.y - a.y;
    if (std::abs(dx) > 1023 || std::abs(dy) > 511) return;
    const s32 steps = std::max(std::abs(dx), std::abs(dy));
    for (s32 i = 0; i <= steps; ++i) {
        const s32 x = steps ? a.x + static_cast<s32>((static_cast<s64>(dx) * i + (dx < 0 ? -steps / 2 : steps / 2)) / steps) : a.x;
        const s32 y = steps ? a.y + static_cast<s32>((static_cast<s64>(dy) * i + (dy < 0 ? -steps / 2 : steps / 2)) / steps) : a.y;
        if (x < clip_x1_ || x > clip_x2_ || y < clip_y1_ || y > clip_y2_) continue;
        const s32 t = steps ? i : 0;
        const u32 r = steps ? static_cast<u32>(static_cast<s32>(a.r) + (static_cast<s32>(b.r) - static_cast<s32>(a.r)) * t / steps) : a.r;
        const u32 g = steps ? static_cast<u32>(static_cast<s32>(a.g) + (static_cast<s32>(b.g) - static_cast<s32>(a.g)) * t / steps) : a.g;
        const u32 bl = steps ? static_cast<u32>(static_cast<s32>(a.b) + (static_cast<s32>(b.b) - static_cast<s32>(a.b)) * t / steps) : a.b;
        put_pixel(x, y, pack555(r, g, bl), semi);
    }
}

}
