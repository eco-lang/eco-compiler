//===- EcoUnitPlan.cpp - Cut a program into lazily lowered units ----------===//
//
// The blocks on every path from a function's entry to a return are the entry and its chain of immediate
// post-dominators, in the control-flow graph limited to blocks that can be reached and can reach a return. The
// post-dominators are found with the iterative algorithm of Cooper, Harvey and Kennedy, run on the reversed graph
// from a virtual exit that joins all the returns. Loops are the strongly connected components found by Tarjan's
// algorithm, where a single block counts only if it branches to itself. The depth-first walk that orders the reversed
// graph and Tarjan's algorithm are both written without recursion, so their depth is not limited by the call stack.
//
//===----------------------------------------------------------------------===//

#include "EcoUnitPlan.h"
#include "EcoSplit.h"
#include "EcoByteCodec.h"
#include "Passes.h"

#include "Passes/EcoParallel.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/LLVMIR/LLVMTypes.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/BuiltinTypes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringSet.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <deque>

using namespace mlir;

namespace eco {

namespace {

/// The control-flow graph of one function body. A block is identified by its position in the region.
///
/// It does not own the blocks, and is valid until the function's blocks or their terminators change.
struct Cfg {
    std::vector<Block *> blocks;
    std::vector<std::vector<uint32_t>> succ, pred; ///< Each neighbour once, however many edges lead to it.
    std::vector<char> isReturn;   ///< Whether each block ends in `llvm.return`.
};

/// Builds the control-flow graph of `body`, which may be empty.
Cfg buildCfg(Region &body) {
    Cfg c;
    llvm::DenseMap<Block *, uint32_t> num;
    for (Block &b : body) {
        num[&b] = (uint32_t)c.blocks.size();
        c.blocks.push_back(&b);
    }
    const size_t n = c.blocks.size();
    c.succ.resize(n);
    c.pred.resize(n);
    c.isReturn.assign(n, 0);
    for (uint32_t i = 0; i < n; ++i) {
        Block *b = c.blocks[i];
        if (b->empty())
            continue;
        Operation *term = &b->back();
        if (isa<LLVM::ReturnOp>(term))
            c.isReturn[i] = 1;
        for (Block *s : term->getSuccessors()) {
            uint32_t j = num.lookup(s);
            if (std::find(c.succ[i].begin(), c.succ[i].end(), j) == c.succ[i].end()) {
                c.succ[i].push_back(j);
                c.pred[j].push_back(i);
            }
        }
    }
    return c;
}

/// Returns a flag for each block of `c`, set when a call in the block is certain to run with the function, in the sense
/// of the file comment of EcoUnitPlan.h.
std::vector<char> certainBlocks(const Cfg &c) {
    const uint32_t n = (uint32_t)c.blocks.size();
    std::vector<char> certain(n, 0);
    if (n == 0)
        return certain;

    std::vector<char> reach(n, 0);
    {
        std::vector<uint32_t> work{0};
        reach[0] = 1;
        while (!work.empty()) {
            uint32_t b = work.back();
            work.pop_back();
            for (uint32_t s : c.succ[b])
                if (!reach[s]) {
                    reach[s] = 1;
                    work.push_back(s);
                }
        }
    }
    // R is the set of reachable blocks that can reach a return.
    std::vector<char> inR(n, 0);
    {
        std::vector<uint32_t> work;
        for (uint32_t b = 0; b < n; ++b)
            if (reach[b] && c.isReturn[b]) {
                inR[b] = 1;
                work.push_back(b);
            }
        while (!work.empty()) {
            uint32_t b = work.back();
            work.pop_back();
            for (uint32_t p : c.pred[b])
                if (reach[p] && !inR[p]) {
                    inR[p] = 1;
                    work.push_back(p);
                }
        }
    }

    if (!inR[0]) {
        certain[0] = 1;   // The function never returns.
    } else {
        // The virtual exit is numbered after the last block.
        const uint32_t exitNode = n;
        auto rsucc = [&](uint32_t b, auto &&f) {   // Visits successors in the reversed graph.
            if (b == exitNode) {
                for (uint32_t r = 0; r < n; ++r)
                    if (inR[r] && c.isReturn[r])
                        f(r);
            } else {
                for (uint32_t p : c.pred[b])
                    if (inR[p])
                        f(p);
            }
        };
        std::vector<uint32_t> order;   // Post-order of the reversed graph.
        std::vector<int> po(n + 1, -1);
        {
            std::vector<std::pair<uint32_t, std::vector<uint32_t>>> stack;
            std::vector<char> seen(n + 1, 0);
            auto children = [&](uint32_t b) {
                std::vector<uint32_t> ch;
                rsucc(b, [&](uint32_t x) { ch.push_back(x); });
                std::reverse(ch.begin(), ch.end());
                return ch;
            };
            seen[exitNode] = 1;
            stack.push_back({exitNode, children(exitNode)});
            while (!stack.empty()) {
                auto &top = stack.back();
                if (top.second.empty()) {
                    po[top.first] = (int)order.size();
                    order.push_back(top.first);
                    stack.pop_back();
                    continue;
                }
                uint32_t x = top.second.back();
                top.second.pop_back();
                if (!seen[x]) {
                    seen[x] = 1;
                    stack.push_back({x, children(x)});
                }
            }
        }
        // An immediate dominator in the reversed graph is an immediate post-dominator in `c`.
        std::vector<int> idom(n + 1, -1);
        idom[exitNode] = (int)exitNode;
        auto intersect = [&](int a, int b) {
            while (a != b) {
                while (po[a] < po[b])
                    a = idom[a];
                while (po[b] < po[a])
                    b = idom[b];
            }
            return a;
        };
        // Predecessors in the reversed graph are successors in `c` that are in R, and the virtual exit for a return
        // block.
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto it = order.rbegin(); it != order.rend(); ++it) {
                uint32_t b = *it;
                if (b == exitNode)
                    continue;
                int newIdom = -1;
                auto consider = [&](uint32_t p) {
                    if (idom[p] < 0)
                        return;
                    newIdom = newIdom < 0 ? (int)p : intersect((int)p, newIdom);
                };
                if (c.isReturn[b])
                    consider(exitNode);
                for (uint32_t s : c.succ[b])
                    if (inR[s])
                        consider(s);
                if (newIdom >= 0 && idom[b] != newIdom) {
                    idom[b] = newIdom;
                    changed = true;
                }
            }
        }
        for (int b = 0; b != (int)exitNode && b >= 0; b = idom[b])
            certain[b] = 1;
    }

