// tensorpack: lossless compressor for files made of numeric tensors (model files).
// Build: compile.sh (this file plus every .cpp in formats/ and codecs/)
//
// This is the engine: archive layout, duplicate detection, threads, checksums.
//   formats/  recognise a file and locate its tensors
//   codecs/   compress one number type
// Identical tensors (within or across files) are stored once. Data no codec knows
// gets a generic byte model; chunks that do not shrink are stored raw.
// Integer arithmetic only, so archives decode identically on any little-endian CPU.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <condition_variable>
#include <future>
#include <mutex>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include "module.hpp"
#include "platform.hpp"
#include "pool.hpp"
#include "repeats.hpp"
#include "sha256.hpp"

static const Codec *codecById(u8 id) {
    for (auto *c : codecs()) if (c->id == id) return c;
    return nullptr;
}
static const RefCodec *refById(u8 id) {
    for (auto *c : refCodecs()) if (c->id == id) return c;
    return nullptr;
}
static const Codec *codecFor(const string &dtype) {
    for (auto *c : codecs()) if (*c->dtype && dtype == c->dtype) return c;
    return nullptr;
}

// ---------------------------------------------------------------- describing a file
static const u32 MAX_ROW = 1u << 28;        // in codec units
struct Span { u64 off, len; const Codec *codec; u32 row; string name; };
struct Layout {
    const Format *format = nullptr;
    bool ok = false;              // the format's parser understood it and the tensors are sane
    vector<Tensor> tensors;
    vector<Span> spans;           // tensors that have a codec, in file order
};

static Layout describe(const u8 *p, u64 n) {
    Layout l;
    for (auto *f : formats()) if (f->detect(p, n)) { l.format = f; break; }
    if (!l.format) return l;
    try {
        if (!l.format->parse(p, n, l.tensors)) return l;
    } catch (std::exception &) { return l; }
    for (auto &t : l.tensors) {
        const Codec *c = codecFor(t.dtype);
        if (!c) continue;                               // falls into the generic gaps
        if (t.off > n || t.len > n - t.off) { l.spans.clear(); return l; }
        u64 row = t.row / c->elems;                     // an implausible row length counts as unknown
        if (t.len) l.spans.push_back({t.off, t.len, c, row > MAX_ROW ? 0 : (u32)row, t.name});
    }
    std::sort(l.spans.begin(), l.spans.end(), [](const Span &a, const Span &b) { return a.off < b.off; });
    for (size_t i = 1; i < l.spans.size(); i++)
        if (l.spans[i-1].off + l.spans[i-1].len > l.spans[i].off) { l.spans.clear(); return l; }
    l.ok = true;
    return l;
}

// rfile, roff: where the hint is, for a hinted codec (always in an earlier file)
struct Chunk { u32 file; u64 off, len; u8 kind; u32 row; u64 at, clen; u32 rfile; u64 roff; };
struct Dup { u32 file; u64 off, len; u32 src; u64 soff; };
static const char MAGIC[8] = {'T','P','A','K','0','0','0','2'};
static const u64 CHUNK = 16 << 20;

static size_t trial(const RefCodec *c, const u8 *p, const u8 *ref, u64 n, u32 row) {
    Enc e; c->encode(e, p, ref, n, row); e.finish(); return e.out.size();
}
static size_t trial(const Codec *c, const u8 *p, u64 n, u32 row) {
    Enc e; c->encode(e, p, n, row); e.finish(); return e.out.size();
}
// The hinted codec that does best on the start of this piece, or null if none beats
// the plain one. `size` receives the best size for the sample.
static const RefCodec *bestHint(const Codec *plain, const u8 *p, const u8 *ref, u64 n, u32 row, size_t &size) {
    const RefCodec *best = nullptr;
    size = trial(plain, p, n, row);
    for (auto *r : refCodecs()) {
        if (strcmp(r->dtype, plain->dtype)) continue;
        size_t k = trial(r, p, ref, n, row);
        if (k < size) size = k, best = r;
    }
    return best;
}

// ref: the hint for this chunk, or null
static vector<u8> encodeChunk(const u8 *p, const u8 *ref, Chunk &c) {
    const RefCodec *hint = nullptr;
    if (ref) { size_t unused; hint = bestHint(codecById(c.kind), p, ref, std::min<u64>(c.len, 256 << 10), c.row, unused); }
    Enc e; e.out.reserve(c.len + 64);
    if (hint) { c.kind = hint->id; hint->encode(e, p, ref, c.len, c.row); }
    else { c.rfile = 0; c.roff = 0; codecById(c.kind)->encode(e, p, c.len, c.row); }
    e.finish();
    if (e.out.size() >= c.len) { c.kind = RAW_ID; return vector<u8>(p, p + c.len); }
    return std::move(e.out);
}

template <class T> static void put(string &s, T v) { s.append((const char *)&v, sizeof v); }

static void writeAll(FILE *f, const void *p, size_t n) { if (n && fwrite(p, 1, n, f) != n) fail("write failed (disk full?)"); }

static vector<Map *> pointers(const vector<std::unique_ptr<Map>> &maps) {
    vector<Map *> v;
    for (auto &m : maps) v.push_back(m.get());
    return v;
}

static bool safeName(const string &s) {
    fs::path p = P(s);
    if (s.empty() || p.is_absolute() || s.find('\0') != string::npos) return false;
    for (auto &part : p) if (part == ".." || part == "." || part.empty()) return false;
    return true;
}

