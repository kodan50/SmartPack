// Adding model files to an archive that already exists. Included by tensorpack.cpp.
//
// The new data goes after the old, as a new part: MORE, the distance back to the first byte
// of the archive, the new chunks, their notes, and an index of everything old and new. The
// old bytes, old indexes included, stay as they are. Offsets count from the first part.
#pragma once

static const char MORE[8] = {'T','P','A','K','M','O','R','E'};

// A slice that is a later part of an archive is widened to begin at the first part.
static void wholeArchive(const Map &file, u64 &start, u64 &size) {
    if (size < 16 || memcmp(file.p + start, MORE, 8)) return;
    u64 back; memcpy(&back, file.p + start + 8, 8);
    if (back > start) fail("damaged archive");
    start -= back; size += back;
}

static void seekTo(FILE *f, u64 at) {
#ifdef _WIN32
    if (_fseeki64(f, (long long)at, SEEK_SET)) fail("cannot seek in the archive");
#else
    if (fseeko(f, (off_t)at, SEEK_SET)) fail("cannot seek in the archive");
#endif
}
static FILE *openToChange(const string &path) {
#ifdef _WIN32
    return _wfopen(P(path).c_str(), L"r+b");
#else
    return fopen(path.c_str(), "r+b");
#endif
}

struct OldFile { string name, sha; u64 size; };
struct Index { vector<OldFile> files; vector<Chunk> chunks; vector<Dup> dups; vector<NoteBlock> notes; };

static Index readIndex(const u8 *p, u64 n) {
    if (n < 56 || memcmp(p, MAGIC, 8) || memcmp(p + n - 8, MAGIC, 8)) fail("not a tensorpack archive, or truncated");
    u64 at; memcpy(&at, p + n - 48, 8);
    if (at < 8 || at > n - 48) fail("damaged archive");
    if (Sha::of(p + at, n - 48 - at) != string((const char *)p + n - 40, 32)) fail("archive index is damaged");
    Reader r{p + at, n - 48 - at};
    Index ix;
    for (u32 k = r.get<u32>(); k--;) { OldFile f; f.name = r.str(r.get<u32>()); f.size = r.get<u64>(); f.sha = r.str(32); ix.files.push_back(f); }
    for (u64 k = r.get<u64>(); k--;) {
        Chunk c; c.file = r.get<u32>(); c.off = r.get<u64>(); c.len = r.get<u64>(); c.kind = r.get<u8>(); c.row = r.get<u32>();
        c.at = r.get<u64>(); c.clen = r.get<u64>(); c.rfile = r.get<u32>(); c.roff = r.get<u64>();
        if (c.file >= ix.files.size()) fail("damaged archive");
        ix.chunks.push_back(c);
    }
    for (u64 k = r.get<u64>(); k--;) {
        Dup d; d.file = r.get<u32>(); d.off = r.get<u64>(); d.len = r.get<u64>(); d.src = r.get<u32>(); d.soff = r.get<u64>();
        if (d.file >= ix.files.size() || d.src >= ix.files.size()) fail("damaged archive");
        ix.dups.push_back(d);
    }
    if (r.at < r.n) {
        if (r.str(8) != string(NOTES_MAGIC, 8)) fail("damaged archive");
        for (u32 k = r.get<u32>(); k--;) {
            NoteBlock b; b.at = r.get<u64>(); b.len = r.get<u64>(); b.sha = r.str(32);
            if (b.at > at || b.len > at - b.at) fail("damaged archive");
            ix.notes.push_back(b);
        }
    }
    return ix;
}

static vector<FileNotes> noteFiles(const vector<Map *> &maps, const vector<vector<Span>> &spans, unsigned threads) {
    vector<FileNotes> out(maps.size());
    Pool pool(threads); vector<std::future<void>> jobs;
    for (size_t f = 0; f < maps.size(); f++)
        jobs.push_back(pool.submit([&, f] {
            TensorHasher h({maps[f]}, {spans[f]}); h.upto(0, maps[f]->n); out[f] = std::move(h.finish()[0]);
        }));
    for (auto &j : jobs) j.get();
    return out;
}

// Bytes expected to be saved on b by taking hints from a, judged from the samples alone.
static double gainFrom(const FileNotes &a, const FileNotes &b) {
    std::map<std::pair<string, u64>, const Note *> named;
    for (auto &n : a) if (!n.name.empty()) named[{n.name, n.len}] = &n;
    u64 plain = 0, hinted = 0, shared = 0;
    for (auto &n : b) {
        auto it = named.find({n.name, n.len});
        if (it == named.end() || it->second->codec != n.codec || it->second->sha == n.sha || n.len < 4096) continue;
        const Codec *c = codecById(n.codec);
        if (!hintable(c)) continue;
        shared += n.len;
        const string &p = n.sample, &ref = it->second->sample;
        if (p.empty() || p.size() != ref.size()) continue;
        size_t best;
        plain += trial(c, (const u8 *)p.data(), p.size(), 0);
        bestHint(c, (const u8 *)p.data(), (const u8 *)ref.data(), p.size(), 0, best);
        hinted += best;
    }
    return plain && shared >= MIN_SHARED ? (double)shared * (1.0 - (double)hinted / plain) : 0.0;
}

