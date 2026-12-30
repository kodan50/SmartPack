// Q4_K, Q5_K, Q6_K: llama.cpp "K-quants". Weights come in blocks of 256, split into
// sub-blocks that each have their own scale.
//
//   Q4_K, Q5_K: weight = d*scale*q - dmin*min. The q that stands for zero follows
//               from the stored scale and minimum, and q clusters around it.
//   Q6_K:       weight = d*scale*q, q centred on zero. Its size depends on the
//               column and on how large its sub-block's scale is.
#include <algorithm>
#include <cstdlib>
#include "module.hpp"

namespace {

// bucket for a magnitude or scale in 1/16 units
int bucket(u32 a, const u16 *edge, int n) { int b = 0; while (b < n && a >= edge[b]) b++; return b; }

// bucket of a Q6_K column magnitude (at most 32 * 16 = 512), by table lookup
int magBucket(u32 a) {
    static const struct Table {
        u8 b[513];
        Table() {
            static const u16 edge[] = {40,64,80,92,104,114,124,134,144,156,168,182,198,216,238,264,296,344,420};
            for (u32 v = 0; v < 513; v++) b[v] = bucket(v, edge, 19);
        }
    } t;
    return t.b[a < 512 ? a : 512];
}

// exact value of a half float in units of 2^-24, sign dropped
u64 half(u32 h) { u32 e = h >> 10 & 31, m = h & 1023; return e ? (u64)(m | 1024) << (e - 1) : m; }

// Block: half d, half dmin, 12 bytes holding 8 scales and 8 minimums (6 bits each),
// then for Q5 a 32 byte plane of high bits, then 128 bytes of low nibbles.
template <int BITS, class C> void codeQ45(C &c, const u8 *in, u8 *out, u64 n) {
    const int Q = 1 << BITS, B = BITS == 4 ? 144 : 176, LOW = B - 128;
    static const u16 edge[] = {16,28,38,46,54,61,68,75,83,92,103,116,134,160,200};
    u64 blocks = n / B;
    vector<Prob> half8(4 * 256, P0), sc(65 * 64, P0), mn(64 * 64, P0), w((size_t)32 * 16 * Q, P0);
    u32 prevScale = 64;
    for (u64 b = 0; b < blocks; b++) {
        u8 v[176] = {0}, res[176] = {0};
        if (in) memcpy(v, in + b * B, B);
        for (int k = 0; k < 4; k++) res[k] = tree(c, &half8[k * 256], 8, v[k]);
        u32 d = half(res[0] | res[1] << 8), dmin = half(res[2] | res[3] << 8);
        const u8 *s = v + 4; u8 *rs = res + 4;
        u32 S[8], M[8];
        for (int k = 0; k < 8; k++) {
            u32 S0 = k < 4 ? s[k] & 63 : (s[k+4] & 15) | (s[k-4] >> 6) << 4;
            u32 M0 = k < 4 ? s[k+4] & 63 : (s[k+4] >> 4) | (s[k] >> 6) << 4;
            S[k] = tree(c, &sc[prevScale * 64], 6, S0); prevScale = S[k];
            M[k] = tree(c, &mn[S[k] * 64], 6, M0);
            if (k < 4) { rs[k] |= S[k]; rs[k+4] |= M[k]; }
            else { rs[k+4] |= (S[k] & 15) | (M[k] & 15) << 4; rs[k-4] |= (S[k] >> 4) << 6; rs[k] |= (M[k] >> 4) << 6; }
        }
        for (int k = 0; k < 8; k++) {
            // the q standing for weight zero, scaled to 0..31
            u64 den = (u64)d * S[k], z = den ? (u64)dmin * M[k] * 32 / (den * Q) : 0;
            Prob *t = &w[(std::min<u64>(z, 31) * 16 + bucket(S[k] * 4, edge, 15)) * Q];
            int at = LOW + (k / 2) * 32, shift = 4 * (k & 1);
            for (int l = 0; l < 32; l++) {
                u32 q = v[at + l] >> shift & 15;
                if (BITS == 5) q |= (v[16 + l] >> k & 1) << 4;
                q = tree(c, t, BITS, q);
                res[at + l] |= (q & 15) << shift;
                if (BITS == 5) res[16 + l] |= (q >> 4) << k;
            }
        }
        if (out) memcpy(out + b * B, res, B);
    }
    for (u64 i = blocks * B; i < n; i++) { u32 x = c.raw(in ? in[i] : 0, 8); if (out) out[i] = x; }
}

// Block: 128 bytes of low nibbles, 64 of high bit pairs, 16 int8 scales, half d.
template <class C> void codeQ6(C &c, const u8 *in, u8 *out, u64 n, u32 stride) {
    u64 blocks = n / 210; if (!stride) stride = 1;
    u32 j = 0, rows = 0;                                // b % stride and b / stride
    vector<u16> col((size_t)stride * 256, 0);           // typical magnitude per column
    vector<Prob> half8(2 * 256, P0), sc(256 * 256, P0), mag((size_t)8 * 10 * 32, P0);
    Prob sign = P0;
    u32 prevScale = 0;
    for (u64 b = 0; b < blocks; b++) {
        u8 v[210] = {0}, res[210] = {0};
        if (in) memcpy(v, in + b * 210, 210);
        res[209] = tree(c, &half8[0], 8, v[209]);
        res[208] = tree(c, &half8[256], 8, v[208]);
        u32 S[16], sum = 0;
        for (int k = 0; k < 16; k++) {
            res[192 + k] = S[k] = tree(c, &sc[prevScale * 256], 8, v[192 + k]); prevScale = S[k];
            sum += std::abs((int8_t)S[k]);
        }
        u16 *cm = &col[(size_t)j * 256];
        int weight = (int)std::min<u64>(rows + 2, 64);
        int ratio[16];                                  // each sub-block's scale against the block's total
        for (int k = 0; k < 16; k++) ratio[k] = sum ? std::min<int>(std::abs((int8_t)S[k]) * 64 / sum, 7) : 0;
        for (int i = 0; i < 256; i++) {                 // i = position in the tensor row
            int h = i / 128, g = i % 128 / 32, l = i % 32;
            int at = 64 * h + l + (g & 1) * 32, nib = 4 * (g >> 1), hat = 128 + 32 * h + l, pair = 2 * g;
            int q = (int)((v[at] >> nib & 15) | (v[hat] >> pair & 3) << 4) - 32;
            // sign + 5-bit magnitude; "negative zero" stands for -32
            int neg = c.bit(sign, q < 0);
            int sr = ratio[h * 8 + g * 2 + l / 16];
            u32 m = tree(c, &mag[(sr * 10 + magBucket(cm[i]) / 2) * 32], 5, q == -32 ? 0 : std::abs(q));
            q = neg ? (m ? -(int)m : -32) : (int)m;
            res[at] |= ((q + 32) & 15) << nib;
            res[hat] |= ((q + 32) >> 4) << pair;
            cm[i] = (u16)(cm[i] + recip().sdiv(std::abs(q) * 16 - cm[i], weight));
        }
        if (out) memcpy(out + b * 210, res, 210);
        if (++j == stride) { j = 0; rows++; }
    }
    for (u64 i = blocks * 210; i < n; i++) { u32 x = c.raw(in ? in[i] : 0, 8); if (out) out[i] = x; }
}

const Codec q4k = {7, "q4k", "Q4_K", 256, 144,
    [](Enc &c, const u8 *in, u64 n, u32) { codeQ45<4>(c, in, nullptr, n); },
    [](Dec &c, u8 *out, u64 n, u32) { codeQ45<4>(c, nullptr, out, n); }};
const Codec q5k = {8, "q5k", "Q5_K", 256, 176,
    [](Enc &c, const u8 *in, u64 n, u32) { codeQ45<5>(c, in, nullptr, n); },
    [](Dec &c, u8 *out, u64 n, u32) { codeQ45<5>(c, nullptr, out, n); }};
static u32 clampRow(u32 row) { return std::min(row, 1u << 16); }   // only sizes the column table
const Codec q6k = {9, "q6k", "Q6_K", 256, 210,
    [](Enc &c, const u8 *in, u64 n, u32 row) { codeQ6(c, in, nullptr, n, clampRow(row)); },
    [](Dec &c, u8 *out, u64 n, u32 row) { codeQ6(c, nullptr, out, n, clampRow(row)); }};
RegisterCodec reg4(q4k), reg5(q5k), reg6(q6k);

}  // namespace