    // The loops are taken over every reachable block, not only R, so one that is never left can count too.
    std::vector<int> index(n, -1), low(n, 0), comp(n, -1);
    std::vector<char> onStack(n, 0);
    std::vector<uint32_t> sstack;
    std::vector<std::vector<uint32_t>> comps;
    int counter = 0;
    for (uint32_t root = 0; root < n; ++root) {
        if (!reach[root] || index[root] >= 0)
            continue;
        std::vector<std::pair<uint32_t, size_t>> call{{root, 0}};
        index[root] = low[root] = counter++;
        sstack.push_back(root);
        onStack[root] = 1;
        while (!call.empty()) {
            auto &[v, k] = call.back();
            if (k < c.succ[v].size()) {
                uint32_t w = c.succ[v][k++];
                if (index[w] < 0) {
                    index[w] = low[w] = counter++;
                    sstack.push_back(w);
                    onStack[w] = 1;
                    call.push_back({w, 0});
                } else if (onStack[w]) {
                    low[v] = std::min(low[v], index[w]);
                }
                continue;
            }
            if (low[v] == index[v]) {
                std::vector<uint32_t> cc;
                uint32_t w;
                do {
                    w = sstack.back();
                    sstack.pop_back();
                    onStack[w] = 0;
                    comp[w] = (int)comps.size();
                    cc.push_back(w);
                } while (w != v);
                comps.push_back(std::move(cc));
            }
            uint32_t done = v;
            call.pop_back();
            if (!call.empty())
                low[call.back().first] = std::min(low[call.back().first], low[done]);
        }
    }
    // Chosen before any block is added, so a block that is added only as part of a loop does not cause another loop
    // to be added.
    std::vector<char> addComp(comps.size(), 0);
    for (size_t k = 0; k < comps.size(); ++k) {
        const auto &cc = comps[k];
        bool nontrivial = cc.size() > 1;
        if (!nontrivial)
            for (uint32_t s : c.succ[cc[0]])
                nontrivial |= s == cc[0];
        if (!nontrivial)
            continue;
        for (uint32_t b : cc) {
            if (certain[b])
                addComp[k] = 1;
            for (uint32_t p : c.pred[b])
                if (certain[p] && comp[p] != (int)k)
                    addComp[k] = 1;
        }
    }
    for (uint32_t b = 0; b < n; ++b)
        if (comp[b] >= 0 && addComp[comp[b]])
            certain[b] = 1;
    return certain;
}

