/* Inverse, bilinear side-lyric sampling. Compiled for gfx1030 and the host.
 * Each job owns disjoint scanlines of a cue, regardless of holes in its source.
 * SPDX-License-Identifier: GPL-3.0-only */
typedef unsigned u32;
typedef u32 vec4 __attribute__((vector_size(16)));
extern u32 eq_alpha(vec4, u32); /* coherent raw word load from the GPU block */
extern u32 g6_read_pixel(vec4, u32);
extern void g6_write_pixel(vec4, u32, u32);
extern u32 g6_blend_sdr(u32, u32, u32);
extern u32 g6_blend_hdr(u32, u32, u32, u32);

static inline u32 texel(u32 x, u32 y) {
    x &= 127;
    y &= 127;
    return ((x << 2) & 12) ^ ((x << 5) & 0x380) ^ ((x << 4) & 0x400) ^ ((x << 6) & 0x800)
         ^ ((x << 9) & 0xa000) ^ ((y << 4) & 0x70) ^ ((y << 5) & 0xf00)
         ^ ((y << 9) & 0x1000) ^ ((y << 8) & 0x4000);
}

/* Integer Q14, including for non-constant denominators (no hardware FP divide). */
static inline int fraction(int n, int d) {
    int q = 0;
    if (n >= d) return 16384;
    for (int bit = 0; bit < 14; ++bit) {
        n *= 2;
        q = 2 * q + (n >= d);
        if (n >= d) n -= d;
    }
    return q;
}

static inline int lerp(int a, int b, int p) {
    return a + (((b - a) * p + 8192) >> 14);
}

static inline int opacity(int r) { return r == 0 ? 66 : r == 1 ? 255 : r == 2 ? 115 : 0; }
static inline int size_q14(int r) { return r == 0 ? 9830 : r == 1 ? 16384 : 10813; }

#ifdef __AMDGCN__
__attribute__((always_inline))
#endif
void g6_draw_scale(vec4 blk, vec4 dst, vec4 j, vec4 m, u32 flip, u32 tid, u32 tg, u32 map) {
    u32 flags = m[0], hdr = flags & 1, right = (flags >> 30) & 1;
    int before = (flags >> 4) & 3, after = (flags >> 6) & 3;
    int elapsed = (int)(flip - m[1]);
    int t = 16384 - fraction(elapsed > 0 ? elapsed : 0, j[1] >> 21);
    int p = 16384 - ((((t * t + 8192) >> 14) * t + 8192) >> 14); /* OutCubic */
    int a = lerp(flags & 4 ? 0 : opacity(before), flags >> 31 ? 0 : opacity(after), p);
    if (before == 1 && after == 0 && !(flags >> 31)) {
        /* QML outgoing = frontness * (.25 + .75 * max(0, 1 - 2*p)). */
        int fade = lerp(255, 64, p < 8192 ? p * 2 : 16384);
        a = lerp(fade, 0, p);
        if (a < 66) a = 66;
    }
    if (!a) return;
    u32 k = ((j[1] & 511) * (a + (a >> 7))) >> 8;
    int scale = lerp(size_q14(before), size_q14(after), p);
    int inv = 16384 + fraction(16384 - scale, scale);
    int cy = lerp((short)m[2], (short)(m[2] >> 16), p);
    int anchor = (flags >> 8) & 4095;
    int lo = ((flags >> 20) & 31) * 128, hi = ((flags >> 25) & 31) * 128;
    int width = ((j[0] >> 16) + 1) * 128;
    int left = right ? 3840 - width : 0, limit = left + width;
    int start = anchor + (((left - anchor) * scale) >> 14);
    int end = anchor + (((limit - anchor) * scale + 16383) >> 14);
    int radius = ((hi - lo) * scale + 32767) >> 15;
    int y0 = cy - radius, y1 = cy + radius;
    if (y0 < (int)(m[3] & 65535)) y0 = m[3] & 65535;
    if (y1 > (int)(m[3] >> 16)) y1 = m[3] >> 16;
    u32 colours = j[2] - tg * 65536, alpha = j[3] - tg * 16384;
    int part = (j[1] >> 9) & 63, count = (j[1] >> 15) & 63;
    if (!count) return;

    for (int y = y0 + part; y < y1; y += count) {
        int sy = (lo + hi) * 128 + (((2 * (y - cy) + 1) * inv) >> 7) - 128;
        /* Hoist the sparse-table lookups out of the filter. Two packed words cover a
         * scanline. A second row is only needed when a sample straddles a tile edge. */
        u32 row = (u32)(sy >> 15) & 15, next = (u32)((sy + 256) >> 15) & 15;
        u32 l0 = eq_alpha(blk, map + row * 8), r0 = eq_alpha(blk, map + row * 8 + 4);
        u32 l1 = next == row ? l0 : eq_alpha(blk, map + next * 8);
        u32 r1 = next == row ? r0 : eq_alpha(blk, map + next * 8 + 4);
        for (int x = start + (int)tid; x < end; x += 256) {
            if ((unsigned)x >= 3840) continue;
            int sx = anchor * 256 + (((2 * (x - anchor) + 1) * inv) >> 7) - 128;
            u32 fx = sx & 255, fy = sy & 255;
            u32 r = 0, g = 0, b = 0, a8 = 0;
            u32 bits = hdr ? 10 : 8, mask = (1u << bits) - 1;
#pragma clang loop unroll(disable)
            for (u32 tap = 0; tap < 4; tap++) {
                int u = (sx >> 8) + (int)(tap & 1), v = (sy >> 8) + (int)(tap >> 1);
                u32 w = ((tap & 1) ? fx : 256 - fx) * ((tap & 2) ? fy : 256 - fy);
                if (!w || u < left || u >= limit || v < lo || v >= hi) continue;
                u32 slots = tap & 2 ? (u & 512 ? r1 : l1) : (u & 512 ? r0 : l0);
                u32 slot = (slots >> (8 * ((u >> 7) & 3))) & 255;
                if (!slot) continue;
                u32 off = (slot - 1) * 65536 + texel(u, v);
                u32 c = eq_alpha(blk, colours + off);
                u32 al = hdr ? (eq_alpha(blk, alpha + ((off >> 2) & ~3u)) >> (2 * (off & 12))) & 255 : c >> 24;
                r += (c & mask) * w;
                g += ((c >> bits) & mask) * w;
                b += ((c >> (bits * 2)) & mask) * w;
                a8 += al * w;
            }
            a8 = (a8 + 32768) >> 16;
            if (!a8) continue;
            u32 col = ((r + 32768) >> 16) | (((g + 32768) >> 16) << bits) | (((b + 32768) >> 16) << (2 * bits));
            u32 off = ((y >> 7) * 30 + (x >> 7)) * 65536u + texel(x, y);
            u32 d = g6_read_pixel(dst, off);
            g6_write_pixel(dst, off, hdr ? g6_blend_hdr(d, col, a8, k) : g6_blend_sdr(d, col | (a8 << 24), k));
        }
    }
}
