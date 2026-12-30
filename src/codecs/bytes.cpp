// Generic bytes: order-1 context (good for headers, vocabularies, unknown types).
#include "module.hpp"

template <class C> static void codeBytes(C &c, const u8 *in, u8 *out, u64 n) {
    vector<Prob> t(256 * 256, P0); u32 prev = 0;
    for (u64 i = 0; i < n; i++) { prev = tree(c, &t[prev * 256], 8, in ? in[i] : 0); if (out) out[i] = prev; }
}

static const Codec codec = {BYTES_ID, "bytes", "", 1, 1,
    [](Enc &c, const u8 *in, u64 n, u32) { codeBytes(c, in, nullptr, n); },
    [](Dec &c, u8 *out, u64 n, u32) { codeBytes(c, nullptr, out, n); }};
static RegisterCodec reg(codec);