/// Returns the callees of the direct `llvm.call`s in the blocks of `c` that are flagged in `blocks`, in block and
/// operation order, each once. A null `blocks` means every block. `func` is not used.
std::vector<StringAttr> directCallees(LLVM::LLVMFuncOp func, const Cfg &c,
                                      const std::vector<char> *blocks) {
    std::vector<StringAttr> out;
    llvm::DenseSet<StringAttr> seen;
    for (uint32_t b = 0; b < c.blocks.size(); ++b) {
        if (blocks && !(*blocks)[b])
            continue;
        c.blocks[b]->walk([&](LLVM::CallOp call) {
            if (auto callee = call.getCalleeAttr())
                if (seen.insert(callee.getAttr()).second)
                    out.push_back(callee.getAttr());
        });
    }
    (void)func;
    return out;
}

/// Returns the first reason found not to rely on the JIT's lazy resolver to preserve the arguments of a call to `f`,
/// or an empty string if none is found. It does not look inside a struct or array parameter.
///
/// The resolver saves the registers in which the C calling convention passes integer, pointer, `float` and `double`
/// arguments. What the function refuses is another calling convention, a vector or `x86_fp80` parameter, and a
/// parameter with one of the `inalloca`, `preallocated` or Swift attributes.
std::string abiReason(LLVM::LLVMFuncOp f) {
    if (f.getCConv() != LLVM::cconv::CConv::C)
        return "calling convention " +
               LLVM::cconv::stringifyCConv(f.getCConv()).str();
    LLVM::LLVMFunctionType type = f.getFunctionType();
    for (unsigned i = 0; i < type.getNumParams(); ++i) {
        Type t = type.getParams()[i];
        if (isa<VectorType>(t) || LLVM::isCompatibleVectorType(t))
            return "vector parameter " + std::to_string(i);
        if (isa<Float80Type>(t))
            return "x86_fp80 parameter " + std::to_string(i);
        for (const char *attr : {"llvm.inalloca", "llvm.preallocated", "llvm.swiftself",
                                 "llvm.swifterror", "llvm.swiftasync"})
            if (f.getArgAttr(i, attr))
                return std::string(attr + 5) + " parameter " + std::to_string(i);
    }
    return "";
}

} // namespace

std::vector<std::string> certainCallees(Operation *op) {
    auto func = cast<LLVM::LLVMFuncOp>(op);
    std::vector<std::string> out;
    if (func.getBody().empty())
        return out;
    Cfg c = buildCfg(func.getBody());
    std::vector<char> certain = certainBlocks(c);
    for (StringAttr s : directCallees(func, c, &certain))
        out.push_back(s.getValue().str());
    return out;
}

llvm::Expected<unsigned> unitMaxOpsFromEnvironment() {
    const char *e = std::getenv("ECO_JIT_UNIT_MAX_OPS");
    if (!e)
        return kDefaultUnitMaxOps;
    llvm::StringRef s(e);
    unsigned long long v = 0;
    if (s.empty() || s.getAsInteger(10, v) || v > 4294967295ULL || !std::isdigit((unsigned char)s[0]))
        return llvm::createStringError(
            std::errc::invalid_argument,
            "ECO_JIT_UNIT_MAX_OPS must be a decimal number from 0 to 4294967295, not '%s'", e);
    return (unsigned)v;
}

