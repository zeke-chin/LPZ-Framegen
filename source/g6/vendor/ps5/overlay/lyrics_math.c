/* Compiled into the gfx1030 kernel and the host tests. Integer-only, no runtime or memory accesses.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifdef __AMDGCN__
#define INLINE __attribute__((always_inline))
#else
#define INLINE
#endif

/* Low half: signed destination y of the first source row. High half: effective opacity 0..256. */
INLINE unsigned g6_motion(unsigned flags, unsigned start, unsigned endpoints, unsigned now, unsigned k)
{
    if (!(flags & 2u)) return k << 16;
    int elapsed = (int)(now - start); /* modular milliseconds, including a wrap during the transition */
    unsigned ms = elapsed < 0 ? 0 : elapsed > 1000 ? 1000 : (unsigned)elapsed;
    unsigned t = (ms * ((flags >> 3) & 8191u) + 1024u) >> 11;
    if (t > 256) t = 256;
    if (flags & 4u) t = (t * t * (768 - 2 * t) + 32768) >> 16;
    int y0 = (short)endpoints, y1 = (short)(endpoints >> 16);
    int y = (y0 * (256 - (int)t) + y1 * (int)t + 128) >> 8;
    unsigned a = (((flags >> 16) & 255) * (256 - t) + (flags >> 24) * t + 128) >> 8;
    return ((k * (a + (a >> 7)) >> 8) << 16) | ((unsigned)y & 65535);
}

static inline unsigned dy(unsigned i)
{
    return ((i << 4) & 0x70u) ^ ((i << 5) & 0xf00u) ^ ((i << 9) & 0x1000u) ^ ((i << 8) & 0x4000u);
}

/* A 16-byte vector is four horizontally adjacent pixels. Recover y from 64KB_R_X address
 * bits, retain dx, substitute dy and carry across tile rows. A clipped vector never stores. */
INLINE unsigned g6_destination(unsigned dst, unsigned t, unsigned motion, unsigned clip)
{
    if (!clip) return dst + t;
    unsigned sy = ((t >> 4) & 7) | ((t >> 9) & 8) | (((t >> 5) ^ (t >> 9)) & 16)
                  | (((t >> 5) ^ (t >> 10)) & 32) | ((t >> 8) & 64);
    unsigned y = (short)motion + sy;
    if (y < (clip & 65535) || y >= (clip >> 16)) return ~0u;
    return dst + (y >> 7) * (30u << 16) + (t ^ dy(sy) ^ dy(y & 127));
}
