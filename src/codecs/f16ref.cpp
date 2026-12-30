// F16 coded with a hint: the same weight in a related model. Two ways, because
// near relatives and distant ones favour different ones.
#include "module.hpp"

namespace {

static inline u32 bits(u32 v) { u32 n = 0; while (v) v >>= 1, n++; return n; }
// F16 without its two lowest bits, as a signed number in value order
static inline int high(u32 v) { int m = (v & 0x7fff) >> 2; return v & 0x8000 ? -m - 1 : m; }

// Method A: code the difference from the base, in steps of the number format.
template <class C> static void codeDiff(C &c, const u8 *in, const u8 *ref, u8 *out, u64 n, u32 rowlen) {
    u64 count = n / 2; if (!rowlen || rowlen > (1u << 22)) rowlen = 1;
    vector<u8> col(rowlen, 0);                      // column's typical size of difference, in 1/8
    vector<Prob> zero(32 * 64, P0), sign(32 * 3 * 16, P0), size(32 * 64 * 16, P0), mant(16 * 8, P0), low(16 * 4 * 4, P0), rest(4 * 16 * 256, P0);
    u32 j = 0; int prevsign = 0;
    for (u64 k = 0; k < count; k++) {
        u16 r, v = 0; memcpy(&r, ref + k * 2, 2); if (in) memcpy(&v, in + k * 2, 2);
        u32 re = r >> 10 & 31, hist = col[j] >> 1; if (hist > 63) hist = 63;
        int hr = high(r), d = high(v) - hr;
        // the lowest bits first: they may be structured (all zero) in either file
        u32 lo = tree(c, &low[((r & 3) * 4 + (re & 3)) * 4], 2, v & 3);
        u32 mag = (u32)(d < 0 ? -d : d), b = 0;
        if (!c.bit(zero[re * 64 + hist], mag == 0)) {
            int s = c.bit(sign[(re * 3 + prevsign) * 16 + (r >> 15)], d < 0); prevsign = 1 + s;
            b = tree(c, &size[(re * 64 + hist) * 16], 4, bits(mag) - 1) + 1;
            u32 left = b - 1, m = 1;
            if (left) {
                int top = left > 3 ? 3 : left; left -= top;
                u32 part = tree(c, &mant[(b & 15) * 8], top, mag >> left);      // leading one is in mag
                m = 1u << top | (part & ((1u << top) - 1));
                u32 at = 0;
                while (left) {
                    int step = left > 8 ? 8 : left; left -= step;
                    u32 x = tree(c, &rest[((at & 3) * 16 + (b & 15)) * 256], step, mag >> left & ((1u << step) - 1));
                    m = m << step | x; at++;
                }
            }
            mag = m; d = s ? -(int)mag : (int)mag;
        } else { mag = 0; d = 0; }
        int h = hr + d;
        v = (u16)((h < 0 ? 0x8000 | (u32)(-h - 1) << 2 : (u32)h << 2) | lo);
        if (out) memcpy(out + k * 2, &v, 2);
        col[j] = (u8)((col[j] * 7 + b * 8 + 4) / 8);
        if (++j == rowlen) j = 0;
    }
}

// Method B: code the number itself, choosing probabilities by what the base holds.
// Suits looser relationships, where the difference is as large as the values.
template <class C> static void codeContext(C &c, const u8 *in, const u8 *ref, u8 *out, u64 n) {
    u64 count = n / 2;
    vector<Prob> sg(64, P0), ex(64 * 32, P0), mt(32 * 5 * 16 * 128, P0), tl(4 * 4 * 4, P0);
    for (u64 k = 0; k < count; k++) {
        u16 r, v = 0; memcpy(&r, ref + k * 2, 2); if (in) memcpy(&v, in + k * 2, 2);
        u32 re = r >> 10 & 31, rm = r >> 6 & 15;
        u32 s = c.bit(sg[r >> 10], v >> 15);                       // base sign and exponent
        u32 e = tree(c, &ex[((s != (u32)(r >> 15)) * 32 + re) * 32], 5, v >> 10 & 31);
        int de = (int)e - (int)re; u32 rel = de < -1 ? 0 : de > 1 ? 4 : de + 2;
        u32 m = tree(c, &mt[((e * 5 + rel) * 16 + rm) * 128], 7, v >> 3 & 127);
        u32 t = tree(c, &tl[((r & 3) * 4 + (r >> 2 & 3)) * 4], 2, v >> 1 & 3);
        u32 last = tree(c, &tl[(r & 3) * 4], 1, v & 1);
        v = (u16)(s << 15 | e << 10 | m << 3 | t << 1 | last);
        if (out) memcpy(out + k * 2, &v, 2);
    }
}

const RefCodec diff = {10, "f16-diff", "F16",
    [](Enc &c, const u8 *in, const u8 *ref, u64 n, u32 row) { codeDiff(c, in, ref, nullptr, n, row); if (n % 2) c.raw(in[n - 1], 8); },
    [](Dec &c, u8 *out, const u8 *ref, u64 n, u32 row) { codeDiff(c, nullptr, ref, out, n, row); if (n % 2) out[n - 1] = (u8)c.raw(0, 8); }};
RegisterRefCodec reg_diff(diff);

const RefCodec context = {11, "f16-context", "F16",
    [](Enc &c, const u8 *in, const u8 *ref, u64 n, u32) { codeContext(c, in, ref, nullptr, n); if (n % 2) c.raw(in[n - 1], 8); },
    [](Dec &c, u8 *out, const u8 *ref, u64 n, u32) { codeContext(c, nullptr, ref, out, n); if (n % 2) out[n - 1] = (u8)c.raw(0, 8); }};
RegisterRefCodec reg_context(context);

}  // namespace