llvm::Expected<UnitPlan> buildUnitPlan(ModuleOp module, unsigned maxOps) {
    UnitPlan plan;
    plan.maxOps = maxOps;
    ProgramIndex &index = plan.index;
    std::vector<LLVM::LLVMFuncOp> funcs;
    for (auto f : module.getOps<LLVM::LLVMFuncOp>())
        if (!f.isExternal())
            funcs.push_back(f);
    const size_t n = funcs.size();
    index.functions.resize(n);
    llvm::DenseMap<StringAttr, uint32_t> byAttr;
    for (uint32_t i = 0; i < n; ++i) {
        IndexedFunction &fn = index.functions[i];
        fn.mlirName = funcs[i].getSymName().str();
        fn.name = fn.mlirName == "main" ? "eco_main" : fn.mlirName;
        if (!index.byName.try_emplace(fn.name, i).second)
            return llvm::createStringError(std::errc::invalid_argument,
                                           "the module defines both 'main' and 'eco_main'");
        byAttr[funcs[i].getSymNameAttr()] = i;
    }

    // `named` holds the functions that each function names other than as the callee of a direct call.
    std::vector<std::vector<uint32_t>> allCallees(n), certain(n), named(n);
    MLIRContext *ctx = module.getContext();
    // Appends the defined functions that the attributes of `op` name, except a call's callee.
    auto namedBy = [&](Operation *op, std::vector<uint32_t> &out) {
        const bool isCall = isa<LLVM::CallOp>(op);
        for (NamedAttribute na : op->getAttrs()) {
            if (isCall && na.getName() == "callee")
                continue;
            na.getValue().walk([&](SymbolRefAttr s) {
                auto it = byAttr.find(s.getRootReference());
                if (it != byAttr.end())
                    out.push_back(it->second);
            });
        }
    };
    eco::forEachChunk(ctx, n, [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi; ++i) {
            LLVM::LLVMFuncOp f = funcs[i];
            uint64_t ops = 1;
            f->walk([&](Operation *op) {
                ++ops;
                namedBy(op, named[i]);
            });
            IndexedFunction &fn = index.functions[i];
            fn.ops = (uint32_t)std::min<uint64_t>(ops, UINT32_MAX);
            fn.abiReason = abiReason(f);
            fn.lazyCallable = fn.abiReason.empty();
            Cfg c = buildCfg(f.getBody());
            std::vector<char> cb = certainBlocks(c);
            for (StringAttr s : directCallees(f, c, nullptr)) {
                auto it = byAttr.find(s);
                if (it != byAttr.end())
                    allCallees[i].push_back(it->second);
            }
            for (StringAttr s : directCallees(f, c, &cb)) {
                auto it = byAttr.find(s);
                if (it != byAttr.end())
                    certain[i].push_back(it->second);
            }
        }
    });

    std::vector<char> taken(n, 0);
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t t : named[i])
            taken[t] = 1;
    for (auto g : module.getOps<LLVM::GlobalOp>())
        if (!g.getInitializerRegion().empty())
            g.getInitializerRegion().walk([&](Operation *op) {
                std::vector<uint32_t> refs;
                namedBy(op, refs);
                for (uint32_t t : refs)
                    taken[t] = 1;
            });
    std::vector<int64_t> soleCaller(n, -1);   // -1 for none, -2 for two or more.
    for (uint32_t f = 0; f < n; ++f)
        for (uint32_t g : allCallees[f])
            soleCaller[g] = soleCaller[g] == -1 ? (int64_t)f : -2;
    int64_t initIdx = -1, mainIdx = -1;
    if (auto it = index.byName.find("__eco_init_globals"); it != index.byName.end())
        initIdx = it->second;
    if (auto it = index.byName.find("eco_main"); it != index.byName.end())
        mainIdx = it->second;
    std::vector<std::vector<uint32_t>> children(n);
    std::vector<char> hasParent(n, 0);
    for (uint32_t f = 0; f < n; ++f)
        for (uint32_t g : certain[f])
            if (soleCaller[g] == (int64_t)f && g != f && !taken[g] && (int64_t)g != initIdx &&
                (int64_t)g != mainIdx) {
                children[f].push_back(g);
                hasParent[g] = 1;
            }
    auto byNameLess = [&](uint32_t a, uint32_t b) {
        return index.functions[a].name < index.functions[b].name;
    };
    for (auto &ch : children)
        std::sort(ch.begin(), ch.end(), byNameLess);

    // A group is a unit before it is numbered.
    std::vector<uint32_t> byName(n);
    for (uint32_t i = 0; i < n; ++i)
        byName[i] = i;
    std::sort(byName.begin(), byName.end(), byNameLess);
    std::vector<int64_t> groupOf(n, -1);
    std::vector<std::vector<uint32_t>> groups;
    // Cuts the tree under `root` into groups.
    auto grow = [&](uint32_t root) {
        std::vector<uint32_t> heads{root};
        while (!heads.empty()) {
            const uint32_t h = heads.back();
            heads.pop_back();
            if (groupOf[h] >= 0)
                continue;
            const int64_t gid = (int64_t)groups.size();
            std::vector<uint32_t> members{h};
            groupOf[h] = gid;
            uint64_t ops = index.functions[h].ops;
            std::deque<uint32_t> queue{h};
            std::vector<uint32_t> split;
            while (!queue.empty()) {
                const uint32_t f = queue.front();
                queue.pop_front();
                for (uint32_t g : children[f]) {
                    if (groupOf[g] >= 0)
                        continue;
                    if (ops + index.functions[g].ops > maxOps) {
                        split.push_back(g);
                        continue;
                    }
                    groupOf[g] = gid;
                    ops += index.functions[g].ops;
                    members.push_back(g);
                    queue.push_back(g);
                }
            }
            groups.push_back(std::move(members));
            for (auto it = split.rbegin(); it != split.rend(); ++it)
                heads.push_back(*it);
        }
    };
    for (uint32_t i : byName)
        if (!hasParent[i])
            grow(i);
    // What is left is on a cycle of sole callers or hangs off one, so no root reaches it.
    for (uint32_t i : byName)
        if (groupOf[i] < 0)
            grow(i);

    std::vector<char> visited(n, 0);
    std::vector<int64_t> unitOfGroup(groups.size(), -1);
    // Gives the unit that holds `f` the next number, unless it has one.
    auto place = [&](uint32_t f) {
        const int64_t gid = groupOf[f];
        if (unitOfGroup[gid] >= 0)
            return;
        unitOfGroup[gid] = (int64_t)plan.units.size();
        Unit unit;
        unit.members = groups[gid];
        std::sort(unit.members.begin() + 1, unit.members.end(), byNameLess);
        for (uint32_t m : unit.members) {
            unit.ops += index.functions[m].ops;
            index.functions[m].unit = (uint32_t)unitOfGroup[gid];
            unit.pinned |= !index.functions[m].lazyCallable;
        }
        plan.units.push_back(std::move(unit));
    };
    auto dfs = [&](uint32_t root) {
        if (visited[root])
            return;
        std::vector<std::pair<uint32_t, size_t>> stack{{root, 0}};
        visited[root] = 1;
        place(root);
        while (!stack.empty()) {
            auto &[v, k] = stack.back();
            if (k == allCallees[v].size()) {
                stack.pop_back();
                continue;
            }
            uint32_t w = allCallees[v][k++];
            if (!visited[w]) {
                visited[w] = 1;
                place(w);
                stack.push_back({w, 0});
            }
        }
    };
    if (initIdx >= 0)
        dfs((uint32_t)initIdx);
    if (mainIdx >= 0)
        dfs((uint32_t)mainIdx);
    for (uint32_t i : byName)
        dfs(i);
    return plan;
}

