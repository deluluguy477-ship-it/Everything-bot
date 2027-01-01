#pragma once
#include <vector>

// Depth-first search over press/release ticks. Each toggle flips the jump button.
struct Search {
    struct Node { int death; int tries; size_t size; };
    static constexpr int window = 120; // how far before a death to try
    std::vector<int> toggles;
    std::vector<Node> stack;
    void reset() { toggles.clear(); stack.clear(); }
    // Call after each death. Returns false when out of options.
    bool next(int death) {
        if (stack.empty() || death > stack.back().death)
            stack.push_back({death, 0, toggles.size()});
        while (!stack.empty()) {
            auto& n = stack.back();
            toggles.resize(n.size);
            int last = toggles.empty() ? 0 : toggles.back();
            int offset = n.tries / 2;
            bool tap = n.tries % 2;
            int t = n.death - offset;
            n.tries++;
            if (offset >= window || t <= last) { stack.pop_back(); continue; }
            toggles.push_back(t);
            if (tap) toggles.push_back(t + 2);
            return true;
        }
        return false;
    }
};

