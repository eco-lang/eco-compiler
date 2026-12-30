//===- EcoSymbolScan.cpp - What the whole-program passes read of a symbol --===//
//
// The blocks on every path from a function's entry to a return are the entry and its chain of immediate
// post-dominators, in the control-flow graph limited to blocks that can be reached and can reach a return. The
// post-dominators are found with the iterative algorithm of Cooper, Harvey and Kennedy, run on the reversed graph
// from a virtual exit that joins all the returns. Loops are the strongly connected components found by Tarjan's
// algorithm, where a single block counts only if it branches to itself. The depth-first walk that orders the reversed
// graph and Tarjan's algorithm are both written without recursion, so their depth is not limited by the call stack.
//
//===----------------------------------------------------------------------===//

#include "EcoSymbolScan.h"
#include "../EcoByteCodec.h"
#include "EcoParallel.h"
#include "EcoSymbolGraph.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/LLVMIR/LLVMTypes.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/CallInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"

#include <algorithm>
#include <functional>

using namespace mlir;

namespace eco::symscan {

static_assert(RefKinds == symgraph::AllEdgeKinds);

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
///
/// `inLoop` is set to a flag for each block, set when the block can be reached from the entry and lies on a cycle.
std::vector<char> certainBlocks(const Cfg &c, std::vector<char> &inLoop) {
    const uint32_t n = (uint32_t)c.blocks.size();
    std::vector<char> certain(n, 0);
    inLoop.assign(n, 0);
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
            inLoop[b] = 1;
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

/// Returns the number of operations in `func` that are not expected to fold into constants while it is translated.
uint64_t countInstructions(LLVM::LLVMFuncOp func) {
    llvm::DenseMap<Operation *, bool> folds;
    std::function<bool(Operation *)> foldable = [&](Operation *op) -> bool {
        if (op->hasTrait<OpTrait::ConstantLike>() ||
            isa<LLVM::AddressOfOp, LLVM::UndefOp, LLVM::PoisonOp, LLVM::ZeroOp>(op))
            return true;
        if (op->getNumRegions() || op->getNumResults() == 0 || isa<LLVM::CallOp, LLVM::CallIntrinsicOp>(op) ||
            !isMemoryEffectFree(op))
            return false;
        auto it = folds.find(op);
        if (it != folds.end())
            return it->second;
        folds[op] = false; // Ends the recursion if operands form a cycle.
        bool f = true;
        for (Value v : op->getOperands()) {
            Operation *d = v.getDefiningOp();
            if (!d || !foldable(d)) {
                f = false;
                break;
            }
        }
        return folds[op] = f;
    };
    uint64_t count = 0;
    func->walk([&](Operation *op) {
        if (isa<LLVM::LLVMFuncOp>(op) || op->getName().getStringRef().starts_with("llvm.intr.dbg"))
            return;
        if (!foldable(op))
            ++count;
    });
    return count;
}

/// Collects the references and calls of one symbol into a `SymbolScan`.
class Scanner {
public:
    Scanner(SymbolScan &scan, llvm::function_ref<Operation *(StringAttr)> functionNamed)
        : scan_(scan), functionNamed_(functionNamed) {}

    /// Records the symbols that `op` itself refers to.
    void references(Operation *op) {
        auto address = dyn_cast<LLVM::AddressOfOp>(op);
        if (!address) {
            symgraph::forEachSymbolRef(op, [&](SymbolRefAttr r, bool isCallee) {
                refer(r.getRootReference(), isCallee ? symgraph::Call : symgraph::Address | RefNamed);
            });
            return;
        }
        const StringAttr name = address.getGlobalNameAttr().getAttr();
        if (address->use_empty()) {
            refer(name, RefUnused | RefNamed);
            return;
        }
        auto function = dyn_cast_or_null<LLVM::LLVMFuncOp>(functionNamed_(name));
        uint8_t kind = symgraph::Call;
        for (OpOperand &use : address->getUses()) {
            auto call = dyn_cast<LLVM::CallOp>(use.getOwner());
            if (!function || !call || call.getCallee() || use.getOperandNumber() != 0) {
                kind = symgraph::Address;
                break;
            }
            if (call.getCalleeFunctionType() != function.getFunctionType())
                kind = symgraph::CallMismatch;
        }
        refer(name, kind | RefNamed);
    }

    /// Records `call`, whose block has the flags `block`.
    void call(LLVM::CallOp call, uint8_t block) {
        if (auto callee = call.getCalleeAttr()) {
            const uint32_t name = nameIndex(callee.getAttr());
            scan_.calls.push_back({name, uint8_t(block | CallHasCallee | CallDirect)});
            countAllocation(call, callee.getValue(), block);
            return;
        }
        auto address = call->getOperand(0).getDefiningOp<LLVM::AddressOfOp>();
        if (!address) {
            scan_.calls.push_back({kNoName, block});
            return;
        }
        const StringAttr name = address.getGlobalNameAttr().getAttr();
        auto function = dyn_cast_or_null<LLVM::LLVMFuncOp>(functionNamed_(name));
        const bool direct = function && call.getCalleeFunctionType() == function.getFunctionType();
        scan_.calls.push_back({nameIndex(name), uint8_t(block | (direct ? CallDirect : 0))});
        if (direct)
            countAllocation(call, name.getValue(), block);
    }

private:
    /// Returns the index of `name` in `names`, where it is added if it is new.
    uint32_t nameIndex(StringAttr name) {
        auto [it, inserted] = names_.try_emplace(name, uint32_t(scan_.names.size()));
        if (inserted)
            scan_.names.push_back(name);
        return it->second;
    }

    /// Adds `bits` to the reference to `name`.
    void refer(StringAttr name, uint8_t bits) {
        const uint32_t n = nameIndex(name);
        auto [it, inserted] = refs_.try_emplace(n, uint32_t(scan_.refs.size()));
        if (inserted)
            scan_.refs.push_back({n, bits});
        else
            scan_.refs[it->second].bits |= bits;
    }

    /// Adds the size to `ownBytes` if `call`, a direct call of `callee`, is an inline allocation outside any loop.
    void countAllocation(LLVM::CallOp call, StringRef callee, uint8_t block) {
        if (callee != "__eco_alloc_inline" || (block & CallInLoop))
            return;
        if (auto size = call->getOperand(0).getDefiningOp<LLVM::ConstantOp>())
            if (auto value = dyn_cast<IntegerAttr>(size.getValue()))
                scan_.ownBytes += value.getValue().getZExtValue();
    }

    SymbolScan &scan_;
    llvm::function_ref<Operation *(StringAttr)> functionNamed_;
    llvm::DenseMap<StringAttr, uint32_t> names_; ///< The index of each entry of `scan_.names`.
    llvm::DenseMap<uint32_t, uint32_t> refs_;    ///< The index in `scan_.refs` of the reference to each name.
};

} // namespace

SymbolScan scanSymbol(Operation *op, llvm::function_ref<Operation *(StringAttr)> functionNamed) {
    SymbolScan scan;
    Scanner scanner(scan, functionNamed);
    auto func = dyn_cast<LLVM::LLVMFuncOp>(op);
    if (!func || func.isExternal()) {
        op->walk([&](Operation *inner) { scanner.references(inner); });
        return scan;
    }
    scan.defined = true;
    Region &body = func.getBody();
    const Cfg cfg = buildCfg(body);
    std::vector<char> inLoop;
    const std::vector<char> certain = certainBlocks(cfg, inLoop);
    scan.ops = 2; // The function itself, and the one that the count starts from.
    scanner.references(op);
    for (uint32_t b = 0; b < cfg.blocks.size(); ++b) {
        const uint8_t flags = (inLoop[b] ? CallInLoop : 0) | (certain[b] ? CallCertain : 0);
        cfg.blocks[b]->walk([&](Operation *inner) {
            ++scan.ops;
            scanner.references(inner);
            if (auto call = dyn_cast<LLVM::CallOp>(inner))
                scanner.call(call, flags);
            else if (isa<LLVM::InlineAsmOp>(inner))
                scan.inlineAsm = true;
            else if (isa<LLVM::InvokeOp, LLVM::LandingpadOp>(inner) || isa<CallOpInterface>(inner))
                scan.otherCalls = true;
        });
    }
    scan.abiReason = abiReason(func);
    if (func.getSymName().ends_with("$cap"))
        scan.instructions = countInstructions(func);
    return scan;
}

ProgramScan scanProgram(ModuleOp module, bool serial, const std::atomic<bool> *cancel) {
    std::vector<Operation *> ops;
    llvm::DenseMap<StringAttr, Operation *> byName;
    for (Operation &op : *module.getBody()) {
        ops.push_back(&op);
        if (auto name = op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName()))
            byName[name] = &op;
    }
    std::vector<SymbolScan> scans(ops.size());
    eco::forEachChunk(module.getContext(), ops.size(), [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi && !(cancel && cancel->load(std::memory_order_relaxed)); ++i)
            scans[i] = scanSymbol(ops[i], [&](StringAttr name) { return byName.lookup(name); });
    }, 16, serial);
    ProgramScan program;
    program.made = true;
    program.symbols.reserve(ops.size());
    for (size_t i = 0; i < ops.size(); ++i) {
        if (auto name = ops[i]->getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName()))
            program.symbols[name] = std::move(scans[i]);
        else
            program.others.push_back(std::move(scans[i]));
    }
    return program;
}

