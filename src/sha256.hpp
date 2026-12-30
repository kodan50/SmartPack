// SHA-256, used for deduplication and for verifying every file.
// Can be fed in pieces (update, then finish) or used in one call (of).
#pragma once
#include <algorithm>
#include <cstring>
#include "common.hpp"

struct Sha {
    u32 h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    u8 buf[64]; u32 have = 0; u64 total = 0;

    static u32 ror(u32 x, int n) { return x >> n | x << (32 - n); }
    void block(const u8 *p) {
        static const u32 K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
        u32 w[64];
        for (int i = 0; i < 16; i++) w[i] = (u32)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8 | p[4*i+3];
        for (int i = 16; i < 64; i++)
            w[i] = w[i-16] + (ror(w[i-15],7) ^ ror(w[i-15],18) ^ (w[i-15] >> 3)) + w[i-7] + (ror(w[i-2],17) ^ ror(w[i-2],19) ^ (w[i-2] >> 10));
        u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        // eight rounds per pass with the roles of a..h rotated by renaming, so nothing is moved
#define SHA_ROUND(a, b, c, d, e, f, g, h, i) { \
            u32 t1 = h + (ror(e,6) ^ ror(e,11) ^ ror(e,25)) + (g ^ (e & (f ^ g))) + K[i] + w[i]; \
            u32 t2 = (ror(a,2) ^ ror(a,13) ^ ror(a,22)) + ((a & b) | (c & (a | b))); \
            d += t1; h = t1 + t2; }
        for (int i = 0; i < 64; i += 8) {
            SHA_ROUND(a, b, c, d, e, f, g, hh, i)
            SHA_ROUND(hh, a, b, c, d, e, f, g, i + 1)
            SHA_ROUND(g, hh, a, b, c, d, e, f, i + 2)
            SHA_ROUND(f, g, hh, a, b, c, d, e, i + 3)
            SHA_ROUND(e, f, g, hh, a, b, c, d, i + 4)
            SHA_ROUND(d, e, f, g, hh, a, b, c, i + 5)
            SHA_ROUND(c, d, e, f, g, hh, a, b, i + 6)
            SHA_ROUND(b, c, d, e, f, g, hh, a, i + 7)
        }
#undef SHA_ROUND
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void update(const u8 *p, u64 n) {
        total += n;
        if (have) {
            u64 k = std::min<u64>(64 - have, n);
            memcpy(buf + have, p, k); have += k; p += k; n -= k;
            if (have < 64) return;
            block(buf); have = 0;
        }
        for (; n >= 64; p += 64, n -= 64) block(p);
        if (n) { memcpy(buf, p, n); have = (u32)n; }
    }
    string finish() {
        u8 t[128] = {0}; u32 r = have, len = r + 9 > 64 ? 128 : 64;
        memcpy(t, buf, r);
        t[r] = 0x80;
        for (int k = 0; k < 8; k++) t[len-1-k] = (u8)((total * 8) >> (8 * k));
        block(t); if (len == 128) block(t + 64);
        string out(32, 0);
        for (int k = 0; k < 32; k++) out[k] = (char)(h[k/4] >> (24 - 8 * (k % 4)));
        return out;
    }
    static string of(const u8 *p, u64 n) { Sha s; s.update(p, n); return s.finish(); }
};
