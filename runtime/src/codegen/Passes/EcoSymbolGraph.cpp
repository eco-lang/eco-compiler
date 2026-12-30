//===- EcoSymbolGraph.cpp - Symbol reference graph of an llvm-dialect module ===//
//
// Edges are collected from each symbol node independently, so `build` runs the
// collection in parallel, one edge list per node, and only then lays the lists
// out in compressed sparse row form.
//
// `getAttrDictionary()` builds a `DictionaryAttr` for an op whose inherent
// attributes are stored as properties, and building it goes through the
// context's attribute uniquer, which the parallel workers share. The workers
// therefore read attributes in a mode that does not build it, `RefMode::Fast`.
// The dictionary walk is kept as a second mode, `RefMode::Dictionary`, so that
// `ECO_SYMREF_VALIDATE` can compare the two.
//
//===----------------------------------------------------------------------===//
#include "EcoSymbolGraph.h"
#include "EcoSymbolScan.h"
#include "EcoParallel.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Threading.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

using namespace mlir;

namespace eco::symgraph {

namespace {

/// The edges of one node or of one operation that is not a symbol: pairs of
/// target node index and edge kinds.
using EdgeList = std::vector<std::pair<uint32_t, uint8_t>>;

/// Returns whether `a` is of one of the listed kinds, which are taken to hold no
/// symbol reference, so that it need not be walked. False says nothing: other
/// kinds may hold none either.
bool isSymbolFreeLeaf(Attribute a) {
    return isa<IntegerAttr, FloatAttr, StringAttr, TypeAttr, UnitAttr,
               DenseArrayAttr, DenseIntOrFPElementsAttr, LLVM::LinkageAttr,
               LLVM::CConvAttr, LLVM::FastmathFlagsAttr>(a);
}

/// Calls `fn(ref, isCallee)` with `a` if it is a symbol reference, and otherwise
/// for each symbol reference that a walk of `a` finds. Does nothing for a null
/// `a`.
void visitAttr(Attribute a, bool isCallee,
               llvm::function_ref<void(SymbolRefAttr, bool)> fn) {
    if (!a || isSymbolFreeLeaf(a))
        return;
    if (auto r = dyn_cast<SymbolRefAttr>(a)) {
        fn(r, isCallee);
        return;
    }
    a.walk([&](SymbolRefAttr r) { fn(r, isCallee); });
}

/// How `forEachRef` reads an op's attributes. `Fast` reads them as
/// `forEachSymbolRef` describes. `Dictionary` walks all of
/// `getAttrDictionary()`, and is used only by the `ECO_SYMREF_VALIDATE` check in
/// `build`.
enum class RefMode { Fast, Dictionary };

/// Calls `fn(ref, isCallee)` for the symbol references in `op`'s own
/// attributes, read as `mode` says. In both modes `isCallee` is true only for an
/// `llvm.call`'s `callee`.
void forEachRef(Operation *op, RefMode mode,
                llvm::function_ref<void(SymbolRefAttr, bool)> fn) {
    const bool isCall = isa<LLVM::CallOp>(op);
    if (mode == RefMode::Dictionary) {
        for (NamedAttribute na : op->getAttrDictionary())
            na.getValue().walk([&](SymbolRefAttr r) {
                fn(r, isCall && na.getName().getValue() == "callee");
            });
        return;
    }
    if (auto call = dyn_cast<LLVM::CallOp>(op)) {
        // `callee` is taken to be the only inherent attribute of an llvm.call
        // that holds a symbol. The `ECO_SYMREF_VALIDATE` check in `build` can
        // catch a case where that is false. Populating the others would create
        // attributes for them, such as the operand segment sizes, in the shared
        // uniquer.
        if (auto callee = call.getCalleeAttr())
            fn(callee, true);
        for (NamedAttribute na : op->getRawDictionaryAttrs())
            visitAttr(na.getValue(), false, fn);
        return;
    }
    if (op->getPropertiesStorage()) {
        NamedAttrList inherent;
        op->getName().populateInherentAttrs(op, inherent);
        for (NamedAttribute na : inherent)
            visitAttr(na.getValue(), false, fn);
    }
    // With properties the raw dictionary holds only the discardable
    // attributes; without, it holds them all (== getAttrDictionary()).
    for (NamedAttribute na : op->getRawDictionaryAttrs())
        visitAttr(na.getValue(), false, fn);
}

/// Appends to `out` the edges from `root` and every op nested in it, classified
/// by the rules in the header's file comment, then sorts all of `out` by target
/// and merges entries with the same target by OR-ing their kinds. References to
/// names `g` has no node for are dropped. Of `g` it reads only `nodes` and
/// `index`, so calls with different `out` lists can run in parallel.
void collect(Operation *root, const Graph &g, EdgeList &out,
             bool keepUnusedAddressOf, RefMode mode = RefMode::Fast) {
    auto add = [&](StringAttr s, uint8_t kind) {
        int t = g.lookup(s);
        if (t >= 0)
            out.push_back({(uint32_t)t, kind});
    };
    root->walk([&](Operation *op) {
        if (auto ao = dyn_cast<LLVM::AddressOfOp>(op)) {
            if (ao->use_empty()) {
                if (keepUnusedAddressOf)
                    add(ao.getGlobalNameAttr().getAttr(), Address);
                return;
            }
            StringAttr name = ao.getGlobalNameAttr().getAttr();
            int t = g.lookup(name);
            if (t < 0)
                return;
            auto fn = dyn_cast<LLVM::LLVMFuncOp>(g.nodes[t].op);
            bool allCallee = true, mismatch = false;
            for (OpOperand &use : ao->getUses()) {
                auto call = dyn_cast<LLVM::CallOp>(use.getOwner());
                if (!fn || !call || call.getCallee() ||
                    use.getOperandNumber() != 0) {
                    allCallee = false;
                    break;
                }
                if (call.getCalleeFunctionType() != fn.getFunctionType())
                    mismatch = true;
            }
            add(name, !allCallee ? Address : mismatch ? CallMismatch : Call);
            return;
        }
        forEachRef(op, mode, [&](SymbolRefAttr r, bool isCallee) {
            add(r.getRootReference(), isCallee ? Call : Address);
        });
    });
    std::sort(out.begin(), out.end());
    size_t w = 0;
    for (size_t r = 0; r < out.size(); ++r) {
        if (w > 0 && out[w - 1].first == out[r].first)
            out[w - 1].second |= out[r].second;
        else
            out[w++] = out[r];
    }
    out.resize(w);
}

/// Returns whether `ECO_SYMREF_VALIDATE` is set to a value that is not empty and
/// does not start with `0`. The variable is read on the first call only.
bool symrefValidate() {
    static const bool on = [] {
        const char *e = ::getenv("ECO_SYMREF_VALIDATE");
        return e && *e && *e != '0';
    }();
    return on;
}

/// Adds a node to `g` for each top-level symbol of `module`, and returns the
/// top-level operations that are not symbols.
std::vector<Operation *> addNodes(ModuleOp module, Graph &g) {
    std::vector<Operation *> nonSymbol;
    for (Operation &op : *module.getBody()) {
        auto nameAttr =
            op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName());
        if (!nameAttr) {
            nonSymbol.push_back(&op);
            continue;
        }
        Node n;
        n.op = &op;
        n.name = nameAttr;
        if (auto f = dyn_cast<LLVM::LLVMFuncOp>(op)) {
            n.isFunc = true;
            n.isDef = !f.isExternal();
            auto l = f.getLinkage();
            n.interposable = l == LLVM::Linkage::Weak ||
                             l == LLVM::Linkage::Linkonce ||
                             l == LLVM::Linkage::ExternWeak ||
                             l == LLVM::Linkage::Common;
        } else if (auto gv = dyn_cast<LLVM::GlobalOp>(op)) {
            n.isGlobal = true;
            n.isDef = gv.getValueAttr() || !gv.getInitializerRegion().empty();
            auto l = gv.getLinkage();
            n.localGlobal = l == LLVM::Linkage::Private || l == LLVM::Linkage::Internal ||
                            l == LLVM::Linkage::AvailableExternally;
        }
        g.index[nameAttr] = (uint32_t)g.nodes.size();
        g.nodes.push_back(n);
    }
    return nonSymbol;
}

/// Sets the edges of `g` to `lists`, which has the sorted edges of each node.
void addEdges(Graph &g, const std::vector<EdgeList> &lists) {
    g.outBegin.resize(g.nodes.size() + 1, 0);
    size_t total = 0;
    for (size_t i = 0; i < lists.size(); ++i) {
        g.outBegin[i] = (uint32_t)total;
        total += lists[i].size();
    }
    g.outBegin[lists.size()] = (uint32_t)total;
    g.outTarget.reserve(total);
    g.outKind.reserve(total);
    for (auto &l : lists)
        for (auto &e : l) {
            g.outTarget.push_back(e.first);
            g.outKind.push_back(e.second);
        }
}

} // namespace