// Which file each new one takes hints from (-1: none), and the order to write them in.
// Only files that take no hints themselves give any, so restoring a model decodes at most
// one other in full. Where a new file would serve the others better than what the archive
// has, it is written without hints and becomes one of those.
struct HintPlan { vector<u32> order; vector<int> base; };
static HintPlan planHints(const vector<FileNotes> &notes, u32 old, const vector<bool> &hinted, const vector<u64> &sizes, unsigned threads) {
    const u32 all = (u32)notes.size();
    vector<vector<double>> gain(all, vector<double>(all, 0));
    {
        Pool pool(threads); vector<std::pair<std::pair<u32, u32>, std::future<double>>> jobs;
        for (u32 a = 0; a < all; a++)
            for (u32 b = old; b < all; b++)
                if (a != b && !(a < old && hinted[a])) jobs.emplace_back(std::make_pair(a, b), pool.submit([&notes, a, b] { return gainFrom(notes[a], notes[b]); }));
        for (auto &j : jobs) { double g = j.second.get(); if (g > 0.01 * sizes[j.first.second]) gain[j.first.first][j.first.second] = g; }
    }
    HintPlan plan; plan.base.assign(all, -1);
    vector<double> have(all, 0);                        // the saving the best base so far gives each new file
    vector<bool> root(all, false);
    auto offer = [&](u32 a) { for (u32 b = old; b < all; b++) if (!root[b] && gain[a][b] > have[b]) have[b] = gain[a][b], plan.base[b] = (int)a; };
    for (u32 a = 0; a < old; a++) offer(a);
    for (;;) {
        int pick = -1; double most = 0;
        for (u32 a = old; a < all; a++) {
            if (root[a]) continue;
            double better = -have[a];                   // it would give up its own hint
            for (u32 b = old; b < all; b++) if (b != a && !root[b]) better += std::max(0.0, gain[a][b] - have[b]);
            if (better > most) most = better, pick = (int)a;
        }
        if (pick < 0) break;
        root[pick] = true; plan.base[pick] = -1; have[pick] = 0; plan.order.push_back((u32)pick);
        offer((u32)pick);
    }
    for (u32 b = old; b < all; b++) if (!root[b]) plan.order.push_back(b);
    return plan;
}

