#pragma once
#include <vector>
#include <algorithm>
struct Input { int tick; bool down; int button; bool p1; };

// Shifts one click (press + release) at a time to find how many frames survive.
struct Analyzer {
    struct Result { int tick, early, late; bool ok; int size() const { return ok ? early + late + 1 : 0; } };
    static constexpr int range = 12;
    std::vector<Input> base, trial;
    std::vector<Result> results;
    size_t at = 0; int offset = 0, early = 0, late = 0, goal = 0;

    size_t release(size_t i) const {
        for (size_t j = i + 1; j < base.size(); j++)
            if (!base[j].down && base[j].button == base[i].button && base[j].p1 == base[i].p1) return j;
        return base.size();
    }
    bool fits(int off) const {
        int t = base[at].tick + off;
        if (t < 1) return false;
        if (at && t <= base[at - 1].tick) return false;
        size_t r = release(at);
        return r + 1 >= base.size() || base[r].tick + off < base[r + 1].tick;
    }
    void build() {
        trial = base;
        trial[at].tick += offset;
        size_t r = release(at);
        if (r < base.size()) trial[r].tick += offset;
        goal = base[at].tick + 120;
    }
    bool seek() { // move to the next press
        while (at < base.size() && !base[at].down) at++;
        offset = early = late = 0;
        if (at >= base.size()) return false;
        build();
        return true;
    }
    bool start(std::vector<Input> const& in) {
        base = in; results.clear(); at = 0;
        return seek();
    }
    bool report(bool survived) { // false when finished
        if (offset == 0 && !survived) results.push_back({base[at].tick, 0, 0, false});
        else {
            if (survived && offset < 0) early++;
            if (survived && offset > 0) late++;
            if (offset <= 0) {
                if (survived && offset > -range && fits(offset - 1)) offset--;
                else if (fits(1)) offset = 1;
                else { results.push_back({base[at].tick, early, late, true}); at++; return seek(); }
                build(); return true;
            }
            if (survived && offset < range && fits(offset + 1)) { offset++; build(); return true; }
            results.push_back({base[at].tick, early, late, true});
        }
        at++;
        return seek();
    }
};
