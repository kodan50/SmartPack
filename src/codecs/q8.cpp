// Q8_0: block scales and int8 weights are modelled separately; weights are
// predicted from their column's and block's typical magnitude.
#include <algorithm>
#include "module.hpp"

// bucket for a running magnitude kept in 1/16 units
static inline int bucket(u32 a) {
    static const struct Table {
        u8 b[1057];
        Table() {
            static const u16 edge[] = {8,12,16,19,21,23,25,27,29,31,33,35,37,40,43,47,52,58,66};
            for (u32 v = 0; v < 1057; v++) { int k = 0; while (k < 19 && v >= edge[k] * 16u) k++; b[v] = k; }
        }
    } t;
    return t.b[a < 1056 ? a : 1056];       // 66 * 16 = 1056 is the last edge
}

// Q8_0: 34-byte blocks = f16 scale + 32 int8. `stride` = blocks per tensor row.
template <class C> static void codeQ8(C &c, const u8 *in, u8 *out, u64 n, u32 stride) {
    u64 blocks = n / 34; if (!stride) stride = 1;
    const Recip &R = recip();
    u32 j = 0, rows = 0;                                    // b % stride and b / stride
    vector<u16> col((size_t)stride * 32, 33 * 16);          // typical magnitude per column
    vector<u16> above(stride, 0);                           // typical scale per block column
    vector<Prob> hiS(256 * 256, P0), loS(256 * 256, P0);
    vector<Prob> mag(8 * 20 * 20 * 128, P0), low(20 * 8 * 8, P0);
    Prob sign[3] = {P0, P0, P0};
    u32 rowavg = 0;
    for (u64 b = 0; b < blocks; b++) {
        u32 s = in ? (u32)(in[34*b] | in[34*b+1] << 8) : 0;
        u32 pred = !rowavg ? above[j] : !above[j] ? rowavg : (rowavg + above[j]) / 2;
        u32 h = tree(c, &hiS[(pred >> 6 & 255) * 256], 8, s >> 8);
        u32 l = tree(c, &loS[h * 256], 8, s & 255);
        s = h << 8 | l;
        if (out) { out[34*b] = l; out[34*b+1] = h; }
        above[j] = above[j] ? (above[j] * 3 + s) / 4 : s;
        rowavg = rowavg ? (rowavg * 7 + s) / 8 : s;
        // is this block's scale unusually large (an outlier squeezes the other weights)?
        int dr = (int)s - (int)pred;
        int sr = !pred ? 0 : dr < -96 ? 1 : dr < -48 ? 2 : dr < -16 ? 3 : dr < 16 ? 4 : dr < 48 ? 5 : dr < 96 ? 6 : 7;
        u32 blk = 33 * 16;                                  // typical magnitude in this block
        u16 *cm = &col[(size_t)j * 32];
        for (int i = 0; i < 32; i++) {
            int v = in ? (int8_t)in[34*b+2+i] : 0;
            // sign + 7-bit magnitude; "negative zero" stands for -128
            int sg = v < 0, m = v == -128 ? 0 : v < 0 ? -v : v;
            sg = c.bit(sign[0], sg);
            int cb = bucket(cm[i]);
            // blend the block's history with the column prior while the block is young
            u32 est = R.div(blk * (i + 1) + cm[i] * 2, i + 3);
            int bb = bucket(i ? est : cm[i]);
            u32 top = tree(c, &mag[((sr * 20 + cb) * 20 + bb) * 128], 4, m >> 3);
            u32 rest = tree(c, &low[(bb * 8 + (top >> 1)) * 8], 3, m & 7);
            m = top << 3 | rest;
            if (out) out[34*b+2+i] = (u8)(sg ? (m ? -m : -128) : m);
            u32 a = (u32)m * 16;
            blk = i ? R.div(blk * i + a, i + 1) : a;
            // running mean over the rows seen so far, then a slow moving average
            int w = (int)std::min<u64>(rows + 2, 128);
            cm[i] = (u16)(cm[i] + R.sdiv((int)a - (int)cm[i], w));
        }
        if (++j == stride) { j = 0; rows++; }
    }
    for (u64 i = blocks * 34; i < n; i++) { u32 v = c.raw(in ? in[i] : 0, 8); if (out) out[i] = v; }
}

static u32 clampRow(u32 row) { return std::min(row, 16u << 20); }   // only sizes the model tables

static const Codec codec = {2, "q8", "Q8_0", 32, 34,
    [](Enc &c, const u8 *in, u64 n, u32 row) { codeQ8(c, in, nullptr, n, clampRow(row)); },
    [](Dec &c, u8 *out, u64 n, u32 row) { codeQ8(c, nullptr, out, n, clampRow(row)); }};
static RegisterCodec reg(codec);
