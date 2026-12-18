/* Compiled into the gfx1030 kernel and the host compositor. Accessors are MUBUF
 * instructions in subs_blend_cs.ll and bounds-checked host arrays in tests.
 * SPDX-License-Identifier: GPL-3.0-only */
typedef unsigned u32;
typedef u32 vec4 __attribute__((vector_size(16)));
extern vec4 eq_read(vec4, u32);
extern vec4 eq_source(vec4, u32);
extern u32 eq_alpha(vec4, u32);
extern void eq_write(vec4, u32, vec4);
extern u32 g6_blend_sdr(u32, u32, u32);
extern u32 g6_blend_hdr(u32, u32, u32, u32);

/* QML levels in twentieths. Qt Quick's software renderer rounds the local item
 * bounds up to a whole design pixel before the 2x canvas transform. */
static inline u32 bar_height(u32 phase, u32 bar, u32 h)
{
    u32 i = (phase + 3 * bar) % 12;
    u32 word = i < 6 ? (5 | 12<<5 | 20<<10 | 14<<15 | 7<<20 | 16<<25)
                     : (9 | 19<<5 | 11<<10 | 6<<15 | 15<<20 | 10<<25);
    u32 level = (word >> (5 * (i % 6))) & 31;
    return 2 * ((h * level + 19) / 20);
}

#ifdef __AMDGCN__
__attribute__((always_inline))
#endif
void g6_draw_equalizer(vec4 blk, vec4 dst, vec4 j, vec4 m, u32 flip, u32 tid)
{
    u32 info = j[1], k = info & 511, h = (info >> 25) & 31;
    u32 ox = ((info >> 9) & 255) - 64, oy = ((info >> 17) & 255) - 64;
    u32 hdr = m[0] & 1, empty = info >> 31, clip = m[3], base = m[2] & 65535;
    u32 phase = info & (1u << 30) ? ((flip - m[1]) / 180) % 12 : 0;
    /* Shared metadata tiles keep their own source and clipping. Empty jobs
     * visit at most 12 vectors x 34 rows, including partial edge vectors. */
    for (u32 v = tid; v < (empty ? 12 * 2 * h : 4096); v += 256) {
        u32 x = empty ? (ox & ~3u) + 4 * (v % 12) : (v % 32) * 4;
        u32 y = empty ? oy + v / 12 : v / 32;
        if (x >= 128 || y >= 128 || (clip && (base + y < (clip & 65535) || base + y >= (clip >> 16)))) continue;
        u32 dx = ((x << 5) & 0x380) ^ ((x << 4) & 0x400) ^ ((x << 6) & 0x800) ^ ((x << 9) & 0xa000);
        u32 dy = ((y << 4) & 0x70) ^ ((y << 5) & 0xf00) ^ ((y << 9) & 0x1000) ^ ((y << 8) & 0x4000);
        u32 t = dx ^ dy, address = j[0] + t + (clip ? (base >> 7) * (30u << 16) : 0);
        vec4 d = eq_read(dst, address);
        if (!empty) {
            vec4 s = eq_source(blk, j[2] + t);
            u32 a = hdr ? eq_alpha(blk, j[3] + t / 4) : 0;
            for (u32 c = 0; c < 4; c++)
                d[c] = hdr ? g6_blend_hdr(d[c], s[c], a >> (8*c), k) : g6_blend_sdr(d[c], s[c], k);
        }
        if (x + 3 - ox < 45 && y - oy < 2 * h) {
            u32 row = oy + 2 * h - 1 - y;
            u32 bar = (x + 3 - ox) / 12, height = bar_height(phase, bar, h);
            for (u32 c = 0; c < 4; c++) {
                u32 col = x + c - ox - bar * 12;
                if (col >= 6 || row >= height) continue;
                int edge = col < 2 || col >= 4 || row < 2 || row >= height - 2;
                /* Premultiplied QML samples. PQ values verified against ovl_pack_hdr at 203 nits. */
                d[c] = hdr ? g6_blend_hdr(d[c], edge ? 0x04e11c47 : 0x1775cd73, edge ? 107 : 178, k)
                           : g6_blend_sdr(d[c], edge ? 0x6b0a0808 : 0xb28c8989, k);
            }
        }
        eq_write(dst, address, d);
    }
}
