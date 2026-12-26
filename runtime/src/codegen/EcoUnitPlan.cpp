//===- EcoUnitPlan.cpp - Cut a program into lazily lowered units ----------===//
//
// What the plan needs to know of a function's body comes from its `symscan::SymbolScan`.
//
//===----------------------------------------------------------------------===//

#include "EcoUnitPlan.h"
#include "EcoSplit.h"
#include "EcoByteCodec.h"
#include "Passes.h"

#include "Passes/EcoParallel.h"
#include "Passes/EcoSymbolScan.h"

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

std::vector<std::string> certainCallees(Operation *op) {
    const symscan::SymbolScan scan = symscan::scanSymbol(op, [](StringAttr) { return nullptr; });
    std::vector<std::string> out;
    std::vector<char> seen(scan.names.size(), 0);
    for (const symscan::Call &c : scan.calls)
        if ((c.bits & symscan::CallHasCallee) && (c.bits & symscan::CallCertain) && !seen[c.name]++)
            out.push_back(scan.names[c.name].getValue().str());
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

llvm::Expected<UnitPlan> buildUnitPlan(ModuleOp module, unsigned maxOps, symscan::ProgramScan *scan) {
    UnitPlan plan;
    plan.maxOps = maxOps;
    ProgramIndex &index = plan.index;
    symscan::ProgramScan own;
    const symscan::ProgramScan &scans = symscan::scanOnce(module, scan, own);
    std::vector<LLVM::LLVMFuncOp> funcs;
    for (auto f : module.getOps<LLVM::LLVMFuncOp>())
        if (scans.defines(f.getSymNameAttr()))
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
    // Appends the defined functions that `s` names, except as the callee of a direct call.
    auto namedBy = [&](const symscan::SymbolScan &s, std::vector<uint32_t> &out) {
        for (const symscan::Ref &r : s.refs)
            if (r.bits & symscan::RefNamed)
                if (auto it = byAttr.find(s.names[r.name]); it != byAttr.end())
                    out.push_back(it->second);
    };
    eco::forEachChunk(ctx, n, [&](size_t lo, size_t hi) {
        for (size_t i = lo; i < hi; ++i) {
            const symscan::SymbolScan &s = *scans.find(funcs[i].getSymNameAttr());
            namedBy(s, named[i]);
            IndexedFunction &fn = index.functions[i];
            fn.ops = (uint32_t)std::min<uint64_t>(s.ops, UINT32_MAX);
            fn.abiReason = s.abiReason;
            fn.lazyCallable = fn.abiReason.empty();
            // Each callee once, in the order of its first call, and of its first call that is certain to run.
            std::vector<char> seen(s.names.size(), 0), seenCertain(s.names.size(), 0);
            for (const symscan::Call &c : s.calls) {
                if (!(c.bits & symscan::CallHasCallee))
                    continue;
                const bool first = !seen[c.name], firstCertain = (c.bits & symscan::CallCertain) && !seenCertain[c.name];
                if (!first && !firstCertain)
                    continue;
                seen[c.name] = 1;
                seenCertain[c.name] |= firstCertain;
                auto it = byAttr.find(s.names[c.name]);
                if (it == byAttr.end())
                    continue;
                if (first)
                    allCallees[i].push_back(it->second);
                if (firstCertain)
                    certain[i].push_back(it->second);
            }
        }
    });

    std::vector<char> taken(n, 0);
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t t : named[i])
            taken[t] = 1;
    for (auto g : module.getOps<LLVM::GlobalOp>()) {
        std::vector<uint32_t> refs;
        namedBy(*scans.find(g.getSymNameAttr()), refs);
        for (uint32_t t : refs)
            taken[t] = 1;
    }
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