// Hashes files in the background as the encoder finishes their data, so no second
// pass over everything is needed afterwards. Ranges of one file arrive in order.
// Files given as null are not checksummed; finish() gives "" for them.
static const u64 CHUNK_STEP = 16 << 20;
class FileHasher {
public:
    explicit FileHasher(const vector<Map *> &m) : maps(m), state(m.size()), pos(m.size(), 0), worker([this] { run(); }) {}
    ~FileHasher() { stop(); }
    // the file's bytes up to `end` are final
    void upto(u32 file, u64 end) { { std::lock_guard<std::mutex> g(mu); todo.push_back({file, end}); } cv.notify_one(); }
    vector<string> finish() {
        stop();
        vector<string> out;
        for (size_t f = 0; f < maps.size(); f++) {
            if (!maps[f]) { out.emplace_back(); continue; }
            if (pos[f] != maps[f]->n) fail("internal error: file not fully checksummed");
            out.push_back(state[f].finish());
        }
        return out;
    }
private:
    void stop() { { std::lock_guard<std::mutex> g(mu); quit = true; } cv.notify_one(); if (worker.joinable()) worker.join(); }
    void run() {
        for (;;) {
            std::pair<u32, u64> t;
            { std::unique_lock<std::mutex> g(mu); cv.wait(g, [&] { return quit || !todo.empty(); });
              if (todo.empty()) return;
              t = todo.front(); todo.pop_front(); }
            while (t.second > pos[t.first]) {
                u64 k = std::min<u64>(CHUNK_STEP, t.second - pos[t.first]);
                state[t.first].update(maps[t.first]->p + pos[t.first], k);
                maps[t.first]->release(pos[t.first], k); pos[t.first] += k;
            }
        }
    }
    const vector<Map *> maps;
    vector<Sha> state; vector<u64> pos;
    std::mutex mu; std::condition_variable cv; std::deque<std::pair<u32, u64>> todo; bool quit = false;
    std::thread worker;           // last: starts running once everything above exists
};

#include "notes.hpp"

// Files to pack as (path on disk, name stored in the archive). base_dir: if set,
// inputs are relative to it and keep that relative path inside the archive.
typedef vector<std::pair<string, string>> FileList;

// ---------------------------------------------------------------- related models
// Which file should be the hint for which: files that hold weights of the same name
// and size are sampled both ways round, and a tree is grown from the best root, so
// every hint comes from a file earlier in `order`.
struct Relatives {
    vector<u32> order;              // file numbers, hints before the files that use them
    vector<int> parent;             // per file: the file it takes hints from, or -1
};
static const u64 MIN_SHARED = 1 << 20;

static std::map<std::pair<string, u64>, const Span *> byName(const vector<Span> &spans) {
    std::map<std::pair<string, u64>, const Span *> m;
    for (auto &s : spans)
        if (!s.name.empty() && s.len >= 4096)
            for (auto *r : refCodecs())
                if (!strcmp(r->dtype, s.codec->dtype)) { m[{s.name, s.len}] = &s; break; }
    return m;
}

static Relatives relate(const vector<std::unique_ptr<Map>> &maps, const vector<vector<Span>> &spans, unsigned threads) {
    const u32 n = (u32)maps.size();
    vector<std::map<std::pair<string, u64>, const Span *>> names;
    for (u32 i = 0; i < n; i++) names.push_back(byName(spans[i]));
    // gain[a][b]: bytes expected to be saved on b by taking hints from a
    vector<vector<double>> gain(n, vector<double>(n, 0));
    {
        Pool pool(threads);
        vector<std::pair<std::pair<u32, u32>, std::future<double>>> jobs;
        for (u32 a = 0; a < n; a++)
            for (u32 b = 0; b < n; b++) {
                if (a == b) continue;
                vector<std::pair<const Span *, const Span *>> both;
                u64 shared = 0;
                for (auto &e : names[b]) {
                    auto it = names[a].find(e.first);
                    if (it != names[a].end() && it->second->codec == e.second->codec) both.push_back({it->second, e.second}), shared += e.second->len;
                }
                if (shared < MIN_SHARED) continue;
                const u8 *pa = maps[a]->p, *pb = maps[b]->p;
                jobs.emplace_back(std::make_pair(a, b), pool.submit([both, shared, pa, pb]() -> double {
                    u64 plain = 0, hinted = 0;
                    const size_t picks = std::min<size_t>(both.size(), 24);
                    for (size_t k = 0; k < picks; k++) {
                        auto &t = both[k * both.size() / picks];
                        u64 take = std::min<u64>(t.second->len, 32 << 10) & ~1ull, at = (t.second->len - take) / 2 & ~1ull;
                        const u8 *p = pb + t.second->off + at, *ref = pa + t.first->off + at;
                        if (!memcmp(p, ref, take)) continue;        // identical data is stored once anyway
                        size_t best;
                        plain += trial(t.second->codec, p, take, t.second->row);
                        bestHint(t.second->codec, p, ref, take, t.second->row, best);
                        hinted += best;
                    }
                    return plain ? (double)shared * (1.0 - (double)hinted / plain) : 0.0;
                }));
            }
        for (auto &j : jobs) gain[j.first.first][j.first.second] = j.second.get();
    }
    Relatives rel;
    rel.parent.assign(n, -1);
    vector<bool> placed(n, false);
    auto worth = [&](u32 a, u32 b) { return gain[a][b] > 0.01 * maps[b]->n; };
    for (;;) {
        // the next hint-taker: the best saving from a file already placed
        int from = -1, to = -1; double most = 0;
        for (u32 a = 0; a < n; a++)
            for (u32 b = 0; b < n; b++)
                if (placed[a] && !placed[b] && worth(a, b) && gain[a][b] > most) most = gain[a][b], from = a, to = b;
        if (to < 0) {                                   // nothing related left: start a new tree
            double score = -1;
            for (u32 a = 0; a < n; a++) {
                if (placed[a]) continue;
                double sum = 0;
                for (u32 b = 0; b < n; b++) if (!placed[b] && worth(a, b)) sum += gain[a][b];
                if (sum > score) score = sum, to = a;
            }
            if (to < 0) break;
        }
        rel.parent[to] = from; placed[to] = true; rel.order.push_back(to);
    }
    return rel;
}
static FileList gather(const vector<string> &inputs, const string &base_dir) {
    FileList files;
    for (auto &in : inputs) {
        if (!base_dir.empty()) {
            files.push_back({U(P(base_dir) / P(in)), G(P(in))});
            if (!safeName(files.back().second)) fail("with -C, inputs must be plain relative paths: " + in);
            continue;
        }
        fs::path root = P(in).lexically_normal();
        if (root.filename().empty()) root = root.parent_path();
        if (fs::is_directory(root)) {
            fs::path base = fs::absolute(root).lexically_normal();
            vector<fs::path> found;
            for (auto &d : fs::recursive_directory_iterator(root))
                if (d.is_regular_file() && !d.is_symlink()) found.push_back(d.path());
            std::sort(found.begin(), found.end());
            for (auto &f : found) files.push_back({U(f), G(base.filename() / f.lexically_relative(root))});
        } else files.push_back({U(root), U(root.filename())});
    }
    return files;
}

