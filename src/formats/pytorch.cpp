// PyTorch checkpoints (.pt, .pth, .ckpt) in the zip format torch.save has written
// since 1.6: a zip of stored (uncompressed) entries, "data.pkl" saying what each
// storage is, and one entry per storage holding its raw numbers.
//
// data.pkl is read by a small interpreter that builds only plain values: it never
// imports or runs anything named in the file. Everything is bounds-checked.
#include <map>
#include <set>
#include "module.hpp"

namespace {

const u64 MAX_PICKLE = 64 << 20;
const size_t MAX_STACK = 1 << 20;

struct Entry { string name; u64 data, size; };      // data: where the bytes start in the file

u64 u64at(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }
u32 u16at(const u8 *p) { return p[0] | p[1] << 8; }

// The stored entries of a zip file, from its central directory.
bool entries(const u8 *p, u64 n, vector<Entry> &out) {
    if (n < 22) return false;
    u64 at = n - 22, stop = n > 22 + 65535 ? n - 22 - 65535 : 0;
    while (memcmp(p + at, "PK\5\6", 4)) { if (at == stop) return false; at--; }
    Reader e{p + at + 10, n - at - 10};
    u64 count = e.get<u16>(), size = e.get<u32>(), start = e.get<u32>();
    if (count == 0xffff || size == 0xffffffffu || start == 0xffffffffu) {      // zip64
        if (at < 20 || memcmp(p + at - 20, "PK\6\7", 4)) return false;
        u64 z = u64at(p + at - 12);
        if (z > n || n - z < 56 || memcmp(p + z, "PK\6\6", 4)) return false;
        count = u64at(p + z + 32); size = u64at(p + z + 40); start = u64at(p + z + 48);
    }
    if (start > n || size > n - start || count > size / 46) return false;
    Reader c{p + start, size};
    for (u64 i = 0; i < count; i++) {
        if (c.str(4) != "PK\1\2") return false;
        c.str(6); u16 method = c.get<u16>(); c.str(8);
        u64 csize = c.get<u32>(), usize = c.get<u32>(); u32 nl = c.get<u16>(), xl = c.get<u16>(), cl = c.get<u16>();
        c.str(8); u64 header = c.get<u32>();
        string name = c.str(nl), extra = c.str(xl); c.str(cl);
        if (csize == 0xffffffffu || usize == 0xffffffffu || header == 0xffffffffu) {     // the real values are in the extra field
            Reader f{(const u8 *)extra.data(), extra.size()};
            while (f.n - f.at >= 4) {
                u16 id = f.get<u16>(), len = f.get<u16>();
                string body = f.str(len);
                if (id != 1) continue;
                Reader b{(const u8 *)body.data(), body.size()};
                if (usize == 0xffffffffu) usize = b.get<u64>();
                if (csize == 0xffffffffu) csize = b.get<u64>();
                if (header == 0xffffffffu) header = b.get<u64>();
            }
        }
        if (method != 0 || csize != usize) continue;                    // only stored entries can be read in place
        if (header > n || n - header < 30 || memcmp(p + header, "PK\3\4", 4)) return false;
        u64 data = header + 30 + u16at(p + header + 26) + u16at(p + header + 28);
        if (data > n || usize > n - data) return false;
        out.push_back({name, data, usize});
    }
    return true;
}

// ---- the pickle interpreter
struct Val {
    enum Kind { OTHER, STR, INT, GLOBAL, TUPLE, MARK } kind = OTHER;
    string s;               // a string, or the name of a global
    i64 i = 0;
    vector<Val> items;      // a tuple's members
};

struct Storage { string type, key; u64 numel; };

// The storages data.pkl declares. False if it does something this reader does not know.
bool storages(const u8 *p, u64 n, vector<Storage> &out) {
    Reader r{p, n};
    vector<Val> stack; std::map<u64, Val> memo; u64 memoNext = 0;
    auto push = [&](Val v) { if (stack.size() >= MAX_STACK) fail("pickle too deep"); stack.push_back(std::move(v)); };
    auto pop = [&]() { if (stack.empty()) fail("pickle underflow"); Val v = std::move(stack.back()); stack.pop_back(); return v; };
    auto mark = [&]() { size_t k = stack.size(); while (k && stack[k - 1].kind != Val::MARK) k--; if (!k) fail("no mark"); return k - 1; };
    auto popToMark = [&]() { size_t k = mark(); vector<Val> v(std::make_move_iterator(stack.begin() + k + 1), std::make_move_iterator(stack.end())); stack.resize(k); return v; };
    auto text = [&](u64 len) { Val v; v.kind = Val::STR; v.s = r.str(len); return v; };
    auto number = [&](i64 x) { Val v; v.kind = Val::INT; v.i = x; return v; };
    auto line = [&]() { string s; for (;;) { char c = r.get<char>(); if (c == '\n') return s; s += c; } };
    try {
        for (;;) {
            u8 op = r.get<u8>();
            switch (op) {
            case 0x80: r.get<u8>(); break;                                  // PROTO
            case 0x95: r.get<u64>(); break;                                 // FRAME
            case '.': return true;                                          // STOP
            case '(': { Val v; v.kind = Val::MARK; push(v); break; }
            case ')': { Val v; v.kind = Val::TUPLE; push(v); break; }
            case '}': case ']': case 0x8f: push(Val()); break;              // empty dict, list, set
            case 'N': case 0x88: case 0x89: push(Val()); break;
            case 't': { Val v; v.kind = Val::TUPLE; v.items = popToMark(); push(v); break; }
            case 0x85: case 0x86: case 0x87: {
                Val v; v.kind = Val::TUPLE; v.items.resize(op - 0x84);
                for (size_t k = v.items.size(); k--;) v.items[k] = pop();
                push(v); break; }
            case 'q': { Val v = stack.empty() ? Val() : stack.back(); memo[r.get<u8>()] = v; break; }
            case 'r': { Val v = stack.empty() ? Val() : stack.back(); memo[r.get<u32>()] = v; break; }
            case 0x94: { Val v = stack.empty() ? Val() : stack.back(); memo[memoNext++] = v; break; }
            case 'h': { auto it = memo.find(r.get<u8>()); if (it == memo.end()) fail("no memo"); push(it->second); break; }
            case 'j': { auto it = memo.find(r.get<u32>()); if (it == memo.end()) fail("no memo"); push(it->second); break; }
            case 'X': push(text(r.get<u32>())); break;                      // BINUNICODE
            case 0x8c: push(text(r.get<u8>())); break;                      // SHORT_BINUNICODE
            case 'U': push(text(r.get<u8>())); break;                       // SHORT_BINSTRING
            case 'T': push(text(r.get<u32>())); break;                      // BINSTRING
            case 'B': r.str(r.get<u32>()); push(Val()); break;              // BINBYTES
            case 'C': r.str(r.get<u8>()); push(Val()); break;
            case 0x8e: r.str(r.get<u64>()); push(Val()); break;
            case 'J': push(number(r.get<int32_t>())); break;
            case 'K': push(number(r.get<u8>())); break;
            case 'M': push(number(r.get<u16>())); break;
            case 0x8a: { u32 len = r.get<u8>(); string b = r.str(len); i64 x = 0;
                         for (size_t k = std::min<size_t>(len, 8); k--;) x = x << 8 | (u8)b[k];
                         push(len <= 7 ? number(x) : Val()); break; }
            case 'G': r.str(8); push(Val()); break;                         // BINFLOAT
            case 'c': { Val v; v.kind = Val::GLOBAL; line(); v.s = line(); push(v); break; }
            case 0x93: { Val name = pop(); pop(); Val v; v.kind = Val::GLOBAL; v.s = name.s; push(v); break; }
            case 'R': pop(); pop(); push(Val()); break;                     // REDUCE
            case 0x81: pop(); pop(); push(Val()); break;                    // NEWOBJ
            case 0x92: pop(); pop(); pop(); push(Val()); break;             // NEWOBJ_EX
            case 'b': pop(); break;                                         // BUILD
            case 's': pop(); pop(); break;                                  // SETITEM
            case 'a': pop(); break;                                         // APPEND
            case 'u': case 'e': case 0x90: popToMark(); break;              // SETITEMS, APPENDS, ADDITEMS
            case 'l': case 'd': case 0x91: popToMark(); push(Val()); break; // LIST, DICT, FROZENSET
            case '0': pop(); break;
            case '2': { Val v = stack.empty() ? Val() : stack.back(); push(v); break; }
            case 'Q': {                                                     // BINPERSID: a storage
                Val id = pop();
                if (id.kind == Val::TUPLE && id.items.size() >= 5 && id.items[0].s == "storage") {
                    const Val &key = id.items[2], &count = id.items[4];
                    if (key.kind == Val::STR && count.kind == Val::INT && count.i >= 0)
                        out.push_back({id.items[1].s, key.s, (u64)count.i});
                }
                push(Val()); break; }
            default: return false;
            }
        }
    } catch (std::exception &) { return false; }
}

bool detect(const u8 *p, u64 n) { return n >= 30 && !memcmp(p, "PK\3\4", 4); }

bool parse(const u8 *p, u64 n, vector<Tensor> &out) {
    vector<Entry> all;
    if (!entries(p, n, all)) return false;
    std::map<string, const Entry *> byName;
    const Entry *pickle = nullptr;
    for (auto &e : all) {
        byName[e.name] = &e;
        if (e.name.size() >= 8 && e.name.compare(e.name.size() - 8, 8, "data.pkl") == 0 && (e.name.size() == 8 || e.name[e.name.size() - 9] == '/')) pickle = &e;
    }
    if (!pickle || pickle->size > MAX_PICKLE) return false;
    string folder = pickle->name.substr(0, pickle->name.size() - 8);
    vector<Storage> found;
    if (!storages(p + pickle->data, pickle->size, found)) return false;
    std::set<string> seen;
    for (auto &s : found) {
        const char *dtype = s.type == "FloatStorage" ? "F32" : s.type == "HalfStorage" ? "F16" : s.type == "BFloat16Storage" ? "BF16" : nullptr;
        auto it = byName.find(folder + "data/" + s.key);
        if (!dtype || it == byName.end() || !seen.insert(s.key).second) continue;
        u64 width = dtype[1] == '3' ? 4 : 2;
        if (s.numel > it->second->size / width || s.numel * width != it->second->size) continue;
        out.push_back({dtype, it->second->data, it->second->size, 1, ""});
    }
    return true;
}

const Format format = {"pytorch", detect, parse};
RegisterFormat reg(format);

}  // namespace
