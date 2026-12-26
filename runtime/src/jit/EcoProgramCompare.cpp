//===- EcoProgramCompare.cpp - Compare two lowered forms of a program -----===//

#include "EcoProgramCompare.h"

#include "EcoProgramItems.h"
#include "EcoUnitLowering.h"
#include "EcoUnitPlan.h"

#include "mlir/IR/Threading.h"
#include "llvm/Support/raw_ostream.h"

#include <limits>
#include <mutex>
#include <set>
#include <vector>

using namespace mlir;

namespace eco {

std::string printModuleInFull(ModuleOp module) {
    std::string text;
    llvm::raw_string_ostream os(text);
    OpPrintingFlags flags;
    flags.printGenericOpForm(true).enableDebugInfo(true, false).assumeVerified(true)
        .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())
        .elideLargeResourceString(std::numeric_limits<int64_t>::max());
    module->print(os, flags);
    return text;
}

std::string firstDifference(const std::string &x, const std::string &y, const std::string &what) {
    size_t at = 0, line = 1;
    while (at < x.size() && at < y.size() && x[at] == y[at])
        line += x[at++] == '\n';
    auto lineOf = [&](const std::string &t) {
        size_t s0 = t.rfind('\n', at ? at - 1 : 0);
        s0 = s0 == std::string::npos ? 0 : s0 + 1;
        const size_t e = t.find('\n', at);
        return t.substr(s0, (e == std::string::npos ? t.size() : e) - s0).substr(0, 400);
    };
    return what + " differs at line " + std::to_string(line) + "\n  first:  " + lineOf(x) + "\n  second: " + lineOf(y);
}

llvm::Expected<ProgramComparison>
comparePrograms(ModuleOp a, ModuleOp b, uint64_t unitMaxOps, llvm::ArrayRef<SplitFactsParams> levels,
                unsigned globalsPerSlice, const std::function<void(const std::string &)> &report,
                const std::function<void(const std::string &, const std::string &)> &differing,
                symscan::ProgramScan *scanB) {
    ProgramComparison out;
    std::mutex mutex;   // Held while `differ` counts and reports.
    auto differ = [&](const std::string &what) {
        std::lock_guard<std::mutex> lock(mutex);
        if (out.differences++ < 12)
            report(what);
    };
    // Compares two modules that were cut out of the programs, and frees them.
    auto compare = [&](auto x, auto y, const std::string &what) {
        if (!x || !y) {
            std::string why = what + ": ";
            if (!x)
                why += llvm::toString(x.takeError());
            if (!y)
                why += llvm::toString(y.takeError());
            differ(why);
        } else {
            const std::string s = printModuleInFull(**x), t = printModuleInFull(**y);
            if (s != t) {
                differ(firstDifference(s, t, what));
                if (differing)
                    differing(s, t);
            }
        }
        if (x)
            x->release()->erase();
        if (y)
            y->release()->erase();
    };

    auto planA = buildUnitPlan(a, unitMaxOps);
    if (!planA)
        return planA.takeError();
    auto planB = buildUnitPlan(b, unitMaxOps, scanB);
    if (!planB)
        return planB.takeError();
    {
        const std::vector<std::string> x = externalDeclarationNames(a, false, nullptr);
        const std::vector<std::string> y = externalDeclarationNames(b, false, scanB);
        const std::set<std::string> inX(x.begin(), x.end()), inY(y.begin(), y.end());
        for (const std::string &name : inX)
            if (!inY.count(name))
                differ("missing external name " + name);
        for (const std::string &name : inY)
            if (!inX.count(name))
                differ("extra external name " + name);
        if (inX == inY && x != y)
            differ("the external names are in another order");
    }
    const auto &functionsA = planA->index.functions;
    const auto &functionsB = planB->index.functions;
    if (functionsA.size() != functionsB.size())
        differ("functions: " + std::to_string(functionsA.size()) + " and " + std::to_string(functionsB.size()));
    for (const IndexedFunction &f : functionsA)
        if (!planB->index.byName.contains(f.name))
            differ("missing function " + f.name);
    for (const IndexedFunction &f : functionsB)
        if (!planA->index.byName.contains(f.name))
            differ("extra function " + f.name);
    if (functionsA.size() == functionsB.size())
        for (size_t i = 0; i < functionsA.size(); ++i)
            out.movedFunctions += functionsA[i].name != functionsB[i].name;
    out.units = planA->units.size();
    auto members = [](const UnitPlan &p, size_t u) {
        std::string s;
        for (uint32_t m : p.units[u].members)
            s += p.index.functions[m].name + " ";
        return s;
    };
    if (out.units != planB->units.size())
        differ("units: " + std::to_string(out.units) + " and " + std::to_string(planB->units.size()));
    else
        for (size_t u = 0; u < out.units; ++u)
            if (members(*planA, u) != members(*planB, u))
                differ("unit " + std::to_string(u) + " has other members");

    std::unique_ptr<SplitFacts> firstA, firstB;   // Of the first level, for the data slices.
    for (size_t l = 0; l < levels.size(); ++l) {
        const SplitFactsParams &p = levels[l];
        auto factsA = buildSplitFacts(a, p.imports, p.leafMaxOps, p.soloThreshold);
        if (!factsA)
            return factsA.takeError();
        auto factsB = buildSplitFacts(b, p.imports, p.leafMaxOps, p.soloThreshold, nullptr, false, scanB);
        if (!factsB)
            return factsB.takeError();
        if (!out.differences)
            parallelFor(a.getContext(), 0, out.units, [&](size_t u) {
                compare(buildUnitModuleFor(a, **factsA, *planA, u), buildUnitModuleFor(b, **factsB, *planB, u),
                        "level " + std::to_string(l) + " unit " + std::to_string(u) + " (" +
                            functionsA[planA->units[u].members[0]].name + ")");
            });
        if (l == 0) {
            firstA = std::move(*factsA);
            firstB = std::move(*factsB);
        }
    }
    if (!firstA)
        return out;
    auto slicesA = planDataSlices(a, *firstA, globalsPerSlice);
    if (!slicesA)
        return slicesA.takeError();
    auto slicesB = planDataSlices(b, *firstB, globalsPerSlice);
    if (!slicesB)
        return slicesB.takeError();
    out.dataSlices = slicesA->slices();
    if (slicesA->slices() != slicesB->slices())
        differ("data slices: " + std::to_string(slicesA->slices()) + " and " + std::to_string(slicesB->slices()));
    else
        parallelFor(a.getContext(), 0, out.dataSlices, [&](size_t k) {
            compare(cloneDataSliceModule(a, *firstA, *slicesA, k), cloneDataSliceModule(b, *firstB, *slicesB, k),
                    "data slice " + std::to_string(k));
        });
    return out;
}

} // namespace eco