// stdin: pairs of NUL-terminated strings, a path on disk then the name to store it under
static FileList listFromStdin() {
    string all; char buf[1 << 16]; size_t k;
    while ((k = fread(buf, 1, sizeof buf, stdin)) > 0) all.append(buf, k);
    vector<string> parts; size_t from = 0;
    while (from < all.size()) {
        size_t to = all.find('\0', from);
        if (to == string::npos) fail("the file list must end with a NUL");
        parts.push_back(all.substr(from, to - from)); from = to + 1;
    }
    if (parts.size() % 2) fail("the file list must hold pairs of paths and names");
    FileList files;
    for (size_t i = 0; i < parts.size(); i += 2) {
        if (!safeName(parts[i + 1])) fail("not a plain relative name: " + parts[i + 1]);
        files.push_back({parts[i], parts[i + 1]});
    }
    return files;
}

static void pack(const string &arc, const FileList &inputs, unsigned threads) {
    if (fs::exists(P(arc))) fail(arc + " already exists");
    if (inputs.empty()) fail("nothing to pack");
    std::map<string, int> names;
    for (auto &f : inputs) if (names[f.second]++) fail("two inputs would have the same name: " + f.second);
    FileList files = inputs;

    vector<std::unique_ptr<Map>> maps;
    vector<vector<Span>> spans(files.size());
    for (u32 i = 0; i < files.size(); i++) {
        maps.emplace_back(new Map(files[i].first));
        maps[i]->advise(true);                                              // planning touches little; no read-ahead
        spans[i] = describe(maps[i]->p, maps[i]->n).spans;
    }
    // Related models: put each hint before the files that use it.
    Relatives rel = relate(maps, spans, threads);
    vector<u32> place(files.size());                        // old file number -> new
    {
        FileList f2; vector<std::unique_ptr<Map>> m2; vector<vector<Span>> s2;
        for (u32 i : rel.order) {
            place[i] = (u32)f2.size();
            f2.push_back(files[i]); m2.push_back(std::move(maps[i])); s2.push_back(std::move(spans[i]));
        }
        files.swap(f2); maps.swap(m2); spans.swap(s2);
    }
    vector<int> parent(files.size(), -1);
    for (u32 i = 0; i < rel.order.size(); i++) if (rel.parent[rel.order[i]] >= 0) parent[i] = (int)place[rel.parent[rel.order[i]]];
    // Duplicates: tensors of equal length whose first and last 4 KB match are candidates;
    // only those are read and hashed in full. Everything else cannot be a duplicate.
    struct Cand { u32 file; u64 off, len; string sha; bool dup = false; };
    vector<Cand> cands;
    std::map<std::pair<u64, string>, vector<size_t>> groups;
    for (u32 i = 0; i < files.size(); i++)
        for (auto &s : spans[i]) {
            if (s.len < 4096) continue;
            const u8 *p = maps[i]->p + s.off;
            Sha f; f.update(p, 4096); f.update(p + s.len - 4096, 4096);
            groups[{s.len, f.finish()}].push_back(cands.size());
            cands.push_back({i, s.off, s.len, "", false});
        }
    {
        vector<size_t> todo;
        for (auto &g : groups) if (g.second.size() > 1) todo.insert(todo.end(), g.second.begin(), g.second.end());
        std::sort(todo.begin(), todo.end());
        Pool pool(threads);
        vector<std::future<void>> w;
        for (size_t k : todo) {
            Cand &c = cands[k]; const u8 *p = maps[c.file]->p + c.off;
            Map *m = maps[c.file].get();
            w.push_back(pool.submit([&c, p, m] {
                Sha s;
                for (u64 k = 0; k < c.len; k += CHUNK_STEP) {
                    u64 n = std::min<u64>(CHUNK_STEP, c.len - k);
                    s.update(p + k, n); m->release(c.off + k, n);
                }
                c.sha = s.finish();
            }));
        }
        for (auto &f : w) f.get();
    }
    vector<Dup> dups;
    std::map<std::pair<u64, string>, std::pair<u32, u64>> seen;   // (len, sha) -> first copy
    for (auto &c : cands) {
        if (c.sha.empty()) continue;                              // no other tensor like it
        auto key = std::make_pair(c.len, c.sha);
        auto it = seen.find(key);
        if (it != seen.end()) { c.dup = true; dups.push_back({c.file, c.off, c.len, it->second.first, it->second.second}); }
        else seen[key] = {c.file, c.off};
    }
    std::map<std::pair<u32, u64>, std::pair<u32, u64>> copies;
    for (auto &d : dups) copies[{d.file, d.off}] = {d.src, d.soff};
    vector<Chunk> chunks;
    size_t ci = 0;
    for (u32 i = 0; i < files.size(); i++) {
        maps[i]->advise(false);
        u64 n = maps[i]->n, at = 0;
        std::map<std::pair<string, u64>, const Span *> hints;
        if (parent[i] >= 0) hints = byName(spans[parent[i]]);
        auto add = [&](u64 off, u64 len, const Codec *codec, u32 row, const Span *hint) {
            u64 rowbytes = (u64)row * codec->unit;      // split on whole rows where possible
            u64 step = rowbytes && rowbytes <= CHUNK ? CHUNK / rowbytes * rowbytes : CHUNK / codec->unit * codec->unit;
            u32 rfile = 0; u64 roff = 0;
            if (hint) {
                rfile = (u32)parent[i]; roff = hint->off;
                // a hint that is itself a copy is read from the first copy
                auto it = copies.find({rfile, roff});
                if (it != copies.end()) rfile = it->second.first, roff = it->second.second;
            }
            for (u64 k = 0; k < len; k += step)
                chunks.push_back({i, off + k, std::min(step, len - k), codec->id, row, 0, 0, rfile, hint ? roff + k : ~0ull});
        };
        const Codec *bytes = codecById(BYTES_ID);
        for (auto &s : spans[i]) {
            if (s.off > at) add(at, s.off - at, bytes, 0, nullptr);
            at = s.off + s.len;
            if (s.len >= 4096 && cands[ci++].dup) continue;
            const Span *hint = nullptr;
            auto it = hints.find({s.name, s.len});
            if (it != hints.end() && it->second->codec == s.codec) hint = it->second;
            add(s.off, s.len, s.codec, s.row, hint);
        }
        if (n > at) add(at, n - at, bytes, 0, nullptr);
    }

    string tmp = arc + ".partial";
    FILE *out = createNew(P(tmp));
    if (!out) fail("cannot create " + tmp + " (left over from an earlier run?)");
    try {
        writeAll(out, MAGIC, 8); u64 pos = 8, total = 0, done = 0;
        for (auto &m : maps) total += m->n;
        for (auto &d : dups) done += d.len;
        Pool pool(threads);
        const size_t window = (size_t)threads * 3;       // chunks started but not yet written
        std::deque<std::pair<size_t, std::future<vector<u8>>>> q; size_t next = 0;
        vector<size_t> last(files.size(), (size_t)-1);
        for (size_t k = 0; k < chunks.size(); k++) last[chunks[k].file] = k;
        FileHasher hasher(pointers(maps));
        TensorHasher noter(pointers(maps), spans);
        for (u32 f = 0; f < files.size(); f++) if (last[f] == (size_t)-1) hasher.upto(f, maps[f]->n), noter.upto(f, maps[f]->n);
        while (next < chunks.size() || !q.empty()) {
            while (next < chunks.size() && q.size() < window) {
                Chunk &c = chunks[next]; const u8 *p = maps[c.file]->p + c.off;
                const u8 *ref = c.roff == ~0ull ? nullptr : maps[c.rfile]->p + c.roff;
                Map *hm = ref ? maps[c.rfile].get() : nullptr; const u64 hoff = c.roff, hlen = c.len;
                q.emplace_back(next++, pool.submit([p, ref, &c, hm, hoff, hlen] {
                    auto out = encodeChunk(p, ref, c);
                    if (hm) hm->release(hoff, hlen);
                    return out;
                }));
            }
            size_t idx = q.front().first;
            vector<u8> data = q.front().second.get(); Chunk &c = chunks[idx]; q.pop_front();
            u32 shown = rel.order[c.file];                  // the number the caller knows it by
            const u64 final = idx == last[c.file] ? maps[c.file]->n : c.off + c.len;
            hasher.upto(c.file, final); noter.upto(c.file, final);
            c.at = pos; c.clen = data.size(); pos += data.size(); done += c.len;
            writeAll(out, data.data(), data.size());
            if (showProgress()) fprintf(stderr, "\r  packing %5.1f%%  ratio so far %5.1f%%  file %u at %llu ",
                                        100.0 * done / total, 100.0 * pos / done, shown, (unsigned long long)(c.off + c.len));
        }
        vector<string> sha = hasher.finish();
        const string notes = notesBlock(noter.finish());        // for adding files later (append.hpp)
        const NoteBlock block{pos, notes.size(), Sha::of((const u8 *)notes.data(), notes.size())};
        writeAll(out, notes.data(), notes.size()); pos += notes.size();
        string ix; put<u32>(ix, files.size());
        for (size_t i = 0; i < files.size(); i++) {
            put<u32>(ix, files[i].second.size()); ix += files[i].second; put<u64>(ix, maps[i]->n); ix += sha[i];
        }
        put<u64>(ix, chunks.size());
        for (auto &c : chunks) { put(ix, c.file); put(ix, c.off); put(ix, c.len); put(ix, c.kind); put(ix, c.row); put(ix, c.at); put(ix, c.clen); put(ix, c.rfile); put(ix, c.roff); }
        put<u64>(ix, dups.size());
        for (auto &d : dups) { put(ix, d.file); put(ix, d.off); put(ix, d.len); put(ix, d.src); put(ix, d.soff); }
        putNoteList(ix, {block});
        writeAll(out, ix.data(), ix.size());
        string tail; put<u64>(tail, pos); tail += Sha::of((const u8 *)ix.data(), ix.size()); tail.append(MAGIC, 8);
        writeAll(out, tail.data(), tail.size());
        if (!syncFile(out)) fail("write failed");
        fclose(out); out = nullptr;
        fs::rename(P(tmp), P(arc));
        u64 size = pos + ix.size() + tail.size(), dupb = 0;
        for (auto &d : dups) dupb += d.len;
        printf("%zu file(s), %llu -> %llu bytes (%.2f%%), saved %.2f GB, of which %.2f GB duplicate tensors\n",
               files.size(), (unsigned long long)total, (unsigned long long)size, 100.0 * size / std::max<u64>(total, 1),
               ((double)total - size) / 1e9, dupb / 1e9);
    } catch (...) { if (out) fclose(out); std::error_code ec; fs::remove(P(tmp), ec); throw; }
}

