// GGUF (llama.cpp, stable-diffusion.cpp). Starts with "GGUF".
#include "module.hpp"

namespace {

// ggml tensor types: name, numbers per block, bytes per block
struct Type { const char *name; u32 elems, bytes; };
const Type TYPES[] = {
    {"F32",1,4}, {"F16",1,2}, {"Q4_0",32,18}, {"Q4_1",32,20}, {nullptr,0,0}, {nullptr,0,0},
    {"Q5_0",32,22}, {"Q5_1",32,24}, {"Q8_0",32,34}, {"Q8_1",32,40}, {"Q2_K",256,84},
    {"Q3_K",256,110}, {"Q4_K",256,144}, {"Q5_K",256,176}, {"Q6_K",256,210}, {"Q8_K",256,292},
    {"IQ2_XXS",256,66}, {"IQ2_XS",256,74}, {"IQ3_XXS",256,98}, {"IQ1_S",256,56},
    {"IQ4_NL",32,18}, {"IQ3_S",256,114}, {"IQ2_S",256,82}, {"IQ4_XS",256,136}, {"I8",1,1},
    {"I16",1,2}, {"I32",1,4}, {"I64",1,8}, {"F64",1,8}, {"IQ1_M",256,56}, {"BF16",1,2}};

bool detect(const u8 *p, u64 n) { return n >= 4 && !memcmp(p, "GGUF", 4); }

bool parse(const u8 *p, u64 n, vector<Tensor> &out) {
    Reader r{p, n};
    r.str(4);
    if (r.get<u32>() < 2) return false;
    u64 nt = r.get<u64>(), nk = r.get<u64>(); u32 align = 32;
    static const int sz[13] = {1,1,2,2,4,4,4,1,0,0,8,8,8};      // metadata value sizes
    auto skipStr = [&] { r.str(r.get<u64>()); };
    for (u64 i = 0; i < nk; i++) {
        string key = r.str(r.get<u64>()); u32 t = r.get<u32>();
        if (t == 8) skipStr();
        else if (t == 9) {
            u32 et = r.get<u32>(); u64 c = r.get<u64>();
            if (et == 8) for (u64 k = 0; k < c; k++) skipStr();
            else { if (et > 12 || !sz[et] || c > n) return false; r.str(c * sz[et]); }
        } else {
            if (t > 12 || !sz[t]) return false;
            string v = r.str(sz[t]);
            if (key == "general.alignment" && t == 4) memcpy(&align, v.data(), 4);
        }
    }
    if (!align || nt > n) return false;
    struct T { u64 ne, row, off; u32 type; string name; };
    vector<T> ts;
    for (u64 i = 0; i < nt; i++) {
        string name = r.str(r.get<u64>()); u32 nd = r.get<u32>(); if (nd > 8) return false;
        u64 ne = 1, row = 1;
        for (u32 d = 0; d < nd; d++) { u64 x = r.get<u64>(); if (x && ne > n * 64 / x) return false; ne *= x; if (!d) row = x; }
        u32 type = r.get<u32>(); ts.push_back({ne, row, r.get<u64>(), type, name});
    }
    u64 base = (r.at + align - 1) / align * align;
    for (auto &t : ts) {
        if (t.type >= sizeof TYPES / sizeof *TYPES || !TYPES[t.type].name) continue;   // newer type: no codec
        const Type &k = TYPES[t.type];
        u64 off = base + t.off;
        if (off < base) return false;
        out.push_back({k.name, off, t.ne / k.elems * k.bytes, t.row, t.name});
    }
    return true;
}

const Format format = {"gguf", detect, parse};
RegisterFormat reg(format);

}  // namespace
