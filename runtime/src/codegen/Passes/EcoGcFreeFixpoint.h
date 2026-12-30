//===- EcoGcFreeFixpoint.h - Callee-to-caller poison propagation ----------===//
//
// Whether a function can reach a garbage collection depends on the functions
// it calls, and on the functions those call. EcoGcFreePropagation, which marks
// functions it can show cannot, and EcoEarlyGcFreeCensus, which measures how
// well the same question can be answered earlier in the pipeline, must both
// carry the answer from callee to caller. This header holds that step, so that
// both passes do it in the same way.
//
// A function that a pass has to assume may reach a collection is called
// "poisoned" here. This has nothing to do with LLVM's poison values. A function
// can be poisoned on its own, or because it calls a poisoned function. Each pass
// decides for itself what poisons a function on its own. That has to include
// anything in the function that may collect, other than a call recorded in the
// `callees` given to `propagatePoison`, because only those calls are followed.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_GC_FREE_FIXPOINT_H
#define ECO_GC_FREE_FIXPOINT_H

#include <vector>

namespace eco {
namespace gcfree {

/// Extends `poison` from the nodes that are poisoned on their own to every node
/// that calls one of them, directly or through other nodes.
///
/// A node stands for a function, or for another symbol the pass has numbered.
/// Nodes are numbered from 0. On entry `poison[i]` is nonzero if node `i` is
/// poisoned on its own, and `callees[i]` lists the nodes that `i` calls. On
/// return `poison[i]` is also nonzero if a poisoned node can be reached from `i`
/// through `callees`, and all other entries are still zero. Nodes may call
/// themselves or each other in a cycle, and a callee may be listed more than
/// once.
///
/// The two vectors must have the same size, and every number in `callees` must
/// be a valid index into them. Neither is checked. The callees of a node that is
/// poisoned on entry do not affect the result, so its list may be incomplete.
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