static void wholeArchive(const Map &file, u64 &start, u64 &size);      // append.hpp

// mode: 'x' extract, 't' test (decode to a scratch directory, check, delete), 'l' list
// the archive may be a slice [start, start+size) of a larger file (size 0 = to the end)
// only: for 'x', the names of the files to extract (empty = all)
static void unpack(const string &arc, const string &dest, char mode, unsigned threads, u64 start, u64 size, const vector<string> &only) {
    Map whole(arc);
    if (start > whole.n || size > whole.n - start) fail("slice is outside the file");
    if (!size) size = whole.n - start;
    wholeArchive(whole, start, size);
    struct { const u8 *p; u64 n; } a{whole.p + start, size};
    if (a.n < 56 || memcmp(a.p, MAGIC, 8) || memcmp(a.p + a.n - 8, MAGIC, 8)) fail("not a tensorpack archive, or truncated");
    u64 ixat; memcpy(&ixat, a.p + a.n - 48, 8);
    if (ixat < 8 || ixat > a.n - 48) fail("damaged archive");
    u64 ixlen = a.n - 48 - ixat;
    if (Sha::of(a.p + ixat, ixlen) != string((const char *)a.p + a.n - 40, 32)) fail("archive index is damaged");
    Reader r{a.p + ixat, ixlen};
    struct F { string name, sha; u64 size; };
    vector<F> files(0); u32 nf = r.get<u32>();
    for (u32 i = 0; i < nf; i++) {
        F f; f.name = r.str(r.get<u32>()); f.size = r.get<u64>(); f.sha = r.str(32);
        if (!safeName(f.name)) fail("unsafe file name in archive");
        files.push_back(f);
    }
    if (mode == 'l') {
        for (auto &f : files) {
            printf("%14llu  ", (unsigned long long)f.size);
            for (unsigned char ch : f.sha) printf("%02x", ch);
            printf("  %s\n", f.name.c_str());
        }
        return;
    }
    auto inside = [&](u32 f, u64 off, u64 len) { if (f >= files.size() || off > files[f].size || len > files[f].size - off) fail("damaged archive"); };
    vector<Chunk> chunks; u64 nc = r.get<u64>();
    for (u64 i = 0; i < nc; i++) {
        Chunk c; c.file = r.get<u32>(); c.off = r.get<u64>(); c.len = r.get<u64>(); c.kind = r.get<u8>();
        c.row = r.get<u32>(); c.at = r.get<u64>(); c.clen = r.get<u64>(); c.rfile = r.get<u32>(); c.roff = r.get<u64>();
        inside(c.file, c.off, c.len);
        if (c.at > ixat || c.clen > ixat - c.at || c.len > CHUNK || c.row > MAX_ROW || (c.kind == RAW_ID && c.len != c.clen)) fail("damaged archive");
        if (c.kind != RAW_ID && !codecById(c.kind) && !refById(c.kind)) fail("archive uses a codec this build does not have");
        if (refById(c.kind)) { if (c.rfile >= c.file) fail("damaged archive"); inside(c.rfile, c.roff, c.len); }
        chunks.push_back(c);
    }
    vector<Dup> dups; u64 nd = r.get<u64>();
    for (u64 i = 0; i < nd; i++) {
        Dup d; d.file = r.get<u32>(); d.off = r.get<u64>(); d.len = r.get<u64>(); d.src = r.get<u32>(); d.soff = r.get<u64>();
        inside(d.file, d.off, d.len); inside(d.src, d.soff, d.len); dups.push_back(d);
    }
    // Each file is checksummed while it is being written, which relies on the layout
    // tensorpack itself writes: chunks and duplicate regions in file order, none
    // overlapping, every duplicate copying from earlier data. Anything else is refused.
    std::stable_sort(dups.begin(), dups.end(), [](const Dup &x, const Dup &y) { return x.file != y.file ? x.file < y.file : x.off < y.off; });
    for (size_t k = 0; k < chunks.size(); k++)
        if (k && (chunks[k].file < chunks[k-1].file || (chunks[k].file == chunks[k-1].file && chunks[k].off < chunks[k-1].off + chunks[k-1].len))) fail("damaged archive");
    for (size_t k = 0, at = 0; k < dups.size(); k++) {
        const Dup &d = dups[k];
        if (k && d.file == dups[k-1].file && d.off < dups[k-1].off + dups[k-1].len) fail("damaged archive");
        if (!(d.src < d.file || (d.src == d.file && d.soff + d.len <= d.off))) fail("damaged archive");
        while (at < chunks.size() && (chunks[at].file < d.file || (chunks[at].file == d.file && chunks[at].off + chunks[at].len <= d.off))) at++;
        if (at < chunks.size() && chunks[at].file == d.file && chunks[at].off < d.off + d.len && d.len) fail("damaged archive");
    }

    // Which files to write, and which byte ranges of the others they borrow through
    // duplicates. A duplicate always copies from earlier data, so walking the
    // duplicates from last to first finds every range needed, however they chain.
    vector<bool> want(files.size(), only.empty());
    for (auto &name : only) {
        size_t k = 0;
        while (k < files.size() && files[k].name != name) k++;
        if (k == files.size()) fail("not in the archive: " + name);
        want[k] = true;
    }
#ifdef CHECK_WINDOWS_NAMES
    if (mode != 'l') {
        std::map<string, string> seen;                      // lower-case name -> name, for names Windows treats as one
        for (size_t k = 0; k < files.size(); k++) {
            if (!want[k]) continue;
            string why = windowsNameProblem(files[k].name);
            if (!why.empty()) fail("cannot be created on Windows: " + files[k].name + " (" + why + ")");
            auto clash = seen.emplace(lowerAscii(files[k].name), files[k].name);
            if (!clash.second && !getenv("SMARTPACK_CASE_SENSITIVE")) fail("names that Windows treats as one file: " + clash.first->second + " and " + files[k].name);
        }
    }
#endif
    vector<vector<std::pair<u64, u64>>> need(files.size());   // ranges [from, to) of files not wanted
    auto needed = [&](u32 f, u64 off, u64 len) {
        if (want[f]) return true;
        for (auto &r : need[f]) if (off < r.second && r.first < off + len) return true;
        return false;
    };
    {
        // duplicates and hints both read earlier data, so one walk from the end finds everything
        vector<Dup> reads = dups;
        for (auto &c : chunks) if (refById(c.kind)) reads.push_back({c.file, c.off, c.len, c.rfile, c.roff});
        std::sort(reads.begin(), reads.end(), [](const Dup &x, const Dup &y) { return x.file != y.file ? x.file < y.file : x.off < y.off; });
        for (size_t k = reads.size(); k-- > 0;) {
            const Dup &d = reads[k];
            if (d.len && needed(d.file, d.off, d.len) && !want[d.src]) need[d.src].push_back({d.soff, d.soff + d.len});
        }
    }
    if (!only.empty()) {
        vector<Chunk> c2; vector<Dup> d2;
        for (auto &c : chunks) if (needed(c.file, c.off, c.len)) c2.push_back(c);
        for (auto &d : dups) if (d.len && needed(d.file, d.off, d.len)) d2.push_back(d);
        chunks.swap(c2); dups.swap(d2);
    }

    fs::path root = P(dest), scratch;
    if (mode == 't') root = makeTempDir(P(arc).parent_path(), "tensorpack-test-");
    vector<fs::path> made;
    std::set<fs::path> madeDirs;                               // folders this run created; they go again if it fails
    vector<std::pair<fs::path, fs::path>> outputs;             // (partial, final) of each wanted file
    auto makeDirs = [&](const fs::path &dir) {
        for (fs::path d = dir; !d.empty() && !fs::exists(d); d = d.parent_path()) madeDirs.insert(d);
        fs::create_directories(dir);
    };
    auto cleanup = [&] {
        std::error_code ec;
        if (!scratch.empty()) fs::remove_all(scratch, ec);
        if (mode == 't') fs::remove_all(root, ec);
        else {
            for (auto &m : made) fs::remove(m, ec);
            for (auto d = madeDirs.rbegin(); d != madeDirs.rend(); ++d) fs::remove(*d, ec);     // inner folders first; only if empty
        }
    };
    try {
        vector<std::unique_ptr<Map>> maps(files.size());
        for (size_t k = 0; k < files.size(); k++) {
            if (!want[k]) continue;
            fs::path final = under(root, files[k].name), part = final; part += ".partial";
            if (fs::exists(final)) fail(U(final) + " already exists");
            if (final.has_parent_path()) makeDirs(final.parent_path());
            maps[k].reset(new Map(U(part), true, files[k].size)); made.push_back(part); outputs.push_back({part, final});
        }
        // files that are only borrowed from: sparse scratch copies holding just the ranges needed
        for (size_t k = 0; k < files.size(); k++) {
            if (want[k] || need[k].empty()) continue;
            if (scratch.empty()) {
                makeDirs(root);
                scratch = makeTempDir(root, ".tensorpack-borrow-");
            }
            maps[k].reset(new Map(U(scratch / std::to_string(k)), true, files[k].size, true));
        }
        vector<Map *> hashed(files.size(), nullptr);
        for (size_t k = 0; k < files.size(); k++) if (want[k]) hashed[k] = maps[k].get();
        FileHasher hasher(hashed);
        vector<size_t> last(files.size(), (size_t)-1);
        for (size_t k = 0; k < chunks.size(); k++) last[chunks[k].file] = k;
        size_t nextDup = 0;
        // copy the duplicates that lie wholly before (file, before)
        auto applyDups = [&](u32 file, u64 before) {
            while (nextDup < dups.size() && (dups[nextDup].file < file || (dups[nextDup].file == file && dups[nextDup].off + dups[nextDup].len <= before))) {
                const Dup &d = dups[nextDup++];
                for (u64 k = 0; k < d.len; k += CHUNK_STEP) {
                    u64 n = std::min<u64>(CHUNK_STEP, d.len - k);
                    memmove(maps[d.file]->p + d.off + k, maps[d.src]->p + d.soff + k, n);
                    maps[d.src]->release(d.soff + k, n);
                }
            }
        };
        Pool pool(threads);
        const size_t window = (size_t)threads * 3;
        std::deque<std::pair<size_t, std::future<void>>> q;
        auto settle = [&] {          // the oldest chunk is decoded: everything before it is final
            q.front().second.get(); size_t i = q.front().first; q.pop_front();
            const Chunk &c = chunks[i];
            bool end = i == last[c.file];
            applyDups(c.file, end ? ~0ull : c.off);
            if (want[c.file]) hasher.upto(c.file, end ? maps[c.file]->n : c.off + c.len);
        };
        for (size_t i = 0; i < chunks.size(); i++) {
            if (q.size() >= window) settle();
            Chunk c = chunks[i]; u8 *dst = maps[c.file]->p + c.off; const u8 *src = a.p + c.at;
            const RefCodec *hinted = refById(c.kind);
            const u8 *ref = nullptr;
            if (hinted) {                               // its hint must be decoded first
                while (!q.empty()) {
                    const Chunk &f = chunks[q.front().first];
                    if (f.file > c.rfile || (f.file == c.rfile && f.off >= c.roff + c.len)) break;
                    settle();
                }
                applyDups(c.rfile, c.roff + c.len);
                ref = maps[c.rfile]->p + c.roff;
            }
            Map *in = &whole, *hm = hinted ? maps[c.rfile].get() : nullptr;
            const u64 at = start + c.at;
            q.emplace_back(i, pool.submit([c, dst, src, ref, hinted, in, hm, at] {
                struct Done { Map *in, *hm; u64 at, clen, roff, len;
                    ~Done() { in->release(at, clen); if (hm) hm->release(roff, len); } }
                    done{in, hm, at, c.clen, c.roff, c.len};
                if (c.kind == RAW_ID) { memcpy(dst, src, c.len); return; }
                Dec d(src, c.clen);
                if (hinted) hinted->decode(d, dst, ref, c.len, c.row);
                else codecById(c.kind)->decode(d, dst, c.len, c.row);
            }));
            if (showProgress()) fprintf(stderr, "\r  decoding %5.1f%%  file %u at %llu ", 100.0 * (i + 1) / chunks.size(),
                                        c.file, (unsigned long long)(c.off + c.len));
        }
        while (!q.empty()) settle();
        applyDups((u32)-1, ~0ull);
        for (u32 f = 0; f < files.size(); f++) if (want[f] && last[f] == (size_t)-1) hasher.upto(f, maps[f]->n);
        vector<string> sha = hasher.finish();
        size_t count = 0;
        for (size_t k = 0; k < files.size(); k++) if (want[k]) { count++; if (sha[k] != files[k].sha) fail("checksum mismatch: " + files[k].name); }
        for (size_t k = 0; k < files.size(); k++)
            if (want[k]) maps[k]->flush(mode != 't');
        maps.clear();
        if (!scratch.empty()) { fs::remove_all(scratch); scratch.clear(); }
        if (mode == 'x') for (size_t i = 0; i < outputs.size(); i++) {
            fs::rename(outputs[i].first, outputs[i].second); made[i] = outputs[i].second;
        }
        if (mode == 't') cleanup();
        printf("OK: %zu file(s) match their SHA-256 checksums%s\n", count, mode == 't' ? " (test only, nothing kept)" : "");
    } catch (...) { cleanup(); throw; }
}