// arc: the file to add to. [start, start+size): its last part, or size 0 if it has none yet.
// to: where the new part begins; anything there or after it is overwritten.
static void append(const string &arc, u64 start, u64 size, u64 to, const FileList &inputs, unsigned threads) {
    if (inputs.empty()) fail("nothing to add");
    Map whole(arc);
    if (start > whole.n || size > whole.n - start || to < start + size) fail("slice is outside the file");
    const bool fresh = !size;
    if (fresh) start = to; else wholeArchive(whole, start, size);
    const u8 *base0 = whole.p + (fresh ? 0 : start);
    Index ix; if (!fresh) ix = readIndex(base0, size);
    const u32 old = (u32)ix.files.size();
    std::set<string> names; for (auto &f : ix.files) names.insert(f.name);
    for (auto &f : inputs) if (!names.insert(f.second).second) fail("already in the archive: " + f.second);
    vector<bool> hinted(old, false);
    for (auto &c : ix.chunks) if (refById(c.kind)) hinted[c.file] = true;

    fs::path scratch;
    struct Clean { fs::path &p; ~Clean() { std::error_code ec; if (!p.empty()) fs::remove_all(p, ec); } } clean{scratch};
    auto decode = [&](const vector<string> &only) {     // old files, into scratch
        if (scratch.empty()) scratch = makeTempDir(P(arc).parent_path(), ".tensorpack-add-");
        unpack(arc, U(scratch), 'x', threads, start, size, only);
    };

    vector<u64> sizes; for (auto &f : ix.files) sizes.push_back(f.size);
    vector<FileNotes> notes;
    for (auto &b : ix.notes) readNotes(base0, b, sizes, notes);
    vector<FileNotes> rebuilt;
    if (notes.size() < old) {                           // made before there were notes: decode it once to write them
        fprintf(stderr, "this archive has no notes yet; reading its models once to make them\n");
        u64 total = 0; for (u32 f = (u32)notes.size(); f < old; f++) total += sizes[f];
        const bool together = fs::space(fs::absolute(P(arc)).parent_path()).available > total + total / 10;
        vector<string> rest; for (u32 f = (u32)notes.size(); f < old; f++) rest.push_back(ix.files[f].name);
        if (together) decode(rest);
        for (auto &name : rest) {
            if (!together) decode({name});
            const fs::path file = under(scratch, name);
            { Map m(U(file)); m.advise(false); rebuilt.push_back(noteFiles({&m}, {describe(m.p, m.n).spans}, 1)[0]); }
            fs::remove(file);
        }
        notes.insert(notes.end(), rebuilt.begin(), rebuilt.end());
    }

    // the new files, first in the order given, then in the order they will be written
    vector<std::unique_ptr<Map>> maps; vector<vector<Span>> spans; FileList files = inputs;
    for (auto &f : files) { maps.emplace_back(new Map(f.first)); spans.push_back(describe(maps.back()->p, maps.back()->n).spans); sizes.push_back(maps.back()->n); }
    for (auto &n : noteFiles(pointers(maps), spans, threads)) notes.push_back(std::move(n));
    const HintPlan plan = planHints(notes, old, hinted, sizes, threads);
    const vector<int> base = plan.base;
    vector<u32> place(notes.size());                    // file number as read -> as written
    for (u32 f = 0; f < old; f++) place[f] = f;
    for (u32 i = 0; i < plan.order.size(); i++) place[plan.order[i]] = old + i;

    std::map<std::pair<u32, u64>, std::pair<u32, u64>> copies;      // by written numbers
    for (auto &d : ix.dups) copies[{d.file, d.off}] = {d.src, d.soff};
    std::map<std::pair<u64, string>, std::pair<u32, u64>> seen;     // (length, SHA-256) -> first copy
    for (u32 f = 0; f < old; f++) for (auto &n : notes[f]) if (n.len >= 4096 && !copies.count({f, n.off})) seen.insert({{n.len, n.sha}, {f, n.off}});

    struct Job { Chunk c; u32 from; int hint; u64 hoff; };           // from: file as read; hint: its base as read
    vector<Job> jobs; vector<Dup> dups; std::set<u32> decodeFirst;
    for (u32 f : plan.order) {
        const u32 me = place[f]; const auto &mine = spans[f - old]; u64 at = 0;
        std::map<std::pair<string, u64>, const Note *> hints;
        if (base[f] >= 0) for (auto &n : notes[base[f]]) if (!n.name.empty()) hints[{n.name, n.len}] = &n;
        auto add = [&](u64 off, u64 len, const Codec *codec, u32 row, const Note *h) {
            u64 rowbytes = (u64)row * codec->unit, step = rowbytes && rowbytes <= CHUNK ? CHUNK / rowbytes * rowbytes : CHUNK / codec->unit * codec->unit;
            std::pair<u32, u64> ref{0, 0};
            if (h) {                                    // a hint that is itself a copy is read from the first copy
                ref = {place[base[f]], h->off};
                auto it = copies.find(ref); if (it != copies.end()) ref = it->second;
                if (base[f] < (int)old) decodeFirst.insert((u32)base[f]);
            }
            for (u64 k = 0; k < len; k += step)
                jobs.push_back({{me, off + k, std::min(step, len - k), codec->id, row, 0, 0, ref.first, h ? ref.second + k : ~0ull}, f, h ? base[f] : -1, h ? h->off + k : 0});
        };
        for (size_t i = 0; i < mine.size(); i++) {
            auto &s = mine[i];
            if (s.off > at) add(at, s.off - at, codecById(BYTES_ID), 0, nullptr);
            at = s.off + s.len;
            if (s.len >= 4096) {
                auto got = seen.insert({{s.len, notes[f][i].sha}, {me, s.off}});
                if (!got.second) { dups.push_back({me, s.off, s.len, got.first->second.first, got.first->second.second}); copies[{me, s.off}] = got.first->second; continue; }
            }
            auto h = hints.find({s.name, s.len});
            add(s.off, s.len, s.codec, s.row, s.len >= 4096 && h != hints.end() && h->second->codec == s.codec->id && hintable(s.codec) ? h->second : nullptr);
        }
        if (maps[f - old]->n > at) add(at, maps[f - old]->n - at, codecById(BYTES_ID), 0, nullptr);
    }

    // bases whose original is not at hand are decoded once, for every new file that wants them
    std::map<u32, std::unique_ptr<Map>> decoded;
    if (!decodeFirst.empty()) {
        vector<string> only; for (u32 f : decodeFirst) only.push_back(ix.files[f].name);
        decode(only);
        for (u32 f : decodeFirst) decoded[f].reset(new Map(U(under(scratch, ix.files[f].name))));
    }
    auto source = [&](int f) -> Map * { return f < (int)old ? decoded.at((u32)f).get() : maps[f - old].get(); };

    FILE *out = openToChange(arc);
    if (!out) fail("cannot write to " + arc);
    try {
        seekTo(out, to);
        u64 pos = to - start, total = 0, done = 0;
        if (fresh) { writeAll(out, MAGIC, 8); pos += 8; }
        else { string head(MORE, 8); put<u64>(head, to - start); writeAll(out, head.data(), head.size()); pos += head.size(); }
        const u64 first = pos;
        for (auto &m : maps) total += m->n;
        for (auto &d : dups) done += d.len;
        vector<size_t> last(maps.size(), (size_t)-1);
        for (size_t k = 0; k < jobs.size(); k++) last[jobs[k].from - old] = k;
        FileHasher hasher(pointers(maps));
        for (u32 f = 0; f < maps.size(); f++) if (last[f] == (size_t)-1) hasher.upto(f, maps[f]->n);
        Pool pool(threads);
        std::deque<std::pair<size_t, std::future<vector<u8>>>> q; size_t next = 0;
        while (next < jobs.size() || !q.empty()) {
            while (next < jobs.size() && q.size() < (size_t)threads * 3) {
                Job &j = jobs[next]; const u8 *p = maps[j.from - old]->p + j.c.off;
                Map *hm = j.hint < 0 ? nullptr : source(j.hint);
                q.emplace_back(next++, pool.submit([p, hm, &j] {
                    auto data = encodeChunk(p, hm ? hm->p + j.hoff : nullptr, j.c);
                    if (hm) hm->release(j.hoff, j.c.len);
                    return data;
                }));
            }
            size_t i = q.front().first; vector<u8> data = q.front().second.get(); q.pop_front();
            Job &j = jobs[i]; const u32 f = j.from - old;
            hasher.upto(f, i == last[f] ? maps[f]->n : j.c.off + j.c.len);
            j.c.at = pos; j.c.clen = data.size(); pos += data.size(); done += j.c.len;
            writeAll(out, data.data(), data.size());
            if (showProgress()) fprintf(stderr, "\r  packing %5.1f%%  ratio so far %5.1f%%  file %u at %llu ",
                                        100.0 * done / std::max<u64>(total, 1), 100.0 * (pos - first) / std::max<u64>(done, 1), f, (unsigned long long)(j.c.off + j.c.len));
        }
        const vector<string> sha = hasher.finish();
        vector<FileNotes> written = rebuilt;
        for (u32 f : plan.order) {
            ix.files.push_back({files[f - old].second, sha[f - old], sizes[f]}); written.push_back(notes[f]);
            for (auto &j : jobs) if (j.from == f) ix.chunks.push_back(j.c);
        }
        ix.dups.insert(ix.dups.end(), dups.begin(), dups.end());
        const string block = notesBlock(written);
        ix.notes.push_back({pos, block.size(), Sha::of((const u8 *)block.data(), block.size())});
        writeAll(out, block.data(), block.size()); pos += block.size();
        string s; put<u32>(s, ix.files.size());
        for (auto &f : ix.files) { put<u32>(s, f.name.size()); s += f.name; put<u64>(s, f.size); s += f.sha; }
        put<u64>(s, ix.chunks.size());
        for (auto &c : ix.chunks) { put(s, c.file); put(s, c.off); put(s, c.len); put(s, c.kind); put(s, c.row); put(s, c.at); put(s, c.clen); put(s, c.rfile); put(s, c.roff); }
        put<u64>(s, ix.dups.size());
        for (auto &d : ix.dups) { put(s, d.file); put(s, d.off); put(s, d.len); put(s, d.src); put(s, d.soff); }
        putNoteList(s, ix.notes);
        writeAll(out, s.data(), s.size());
        string tail; put<u64>(tail, pos); tail += Sha::of((const u8 *)s.data(), s.size()); tail.append(MAGIC, 8);
        writeAll(out, tail.data(), tail.size());
        if (!syncFile(out)) fail("write failed (disk full?)");
        fclose(out); out = nullptr;
        for (u32 f : plan.order) printf("%s: %s%s\n", files[f - old].second.c_str(), base[f] < 0 ? "stored on its own" : "hints from ",
                                        base[f] < 0 ? "" : base[f] < (int)old ? ix.files[base[f]].name.c_str() : files[base[f] - old].second.c_str());
        printf("%zu file(s) added, %llu -> %llu bytes\n", files.size(), (unsigned long long)total, (unsigned long long)(pos + s.size() + tail.size() - (to - start)));
    } catch (...) { if (out) fclose(out); throw; }
    decoded.clear();                                    // Windows cannot delete a file that is still mapped
}