void completeScan(ModuleOp module, ProgramScan &scan) {
    llvm::DenseMap<StringAttr, Operation *> byName;
    std::vector<std::pair<StringAttr, Operation *>> missing;
    scan.others.clear();
    std::vector<Operation *> others;
    for (Operation &op : *module.getBody()) {
        auto name = op.getAttrOfType<StringAttr>(SymbolTable::getSymbolAttrName());
        if (!name) {
            others.push_back(&op);
            continue;
        }
        byName[name] = &op;
        if (!scan.symbols.count(name))
            missing.push_back({name, &op});
    }
    auto named = [&](StringAttr name) { return byName.lookup(name); };
    std::vector<SymbolScan> scans(missing.size());
    eco::forEachChunk(module.getContext(), missing.size(), [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi; ++i)
            scans[i] = scanSymbol(missing[i].second, named);
    });
    for (size_t i = 0; i < missing.size(); ++i)
        scan.symbols[missing[i].first] = std::move(scans[i]);
    for (Operation *op : others)
        scan.others.push_back(scanSymbol(op, named));
    scan.made = true;
}

void encodeScan(const ProgramScan &scan, bytes::Writer &w) {
    std::vector<StringAttr> order;
    for (auto &s : scan.symbols)
        order.push_back(s.first);
    llvm::sort(order, [](StringAttr a, StringAttr b) { return a.getValue() < b.getValue(); });
    // Every name once, those of the symbols first.
    llvm::DenseMap<StringAttr, uint32_t> number;
    std::vector<StringAttr> names;
    auto add = [&](StringAttr n) {
        if (number.try_emplace(n, uint32_t(names.size())).second)
            names.push_back(n);
    };
    for (StringAttr n : order)
        add(n);
    for (StringAttr n : order)
        for (StringAttr used : scan.symbols.find(n)->second.names)
            add(used);
    w.u32(uint32_t(names.size()));
    for (StringAttr n : names)
        w.str(n.getValue());
    w.u32(uint32_t(order.size()));
    for (StringAttr n : order) {
        const SymbolScan &s = scan.symbols.find(n)->second;
        w.u8(uint8_t(s.defined | s.inlineAsm << 1 | s.otherCalls << 2));
        w.u32(uint32_t(s.names.size()));
        for (StringAttr used : s.names)
            w.u32(number.lookup(used));
        w.u32(uint32_t(s.refs.size()));
        for (const Ref &r : s.refs) {
            w.u32(r.name);
            w.u8(r.bits);
        }
        w.u32(uint32_t(s.calls.size()));
        for (const Call &c : s.calls) {
            w.u32(c.name);
            w.u8(c.bits);
        }
        w.u64(s.ops);
        w.u64(s.instructions);
        w.u64(s.ownBytes);
        w.str(s.abiReason);
    }
}