namespace {
/// The bytes that an encoded plan starts with, which name the format and its version.
constexpr llvm::StringLiteral kPlanMagic("eco-unit-plan=1\n");
} // namespace

std::string encodeUnitPlan(const UnitPlan &plan) {
    bytes::Writer w;
    w.raw(kPlanMagic);
    w.u32(plan.maxOps);
    w.u32((uint32_t)plan.index.functions.size());
    for (const IndexedFunction &f : plan.index.functions) {
        w.str(f.name);
        w.str(f.mlirName);
        w.u32(f.unit);
        w.u32(f.ops);
        w.u8(f.lazyCallable ? 1 : 0);
        w.str(f.abiReason);
    }
    w.u32((uint32_t)plan.units.size());
    for (const Unit &u : plan.units) {
        w.u32s(u.members);
        w.u64(u.ops);
        w.u8(u.pinned ? 1 : 0);
    }
    return w.take();
}

llvm::Expected<UnitPlan> decodeUnitPlan(llvm::StringRef in) {
    auto bad = [](const llvm::Twine &why) {
        return llvm::createStringError(llvm::Twine("unit plan: ") + why);
    };
    bytes::Reader r(in);
    r.expect(kPlanMagic);
    UnitPlan plan;
    plan.maxOps = r.u32();
    // The least a function takes: three empty strings and two numbers of 4 bytes each, and a flag of 1.
    const uint32_t n = r.count(21);
    plan.index.functions.resize(n);
    for (IndexedFunction &f : plan.index.functions) {
        f.name = r.str();
        f.mlirName = r.str();
        f.unit = r.u32();
        f.ops = r.u32();
        f.lazyCallable = r.flag();
        f.abiReason = r.str();
        if (!r.ok())
            return bad("truncated function");
    }
    // The least a unit takes: an empty array of 4 bytes, a number of 8 and a flag of 1.
    const uint32_t units = r.count(13);
    plan.units.resize(units);
    for (Unit &u : plan.units) {
        u.members = r.u32s();
        u.ops = r.u64();
        u.pinned = r.flag();
        if (!r.ok())
            return bad("truncated unit");
    }
    if (!r.atEnd())
        return bad("malformed or trailing bytes");
    for (uint32_t i = 0; i < n; ++i) {
        const IndexedFunction &f = plan.index.functions[i];
        if (f.name != (f.mlirName == "main" ? "eco_main" : f.mlirName))
            return bad("function " + llvm::Twine(i) + ": name and MLIR name disagree");
        if (!plan.index.byName.try_emplace(f.name, i).second)
            return bad("function name " + f.name + " twice");
        if (f.unit >= units)
            return bad("function " + f.name + ": unit out of range");
    }
    std::vector<char> seen(n, 0);
    for (uint32_t u = 0; u < units; ++u) {
        const Unit &unit = plan.units[u];
        if (unit.members.empty())
            return bad("unit " + llvm::Twine(u) + " is empty");
        uint64_t ops = 0;
        bool pinned = false;
        for (uint32_t m : unit.members) {
            if (m >= n || seen[m])
                return bad("unit " + llvm::Twine(u) + ": member out of range or in two units");
            seen[m] = 1;
            if (plan.index.functions[m].unit != u)
                return bad("unit " + llvm::Twine(u) + ": a member names another unit");
            ops += plan.index.functions[m].ops;
            pinned |= !plan.index.functions[m].lazyCallable;
        }
        if (ops != unit.ops || pinned != unit.pinned)
            return bad("unit " + llvm::Twine(u) + ": ops or pinned disagree with its members");
    }
    for (uint32_t i = 0; i < n; ++i)
        if (!seen[i])
            return bad("function " + plan.index.functions[i].name + " is in no unit");
    if (auto it = plan.index.byName.find("__eco_init_globals");
        it != plan.index.byName.end() && plan.index.functions[it->second].unit != 0)
        return bad("__eco_init_globals is not in unit 0");
    return std::move(plan);
}

