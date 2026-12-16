#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nx {

namespace detail {

inline uint16_t rd16_le(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
inline uint32_t rd32_le(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline uint32_t rd32_be(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
inline void wr16_le(uint8_t* p, uint16_t v) {
    p[0] = uint8_t(v & 0xFFu);
    p[1] = uint8_t(v >> 8);
}

inline bool unyaz0(const uint8_t* src, size_t len, std::vector<uint8_t>& out) {
    if (len < 16 || std::memcmp(src, "Yaz0", 4) != 0) return false;
    const uint32_t out_sz = rd32_be(src + 4);
    if (out_sz == 0 || out_sz > 64u * 1024u * 1024u) return false;
    out.clear();
    out.reserve(out_sz);
    size_t i = 16;
    uint8_t mask = 0;
    int bits = 0;
    while (out.size() < out_sz && i < len) {
        if (bits == 0) {
            mask = src[i++];
            bits = 8;
        }
        if (mask & 0x80u) {
            if (i >= len) return false;
            out.push_back(src[i++]);
        } else {
            if (i + 1 >= len) return false;
            const uint8_t b1 = src[i++], b2 = src[i++];
            const size_t dist = (size_t(b1 & 0x0Fu) << 8 | b2) + 1u;
            size_t n = b1 >> 4;
            if (n == 0) {
                if (i >= len) return false;
                n = size_t(src[i++]) + 18u;
            } else {
                n += 2u;
            }
            if (dist > out.size()) return false;
            for (size_t k = 0; k < n && out.size() < out_sz; ++k) out.push_back(out[out.size() - dist]);
        }
        mask <<= 1;
        --bits;
    }
    return out.size() == out_sz;
}

inline void wrap_raw_yaz0(const std::vector<uint8_t>& raw, std::vector<uint8_t>& out) {
    const size_t n = raw.size();
    const size_t groups = (n + 7u) / 8u;
    out.clear();
    out.reserve(16u + n + groups);
    out.push_back('Y'); out.push_back('a'); out.push_back('z'); out.push_back('0');
    out.push_back(uint8_t((n >> 24) & 0xFFu));
    out.push_back(uint8_t((n >> 16) & 0xFFu));
    out.push_back(uint8_t((n >> 8) & 0xFFu));
    out.push_back(uint8_t(n & 0xFFu));
    for (int z = 0; z < 8; ++z) out.push_back(0);
    for (size_t i = 0; i < n; i += 8) {
        out.push_back(0xFFu);
        const size_t take = std::min<size_t>(8, n - i);
        out.insert(out.end(), raw.begin() + ptrdiff_t(i), raw.begin() + ptrdiff_t(i + take));
    }
}

inline size_t bc4_swizzle_addr(uint32_t bx, uint32_t by, uint32_t bw, uint32_t blk_h_log2) {
    const uint32_t bh = 1u << blk_h_log2;
    const uint32_t gob_h = 8u * bh;
    const uint32_t width_gobs = (bw * 8u + 63u) / 64u;
    const uint32_t xb = bx * 8u;
    const uint32_t gob_x = xb / 64u;
    const uint32_t gob_y = by / gob_h;
    const uint32_t off_in_gob = (((xb % 64u) / 32u) * 256u) + (((by % 8u) / 2u) * 64u) +
                                (((xb % 32u) / 16u) * 32u) + ((by % 2u) * 16u) + (xb % 16u);
    return size_t(gob_y * width_gobs + gob_x) * size_t(512u * bh) +
           size_t((by % gob_h) / 8u) * 512u + size_t(off_in_gob);
}

inline void decode_bc4_block(const uint8_t* blk, uint8_t out[16]) {
    const uint8_t a0 = blk[0], a1 = blk[1];
    uint8_t pal[8] = {a0, a1, 0, 0, 0, 0, 0, 0};
    if (a0 > a1) {
        for (int k = 1; k <= 6; ++k) pal[k + 1] = uint8_t(((7 - k) * int(a0) + k * int(a1)) / 7);
    } else {
        for (int k = 1; k <= 4; ++k) pal[k + 1] = uint8_t(((5 - k) * int(a0) + k * int(a1)) / 5);
        pal[6] = 0;
        pal[7] = 255;
    }
    uint64_t bits = 0;
    for (int k = 0; k < 6; ++k) bits |= uint64_t(blk[2 + k]) << (8 * k);
    for (int i = 0; i < 16; ++i) out[i] = pal[(bits >> (i * 3)) & 7u];
}

inline void encode_bc4_block(const uint8_t in[16], uint8_t* blk) {
    uint8_t lo = 255, hi = 0;
    for (int i = 0; i < 16; ++i) lo = std::min(lo, in[i]), hi = std::max(hi, in[i]);
    if (lo == hi) {
        blk[0] = hi;
        blk[1] = lo;
        std::memset(blk + 2, 0, 6);
        return;
    }
    blk[0] = hi;
    blk[1] = lo;
    uint8_t pal[8] = {hi, lo, 0, 0, 0, 0, 0, 0};
    for (int k = 1; k <= 6; ++k) pal[k + 1] = uint8_t(((7 - k) * int(hi) + k * int(lo)) / 7);
    uint64_t bits = 0;
    for (int i = 0; i < 16; ++i) {
        int best = 0, best_d = 256;
        for (int p = 0; p < 8; ++p) {
            int d = std::abs(int(in[i]) - int(pal[p]));
            if (d < best_d) best_d = d, best = p;
        }
        bits |= uint64_t(best) << (i * 3);
    }
    for (int k = 0; k < 6; ++k) blk[2 + k] = uint8_t((bits >> (8 * k)) & 0xFFu);
}

inline float sd_segment(float px, float py, float ax, float ay, float bx, float by) {
    const float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    const float h = std::clamp((pax * bax + pay * bay) / std::max(1e-6f, bax * bax + bay * bay), 0.0f, 1.0f);
    const float dx = pax - bax * h, dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

inline float sd_box(float px, float py, float bx, float by) {
    const float dx = std::fabs(px) - bx, dy = std::fabs(py) - by;
    const float ox = std::max(dx, 0.0f), oy = std::max(dy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(dx, dy), 0.0f);
}

inline float sd_char(char ch, float x, float y) {
    const float hw = 4.2f, hh = 6.8f;
    switch (ch) {
        case 'L':
            return std::min(sd_segment(x, y, -hw, -hh, -hw, hh), sd_segment(x, y, -hw, hh, hw, hh));
        case 'R': {
            float d = sd_segment(x, y, -hw, -hh, -hw, hh);
            d = std::min(d, sd_segment(x, y, -hw, -hh, hw * 0.5f, -hh));
            d = std::min(d, sd_segment(x, y, -hw, 0.0f, hw * 0.5f, 0.0f));
            d = std::min(d, sd_segment(x, y, hw * 0.5f, -hh, hw, -hh * 0.5f));
            d = std::min(d, sd_segment(x, y, hw, -hh * 0.5f, hw * 0.5f, 0.0f));
            d = std::min(d, sd_segment(x, y, 0.0f, 0.0f, hw, hh));
            return d;
        }
        case 'B': {
            float d = sd_segment(x, y, -hw, -hh, -hw, hh);
            d = std::min(d, sd_segment(x, y, -hw, -hh, hw * 0.6f, -hh));
            d = std::min(d, sd_segment(x, y, -hw, 0.0f, hw * 0.7f, 0.0f));
            d = std::min(d, sd_segment(x, y, -hw, hh, hw * 0.7f, hh));
            d = std::min(d, sd_segment(x, y, hw * 0.6f, -hh, hw * 0.85f, -hh * 0.5f));
            d = std::min(d, sd_segment(x, y, hw * 0.85f, -hh * 0.5f, hw * 0.6f, 0.0f));
            d = std::min(d, sd_segment(x, y, hw * 0.7f, 0.0f, hw, hh * 0.5f));
            d = std::min(d, sd_segment(x, y, hw, hh * 0.5f, hw * 0.7f, hh));
            return d;
        }
        case 'T':
            return std::min(sd_segment(x, y, -hw, -hh, hw, -hh), sd_segment(x, y, 0.0f, -hh, 0.0f, hh));
        case 'A': {
            float d = std::min(sd_segment(x, y, 0.0f, -hh, -hw * 0.9f, hh),
                               sd_segment(x, y, 0.0f, -hh, hw * 0.9f, hh));
            return std::min(d, sd_segment(x, y, -hw * 0.55f, hh * 0.25f, hw * 0.55f, hh * 0.25f));
        }
        case 'X':
            return std::min(sd_segment(x, y, -hw * 0.85f, -hh, hw * 0.85f, hh),
                            sd_segment(x, y, -hw * 0.85f, hh, hw * 0.85f, -hh));
        case 'Y': {
            float d = std::min(sd_segment(x, y, -hw * 0.85f, -hh, 0.0f, 0.0f),
                               sd_segment(x, y, hw * 0.85f, -hh, 0.0f, 0.0f));
            return std::min(d, sd_segment(x, y, 0.0f, 0.0f, 0.0f, hh));
        }
        case '1': {
            float d = sd_segment(x, y, 0.5f, -hh, 0.5f, hh);
            d = std::min(d, sd_segment(x, y, -hw * 0.6f, -hh * 0.55f, 0.5f, -hh));
            d = std::min(d, sd_segment(x, y, -hw * 0.7f, hh, hw * 0.8f, hh));
            return d;
        }
        case '2': {
            float d = sd_segment(x, y, -hw * 0.8f, -hh * 0.6f, -hw * 0.2f, -hh);
            d = std::min(d, sd_segment(x, y, -hw * 0.2f, -hh, hw * 0.6f, -hh));
            d = std::min(d, sd_segment(x, y, hw * 0.6f, -hh, hw * 0.9f, -hh * 0.45f));
            d = std::min(d, sd_segment(x, y, hw * 0.9f, -hh * 0.45f, -hw * 0.9f, hh));
            d = std::min(d, sd_segment(x, y, -hw * 0.9f, hh, hw * 0.9f, hh));
            return d;
        }
        default:
            return 100.0f;
    }
}

enum GlyphKind {
    GlyphPsCross,
    GlyphPsCircle,
    GlyphPsSquare,
    GlyphPsTriangle,
    GlyphFaceA,
    GlyphFaceB,
    GlyphFaceX,
    GlyphFaceY,
    GlyphPillLB,
    GlyphPillRB,
    GlyphPillLT,
    GlyphPillRT,
    GlyphPillL1,
    GlyphPillR1,
    GlyphPillL2,
    GlyphPillR2,
    GlyphPillL, GlyphPillZL,
    GlyphCircleMenu,
    GlyphCircleView,
    GlyphCircleTouchpad,
};

inline float eval_glyph_sdf(float x, float y, GlyphKind kind) {
    const float r = std::sqrt(x * x + y * y);
    if (kind <= GlyphFaceY) {
        const float d_ring = std::fabs(r - 24.5f) - 1.4f;
        float d_sym = 100.0f;
        if (kind == GlyphPsCross) {
            const float s = 9.5f;
            d_sym = std::min(sd_segment(x, y, -s, -s, s, s), sd_segment(x, y, -s, s, s, -s)) - 2.3f;
        } else if (kind == GlyphPsCircle) {
            d_sym = std::fabs(r - 10.5f) - 2.2f;
        } else if (kind == GlyphPsSquare) {
            d_sym = std::fabs(sd_box(x, y, 9.5f, 9.5f)) - 2.2f;
        } else if (kind == GlyphPsTriangle) {
            const float rt = 11.5f;
            const float ax = 0.0f, ay = -rt;
            const float bxp = rt * 0.866f, byp = rt * 0.55f;
            const float cxp = -bxp, cyp = byp;
            d_sym = std::min({sd_segment(x, y, ax, ay, bxp, byp),
                              sd_segment(x, y, bxp, byp, cxp, cyp),
                              sd_segment(x, y, cxp, cyp, ax, ay)}) - 2.2f;
        } else {
            const char ch = (kind == GlyphFaceA) ? 'A' : (kind == GlyphFaceB) ? 'B' : (kind == GlyphFaceX) ? 'X' : 'Y';
            d_sym = sd_char(ch, x / 1.55f, y / 1.55f) * 1.55f - 2.2f;
        }
        return std::min(d_ring, d_sym);
    }
    if (kind >= GlyphPillLB && kind <= GlyphPillR2) {
        const char c0 = (kind == GlyphPillLB || kind == GlyphPillLT || kind == GlyphPillL1 || kind == GlyphPillL2) ? 'L' : 'R';
        const char c1 = (kind == GlyphPillLB || kind == GlyphPillRB) ? 'B'
                      : (kind == GlyphPillLT || kind == GlyphPillRT) ? 'T'
                      : (kind == GlyphPillL1 || kind == GlyphPillR1) ? '1' : '2';
        const float d_pill = sd_box(x, y, 20.0f, 13.0f) - 6.0f;
        const float d_txt = std::min(sd_char(c0, x + 7.0f, y), sd_char(c1, x - 7.0f, y)) - 1.75f;
        return std::max(d_pill, -d_txt);
    }
    if (kind == GlyphPillL || kind == GlyphPillZL) {
        const float pill = sd_box(x, y, 20.f, 13.f) - 6.f;
        float letter = sd_char('L', kind == GlyphPillL ? x : x - 7.f, y);
        if (kind == GlyphPillZL)
            letter = std::min({letter, sd_segment(x,y,-12,-8,-2,-8), sd_segment(x,y,-2,-8,-12,8),
                                sd_segment(x,y,-12,8,-2,8)});
        return std::max(pill, 1.75f - letter);
    }
    const float d_circ = r - 24.5f;
    float d_ico = 100.0f;
    if (kind == GlyphCircleMenu) {
        d_ico = std::min({sd_segment(x, y, -10.5f, -7.0f, 10.5f, -7.0f),
                          sd_segment(x, y, -10.5f, 0.0f, 10.5f, 0.0f),
                          sd_segment(x, y, -10.5f, 7.0f, 10.5f, 7.0f)}) - 2.0f;
    } else if (kind == GlyphCircleView) {
        const float b1 = std::fabs(sd_box(x + 3.5f, y + 3.0f, 6.5f, 5.0f)) - 1.5f;
        const float b2 = std::fabs(sd_box(x - 3.5f, y - 3.0f, 6.5f, 5.0f)) - 1.5f;
        d_ico = std::min(b1, b2);
    } else {
        d_ico = std::fabs(sd_box(x, y, 11.5f, 7.5f) - 1.5f) - 1.8f;
    }
    return std::max(d_circ, -d_ico);
}

// Renders a crisp SDF button glyph inside a vertically-flipped (cell_w+1)x(cell_h+1) BC4 cell.
inline void draw_sdf_glyph_bc4(uint8_t* sheet, uint32_t sheet_w, uint32_t blk_h_log2,
                               uint32_t cell_x, uint32_t cell_y, uint32_t stride_w, uint32_t stride_h, GlyphKind kind) {
    const uint32_t bw = sheet_w / 4u;
    const float cx = float(cell_x) + float(stride_w - 1u) * 0.5f;
    const float cy = (stride_h > 62u) ? (float(cell_y) + 30.0f) : (float(cell_y) + float(stride_h - 1u) * 0.5f);
    const float outer_r = std::min(24.5f, float(std::min(stride_w, stride_h) - 2u) * 0.45f);
    const float scale = outer_r / 24.5f;
    const float ring_thick = 2.8f * scale;

    const uint32_t bx0 = cell_x / 4u, by0 = cell_y / 4u;
    const uint32_t bx1 = (cell_x + stride_w - 1u) / 4u, by1 = (cell_y + stride_h - 1u) / 4u;
    for (uint32_t by = by0; by <= by1; ++by) {
        for (uint32_t bx = bx0; bx <= bx1; ++bx) {
            uint8_t* blk = sheet + bc4_swizzle_addr(bx, by, bw, blk_h_log2);
            uint8_t pxls[16];
            decode_bc4_block(blk, pxls);
            for (uint32_t py = 0; py < 4u; ++py) {
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t gx = bx * 4u + px, gy = by * 4u + py;
                    if (gx < cell_x || gx >= cell_x + stride_w || gy < cell_y || gy >= cell_y + stride_h) continue;
                    const float x = (float(gx) + 0.5f - cx) / scale;
                    // Texture sheet is stored bottom-up, so invert y for upright SDF evaluation.
                    const float y = -(float(gy) + 0.5f - cy) / scale;
                    const float d = eval_glyph_sdf(x, y, kind) * scale;
                    const float cov = std::clamp(0.75f - d * 0.7f, 0.0f, 1.0f);
                    pxls[py * 4u + px] = uint8_t(std::lround(cov * 255.0f));
                }
            }
            encode_bc4_block(pxls, blk);
        }
    }
}

inline size_t bc5_swizzle_addr(uint32_t bx, uint32_t by, uint32_t bw, uint32_t blk_h_log2) {
    const uint32_t bh = 1u << blk_h_log2;
    const uint32_t gob_h = 8u * bh;
    const uint32_t width_gobs = (bw * 16u + 63u) / 64u;
    const uint32_t xb = bx * 16u;
    const uint32_t gob_x = xb / 64u;
    const uint32_t gob_y = by / gob_h;
    const uint32_t off_in_gob = (((xb % 64u) / 32u) * 256u) + (((by % 8u) / 2u) * 64u) +
                                (((xb % 32u) / 16u) * 32u) + ((by % 2u) * 16u) + (xb % 16u);
    return size_t(gob_y * width_gobs + gob_x) * size_t(512u * bh) +
           size_t((by % gob_h) / 8u) * 512u + size_t(off_in_gob);
}

// Renders an upright SDF button glyph into the R channel of a BC5 texture, preserving G (alpha).
inline void draw_sdf_glyph_bc5_r(uint8_t* tex, uint32_t w, uint32_t h, uint32_t blk_h_log2, GlyphKind kind) {
    const uint32_t bw = (w + 3u) / 4u, bh = (h + 3u) / 4u;
    const float cx = float(w) * 0.5f, cy = float(h) * 0.5f;
    const float outer_r = float(std::min(w, h)) * 0.36f;
    const float scale = outer_r / 24.5f;
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            uint8_t* blk = tex + bc5_swizzle_addr(bx, by, bw, blk_h_log2);
            uint8_t pxls[16];
            decode_bc4_block(blk, pxls);
            for (uint32_t py = 0; py < 4u; ++py) {
                for (uint32_t px = 0; px < 4u; ++px) {
                    const uint32_t gx = bx * 4u + px, gy = by * 4u + py;
                    if (gx >= w || gy >= h) continue;
                    const float x = (float(gx) + 0.5f - cx) / scale;
                    const float y = (float(gy) + 0.5f - cy) / scale;
                    const float d = eval_glyph_sdf(x, y, kind) * scale;
                    const float cov = std::clamp(0.75f - d * 0.7f, 0.0f, 1.0f);
                    pxls[py * 4u + px] = uint8_t(std::lround(cov * 255.0f));
                }
            }
            encode_bc4_block(pxls, blk);
        }
    }
}

// The localized MessageFont ends the archive. Add private controller
// aliases before the game's action remap, so a custom binding is applied
// exactly once. Only Y, L and ZL need new cells in the font atlas.
inline bool add_quit_icons(std::vector<uint8_t>& sarc, size_t entry, size_t start, int style) {
    auto* b = sarc.data() + start;
    const size_t size = sarc.size() - start;
    if (size < 8192 || std::memcmp(b, "FFNT", 4) || rd32_le(b + 12) != size ||
        std::memcmp(b + 52, "TGLP", 4) || b[60] != 51 || b[61] != 60 ||
        std::memcmp(b + 8176, "BRTD", 4)) return false;
    const unsigned cols = rd16_le(b + 72), rows = rd16_le(b + 74);
    const unsigned width = rd16_le(b + 76), height = rd16_le(b + 78);
    const size_t sheet = size_t(width) * height / 2;
    const size_t widths = size_t(rd32_le(b + 44)) - 8;
    if (!((width == 512 && cols == 9 && b[62] == 1) || (width == 1024 && cols == 19 && b[62] == 2)) ||
        height != 1024 || rows != 16 || widths > size - 16 || widths < 8192 + sheet * b[62] ||
        std::memcmp(b + widths, "CWDH", 4) || rd16_le(b + widths + 8) || rd32_le(b + widths + 12)) return false;
    const unsigned first = rd16_le(b + widths + 10) + 1u;
    const size_t widths_size = rd32_le(b + widths + 4);
    if (first + 3 > cols * rows * b[62] || widths_size < 16 + first * 3 ||
        widths + widths_size + 28 > size || rd32_le(b + 48) != widths + widths_size + 8) return false;

    size_t map = widths + widths_size;
    while (true) {
        if (map + 28 > size || std::memcmp(b + map, "CMAP", 4)) return false;
        const size_t len = rd32_le(b + map + 4);
        if (len < 28 || map + len > size) return false;
        if (!rd32_le(b + map + 20)) break;
        if (rd32_le(b + map + 20) != map + len + 8) return false;
        map += len;
    }
    const unsigned count = rd16_le(b + map + 24);
    if (rd16_le(b + map + 16) != 2 || rd32_le(b + map + 12) != 0xffff ||
        map + 28 + count * 8 != size || !count || count > 65519 || rd32_le(b + size - 8) >= 0xf100) return false;

    constexpr unsigned codes[] = {0xe0a0,0xe0a1,0xe0a2,0,0,0xe0a9,0,0xe0a7,
                                  0xe0b3,0xe0b4,0xe0c1,0xe0c2,0xe0ae,0xe0ad,0xe0ab,0xe0ac};
    uint16_t ids[16]{};
    unsigned missing = first;
    for (unsigned j = 0; j < 16; ++j) {
        if (!codes[j]) { ids[j] = uint16_t(missing++); continue; }
        unsigned k = 0;
        while (k < count && rd32_le(b + map + 28 + k * 8) != codes[j]) ++k;
        if (k == count) return false;
        ids[j] = rd16_le(b + map + 32 + k * 8);
        if (ids[j] >= first) return false;
    }
    if (style == 1) {
        std::swap(ids[0], ids[1]);
        std::swap(ids[2], ids[3]);
    }
    const GlyphKind kinds[] = {style == 3 ? GlyphPsTriangle : GlyphFaceY,
        style == 3 ? GlyphPillL1 : style == 2 ? GlyphPillLB : GlyphPillL,
        style == 3 ? GlyphPillL2 : style == 2 ? GlyphPillLT : GlyphPillZL};
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned gid = first + i, local = gid % (cols * rows);
        draw_sdf_glyph_bc4(b + 8192 + gid / (cols * rows) * sheet, width, 4,
                           local % cols * 52, height - (local / cols + 1) * 61, 52, 61, kinds[i]);
    }

    // Grow the width table with 4-byte alignment and move the CMAP chain.
    constexpr unsigned shift = 12, extra = shift + 16 * 8;
    auto put = [](uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); };
    for (size_t pos = widths + widths_size; pos < map; pos += rd32_le(b + pos + 4))
        put(b + pos + 20, rd32_le(b + pos + 20) + shift);
    put(b + 48, rd32_le(b + 48) + shift);
    put(b + widths + 4, uint32_t(widths_size + shift));
    wr16_le(b + widths + 10, uint16_t(first + 2));
    put(b + map + 4, rd32_le(b + map + 4) + 16 * 8);
    wr16_le(b + map + 24, uint16_t(count + 16));
    sarc.insert(sarc.begin() + start + widths + widths_size, shift, 0);
    sarc.resize(start + size + extra);
    b = sarc.data() + start;
    for (unsigned i = 0; i < 3; ++i)
        std::memcpy(b + widths + 16 + (first + i) * 3, b + widths + 16 + ids[0] * 3, 3);
    for (unsigned j = 0; j < 16; ++j) {
        auto* p = b + size + shift + j * 8;
        put(p, 0xf100 + j);
        wr16_le(p + 4, ids[j]);
    }
    put(b + 12, uint32_t(size + extra));
    put(sarc.data() + entry + 12, rd32_le(sarc.data() + entry + 12) + extra);
    put(sarc.data() + 8, uint32_t(sarc.size()));
    return true;
}

