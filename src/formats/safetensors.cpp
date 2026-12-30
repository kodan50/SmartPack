// safetensors: an 8-byte header length, a JSON table of tensors, then the data.
//   {"name": {"dtype": "F16", "shape": [4, 8], "data_offsets": [0, 64]}, "__metadata__": {...}}
// The dtype names are used unchanged as codec type names.
#include "module.hpp"

namespace {

const u64 MAX_HEADER = 256 << 20;

// Just enough JSON to read the table. Anything unexpected throws.
struct Json {
    const u8 *p, *end;
    char peek() {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
        if (p >= end) fail("bad header");
        return (char)*p;
    }
    bool take(char c) { if (peek() != c) return false; p++; return true; }
    void want(char c) { if (!take(c)) fail("bad header"); }
    // escapes are kept as written: only plain ASCII keys and type names are compared
    string str() {
        want('"'); const u8 *from = p;
        while (p < end && *p != '"') p += *p == '\\' ? 2 : 1;
        if (p >= end) fail("bad header");
        return string((const char *)from, p++ - from);
    }
    u64 num() {
        u64 v = 0; char c = peek();
        if (c < '0' || c > '9') fail("bad header");
        while (p < end && *p >= '0' && *p <= '9') {
            if (v > (~0ull - 9) / 10) fail("bad header");
            v = v * 10 + (*p++ - '0');
        }
        return v;
    }
    // f is called once per member and must consume its value
    template <class F> void object(F f) {
        want('{'); if (take('}')) return;
        do { string k = str(); want(':'); f(k); } while (take(','));
        want('}');
    }
    template <class F> void array(F f) {
        want('['); if (take(']')) return;
        do f(); while (take(','));
        want(']');
    }
    void skip(int depth = 0) {
        if (depth > 32) fail("bad header");
        char c = peek();
        if (c == '"') str();
        else if (c == '{') object([&](const string &) { skip(depth + 1); });
        else if (c == '[') array([&] { skip(depth + 1); });
        else {                                          // number, true, false, null
            const u8 *from = p;
            while (p < end && *p && strchr("+-.0123456789eEaflnrstu", *p)) p++;
            if (p == from) fail("bad header");
        }
    }
};

bool detect(const u8 *p, u64 n) {
    if (n < 10) return false;
    u64 len; memcpy(&len, p, 8);
    return len >= 2 && len <= n - 8 && len <= MAX_HEADER && p[8] == '{';
}

bool parse(const u8 *p, u64 n, vector<Tensor> &out) {
    u64 len; memcpy(&len, p, 8);
    u64 base = 8 + len;
    Json j{p + 8, p + base};
    j.object([&](const string &name) {
        if (name == "__metadata__") { j.skip(); return; }
        Tensor t{"", 0, 0, 1, name};
        int found = 0;
        j.object([&](const string &key) {
            if (key == "dtype") { t.dtype = j.str(); found |= 1; }
            else if (key == "shape") { j.array([&] { t.row = j.num(); }); found |= 2; }
            else if (key == "data_offsets") {
                u64 v[2] = {0, 0}; int k = 0;
                j.array([&] { u64 x = j.num(); if (k < 2) v[k] = x; k++; });
                if (k != 2 || v[1] < v[0] || v[1] > n - base) fail("bad header");
                t.off = base + v[0]; t.len = v[1] - v[0]; found |= 4;
            } else j.skip();
        });
        if (found != 7) fail("bad header");
        out.push_back(t);
    });
    while (j.p < j.end) if (*j.p++ != ' ') return false;       // padding only
    return true;
}

const Format format = {"safetensors", detect, parse};
RegisterFormat reg(format);

}  // namespace
