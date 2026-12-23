// SPDX-License-Identifier: GPL-3.0-only
// Orders LSFG4-VK's passes into stages: passes of one stage don't depend on each other and run without a barrier between them, so the many tiny dispatches of the coarse levels fill the GPU together.
// LSFG4-VK reuses its scratch images from pass to pass, which chains everything; here every write of a scratch image gets an image of its own for as long as it is read (as a register allocator does)
#pragma once
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>
namespace fg4 {
// steps[begin, end) are reordered; barrier[i]: one is needed before steps[i]. pool: the scratch images, grown by make(like) when none of the size and format is free
template <class Pass, class Image, class Make>
void scheduleStages(std::vector<Pass> &steps, size_t begin, size_t end, const std::vector<Image> &images, std::vector<int> &pool, const std::set<int> &scratch, Make make, std::vector<char> &barrier) {
    struct Value { int like, stage, last; };
    std::vector<Value> values;                       // one per write of a scratch image
    std::map<int, int> current;                      // scratch image -> its value
    std::map<int, int> written, read;                // the others: the stage of the last write / the latest read
    const size_t n = end - begin;
    std::vector<int> stage(n);
    std::vector<std::vector<int>> in(n), out(n);     // value or -1
    int stages = 0;
    for (size_t i = 0; i < n; i++) {
        const Pass &p = steps[begin + i];
        int at = 0;
        for (int id : p.in) {
            if (scratch.count(id)) {
                const auto v = current.find(id);
                if (v == current.end()) throw std::runtime_error("LSFG 4.0: a scratch image is read before it is written");
                in[i].push_back(v->second);
                at = std::max(at, values[v->second].stage + 1);
            } else {
                in[i].push_back(-1);
                if (written.count(id)) at = std::max(at, written[id] + 1);
            }
        }
        for (int id : p.out)
            if (!scratch.count(id)) {
                if (written.count(id)) at = std::max(at, written[id] + 1);
                if (read.count(id)) at = std::max(at, read[id] + 1);
            }
        stage[i] = at;
        stages = std::max(stages, at + 1);
        for (size_t k = 0; k < p.in.size(); k++) {
            if (in[i][k] >= 0) values[in[i][k]].last = std::max(values[in[i][k]].last, at);
            else read[p.in[k]] = std::max(read.count(p.in[k]) ? read[p.in[k]] : 0, at);
        }
        for (int id : p.out) {
            if (scratch.count(id)) { current[id] = (int)values.size(); out[i].push_back((int)values.size()); values.push_back({id, at, at}); }
            else { out[i].push_back(-1); written[id] = at; }
        }
    }
    std::vector<int> home(values.size(), -1);
    std::map<int, int> busy;                         // pool image -> the last stage that uses it
    std::vector<Pass> ordered;
    for (int s = 0; s < stages; s++) {
        bool first = true;
        for (size_t i = 0; i < n; i++) {
            if (stage[i] != s) continue;
            Pass p = steps[begin + i];
            for (size_t k = 0; k < p.in.size(); k++) if (in[i][k] >= 0) p.in[k] = home[in[i][k]];
            for (size_t k = 0; k < p.out.size(); k++) {
                const int v = out[i][k];
                if (v < 0) continue;
                const Image want = images[values[v].like];
                int got = -1;
                for (int id : pool)
                    if (images[id].size.w == want.size.w && images[id].size.h == want.size.h && images[id].format == want.format && (!busy.count(id) || busy[id] < s)) { got = id; break; }
                if (got < 0) pool.push_back(got = make(want));
                busy[got] = values[v].last;
                p.out[k] = home[v] = got;
            }
            barrier[begin + ordered.size()] = first;
            first = false;
            ordered.push_back(std::move(p));
        }
    }
    std::move(ordered.begin(), ordered.end(), steps.begin() + begin);
}
} // namespace fg4