Graph build(ModuleOp module, bool keepUnusedAddressOf, bool serial,
            const std::atomic<bool> *cancel) {
    Graph g;
    std::vector<Operation *> nonSymbol = addNodes(module, g);

    std::vector<EdgeList> lists(g.nodes.size());
    eco::forEachChunk(module.getContext(), g.nodes.size(),
                      [&](size_t lo, size_t hi) {
                          for (size_t i = lo; i < hi; ++i) {
                              if (cancel &&
                                  cancel->load(std::memory_order_relaxed))
                                  return;
                              collect(g.nodes[i].op, g, lists[i],
                                      keepUnusedAddressOf);
                          }
                      },
                      16, serial);
    if (cancel && cancel->load(std::memory_order_relaxed))
        return g;
    if (symrefValidate()) {
        // The dictionary walk must find exactly the same edges.
        for (size_t i = 0; i < g.nodes.size(); ++i) {
            EdgeList ref;
            collect(g.nodes[i].op, g, ref, keepUnusedAddressOf,
                    RefMode::Dictionary);
            if (ref != lists[i]) {
                llvm::errs() << "ECO_SYMREF_VALIDATE: edge mismatch in @"
                             << g.nodes[i].name.getValue() << " (fast "
                             << lists[i].size() << " edges, dictionary "
                             << ref.size() << ")\n";
                ::abort();
            }
        }
    }

    addEdges(g, lists);

    for (Operation *op : nonSymbol) {
        EdgeList l;
        collect(op, g, l, keepUnusedAddressOf);
        for (auto &e : l) {
            g.extraRoots.push_back(e.first);
            if (takesAddress(e.second))
                g.extraTakes.push_back(e.first);
        }
    }
    return g;
}

