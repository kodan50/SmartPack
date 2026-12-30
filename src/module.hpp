// The two kinds of module. Each .cpp in formats/ and codecs/ registers itself;
// compile.sh builds every file in those folders, so adding one needs no other edit.
//
//   format: recognises a file by its contents and says where its tensors are
//   codec:  compresses one number type
#pragma once
#include <cstring>
#include "coder.hpp"

// ---------------------------------------------------------------- codecs
struct Codec {
    u8 id;                  // stored in archives: never reuse one, or change what it decodes
    const char *name;
    const char *dtype;      // the tensor type it handles; "" = plain bytes (fallback)
    u32 elems, unit;        // a row is made of units of `unit` bytes holding `elems` numbers
    // `row` is in units; 0 = unknown
    void (*encode)(Enc &, const u8 *in, u64 n, u32 row);
    void (*decode)(Dec &, u8 *out, u64 n, u32 row);
};
const u8 RAW_ID = 0;        // stored as is; built into the engine
const u8 BYTES_ID = 1;

inline vector<const Codec *> &codecs() { static vector<const Codec *> v; return v; }
struct RegisterCodec {
    RegisterCodec(const Codec &c) {
        for (auto *o : codecs()) if (o->id == c.id || (*c.dtype && !strcmp(o->dtype, c.dtype))) fail(string("two codecs clash: ") + o->name + " and " + c.name);
        if (c.id == RAW_ID || !c.elems || !c.unit) fail(string("bad codec: ") + c.name);
        codecs().push_back(&c);
    }
};

// Codecs that use a hint: another tensor of the same type and size, usually the same
// weight in a related model. The IDs share one number space with Codec's.
struct RefCodec {
    u8 id; const char *name; const char *dtype;
    void (*encode)(Enc &, const u8 *in, const u8 *ref, u64 n, u32 row);
    void (*decode)(Dec &, u8 *out, const u8 *ref, u64 n, u32 row);
};
inline vector<const RefCodec *> &refCodecs() { static vector<const RefCodec *> v; return v; }
struct RegisterRefCodec {
    RegisterRefCodec(const RefCodec &c) {
        for (auto *o : codecs()) if (o->id == c.id) fail(string("two codecs clash: ") + o->name + " and " + c.name);
        for (auto *o : refCodecs()) if (o->id == c.id) fail(string("two codecs clash: ") + o->name + " and " + c.name);
        if (c.id <= BYTES_ID) fail(string("bad codec: ") + c.name);
        refCodecs().push_back(&c);
    }
};

// ---------------------------------------------------------------- formats
struct Tensor {
    string dtype;           // type name as codecs know it, e.g. "F16", "Q8_0"
    u64 off, len;           // position in the file; the engine checks it is inside
    u64 row;                // numbers per row (the innermost dimension)
    string name;            // used to find the same weight in a related model
};
struct Format {
    const char *name;
    bool (*detect)(const u8 *p, u64 n);                          // by contents, never by name
    bool (*parse)(const u8 *p, u64 n, vector<Tensor> &out);      // false = damaged or unsupported
};
inline vector<const Format *> &formats() { static vector<const Format *> v; return v; }
struct RegisterFormat { RegisterFormat(const Format &f) { formats().push_back(&f); } };

// bounds-checked reading of untrusted data
struct Reader {
    const u8 *p; u64 n, at = 0;
    void need(u64 k) { if (k > n - at) fail("truncated or damaged file"); }
    template <class T> T get() { need(sizeof(T)); T v; memcpy(&v, p + at, sizeof(T)); at += sizeof(T); return v; }
    string str(u64 k) { need(k); string s((const char *)p + at, k); at += k; return s; }
};
