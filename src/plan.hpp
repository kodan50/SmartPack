// Looking at models before packing them: which are related, which would be the best base for
// the others, and roughly how small they get. Included by tensorpack.cpp. Reads each file's
// table of tensors and a few samples, never whole files, and writes nothing.
#pragma once
#include <cmath>

struct Look { u64 size = 0, coded = 0; bool hints = false; double plain = 1;      // plain: packed / original
              struct Sample { const Span *span; double weight; string data; u64 full, quick; };   // sizes when packed alone
              vector<Sample> samples; std::map<std::pair<string, u64>, const Span *> named; };
static const u64 LOOK = 64 << 10;                       // longer than a note's: this one predicts sizes
static const size_t LOOKS = 96;
// With many models, every pair is first compared by the start of a few samples (QUICK of LOOK
// bytes, one in SKIP); only each family's most promising bases are then compared in full.
static const u64 QUICK = 32 << 10;
static const size_t PLENTY = 12, FINALISTS = 4, SKIP = 6;

static Look lookAt(const Map &m, const vector<Span> &spans) {
    Look l; l.size = m.n;
    vector<std::pair<double, const Span *>> rank;
    for (auto &s : spans) {
        l.coded += s.len;
        if (s.len < 4096) continue;
        if (!s.name.empty()) l.named[{s.name, s.len}] = &s;
        if (hintable(s.codec)) l.hints = true;
        // Picked by chance in proportion to size, so that large tensors, small ones, copies and
        // the rest all count for what they are. The chance comes from the name, so related
        // models have the same tensors sampled.
        string key = (s.name.empty() ? std::to_string(s.off) : s.name) + "/" + std::to_string(s.len), h = Sha::of((const u8 *)key.data(), key.size());
        u64 bits; memcpy(&bits, h.data(), 8);
        rank.push_back({-std::log(((bits >> 11) + 0.5) / 9007199254740992.0) / s.len, &s});
    }
    std::sort(rank.begin(), rank.end());
    const double edge = rank.size() > LOOKS ? rank[LOOKS].first : 0;                   // the first one not picked
    if (rank.size() > LOOKS) rank.resize(LOOKS);
    double in = 0, out = 0;
    for (auto &r : rank) {
        const Span *s = r.second;
        const double weight = edge ? s->len / -std::expm1(-edge * s->len) : s->len;    // the bytes it stands for
        u64 row = (u64)s->row * s->codec->unit, unit = row && row <= LOOK ? row : s->codec->unit;
        u64 take = std::min(s->len, LOOK) / unit * unit, at = (s->len - take) / 2 / unit * unit;
        if (!take) continue;
        l.samples.push_back({s, weight, string((const char *)m.p + s->off + at, take), 0, 0});
        auto &k = l.samples.back(); const u8 *p = (const u8 *)k.data.data();
        k.full = std::min<u64>(take, trial(s->codec, p, take, s->row));
        k.quick = take <= QUICK ? k.full : trial(s->codec, p, QUICK, s->row);
        in += weight; out += weight * k.full / take;
    }
    if (in > 0) l.plain = (l.coded * out / in + (l.size - l.coded)) / l.size;
    return l;
}

// Bytes b would take less by using a: hints where tensors are alike, copies where identical.
struct Kin { double saved = 0; bool same = false; };
static Kin kinship(const Look &a, const Look &b, bool quick) {
    u64 shared = 0;
    for (auto &n : b.named) if (a.named.count(n.first)) shared += n.first.second;
    if (shared < MIN_SHARED) return {};
    std::map<std::pair<string, u64>, const Look::Sample *> theirs;
    for (auto &s : a.samples) theirs[{s.span->name, s.span->len}] = &s;
    double in = 0, copied = 0, other = 0, tried = 0, saved = 0; size_t alike = 0, k = 0;    // weights, and savings by weight
    for (auto &s : b.samples) {
        auto it = theirs.find({s.span->name, s.span->len});
        if (s.span->name.empty() || it == theirs.end() || it->second->span->codec != s.span->codec || it->second->data.size() != s.data.size()) continue;
        const u8 *p = (const u8 *)s.data.data(), *ref = (const u8 *)it->second->data.data();
        in += s.weight;
        if (!memcmp(p, ref, s.data.size())) { copied += s.weight * s.full / s.data.size(); alike++; continue; }
        other += s.weight;
        if (quick && k++ % SKIP) continue;
        const u64 n = quick ? std::min<u64>(QUICK, s.data.size()) : s.data.size(), whole = quick ? s.quick : s.full;
        u64 best = whole;
        for (auto *c : refCodecs()) if (!strcmp(c->dtype, s.span->codec->dtype)) best = std::min<u64>(best, trial(c, p, ref, n, s.span->row));
        tried += s.weight; saved += s.weight * (whole - best) / n;
    }
    if (!in) return {};
    return {shared * (copied + (tried ? saved / tried * other : 0)) / in, alike == b.samples.size() && a.size == b.size};
}

