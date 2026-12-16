// bc7.c - a fast BC7 mode 6 packer for video frames (see bc7.h). Mode 6: one subset, two RGBA endpoints of 7 bits a
// channel plus a shared low bit each, sixteen 4-bit indices (the first one 3 bits). Opaque frames: both low bits are 1
// (alpha 255), so the colors' low bit is 1 too.
// Endpoints: the block's bounding box in color space, along the diagonal its colors actually follow (the signs of the
// red-green and red-blue covariance), pulled in a little; indices: each pixel projected on that line. This is the
// "range fit" of real-time DXT packers: 30 frames a second cost a few percent of one core.
#include "bc7.h"
#include <string.h>

static const int W4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

// Block (x, y) -> where it lies in the texture's memory: 16 x 16-block tiles, row-major, each addressed by the bits
// y0 y1 x0 x1 y2 x2 y3 x3 (bit 0 first)
static unsigned tile(unsigned x, unsigned y, unsigned bw) {
    unsigned m = (y & 1) | (y >> 1 & 1) << 1 | (x & 1) << 2 | (x >> 1 & 1) << 3 | (y >> 2 & 1) << 4 | (x >> 2 & 1) << 5 | (y >> 3 & 1) << 6 | (x >> 3 & 1) << 7;
    return ((y >> 4) * (bw >> 4) + (x >> 4)) << 8 | m;
}
static int q7(int v) { int c = (v - 1 + 1) >> 1; return c < 0 ? 0 : c > 127 ? 127 : c; }   // v ~ (c << 1 | 1)

static void block(const uint8_t *p, int stride, uint8_t out[16]) {
    int lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0}, px[16][3]; long sum[3] = {0, 0, 0};
    for (int i = 0; i < 16; i++) {
        const uint8_t *q = p + (i >> 2) * stride + (i & 3) * 4;
        for (int a = 0; a < 3; a++) { int v = q[a]; px[i][a] = v; sum[a] += v; if (v < lo[a]) lo[a] = v; if (v > hi[a]) hi[a] = v; }
    }
    long crg = 0, crb = 0;
    for (int i = 0; i < 16; i++) { long dr = px[i][0] * 16 - sum[0]; crg += dr * (px[i][1] * 16 - sum[1]) >> 8; crb += dr * (px[i][2] * 16 - sum[2]) >> 8; }
    int e0[3], e1[3], c0[3], c1[3];
    for (int a = 0; a < 3; a++) {
        int l = lo[a], h = hi[a], inset = (h - l) >> 5; l += inset; h -= inset;
        if ((a == 1 && crg < 0) || (a == 2 && crb < 0)) { int t = l; l = h; h = t; }   // this channel falls as red rises
        c0[a] = q7(l); c1[a] = q7(h); e0[a] = c0[a] << 1 | 1; e1[a] = c1[a] << 1 | 1;
    }
    int d[3] = {e1[0] - e0[0], e1[1] - e0[1], e1[2] - e0[2]}, len = d[0] * d[0] + d[1] * d[1] + d[2] * d[2], idx[16];
    for (int i = 0; i < 16; i++) {
        int k = 0;
        if (len) {
            int t = (px[i][0] - e0[0]) * d[0] + (px[i][1] - e0[1]) * d[1] + (px[i][2] - e0[2]) * d[2];
            k = (t * 15 + len / 2) / len; if (t <= 0) k = 0; if (k > 15) k = 15;
        }
        idx[i] = k;
    }
    if (idx[0] & 8) {   // the first index has 3 bits: its top bit must be 0, so the endpoints trade places
        for (int a = 0; a < 3; a++) { int t = c0[a]; c0[a] = c1[a]; c1[a] = t; }
        for (int i = 0; i < 16; i++) idx[i] = 15 - idx[i];
    }
    uint64_t a = 1u << 6, b;
    a |= (uint64_t)c0[0] << 7 | (uint64_t)c1[0] << 14 | (uint64_t)c0[1] << 21 | (uint64_t)c1[1] << 28 | (uint64_t)c0[2] << 35 | (uint64_t)c1[2] << 42;
    a |= (uint64_t)127 << 49 | (uint64_t)127 << 56 | (uint64_t)1 << 63;   // alpha 127 + low bit 1 = 255, twice; the first low bit
    b = 1 | (uint64_t)idx[0] << 1;                                        // the second low bit, the 3-bit index
    for (int i = 1; i < 16; i++) b |= (uint64_t)idx[i] << (4 * i);
    memcpy(out, &a, 8); memcpy(out + 8, &b, 8);   // (little-endian machines: the PS5 and the PC are)
}

void bc7_pack(const uint8_t *rgba, int stride, uint8_t *out) {
    static uint16_t where[(BC7_SIDE / 4) * (BC7_SIDE / 4)]; static int made;
    unsigned bw = BC7_SIDE / 4;
    if (!made) { for (unsigned y = 0; y < bw; y++) for (unsigned x = 0; x < bw; x++) where[y * bw + x] = (uint16_t)tile(x, y, bw); made = 1; }
    for (unsigned y = 0; y < bw; y++) for (unsigned x = 0; x < bw; x++)
        block(rgba + (size_t)y * 4 * (size_t)stride + x * 16, stride, out + (size_t)where[y * bw + x] * 16);
}

void bc7_unpack(const uint8_t *in, uint8_t *rgb) {
    unsigned bw = BC7_SIDE / 4;
    for (unsigned y = 0; y < bw; y++) for (unsigned x = 0; x < bw; x++) {
        uint64_t a, b; const uint8_t *blk = in + (size_t)tile(x, y, bw) * 16; memcpy(&a, blk, 8); memcpy(&b, blk + 8, 8);
        int e[2][3], p[2] = {(int)(a >> 63), (int)(b & 1)};
        for (int c = 0; c < 3; c++) { e[0][c] = (int)(a >> (7 + 14 * c) & 127) << 1 | p[0]; e[1][c] = (int)(a >> (14 + 14 * c) & 127) << 1 | p[1]; }
        for (int i = 0; i < 16; i++) {
            int k = i ? (int)(b >> (4 * i) & 15) : (int)(b >> 1 & 7);
            uint8_t *o = rgb + ((y * 4 + (unsigned)i / 4) * BC7_SIDE + x * 4 + (unsigned)i % 4) * 3;
            for (int c = 0; c < 3; c++) o[c] = (uint8_t)(((64 - W4[k]) * e[0][c] + W4[k] * e[1][c] + 32) >> 6);
        }
    }
}
