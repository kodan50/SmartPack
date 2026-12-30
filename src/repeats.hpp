// Finds stretches of data that appeared earlier, in the same file or another one,
// at any position. Files are cut where their contents say to (so inserting a byte
// moves only the cut points near it), and pieces are compared by SHA-256.
#pragma once
#include <algorithm>
#include <cstdio>
#include <unordered_map>
#include "common.hpp"
#include "platform.hpp"
#include "sha256.hpp"

static const u64 REPEAT_MIN = 64 << 10;       // shorter stretches are left to xz

// For each stretch worth leaving out: "file offset length source_file source_offset".
// A source is always a first appearance, so it is never itself left out.
inline void findRepeats(const vector<string> &paths) {
    u64 gear[256], x = 12345;
    for (auto &g : gear) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; g = x; }
    struct Where { u32 file; u64 off; };
    std::unordered_map<string, Where> first;
    for (u32 f = 0; f < paths.size(); f++) {
        Map m(paths[f]);
        u64 start = 0, h = 0, at = 0, len = 0, from = 0; u32 src = 0;       // the run being gathered
        auto flush = [&] {
            if (len >= REPEAT_MIN)
                printf("%u %llu %llu %u %llu\n", f, (unsigned long long)at, (unsigned long long)len, src, (unsigned long long)from);
            len = 0;
        };
        for (u64 i = 0; i < m.n; i++) {
            h = (h << 1) + gear[m.p[i]];
            const u64 size = i + 1 - start;
            if (!((size >= 4096 && !(h >> 50)) || size >= 131072 || i + 1 == m.n)) continue;
            auto added = first.emplace(Sha::of(m.p + start, size), Where{f, start});
            if (added.second) flush();
            else {
                const Where &w = added.first->second;
                if (len && w.file == src && w.off == from + len) len += size;       // the run goes on
                else { flush(); at = start; len = size; src = w.file; from = w.off; }
            }
            start = i + 1; h = 0;
        }
        flush();
        if (showProgress()) fprintf(stderr, "\r  comparing %5.1f%%  file %u at 0 ", 100.0 * (f + 1) / paths.size(), f);
    }
}