// stdin: NUL-ended paths. Out, one line each, tab-separated, files numbered from 0:
//   file N SIZE PACKED HINTS     PACKED: estimate on its own; HINTS: 1 if its type can use hints
//   kin A B SAVED SAME           what B saves if A is there too; SAME: 1 if every sample is identical
static void planFiles(const vector<string> &paths, unsigned threads) {
    vector<std::unique_ptr<Map>> maps(paths.size()); vector<vector<Span>> spans(paths.size()); vector<Look> looks(paths.size());
    {
        Pool pool(threads); vector<std::future<void>> jobs;
        for (size_t i = 0; i < paths.size(); i++) {     // read one file at a time: hard drives; compress in parallel
            maps[i].reset(new Map(paths[i])); maps[i]->advise(true); spans[i] = describe(maps[i]->p, maps[i]->n).spans;
            jobs.push_back(pool.submit([&, i] { looks[i] = lookAt(*maps[i], spans[i]); }));
            if (jobs.size() >= threads) jobs[jobs.size() - threads].wait();
            if (showProgress()) fprintf(stderr, "\r  looking %5.1f%%  file %zu at 0 ", 50.0 * (i + 1) / paths.size(), i);
        }
        for (auto &j : jobs) j.get();
    }
    for (size_t i = 0; i < looks.size(); i++) printf("file\t%zu\t%llu\t%.0f\t%d\n", i, (unsigned long long)looks[i].size, looks[i].plain * looks[i].size, looks[i].hints);
    const size_t n = looks.size();
    std::map<std::pair<size_t, size_t>, Kin> kin;
    auto compare = [&](const vector<std::pair<size_t, size_t>> &pairs, bool quick) {
        Pool pool(threads); vector<std::future<Kin>> jobs;
        for (auto &p : pairs) jobs.push_back(pool.submit([&looks, p, quick] { return kinship(looks[p.first], looks[p.second], quick); }));
        for (size_t k = 0; k < jobs.size(); k++) {
            kin[pairs[k]] = jobs[k].get();
            if (showProgress() && k % 64 == 0) fprintf(stderr, "\r  comparing %5.1f%%  ", 50 + 50.0 * k / jobs.size());
        }
    };
    vector<std::pair<size_t, size_t>> all, best;
    for (size_t a = 0; a < n; a++) for (size_t b = 0; b < n; b++) if (a != b && (a < b || n <= PLENTY)) all.push_back({a, b});
    auto related = [&](const std::pair<size_t, size_t> &p) { return kin[p].saved > 0.01 * looks[p.second].size; };
    compare(all, n > PLENTY);
    if (n > PLENTY) {
        // what one saves with the other is much the same both ways round, so half was enough
        for (size_t k = all.size(); k-- > 0;) { std::pair<size_t, size_t> back{all[k].second, all[k].first}; kin[back] = kin[all[k]]; all.push_back(back); }
        std::sort(all.begin(), all.end());
        vector<size_t> family(n); vector<double> total(n, 0);
        for (size_t i = 0; i < n; i++) family[i] = i;
        for (auto &p : all) if (related(p)) {
            total[p.first] += kin[p].saved;
            const size_t from = family[p.second], to = family[p.first];
            if (from != to) for (auto &f : family) if (f == from) f = to;
        }
        for (size_t f = 0; f < n; f++) {
            vector<size_t> in;
            for (size_t i = 0; i < n; i++) if (family[i] == f) in.push_back(i);
            std::sort(in.begin(), in.end(), [&](size_t a, size_t b) { return total[a] + looks[a].size * (1 - looks[a].plain) > total[b] + looks[b].size * (1 - looks[b].plain); });
            for (size_t k = 0; k < in.size() && k < FINALISTS; k++) for (size_t b : in) if (b != in[k]) best.push_back({in[k], b});
        }
        compare(best, false);
    }
    for (auto &p : all) if (related(p)) printf("kin\t%zu\t%zu\t%.0f\t%d\n", p.first, p.second, kin[p].saved, kin[p].same);
}
