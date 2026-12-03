//===- EcoGcFreeFixpoint.h - Callee-to-caller poison propagation ----------===//
//
// The fixpoint EcoGcFreePropagation and the early GC-freedom census
// (EcoEarlyGcFreeCensus, plans/eco-span-03-jsarray.md P4) share: functions are
// nodes `0 .. n-1`, `callees[i]` lists the defined functions node `i` calls,
// and a node is poisoned (may reach a collection) when it is poisoned on its
// own or calls a poisoned node. The two passes differ only in how they decide
// a node's own poison.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_GC_FREE_FIXPOINT_H
#define ECO_GC_FREE_FIXPOINT_H

#include <vector>

namespace eco {
namespace gcfree {

// Makes `poison[i]` 1 for every node that is poisoned or calls, directly or
// through other nodes, a poisoned node. `callees[i]` lists node `i`'s callees;
// both vectors have one entry per node.
inline void propagatePoison(const std::vector<std::vector<int>> &callees,
                            std::vector<char> &poison) {
    std::vector<std::vector<int>> callers(callees.size());
    std::vector<int> wl;
    for (int i = 0, n = static_cast<int>(callees.size()); i < n; ++i) {
        for (int c : callees[i])
            callers[c].push_back(i);
        if (poison[i])
            wl.push_back(i);
    }
    while (!wl.empty()) {
        int c = wl.back();
        wl.pop_back();
        for (int caller : callers[c])
            if (!poison[caller]) {
                poison[caller] = 1;
                wl.push_back(caller);
            }
    }
}

} // namespace gcfree
} // namespace eco

#endif // ECO_GC_FREE_FIXPOINT_H
