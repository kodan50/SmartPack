// Notes about the models in an archive, kept inside it so that adding a model later needs
// no decoding of the others: every tensor's name, place, SHA-256 (finds exact copies) and,
// for some, a short sample (tells which model is the best hint for a new one).
//
// Included by tensorpack.cpp. The index ends with a list of note blocks, one for each time
// files were written. Decoding never uses notes, and an index without them is valid.
#pragma once

struct Note { string name; u8 codec; u64 off, len; string sha, sample; };
typedef vector<Note> FileNotes;
struct NoteBlock { u64 at, len; string sha; };          // place, counted from the first byte of the archive
static const char NOTES_MAGIC[8] = {'T','P','A','K','N','O','T','E'};
static const u64 SAMPLE = 32 << 10;
static const size_t SAMPLES = 64;                       // for one file, and at most 1% of its size

static bool hintable(const Codec *c) {
    for (auto *r : refCodecs()) if (!strcmp(r->dtype, c->dtype)) return true;
    return false;
}

// Checksums each tensor in the background as its file is read; used like FileHasher.
class TensorHasher {
public:
    TensorHasher(const vector<Map *> &m, const vector<vector<Span>> &s)
        : maps(m), spans(s), next(m.size(), 0), pos(m.size(), 0), state(m.size()), sums(m.size()), worker([this] { run(); }) {}
    ~TensorHasher() { stop(); }
    void upto(u32 file, u64 end) { { std::lock_guard<std::mutex> g(mu); todo.push_back({file, end}); } cv.notify_one(); }
    vector<FileNotes> finish() {
        stop();
        vector<FileNotes> out(maps.size());
        for (size_t f = 0; f < maps.size(); f++) {
            if (sums[f].size() != spans[f].size()) fail("internal error: tensors not fully checksummed");
            for (size_t i = 0; i < spans[f].size(); i++) {
                auto &s = spans[f][i];
                out[f].push_back({s.name, s.codec->id, s.off, s.len, sums[f][i], ""});
            }
            sample(*maps[f], spans[f], out[f]);
        }
        return out;
    }
private:
    // The tensors sampled follow from their names, so related models have the same ones sampled.
    static void sample(const Map &m, const vector<Span> &spans, FileNotes &notes) {
        vector<std::pair<string, size_t>> rank;
        for (size_t i = 0; i < spans.size(); i++) {
            if (spans[i].len < 4096 || spans[i].name.empty() || !hintable(spans[i].codec)) continue;
            string key = spans[i].name + "/" + std::to_string(spans[i].len);
            rank.push_back({Sha::of((const u8 *)key.data(), key.size()), i});
        }
        std::sort(rank.begin(), rank.end());
        const size_t most = std::min<u64>(SAMPLES, m.n / 100 / SAMPLE);
        for (size_t k = 0; k < rank.size() && k < most; k++) {
            auto &s = spans[rank[k].second];
            u64 take = std::min<u64>(s.len, SAMPLE) & ~1ull, at = (s.len - take) / 2 & ~1ull;
            notes[rank[k].second].sample.assign((const char *)m.p + s.off + at, take);
        }
    }
    void stop() { { std::lock_guard<std::mutex> g(mu); quit = true; } cv.notify_one(); if (worker.joinable()) worker.join(); }
    void run() {
        for (;;) {
            std::pair<u32, u64> t;
            { std::unique_lock<std::mutex> g(mu); cv.wait(g, [&] { return quit || !todo.empty(); });
              if (todo.empty()) return;
              t = todo.front(); todo.pop_front(); }
            const u32 f = t.first;
            while (next[f] < spans[f].size()) {
                auto &s = spans[f][next[f]];
                u64 from = std::max(pos[f], s.off), to = std::min(t.second, s.off + s.len);
                while (from < to) {
                    u64 k = std::min<u64>(CHUNK_STEP, to - from);
                    state[f].update(maps[f]->p + from, k); maps[f]->release(from, k); from += k;
                }
                if (t.second < s.off + s.len) break;
                sums[f].push_back(state[f].finish()); state[f] = Sha(); next[f]++;
            }
            pos[f] = std::max(pos[f], t.second);
        }
    }
    const vector<Map *> maps; const vector<vector<Span>> spans;
    vector<size_t> next; vector<u64> pos; vector<Sha> state; vector<vector<string>> sums;
    std::mutex mu; std::condition_variable cv; std::deque<std::pair<u32, u64>> todo; bool quit = false;
    std::thread worker;           // last: starts running once everything above exists
};

static string notesBlock(const vector<FileNotes> &files) {
    string s; put<u32>(s, files.size());
    for (auto &f : files) {
        put<u32>(s, f.size());
        for (auto &n : f) {
            put<u32>(s, n.name.size()); s += n.name; put(s, n.codec); put(s, n.off); put(s, n.len); s += n.sha;
            put<u32>(s, n.sample.size()); s += n.sample;
        }
    }
    return s;
}
// the end of the index: where the note blocks are
static void putNoteList(string &index, const vector<NoteBlock> &blocks) {
    index.append(NOTES_MAGIC, 8); put<u32>(index, blocks.size());
    for (auto &b : blocks) { put(index, b.at); put(index, b.len); index += b.sha; }
}
// Adds a block's notes to `out`, checking them against the files they describe (from file out.size() on).
static void readNotes(const u8 *archive, const NoteBlock &b, const vector<u64> &sizes, vector<FileNotes> &out) {
    if (Sha::of(archive + b.at, b.len) != b.sha) fail("the archive's notes are damaged");
    Reader r{archive + b.at, b.len};
    for (u32 n = r.get<u32>(); n--;) {
        if (out.size() >= sizes.size()) fail("the archive's notes do not match its files");
        const u64 size = sizes[out.size()];
        out.emplace_back();
        for (u32 k = r.get<u32>(); k--;) {
            Note t; t.name = r.str(r.get<u32>()); t.codec = r.get<u8>(); t.off = r.get<u64>(); t.len = r.get<u64>();
            t.sha = r.str(32); t.sample = r.str(r.get<u32>());
            if (!codecById(t.codec) || t.off > size || t.len > size - t.off) fail("the archive's notes do not match its files");
            out.back().push_back(std::move(t));
        }
    }
}