Graph build(ModuleOp module, const symscan::ProgramScan &scan,
            bool keepUnusedAddressOf, bool serial) {
    Graph g;
    addNodes(module, g);
    for (Node &n : g.nodes)
        if (n.isFunc)
            n.isDef = scan.defines(n.name);
    // The edges of one scan, without the references that the graph leaves out.
    auto edgesOf = [&](const symscan::SymbolScan &s) {
        EdgeList out;
        for (const symscan::Ref &r : s.refs) {
            uint8_t kind = r.bits & symscan::RefKinds;
            if (keepUnusedAddressOf && (r.bits & symscan::RefUnused))
                kind |= Address;
            if (int t = kind ? g.lookup(s.names[r.name]) : -1; t >= 0)
                out.push_back({(uint32_t)t, kind});
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    std::vector<EdgeList> lists(g.nodes.size());
    eco::forEachChunk(module.getContext(), lists.size(), [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi; ++i)
            if (const symscan::SymbolScan *s = scan.find(g.nodes[i].name))
                lists[i] = edgesOf(*s);
    }, 16, serial);
    addEdges(g, lists);
    for (const symscan::SymbolScan &s : scan.others)
        for (auto &e : edgesOf(s)) {
            g.extraRoots.push_back(e.first);
            if (takesAddress(e.second))
                g.extraTakes.push_back(e.first);
        }
    return g;
}

void forEachSymbolRef(Operation *op,
                      llvm::function_ref<void(SymbolRefAttr, bool)> fn) {
    forEachRef(op, RefMode::Fast, fn);
}

llvm::StringMap<bool> addressTakenByName(ModuleOp module) {
    Graph g = build(module);
    std::vector<char> taken(g.nodes.size(), 0);
    for (size_t i = 0; i < g.outTarget.size(); ++i)
        if (takesAddress(g.outKind[i]))
            taken[g.outTarget[i]] = 1;
    for (uint32_t t : g.extraTakes)
        taken[t] = 1;
    llvm::StringMap<bool> out;
    for (size_t i = 0; i < g.nodes.size(); ++i)
        if (g.nodes[i].isFunc && g.nodes[i].isDef)
            out[g.nodes[i].name.getValue()] = taken[i];
    return out;
}

} // namespace eco::symgraph