inline bool patch_bffnt_buttons(uint8_t* b, size_t len, int style, const std::array<int, 16>& action_to_physical,
                                bool ascii_nx_icon_codes) {
    if (len < 0x40 || std::memcmp(b, "FFNT", 4) != 0) return false;

    size_t tglp = 0, cmap = 0;
    for (size_t i = 0; i + 16 < len; ++i) {
        if (!tglp && std::memcmp(b + i, "TGLP", 4) == 0) tglp = i;
        if (std::memcmp(b + i, "CMAP", 4) == 0) {
            if (rd16_le(b + i + 16) == 2) { cmap = i; break; }
        }
    }
    if (!tglp || !cmap || cmap + 28 > len) return false;

    const uint8_t cell_w = b[tglp + 8];
    const uint8_t cell_h = b[tglp + 9];
    const uint16_t cols = rd16_le(b + tglp + 20);
    const uint16_t rows = rd16_le(b + tglp + 22);
    const uint16_t n_ent = rd16_le(b + cmap + 24);
    if (!cols || !rows || cmap + 28 + size_t(n_ent) * 8u > len) return false;

    struct Group {
        size_t idx_e[10]{};
        bool found[10]{};
        uint16_t orig_gid[10]{};
    };
    Group g_main{}, g_alt{};  // g_main: 0xE0E0..0xE0F0 (or 0x30..0x3B); g_alt: 0xE0A0..0xE0B4
    for (uint16_t k = 0; k < n_ent; ++k) {
        const size_t eoff = cmap + 28 + size_t(k) * 8u;
        const uint32_t code = rd32_le(b + eoff);
        int slot = -1;
        bool is_alt = false;
        if (ascii_nx_icon_codes) {
            if (code >= 0x30u && code <= 0x33u) slot = int(code - 0x30u);
            else if (code >= 0x38u && code <= 0x3Bu) slot = int(code - 0x38u) + 4;
        } else {
            if (code >= 0xE0E0u && code <= 0xE0E7u) slot = int(code - 0xE0E0u);
            else if (code == 0xE0EFu) slot = 8;
            else if (code == 0xE0ECu || code == 0xE0F0u) slot = 9;
            else {
                is_alt = true;
                if (code >= 0xE0A0u && code <= 0xE0A2u) slot = int(code - 0xE0A0u);
                else if (code == 0xE0A9u) slot = 5;
                else if (code == 0xE0A7u) slot = 7;
                else if (code == 0xE0B3u) slot = 8;
                else if (code == 0xE0B4u) slot = 9;
            }
        }
        if (slot >= 0) {
            Group& g = is_alt ? g_alt : g_main;
            g.idx_e[slot] = eoff;
            g.orig_gid[slot] = rd16_le(b + eoff + 4);
            g.found[slot] = true;
        }
    }
    auto has_any = [](const Group& g) {
        for (bool f : g.found) if (f) return true;
        return false;
    };
    if (!has_any(g_main) && !has_any(g_alt)) return false;

    if (style == 2 || style == 3) {
        size_t bntx = 0, brti = 0, brtd = 0;
        for (size_t i = tglp; i + 16 < len; ++i) {
            if (!bntx && std::memcmp(b + i, "BNTX", 4) == 0) bntx = i;
            else if (bntx && !brti && std::memcmp(b + i, "BRTI", 4) == 0) brti = i;
            else if (bntx && !brtd && std::memcmp(b + i, "BRTD", 4) == 0) { brtd = i; break; }
        }
        if (brti && brtd && brti + 0x38 <= len) {
            const uint32_t fmt = rd32_le(b + brti + 0x1c);
            const uint32_t w = rd32_le(b + brti + 0x24);
            const uint32_t h = rd32_le(b + brti + 0x28);
            const uint32_t arr = rd32_le(b + brti + 0x30);
            const uint32_t blk_log2 = rd32_le(b + brti + 0x34) & 7u;
            const size_t sheet_bytes = size_t(w) * size_t(h) / 2u;
            if (fmt == 0x1d01u && w >= 64u && h >= 64u && (w % 4u) == 0 && (h % 4u) == 0 &&
                brtd + 16u + size_t(arr) * sheet_bytes <= len) {
                const uint32_t per_sheet = uint32_t(cols) * uint32_t(rows);
                const uint32_t stride_x = uint32_t(cell_w) + 1u;
                const uint32_t stride_y = uint32_t(cell_h) + 1u;
                auto draw_at = [&](uint32_t gid, GlyphKind gk) {
                    const uint32_t sh = gid / per_sheet, local = gid % per_sheet;
                    if (sh >= arr) return;
                    const uint32_t col = local % cols, row = local / cols;
                    const uint32_t cell_y = h - (row + 1u) * stride_y;
                    uint8_t* sheet = b + brtd + 16u + size_t(sh) * sheet_bytes;
                    draw_sdf_glyph_bc4(sheet, w, blk_log2, col * stride_x, cell_y, stride_x, stride_y, gk);
                };
                auto draw_group = [&](const Group& g) {
                    if (style == 3) {
                        if (g.found[0]) draw_at(g.orig_gid[0], GlyphPsCross);
                        if (g.found[1]) draw_at(g.orig_gid[1], GlyphPsCircle);
                        if (g.found[2]) draw_at(g.orig_gid[2], GlyphPsSquare);
                        if (g.found[3]) draw_at(g.orig_gid[3], GlyphPsTriangle);
                    }
                    if (g.found[4]) draw_at(g.orig_gid[4], style == 2 ? GlyphPillLB : GlyphPillL1);
                    if (g.found[5]) draw_at(g.orig_gid[5], style == 2 ? GlyphPillRB : GlyphPillR1);
                    if (g.found[6]) draw_at(g.orig_gid[6], style == 2 ? GlyphPillLT : GlyphPillL2);
                    if (g.found[7]) draw_at(g.orig_gid[7], style == 2 ? GlyphPillRT : GlyphPillR2);
                    if (g.found[8]) draw_at(g.orig_gid[8], GlyphCircleMenu);
                    if (g.found[9]) draw_at(g.orig_gid[9], style == 2 ? GlyphCircleView : GlyphCircleTouchpad);
                };
                draw_group(g_main);
                draw_group(g_alt);
            }
        }
    }

    auto remap_cmap = [&](const Group& g) {
        uint16_t phys_gid[4]{};
        if (style == 1) {
            phys_gid[0] = g.orig_gid[1];
            phys_gid[1] = g.orig_gid[0];
            phys_gid[2] = g.orig_gid[3];
            phys_gid[3] = g.orig_gid[2];
        } else {
            phys_gid[0] = g.orig_gid[0];
            phys_gid[1] = g.orig_gid[1];
            phys_gid[2] = g.orig_gid[2];
            phys_gid[3] = g.orig_gid[3];
        }
        for (int a = 0; a < 4; ++a) {
            if (!g.found[a]) continue;
            const int phys = std::clamp(action_to_physical[size_t(a)], 0, 3);
            if (g.found[phys]) wr16_le(b + g.idx_e[a] + 4, phys_gid[phys]);
        }
    };
    remap_cmap(g_main);
    remap_cmap(g_alt);
    return true;
}

}  // namespace detail