// say what a file is and how much of it has a codec
static void identify(const string &path) {
    Map m(path);
    Layout l = describe(m.p, m.n);
    printf("%s: %llu bytes\n", path.c_str(), (unsigned long long)m.n);
    if (!l.format) {
        printf("  format: not recognised\n  first bytes:");
        for (u64 i = 0; i < std::min<u64>(m.n, 16); i++) printf(" %02x", m.p[i]);
        printf("  |");
        for (u64 i = 0; i < std::min<u64>(m.n, 16); i++) putchar(m.p[i] >= 32 && m.p[i] < 127 ? m.p[i] : '.');
        printf("|\n");
        return;
    }
    if (!l.ok) { printf("  format: %s, but damaged or unsupported\n", l.format->name); return; }
    printf("  format: %s, %zu tensors\n", l.format->name, l.tensors.size());
    std::map<string, std::pair<u64, u64>> types;       // dtype -> (count, bytes)
    u64 inside = 0;
    for (auto &t : l.tensors) {
        string name;                                   // names come from the file: keep printable
        for (char ch : t.dtype.substr(0, 16)) name += ch >= 32 && ch < 127 ? ch : '?';
        types[name].first++; types[name].second += t.len; inside += t.len;
    }
    printf("  %-16s %8s %15s  %s\n", "type", "tensors", "bytes", "codec");
    for (auto &t : types) {
        const Codec *c = codecFor(t.first);
        printf("  %-16s %8llu %15llu  %s\n", t.first.c_str(), (unsigned long long)t.second.first,
               (unsigned long long)t.second.second, c ? c->name : "none (plain bytes)");
    }
    if (m.n >= inside) printf("  outside tensors: %llu bytes\n", (unsigned long long)(m.n - inside));
}

