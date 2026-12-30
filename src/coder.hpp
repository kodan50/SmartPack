// Binary range coder shared by all codecs. Integer arithmetic only.
#pragma once
#include "common.hpp"

// A probability is a u32: high 16 bits = P(bit is 1), low bits = how often seen,
// so new contexts adapt fast and mature ones settle.
typedef u32 Prob;
const Prob P0 = 0x80000000u;
// Written without branches: the bits are often unpredictable, and a mispredicted
// branch costs more than computing both outcomes.
inline void adapt(Prob &p, int bit) {
    static const u8 RATE[16] = {2, 3, 4, 4, 4, 4, 5, 5, 5, 5, 7, 7, 7, 7, 7, 8};   // by how often seen
    u32 n = p & 15, v = p >> 16, r = RATE[n], m = 0u - (u32)(bit != 0);
    v += ((65535 - v) >> r) & m;
    v -= (v >> r) & ~m;
    p = v << 16 | (n + (n < 15));
}
struct Enc {
    vector<u8> out; u32 lo = 0, hi = 0xffffffffu;
    void shift() { while (!((lo ^ hi) & 0xff000000u)) { out.push_back(hi >> 24); lo <<= 8; hi = hi << 8 | 255; } }
    int bit(Prob &p, int b) {
        u32 mid = lo + (u32)(((u64)(hi - lo) * ((p >> 16) | 1)) >> 16);
        u32 m = 0u - (u32)(b != 0);
        hi = (mid & m) | (hi & ~m); lo = (lo & m) | ((mid + 1) & ~m);
        adapt(p, b); shift(); return b;
    }
    u32 raw(u32 v, int n) {
        for (int i = n - 1; i >= 0; i--) {
            u32 mid = lo + ((hi - lo) >> 1), m = 0u - (v >> i & 1);
            hi = (mid & m) | (hi & ~m); lo = (lo & m) | ((mid + 1) & ~m);
            shift();
        }
        return v;
    }
    void finish() { for (int i = 0; i < 4; i++) { out.push_back(lo >> 24); lo <<= 8; } }
};
struct Dec {
    const u8 *p, *end; u32 lo = 0, hi = 0xffffffffu, x = 0;
    Dec(const u8 *b, u64 n) : p(b), end(b + n) { for (int i = 0; i < 4; i++) x = x << 8 | next(); }
    u32 next() { return p < end ? *p++ : 0; }
    void shift() { while (!((lo ^ hi) & 0xff000000u)) { lo <<= 8; hi = hi << 8 | 255; x = x << 8 | next(); } }
    int bit(Prob &pr, int) {
        u32 mid = lo + (u32)(((u64)(hi - lo) * ((pr >> 16) | 1)) >> 16);
        int b = x <= mid; u32 m = 0u - (u32)b;
        hi = (mid & m) | (hi & ~m); lo = (lo & m) | ((mid + 1) & ~m);
        adapt(pr, b); shift(); return b;
    }
    u32 raw(u32, int n) {
        u32 v = 0;
        while (n--) {
            u32 mid = lo + ((hi - lo) >> 1);
            int b = x <= mid; u32 m = 0u - (u32)b;
            hi = (mid & m) | (hi & ~m); lo = (lo & m) | ((mid + 1) & ~m);
            v = v << 1 | b; shift();
        }
        return v;
    }
};
// code an n-bit symbol MSB first; t needs 1<<n entries. The same code encodes and decodes.
template <class C> inline u32 tree(C &c, Prob *t, int n, u32 v) {
    u32 m = 1;
    for (int i = n - 1; i >= 0; i--) m = m << 1 | c.bit(t[m], v >> i & 1);
    return m - (1u << n);
}

// Exact integer division by a small divisor using a multiplication: n / d for
// n < 2^20 and 1 <= d <= 255 gives the same result as the / operator.
struct Recip {
    u32 m[256];
    Recip() { m[0] = 0; for (u32 d = 1; d < 256; d++) m[d] = (u32)((1ull << 32) / d + 1); }
    u32 div(u32 n, u32 d) const { return (u32)((u64)n * m[d] >> 32); }
    // signed, rounding toward zero like /
    int sdiv(int n, u32 d) const { int q = (int)div((u32)(n < 0 ? -n : n), d); return n < 0 ? -q : q; }
};
inline const Recip &recip() { static const Recip r; return r; }