inline bool remap_font_data_szs(const std::vector<uint8_t>& szs_in, int style,
                                const std::array<int, 16>& action_to_physical, std::vector<uint8_t>& szs_out) {
    std::vector<uint8_t> sarc;
    if (!detail::unyaz0(szs_in.data(), szs_in.size(), sarc)) return false;
    if (sarc.size() < 32 || std::memcmp(sarc.data(), "SARC", 4) != 0) return false;
    const uint32_t data_off = detail::rd32_le(sarc.data() + 12);
    const uint16_t cnt = detail::rd16_le(sarc.data() + 26);
    const size_t sfnt_off = 20u + 12u + size_t(cnt) * 16u + 8u;
    if (sfnt_off > sarc.size()) return false;

    bool patched = false;
    for (uint16_t i = 0; i < cnt; ++i) {
        const size_t off = 20u + 12u + size_t(i) * 16u;
        if (off + 16u > sarc.size()) break;
        const uint32_t attr = detail::rd32_le(sarc.data() + off + 4);
        const uint32_t start = detail::rd32_le(sarc.data() + off + 8);
        const uint32_t end = detail::rd32_le(sarc.data() + off + 12);
        const size_t name_off = sfnt_off + size_t(attr & 0xFFFFu) * 4u;
        if (name_off >= sarc.size()) continue;
        const char* name = reinterpret_cast<const char*>(sarc.data() + name_off);
        const size_t nlen = std::strlen(name);
        if (nlen < 6 || std::memcmp(name + nlen - 6, ".bffnt", 6) != 0) continue;
        if (size_t(data_off) + size_t(end) > sarc.size() || end <= start) continue;

        const bool is_nx_icon = std::strncmp(name, "MessageNXIconFont", 17) == 0;
        const bool is_msg_font = std::strncmp(name, "MessageFont", 11) == 0;
        const bool is_switch_font = std::strncmp(name, "nintendo_NTLG_DB_002_Switch_50px", 32) == 0;
        if (is_msg_font && size_t(data_off) + end == sarc.size())
            patched |= detail::add_quit_icons(sarc, off, size_t(data_off) + start, style);
        if (is_nx_icon || is_msg_font || is_switch_font) {
            const size_t length = detail::rd32_le(sarc.data() + off + 12) - start;
            patched |= detail::patch_bffnt_buttons(sarc.data() + data_off + start, length, style,
                                                   action_to_physical, is_nx_icon);
        }
    }
    if (!patched) return false;
    detail::wrap_raw_yaz0(sarc, szs_out);
    std::memcpy(szs_out.data() + 8, szs_in.data() + 8, 8);
    return true;
}

