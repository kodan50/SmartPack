// BF16, F16, F32: sign+exponent are modelled, random mantissa bits cost little.
// Codec ID 4 (an earlier F16 that did not model the lowest bits) is retired.
#include "module.hpp"

// Floats: `top` = sign+leading bits (modelled by column), the rest is mostly noise.
template <class C> static void codeFloat(C &c, const u8 *in, u8 *out, u64 n, u32 width, int bytes, int ebits, u32 rowlen) {
    u64 count = n / bytes; if (!rowlen || rowlen > (1u << 22)) rowlen = 1;
    int rest = width - 1 - ebits;                    // mantissa bits
    int mm = rest < 7 ? rest : 7;                    // leading mantissa bits worth modelling
    int tail = rest - mm;
    vector<u16> col(rowlen, 0);
    vector<Prob> ex((size_t)64 << ebits, P0), mt((size_t)(1 << ebits) << mm, P0), tl(tail ? 4 * 256 : 0, P0);
    Prob sg[2] = {P0, P0}; int prevs = 0; u32 prev = 0;
    u32 j = 0;                                       // k % rowlen, without dividing
    for (u64 k = 0; k < count; k++) {
        u32 v = 0; if (in) memcpy(&v, in + k * bytes, bytes);
        u32 s = c.bit(sg[prevs], v >> (width - 1) & 1); prevs = s;
        u32 ctx = col[j] ? col[j] : prev * 16;       // column's typical exponent, in 1/16
        u32 center = (1u << (ebits - 1)) - 1;
        int q = (int)(ctx / 4) - (int)(center * 4) + 52; q = q < 0 ? 0 : q > 63 ? 63 : q;
        u32 e = tree(c, &ex[(size_t)q << ebits], ebits, v >> rest & ((1u << ebits) - 1));
        u32 m = tree(c, &mt[(size_t)e << mm], mm, v >> tail & ((1u << mm) - 1));
        u32 t = 0, left = tail, at = 0;
        while (left) {
            int step = left > 8 ? 8 : left; left -= step;
            u32 part = v >> left & ((1u << step) - 1);
            // lowest bits can be non-random (converted from a narrower type, or rounded)
            part = tree(c, &tl[(at & 3) * 256], step, part);
            t = t << step | part; at++;
        }
        v = s << (width - 1) | e << rest | m << tail | t;
        if (out) memcpy(out + k * bytes, &v, bytes);
        col[j] = col[j] ? (u16)((col[j] * 7 + e * 16 + 4) / 8) : (u16)(e * 16);
        prev = e;
        if (++j == rowlen) j = 0;
    }
    for (u64 i = count * bytes; i < n; i++) { u32 v = c.raw(in ? in[i] : 0, 8); if (out) out[i] = v; }
}

static const Codec bf16 = {3, "bf16", "BF16", 1, 2,
    [](Enc &c, const u8 *in, u64 n, u32 row) { codeFloat(c, in, nullptr, n, 16, 2, 8, row); },
    [](Dec &c, u8 *out, u64 n, u32 row) { codeFloat(c, nullptr, out, n, 16, 2, 8, row); }};
static RegisterCodec reg_bf16(bf16);

static const Codec f16 = {6, "f16", "F16", 1, 2,
    [](Enc &c, const u8 *in, u64 n, u32 row) { codeFloat(c, in, nullptr, n, 16, 2, 5, row); },
    [](Dec &c, u8 *out, u64 n, u32 row) { codeFloat(c, nullptr, out, n, 16, 2, 5, row); }};
static RegisterCodec reg_f16(f16);

static const Codec f32 = {5, "f32", "F32", 1, 4,
    [](Enc &c, const u8 *in, u64 n, u32 row) { codeFloat(c, in, nullptr, n, 32, 4, 8, row); },
    [](Dec &c, u8 *out, u64 n, u32 row) { codeFloat(c, nullptr, out, n, 32, 4, 8, row); }};
static RegisterCodec reg_f32(f32);