void decodeScan(bytes::Reader &r, MLIRContext *context, ProgramScan &scan) {
    std::vector<StringAttr> names(r.count(4));
    for (StringAttr &n : names)
        n = StringAttr::get(context, r.str());
    const uint32_t symbols = r.count(41);
    if (symbols > names.size())
        r.fail();
    if (r.ok())
        scan.symbols.reserve(symbols);
    for (uint32_t i = 0; i < symbols && r.ok(); ++i) {
        SymbolScan s;
        const uint8_t flags = r.u8();
        s.defined = flags & 1;
        s.inlineAsm = flags & 2;
        s.otherCalls = flags & 4;
        s.names.resize(r.count(4));
        for (StringAttr &n : s.names) {
            const uint32_t k = r.u32();
            if (k >= names.size())
                return r.fail();
            n = names[k];
        }
        s.refs.resize(r.count(5));
        for (Ref &ref : s.refs) {
            ref.name = r.u32();
            ref.bits = r.u8();
            if (ref.name >= s.names.size())
                return r.fail();
        }
        s.calls.resize(r.count(5));
        for (Call &c : s.calls) {
            c.name = r.u32();
            c.bits = r.u8();
            if (c.name >= s.names.size() && c.name != kNoName)
                return r.fail();
        }
        s.ops = r.u64();
        s.instructions = r.u64();
        s.ownBytes = r.u64();
        s.abiReason = r.str();
        if (flags > 7)
            return r.fail();
        scan.symbols[names[i]] = std::move(s);
    }
}

const ProgramScan &scanOnce(ModuleOp module, ProgramScan *shared, ProgramScan &own) {
    ProgramScan &scan = shared ? *shared : own;
    if (!scan.made)
        scan = scanProgram(module);
    return scan;
}

} // namespace eco::symscan