std::vector<std::vector<uint32_t>> buildUnitRefs(const SplitFacts &facts, const UnitPlan &plan,
                                                 const std::atomic<bool> *cancel, uint8_t edgeKinds) {
    const auto &fns = plan.index.functions;
    std::vector<std::vector<llvm::StringRef>> members(plan.units.size());
    for (uint32_t u = 0; u < plan.units.size(); ++u)
        for (uint32_t m : plan.units[u].members)
            members[u].push_back(fns[m].mlirName);
    return referencedUnits(facts, members, [&](llvm::StringRef mlirName) -> uint32_t {
        auto it = plan.index.byName.find(mlirName == "main" ? "eco_main" : mlirName);
        return it == plan.index.byName.end() ? UINT32_MAX : fns[it->second].unit;
    }, cancel, edgeKinds);
}

std::vector<std::vector<uint32_t>> buildSpeculationRefs(const SplitFacts &facts, const UnitPlan &plan,
                                                        const std::atomic<bool> *cancel, uint8_t edgeKinds) {
    std::vector<std::vector<uint32_t>> refs = buildUnitRefs(facts, plan, cancel, edgeKinds);
    const auto &fns = plan.index.functions;
    const uint32_t units = (uint32_t)plan.units.size();
    // A transparent unit holds closure wrappers alone.
    std::vector<char> transparent(units, 0);
    for (uint32_t u = 0; u < units; ++u) {
        const auto &members = plan.units[u].members;
        transparent[u] = !members.empty() &&
                         std::all_of(members.begin(), members.end(), [&](uint32_t m) {
                             return isClosureWrapperName(fns[m].mlirName);
                         });
    }
    std::vector<std::vector<uint32_t>> out(refs.size());
    std::vector<uint32_t> seen(units, UINT32_MAX);   // The last unit whose list reached each unit.
    for (uint32_t u = 0; u < refs.size(); ++u) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            break;
        seen[u] = u;
        std::vector<uint32_t> found, work;
        auto reach = [&](uint32_t r) {
            if (r < units && seen[r] != u) {
                seen[r] = u;
                work.push_back(r);
            }
        };
        for (uint32_t r : refs[u])
            reach(r);
        while (!work.empty()) {
            const uint32_t r = work.back();
            work.pop_back();
            if (!transparent[r]) {
                found.push_back(r);
                continue;
            }
            for (uint32_t t : refs[r])
                reach(t);
        }
        std::sort(found.begin(), found.end());
        out[u] = std::move(found);
    }
    return out;
}

} // namespace eco