inline bool remap_layout_szs(const std::vector<uint8_t>& szs_in, int style,
                             const std::array<int, 16>& action_to_physical, std::vector<uint8_t>& szs_out) {
    std::vector<uint8_t> sarc;
    if (!detail::unyaz0(szs_in.data(), szs_in.size(), sarc)) return false;
    if (sarc.size() < 32 || std::memcmp(sarc.data(), "SARC", 4) != 0) return false;
    const uint32_t data_off = detail::rd32_le(sarc.data() + 12);
    const uint16_t cnt = detail::rd16_le(sarc.data() + 26);
    const size_t sfnt_off = 20u + 12u + size_t(cnt) * 16u + 8u;
    if (sfnt_off > sarc.size()) return false;

    auto face_kind = [&](int action) -> detail::GlyphKind {
        const int phys = std::clamp(action_to_physical[size_t(action)], 0, 3);
        if (style == 3) {
            constexpr detail::GlyphKind kPs[4] = {detail::GlyphPsCross, detail::GlyphPsCircle,
                                                  detail::GlyphPsSquare, detail::GlyphPsTriangle};
            return kPs[phys];
        }
        if (style == 2) {
            constexpr detail::GlyphKind kXb[4] = {detail::GlyphFaceA, detail::GlyphFaceB,
                                                  detail::GlyphFaceX, detail::GlyphFaceY};
            return kXb[phys];
        }
        constexpr detail::GlyphKind kNi[4] = {detail::GlyphFaceB, detail::GlyphFaceA,
                                              detail::GlyphFaceY, detail::GlyphFaceX};
        return kNi[phys];
    };

    bool patched = false;
    for (uint16_t i = 0; i < cnt; ++i) {
        const size_t off = 20u + 12u + size_t(i) * 16u;
        if (off + 16u > sarc.size()) break;
        const uint32_t attr = detail::rd32_le(sarc.data() + off + 4);
        const uint32_t start = detail::rd32_le(sarc.data() + off + 8);
        const uint32_t end = detail::rd32_le(sarc.data() + off + 12);
        const size_t name_off = sfnt_off + size_t(attr & 0xFFFFu) * 4u;
        if (name_off >= sarc.size()) continue;
        const char* name = reinterpret_cast<const char*>(sarc.data() + name_off);
        if (std::strcmp(name, "layout.lyarc") != 0) continue;
        if (size_t(data_off) + size_t(end) > sarc.size() || end <= start) continue;

        uint8_t* ly = sarc.data() + data_off + start;
        const size_t ly_len = size_t(end - start);
        if (ly_len < 32 || std::memcmp(ly, "SARC", 4) != 0) continue;
        const uint32_t ly_data = detail::rd32_le(ly + 12);
        const uint16_t ly_cnt = detail::rd16_le(ly + 26);
        const size_t ly_sfnt = 20u + 12u + size_t(ly_cnt) * 16u + 8u;
        if (ly_sfnt > ly_len) continue;

        for (uint16_t j = 0; j < ly_cnt; ++j) {
            const size_t joff = 20u + 12u + size_t(j) * 16u;
            if (joff + 16u > ly_len) break;
            const uint32_t jattr = detail::rd32_le(ly + joff + 4);
            const uint32_t jstart = detail::rd32_le(ly + joff + 8);
            const uint32_t jend = detail::rd32_le(ly + joff + 12);
            const size_t jname_off = ly_sfnt + size_t(jattr & 0xFFFFu) * 4u;
            if (jname_off >= ly_len) continue;
            const char* jname = reinterpret_cast<const char*>(ly + jname_off);
            const size_t jnlen = std::strlen(jname);
            if (jnlen < 5 || std::memcmp(jname + jnlen - 5, ".bntx", 5) != 0) continue;
            if (size_t(ly_data) + size_t(jend) > ly_len || jend <= jstart) continue;

            uint8_t* bntx = ly + ly_data + jstart;
            const size_t blen = size_t(jend - jstart);
            if (blen < 0x80 || std::memcmp(bntx, "BNTX", 4) != 0) continue;

            for (size_t p = 0; p + 0x78 <= blen; ++p) {
                if (std::memcmp(bntx + p, "BRTI", 4) != 0) continue;
                const uint32_t fmt = detail::rd32_le(bntx + p + 0x1c);
                const uint32_t w = detail::rd32_le(bntx + p + 0x24);
                const uint32_t h = detail::rd32_le(bntx + p + 0x28);
                const uint32_t blk_log2 = detail::rd32_le(bntx + p + 0x34) & 7u;
                const uint64_t n_off = uint64_t(detail::rd32_le(bntx + p + 0x60)) |
                                       (uint64_t(detail::rd32_le(bntx + p + 0x64)) << 32);
                const uint64_t mip_arr = uint64_t(detail::rd32_le(bntx + p + 0x70)) |
                                         (uint64_t(detail::rd32_le(bntx + p + 0x74)) << 32);
                if (fmt != 0x1e01u || w < 16u || h < 16u || n_off + 2u > blen || mip_arr + 8u > blen) continue;
                const uint16_t nlen = detail::rd16_le(bntx + n_off);
                if (n_off + 2u + nlen > blen) continue;
                const char* tname = reinterpret_cast<const char*>(bntx + n_off + 2u);
                const uint64_t mip0 = uint64_t(detail::rd32_le(bntx + mip_arr)) |
                                      (uint64_t(detail::rd32_le(bntx + mip_arr + 4)) << 32);
                const size_t bw = (w + 3u) / 4u, bh = (h + 3u) / 4u;
                const size_t need_bytes = detail::bc5_swizzle_addr(uint32_t(bw - 1), uint32_t(bh - 1), uint32_t(bw), blk_log2) + 16u;
                if (mip0 + need_bytes > blen) continue;

                detail::GlyphKind gk;
                bool match = false;
                if (nlen == 14 && std::memcmp(tname, "SKP_BtnIcnA2^t", 14) == 0) {
                    gk = face_kind(0); match = true;
                } else if (nlen == 14 && std::memcmp(tname, "SKP_BtnIcnB1^t", 14) == 0) {
                    gk = face_kind(1); match = true;
                } else if ((style == 2 || style == 3) && nlen == 16 && std::memcmp(tname, "SKP_BtnIcnPlus^t", 16) == 0) {
                    gk = detail::GlyphCircleMenu; match = true;
                } else if ((style == 2 || style == 3) && nlen == 14 && std::memcmp(tname, "SKP_BtnIcnZR^t", 14) == 0) {
                    gk = (style == 2) ? detail::GlyphPillRT : detail::GlyphPillR2; match = true;
                } else if ((style == 2 || style == 3) && nlen == 22 && std::memcmp(tname, "SKP_ControlGuideBtnL^t", 22) == 0) {
                    gk = (style == 2) ? detail::GlyphPillLB : detail::GlyphPillL1; match = true;
                } else if ((style == 2 || style == 3) && nlen == 22 && std::memcmp(tname, "SKP_ControlGuideBtnR^t", 22) == 0) {
                    gk = (style == 2) ? detail::GlyphPillRB : detail::GlyphPillR1; match = true;
                }
                if (match) {
                    detail::draw_sdf_glyph_bc5_r(bntx + mip0, w, h, blk_log2, gk);
                    patched = true;
                }
            }
        }
    }
    if (!patched) return false;
    detail::wrap_raw_yaz0(sarc, szs_out);
    return true;
}

}  // namespace nx