// NUL-separated paths on stdin; for each, one line: the format that should handle it, or "-"
static void probe() {
    string path; int ch;
    while ((ch = getchar()) != EOF) {
        if (ch) { path += (char)ch; continue; }
        Map m(path); Layout l = describe(m.p, m.n);
        puts(l.ok && !l.spans.empty() ? l.format->name : "-");
        path.clear();
    }
}

#include "append.hpp"
#include "plan.hpp"

int main(int argc, char **argv) {
    unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    binaryStdio();
    vector<string> a;
    try {
        a = commandLine(argc, argv);
        if (a.size() >= 2 && a[0] == "-j") { threads = std::max(1, std::stoi(a[1])); a.erase(a.begin(), a.begin() + 2); }
        u64 start = 0, size = 0;
        if (a.size() >= 3 && a[0] == "-s") { start = std::stoull(a[1]); size = std::stoull(a[2]); a.erase(a.begin(), a.begin() + 3); }
        string base;
        if (a.size() >= 2 && a[0] == "-C") { base = a[1]; a.erase(a.begin(), a.begin() + 2); }
        bool listed = false;
        if (!a.empty() && a[0] == "-I") { listed = true; a.erase(a.begin()); }
        if (listed && a.size() == 2 && a[0] == "c") pack(a[1], listFromStdin(), threads);
        else if (listed && a.size() == 3 && a[0] == "a") append(a[1], start, size, std::stoull(a[2]), listFromStdin(), threads);
        else if (a.size() >= 3 && a[0] == "c") pack(a[1], gather(vector<string>(a.begin() + 2, a.end()), base), threads);
        else if (a.size() >= 2 && a[0] == "x") unpack(a[1], a.size() >= 3 ? a[2] : ".", 'x', threads, start, size,
                                                     vector<string>(a.begin() + std::min<size_t>(3, a.size()), a.end()));
        else if (a.size() == 2 && (a[0] == "t" || a[0] == "l")) unpack(a[1], "", a[0][0], threads, start, size, {});
        else if (a.size() >= 2 && a[0] == "identify") for (size_t i = 1; i < a.size(); i++) identify(a[i]);
        else if (a.size() == 1 && a[0] == "probe") probe();
        else if (a.size() == 1 && (a[0] == "repeats" || a[0] == "plan")) {      // NUL-ended paths on stdin
            vector<string> paths; string path; int ch;
            while ((ch = getchar()) != EOF) { if (ch) path += (char)ch; else { paths.push_back(path); path.clear(); } }
            if (a[0] == "plan") planFiles(paths, threads); else findRepeats(paths);
        }
        else {
            fprintf(stderr, "usage: tensorpack [-j N] [-C BASE] c ARCHIVE FILE_OR_DIR...   compress\n"
                            "       tensorpack [-j N] -I c ARCHIVE               compress the files named on stdin\n"
                            "                                       (pairs of NUL-ended strings: path, stored name)\n"
                            "       tensorpack [-j N] -s OFFSET SIZE -I a ARCHIVE AT\n"
                            "                                       add the files named on stdin, writing from byte AT\n"
                            "                                       (OFFSET SIZE: the archive so far; 0 0 if none)\n"
                            "       tensorpack [-j N] x ARCHIVE [DEST_DIR [NAME...]]\n"
                            "                                       extract and verify (only NAME... if given)\n"
                            "       tensorpack [-j N] t ARCHIVE                  full decode test (needs free space)\n"
                            "       tensorpack l ARCHIVE                         list files\n"
                            "       tensorpack identify FILE...                report format and tensor types\n"
                            "       tensorpack plan                              compare the models named on stdin (NUL-ended paths)\n"
                            "x, t and l accept -s OFFSET SIZE to read an archive stored inside another file\n");
            return 2;
        }
    } catch (std::exception &e) { fprintf(stderr, "\nerror: %s\n", e.what()); return 1; }
    return 0;
}
