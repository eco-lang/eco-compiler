// While a program runs in the JIT, a unit (one or more functions that are lowered together) that
// turns out to be hot can be lowered a second time, optimized, so that the new code takes over calls
// from callers that were compiled earlier. That is sound only if, among other things, the new code
// is for the same functions and each is still called in the same way. These tests check that second
// lowering, tier 1, against the first, tier 0.
//
// The JIT engine is not used. A case that needs the module of a unit extracts it with
// `buildUnitModuleFor`, or with `buildDataUnitModuleFor` for the data unit, which holds the
// program's global data. One that needs the object of a unit lowers that module with
// `lowerUnitModule`. None of the code made is linked or run.
//
// Two groups of programs serve as input (`forEachProgram`):
//
// - S is `JitTestSupport::syntheticProgram(60)`, once with the default cap on the size of a unit,
//   and once with cap 0, which gives each function a unit of its own. Its `step$cap` is small and
//   called from other functions, so above level 0, with default settings, a unit that calls it
//   without owning it gets an import copy: an `available_externally` copy, there to be inlined.
// - R is six `.mlir` files of the codegen and eco-run suites, read from the source tree.
//
// The cases:
//
// - RequestNames: the names, members and options in the lowering requests of the two tiers.
// - TierFactsImportCopies: a unit's modules for the two tiers define the same functions in the
//   same way, apart from one inlining attribute.
// - LowerBothTiers: units lower at both tiers, keep their calling interface, and agree on which
//   functions are free of garbage collection.
// - SameCodeAsLazyO2: a tier-1 object has the machine code that a run at the tier-1 level makes
//   for the unit, before relocation.
// - RefusedRequests: three requests that `lowerUnitModule` must refuse.
// - AbiSignature: which differences between functions `memberAbiSignature` shows.
// - HotObjectRefusal: which objects `hotObjectRefusal` accepts, and its reasons for others.
//
// The first five are POSIX only, because each runs in a forked child: a fatal error of LLVM then
// fails the case and does not end the test binary. SameCodeAsLazyO2 is also Linux only. The last
// two run in the test process, and HotObjectRefusal compiles there. `test/main.cpp` leaves the
// whole suite out on macOS.
//
// Among what is not tested: linking and running tier-1 code, the optional forms of a request
// (counting, profiling, loop swapping and feedback), a member whose calling interface did change,
// and `GcLeafLedger::checkRelower`.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../ForkedChild.hpp"
#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/codegen/EcoUnitPlan.h"
#include "../../runtime/src/jit/EcoProgramLoader.h"
#include "../../runtime/src/jit/EcoTiering.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace eco { void linkEcoGCStrategy(); }

namespace {

using eco::jit::kTierUpLevel;

/// Returns `op` printed as MLIR text.
std::string printed(mlir::Operation *op) {
    std::string out;
    llvm::raw_string_ostream os(out);
    op->print(os);
    return out;
}

/// Returns whether `s` begins with `prefix`.
bool startsWith(const std::string &s, const std::string &prefix) {
    return s.compare(0, prefix.size(), prefix) == 0;
}

#if !defined(_WIN32)   // the cases below fork a child (ForkedChild.hpp): POSIX only

/// Runs `scenario` in a forked child, and fails the test with the child's stderr unless the child
/// exits with status 0. An exception in the scenario, such as that of `TEST_FAIL`, also fails the
/// test, with its text.
void inChild(const std::function<int()> &scenario) {
    ForkedChild::ChildResult r = ForkedChild::runInChild(scenario);
    if (!WIFEXITED(r.status) || WEXITSTATUS(r.status) != 0)
        TEST_FAIL("child failed (status " + std::to_string(r.status) + "): " + r.stderrText);
}

/// A program lowered to the LLVM dialect and prepared for the extraction of units, with its unit
/// plan and the split facts for each tier.
///
/// Split facts are what extraction needs to know about the whole program. They decide, among other
/// things, which functions a unit's module gets import copies of.
struct Program {
    std::string label;   ///< Names the program in failure messages.
    mlir::MLIRContext ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    eco::UnitPlan plan;
    /// The facts of a run at level 0, for tier 0, and those of `kTierUpLevel`, for tier 1.
    std::unique_ptr<eco::SplitFacts> base, tier;

    /// Loads and prepares a program. `source` is MLIR text or, with `isPath`, the path of a file
    /// relative to the repository root. `cap` is the unit size limit that `buildUnitPlan` takes.
    /// Throws `std::runtime_error` if a step fails.
    Program(const std::string &label, const std::string &source, bool isPath, unsigned cap)
        : label(label) {
        JitTestSupport::initNativeTarget();
        eco::linkEcoGCStrategy();
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        ctx.appendDialectRegistry(registry);
        eco::loadRequiredDialects(ctx);
        ctx.allowUnregisteredDialects();
        module = isPath ? mlir::parseSourceFile<mlir::ModuleOp>(std::string(REPO_ROOT) + "/" + source, &ctx)
                        : mlir::parseSourceString<mlir::ModuleOp>(source, &ctx);
        if (!module) fail("does not parse");
        if (mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)))
            fail("the closed-world pipeline failed");
        eco::prepareSplitSource(*module);
        auto p = eco::buildUnitPlan(*module, cap);
        if (!p) fail("buildUnitPlan: " + llvm::toString(p.takeError()));
        plan = std::move(*p);
        base = factsFor(0);
        tier = factsFor(kTierUpLevel);
        eco::installUnitDiagnosticRouting(ctx);
    }

    /// Throws `std::runtime_error` with the program's label and `what`.
    [[noreturn]] void fail(const std::string &what) const { throw std::runtime_error(label + ": " + what); }

    /// Builds the split facts that a run at optimization level `level` uses.
    std::unique_ptr<eco::SplitFacts> factsFor(unsigned level) {
        eco::SplitFactsParams fp = eco::splitFactsParamsForLevel(level);
        auto f = eco::buildSplitFacts(*module, fp.imports, fp.leafMaxOps, fp.soloThreshold);
        if (!f) fail("buildSplitFacts: " + llvm::toString(f.takeError()));
        return std::move(*f);
    }

    /// Returns the module of unit `u`, extracted with `facts`. Fails the case on an error.
    mlir::OwningOpRef<mlir::ModuleOp> extract(uint32_t u, const eco::SplitFacts &facts) {
        auto m = eco::buildUnitModuleFor(*module, facts, plan, u);
        if (!m) fail("unit " + std::to_string(u) + ": " + llvm::toString(m.takeError()));
        return std::move(*m);
    }

    /// Lowers `unitModule` as `request` says. Fails the case on an error.
    eco::LoweredUnit lower(mlir::ModuleOp unitModule, const eco::UnitRequest &request) {
        auto l = eco::lowerUnitModule(unitModule, request);
        if (!l) fail(request.moduleName + ": " + llvm::toString(l.takeError()));
        return std::move(*l);
    }

    /// Returns the public name of the first member of unit `u`. The reference is valid as long as
    /// `plan` is not changed.
    const std::string &head(uint32_t u) const { return plan.index.functions[plan.units[u].members[0]].name; }
};

/// The files of group R, relative to the repository root. They contain ops of the eco
/// dialect, which the pipeline lowers. S is written in the LLVM dialect.
const char *const kRealPrograms[] = {
    "test/codegen/closure_higher_order.mlir",      "test/codegen/closure_recursive.mlir",
    "test/codegen/call_indirect_many_captured.mlir", "test/codegen/allocate_closure_large_arity.mlir",
    "test/codegen/fast_dispatch_pap_prefix.mlir",  "test/eco-run/mlir/init_globals_gc.mlir",
};

/// Calls `body` on each program of S and, if `real`, on each of R. A program lives only for its call.
/// The labels of the S programs begin with "S ", which tells them from those of R.
void forEachProgram(bool real, const std::function<void(Program &)> &body) {
    for (unsigned cap : {eco::kDefaultUnitMaxOps, 0u}) {
        Program p("S cap " + std::to_string(cap), JitTestSupport::syntheticProgram(60), false, cap);
        body(p);
    }
    if (!real) return;
    for (const char *path : kRealPrograms) {
        Program p(path, path, true, eco::kDefaultUnitMaxOps);
        body(p);
    }
}

/// Returns the names of the functions that `unit` owns, which are those it defines other than as
/// import copies, in module order.
std::vector<std::string> ownedNames(mlir::ModuleOp unit) {
    std::vector<std::string> names;
    for (auto f : unit.getOps<mlir::LLVM::LLVMFuncOp>())
        if (!f.isExternal() && f.getLinkage() != mlir::LLVM::Linkage::AvailableExternally)
            names.push_back(f.getSymName().str());
    return names;
}

/// Returns the import copies in `unit`, in module order. They are handles, valid while the module is.
std::vector<mlir::LLVM::LLVMFuncOp> importCopies(mlir::ModuleOp unit) {
    std::vector<mlir::LLVM::LLVMFuncOp> copies;
    for (auto f : unit.getOps<mlir::LLVM::LLVMFuncOp>())
        if (f.getLinkage() == mlir::LLVM::Linkage::AvailableExternally) copies.push_back(f);
    return copies;
}

/// Returns whether the `passthrough` attribute of `op` has `gc-leaf-function`, which marks a function
/// that never collects.
bool isGcLeaf(mlir::Operation *op) {
    if (auto pt = op->getAttrOfType<mlir::ArrayAttr>("passthrough"))
        for (mlir::Attribute a : pt)
            if (auto s = llvm::dyn_cast<mlir::StringAttr>(a); s && s.getValue() == "gc-leaf-function")
                return true;
    return false;
}

/// Removes the solo stamp from `op`, and the whole `passthrough` attribute if nothing else is in it.
///
/// The solo stamp is the entry `function-inline-threshold`, which the split facts of a level above 0
/// can add to a function. It is all that extraction adds to its clone of an owned function.
void stripSoloStamp(mlir::Operation *op) {
    auto pt = op->getAttrOfType<mlir::ArrayAttr>("passthrough");
    if (!pt) return;
    std::vector<mlir::Attribute> kept;
    for (mlir::Attribute a : pt) {
        if (auto pair = llvm::dyn_cast<mlir::ArrayAttr>(a))
            if (pair.size() == 2)
                if (auto key = llvm::dyn_cast<mlir::StringAttr>(pair[0]);
                    key && key.getValue() == "function-inline-threshold")
                    continue;
        kept.push_back(a);
    }
    if (kept.empty())
        op->removeAttr("passthrough");
    else
        op->setAttr("passthrough", mlir::ArrayAttr::get(op->getContext(), kept));
}

/// Returns the text of each function that `unit` owns, by name.
///
/// Each function is printed in a scope of its own, so that the names of its values do not depend on
/// what else the module holds. The modules of the two tiers can hold different import copies.
std::map<std::string, std::string> ownedPrinted(mlir::ModuleOp unit) {
    std::map<std::string, std::string> out;
    for (auto f : unit.getOps<mlir::LLVM::LLVMFuncOp>())
        if (!f.isExternal() && f.getLinkage() != mlir::LLVM::Linkage::AvailableExternally) {
            std::string text;
            llvm::raw_string_ostream os(text);
            f->print(os, mlir::OpPrintingFlags().useLocalScope());
            out[f.getSymName().str()] = text;
        }
    return out;
}

/// Returns the names of the symbols in the object file `bytes`. Fails the test if it cannot be read.
std::vector<std::string> symbolNames(llvm::StringRef bytes) {
    auto obj = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "object"));
    if (!obj) TEST_FAIL("an object does not parse: " + llvm::toString(obj.takeError()));
    std::vector<std::string> names;
    for (const llvm::object::SymbolRef &s : (*obj)->symbols()) {
        auto n = s.getName();
        if (!n) TEST_FAIL("a symbol has no name: " + llvm::toString(n.takeError()));
        names.push_back(n->str());
    }
    return names;
}

/// Translates `unitModule`, a module of unit `u`, to LLVM IR and returns the `memberAbiSignature` of
/// each member, in member order. Fails the case if the translation fails or a member is missing.
std::vector<std::string> translatedSignatures(Program &p, uint32_t u, mlir::ModuleOp unitModule) {
    llvm::LLVMContext ctx;
    std::unique_ptr<llvm::Module> lm = mlir::translateModuleToLLVMIR(unitModule, ctx, "abi");
    if (!lm) p.fail("unit " + std::to_string(u) + " does not translate");
    std::vector<std::string> out;
    // By the MLIR name, because the translation does not rename the program's `main` to its public
    // name.
    for (uint32_t m : p.plan.units[u].members) {
        const llvm::Function *f = lm->getFunction(p.plan.index.functions[m].mlirName);
        if (!f) p.fail("no translated function " + p.plan.index.functions[m].mlirName);
        out.push_back(eco::memberAbiSignature(*f));
    }
    return out;
}

/// Returns whether `a` and `b` agree in every field except `optLevel`. A field added to
/// `ObjectLoweringOptions` must be added here too, or a difference in it goes unseen.
bool sameButLevel(const eco::ObjectLoweringOptions &a, const eco::ObjectLoweringOptions &b) {
    return a.flavour == b.flavour && a.unitMaxOps == b.unitMaxOps && a.verbose == b.verbose &&
           a.functionSections == b.functionSections && a.dataSliceGlobals == b.dataSliceGlobals &&
           a.jitInlineTls == b.jitInlineTls;
}

/// Checks the request of each unit of S for each tier.
///
/// Both have the same members, at least one, and the module names are `eco-unit-<head>` and
/// `eco-hot-<head>`. The body prefixes are those of the tiers, and their text is checked as well. The
/// level is 0 as given for tier 0, and `kTierUpLevel` for tier 1. The other options must come back as
/// they were given. `flavour` and `verbose` are given with their default values, so a request that
/// reset one of those would pass.
void testRequestNames() {
    inChild([] {
        forEachProgram(false, [](Program &p) {
            eco::ObjectLoweringOptions in;
            in.optLevel = 0;
            in.jitInlineTls = true;
            in.unitMaxOps = 7;
            in.functionSections = false;
            in.dataSliceGlobals = 3;
            for (uint32_t u = 0; u < p.plan.units.size(); ++u) {
                const eco::UnitRequest cold = eco::unitRequestFor(p.plan, u, in);
                const eco::UnitRequest hot = eco::hotUnitRequestFor(p.plan, u, in);
                if (cold.bodyPrefix != eco::kLazyBodyPrefix) p.fail("a tier-0 request has another prefix");
                if (cold.moduleName != "eco-unit-" + p.head(u)) p.fail("tier-0 module name " + cold.moduleName);
                if (hot.owned != cold.owned || hot.owned.empty()) p.fail("the tier-1 members differ from tier 0's");
                if (hot.moduleName != "eco-hot-" + p.head(u)) p.fail("tier-1 module name " + hot.moduleName);
                if (hot.bodyPrefix != eco::kHotBodyPrefix) p.fail("a tier-1 request lacks the hot prefix");
                if (hot.lowering.optLevel != kTierUpLevel) p.fail("a tier-1 request is not at kTierUpLevel");
                if (!sameButLevel(hot.lowering, in)) p.fail("a tier-1 request changed a lowering field");
                if (cold.lowering.optLevel != 0 || !sameButLevel(cold.lowering, in))
                    p.fail("a tier-0 request changed a lowering field");
            }
        });
        if (std::string(eco::kLazyBodyPrefix) != "__eco_body." || std::string(eco::kHotBodyPrefix) != "__eco_hot.")
            TEST_FAIL("the body prefixes are not the contract's");
        return 0;
    });
}

/// Checks the modules extracted for the two tiers, for each unit of S and R.
///
/// - Both define exactly the unit's members, apart from import copies.
/// - Without the solo stamp, each member's definition has the same text in both. So the two
///   lowerings of a function start from the same calling interface.
/// - A second set of tier-1 facts, built separately, gives the same tier-1 module.
/// - No tier-0 module has an import copy. At least one tier-1 module of S at cap 0 has one; for
///   the other programs none is required.
void testTierFactsImportCopies() {
    inChild([] {
        forEachProgram(true, [](Program &p) {
            std::unique_ptr<eco::SplitFacts> again = p.factsFor(kTierUpLevel);
            size_t baseCopies = 0, tierCopies = 0;
            for (uint32_t u = 0; u < p.plan.units.size(); ++u) {
                const std::string un = "unit " + std::to_string(u);
                auto baseModule = p.extract(u, *p.base);
                auto tierModule = p.extract(u, *p.tier);
                auto tierAgain = p.extract(u, *again);
                if (printed(tierModule->getOperation()) != printed(tierAgain->getOperation()))
                    p.fail(un + ": two tier fact sets give different tier modules");
                const std::vector<std::string> owned = ownedNames(*tierModule);
                if (owned != ownedNames(*baseModule)) p.fail(un + ": the two tiers own different functions");
                std::multiset<std::string> members;
                for (uint32_t m : p.plan.units[u].members) members.insert(p.plan.index.functions[m].mlirName);
                if (std::multiset<std::string>(owned.begin(), owned.end()) != members)
                    p.fail(un + ": the tier module does not own exactly the unit's members");
                baseCopies += importCopies(*baseModule).size();
                tierCopies += importCopies(*tierModule).size();
                for (mlir::ModuleOp m : {*baseModule, *tierModule})
                    for (auto f : m.getOps<mlir::LLVM::LLVMFuncOp>()) stripSoloStamp(f.getOperation());
                const auto baseOwned = ownedPrinted(*baseModule), tierOwned = ownedPrinted(*tierModule);
                for (const auto &[name, text] : baseOwned) {
                    auto it = tierOwned.find(name);
                    if (it != tierOwned.end() && it->second != text)
                        p.fail(un + ": an owned definition differs between the tiers beyond the solo stamp: " +
                               name + "\n--- tier 0:\n" + text + "\n--- tier 1:\n" + it->second);
                }
                if (baseOwned.size() != tierOwned.size())
                    p.fail(un + ": the tiers own different definitions");
            }
            if (baseCopies != 0) p.fail("a -O0 unit module has import copies");
            // This is required only at cap 0, although `step$cap` has many callers and so is in a unit
            // of its own at either cap.
            if (p.label == "S cap 0" && tierCopies == 0) p.fail("no tier module has an import copy");
        });
        return 0;
    });
}

/// Lowers the units of S and R at both tiers and compares the results. Pinned units, which are never
/// lowered at tier 1, are lowered only at tier 0.
///
/// Each lowering must report an unchanged calling interface and name its bodies with its tier's
/// prefix, in member order. For a unit that is lowered twice, also:
///
/// - the members' signatures are equal in the two modules as translated;
/// - the two reports on GC-free functions define the same functions and stamp the same ones, and
///   the tier-1 report agrees with the tier-0 reports of all units. The reports are not required
///   to have anything in them;
/// - neither list of external names has a body of either tier, and neither object has a symbol with
///   the other tier's prefix in its name;
/// - `hotObjectRefusal` accepts the tier-1 object, as it already has inside `lowerUnitModule`.
///
/// The data unit must lower at tier 0. The check that it reports no change cannot fail, because it
/// has no members.
///
/// The tier-1 modules of R must hold an import copy of a `$cap` function and one of a GC-free
/// function, which may be the same copy. Otherwise the case fails, because R would not show that
/// units with such copies lower correctly.
void testLowerBothTiers() {
    inChild([] {
        size_t realCapCopies = 0, realLeafCopies = 0, hotLowered = 0;
        forEachProgram(true, [&](Program &p) {
            eco::ObjectLoweringOptions lo;
            lo.optLevel = 0;
            const bool real = !startsWith(p.label, "S ");
            std::vector<eco::LoweredUnit> cold(p.plan.units.size());
            eco::GcLeafLedger ledger;
            for (uint32_t u = 0; u < p.plan.units.size(); ++u) {
                const std::string un = "unit " + std::to_string(u);
                auto m = p.extract(u, *p.base);
                const eco::UnitRequest request = eco::unitRequestFor(p.plan, u, lo);
                cold[u] = p.lower(*m, request);
                if (!cold[u].abiStable || !cold[u].abiChanged.empty()) p.fail(un + ": tier 0 is not abiStable");
                if (cold[u].bodies.size() != request.owned.size()) p.fail(un + ": tier-0 body count");
                for (size_t k = 0; k < request.owned.size(); ++k)
                    if (cold[u].bodies[k] != eco::kLazyBodyPrefix + request.owned[k]) p.fail(un + ": tier-0 body name");
                ledger.commit(cold[u].gcReport);
            }
            for (uint32_t u = 0; u < p.plan.units.size(); ++u) {
                if (p.plan.units[u].pinned) continue;
                const std::string un = "unit " + std::to_string(u);
                auto baseModule = p.extract(u, *p.base);
                auto tierModule = p.extract(u, *p.tier);
                if (real)
                    for (auto f : importCopies(*tierModule)) {
                        realCapCopies += f.getSymName().ends_with("$cap");
                        realLeafCopies += isGcLeaf(f.getOperation());
                    }
                if (translatedSignatures(p, u, *baseModule) != translatedSignatures(p, u, *tierModule))
                    p.fail(un + ": the two unit modules translate to different member signatures");
                const eco::UnitRequest request = eco::hotUnitRequestFor(p.plan, u, lo);
                eco::LoweredUnit hot = p.lower(*tierModule, request);
                ++hotLowered;
                if (!hot.abiStable || !hot.abiChanged.empty()) p.fail(un + ": tier 1 is not abiStable");
                if (hot.bodies.size() != request.owned.size()) p.fail(un + ": tier-1 body count");
                for (size_t k = 0; k < request.owned.size(); ++k)
                    if (hot.bodies[k] != eco::kHotBodyPrefix + request.owned[k]) p.fail(un + ": tier-1 body name");
                auto asSet = [](const std::vector<std::string> &v) { return std::set<std::string>(v.begin(), v.end()); };
                if (asSet(hot.gcReport.allDefs) != asSet(cold[u].gcReport.allDefs))
                    p.fail(un + ": the tiers define different functions in their GC-leaf reports");
                if (asSet(hot.gcReport.stampedDefs) != asSet(cold[u].gcReport.stampedDefs))
                    p.fail(un + ": the tiers stamp different definitions gc-leaf");
                if (llvm::Error err = ledger.check(hot.gcReport))
                    p.fail(un + ": the ledger refuses the tier-1 report: " + llvm::toString(std::move(err)));
                for (const eco::LoweredUnit *l : {&hot, &cold[u]})
                    for (const std::string &n : l->externalNames)
                        if (startsWith(n, eco::kLazyBodyPrefix) || startsWith(n, eco::kHotBodyPrefix))
                            p.fail(un + ": an object references the body " + n);
                const std::string refusal = eco::hotObjectRefusal(hot.object->getMemBufferRef(), hot.bodies);
                if (!refusal.empty()) p.fail(un + ": the tier-1 object is refused: " + refusal);
                for (const std::string &n : symbolNames(hot.object->getBuffer()))
                    if (n.find(eco::kLazyBodyPrefix) != std::string::npos)
                        p.fail(un + ": the tier-1 object has the tier-0 symbol " + n);
                for (const std::string &n : symbolNames(cold[u].object->getBuffer()))
                    if (n.find(eco::kHotBodyPrefix) != std::string::npos)
                        p.fail(un + ": the tier-0 object has the tier-1 symbol " + n);
            }
            auto data = eco::buildDataUnitModuleFor(*p.module, *p.base);
            if (!data) p.fail("data unit: " + llvm::toString(data.takeError()));
            eco::LoweredUnit lowered = p.lower(**data, eco::dataUnitRequest(lo));
            if (!lowered.abiStable || !lowered.abiChanged.empty()) p.fail("the data unit is not abiStable");
        });
        std::printf("  JitHot/LowerBothTiers: %zu units lowered at tier 1; R's tier modules hold %zu $cap "
                    "and %zu gc-leaf import copies\n",
                    hotLowered, realCapCopies, realLeafCopies);
        if (hotLowered == 0) TEST_FAIL("no unit was lowered at tier 1");
        if (realCapCopies == 0) TEST_FAIL("R covers no $cap import copy: add a fixture");
        if (realLeafCopies == 0) TEST_FAIL("R covers no leaf import copy: add a fixture");
        return 0;
    });
}

#if defined(__linux__)   // compares ELF function sections by name

/// The sections of an object file, by name.
struct Sections {
    /// The bytes of the text sections. Of several with one name, the last is kept.
    std::map<std::string, std::string> contents;
    /// The size of every section, summed over those with the same name.
    std::map<std::string, uint64_t> sizes;
};
/// Reads the sections of the object file `bytes`. Fails the test if it cannot be read.
Sections sectionsOf(llvm::StringRef bytes) {
    auto obj = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "object"));
    if (!obj) TEST_FAIL("an object does not parse: " + llvm::toString(obj.takeError()));
    Sections out;
    for (const llvm::object::SectionRef &s : (*obj)->sections()) {
        auto name = s.getName();
        if (!name) TEST_FAIL("a section has no name");
        out.sizes[name->str()] += s.getSize();
        if (s.isText()) {
            auto c = s.getContents();
            if (!c) TEST_FAIL("a text section has no contents");
            out.contents[name->str()] = c->str();
        }
    }
    return out;
}

/// Checks that the tier-1 object of a unit has the code that a run at `kTierUpLevel` from the start
/// makes for it. It does so for each unit of S that is not pinned.
///
/// The two objects are made separately. One comes from the options of a run at that level, facts
/// built for it, and a tier-0 request. The other comes from the options of a run at level 0, the
/// tier-1 facts and a tier-1 request. The lowering options in the two requests must be equal, and so
/// must the extracted modules. Then the function section of each member must have the same bytes in
/// both objects, and at least one byte, and each section name that both objects have must have the
/// same total size, except the string table.
///
/// The bytes are those before relocation, and the relocation sections of a function are named after
/// its body, so they are not compared. Code that differed only in what it calls could pass.
void testSameCodeAsLazyO2() {
    inChild([] {
        size_t compared = 0;
        forEachProgram(false, [&](Program &p) {
            eco::jit::LoadOptions lazyLoad, baseLoad;
            lazyLoad.optLevel = kTierUpLevel;
            baseLoad.optLevel = 0;
            auto lazyOptions = eco::jit::objectLoweringOptionsFor(lazyLoad);
            auto baseOptions = eco::jit::objectLoweringOptionsFor(baseLoad);
            if (!lazyOptions || !baseOptions) p.fail("objectLoweringOptionsFor failed");
            if (lazyOptions->optLevel != kTierUpLevel || baseOptions->optLevel != 0 ||
                !sameButLevel(*lazyOptions, *baseOptions))
                p.fail("the level changes a lowering option other than optLevel");
            std::unique_ptr<eco::SplitFacts> lazyFacts = p.factsFor(lazyOptions->optLevel);
            for (uint32_t u = 0; u < p.plan.units.size(); ++u) {
                if (p.plan.units[u].pinned) continue;
                const std::string un = "unit " + std::to_string(u);
                const eco::UnitRequest lazyRequest = eco::unitRequestFor(p.plan, u, *lazyOptions);
                const eco::UnitRequest hotRequest = eco::hotUnitRequestFor(p.plan, u, *baseOptions);
                if (hotRequest.lowering.optLevel != lazyRequest.lowering.optLevel ||
                    !sameButLevel(hotRequest.lowering, lazyRequest.lowering))
                    p.fail(un + ": the two requests lower with different options");
                auto lazyModule = p.extract(u, *lazyFacts);
                auto tierModule = p.extract(u, *p.tier);
                if (printed(lazyModule->getOperation()) != printed(tierModule->getOperation()))
                    p.fail(un + ": the tier module is not the lazy run's module");
                eco::LoweredUnit lazy = p.lower(*lazyModule, lazyRequest);
                eco::LoweredUnit hot = p.lower(*tierModule, hotRequest);
                Sections a = sectionsOf(lazy.object->getBuffer()), b = sectionsOf(hot.object->getBuffer());
                for (const std::string &n : lazyRequest.owned) {
                    auto x = a.contents.find(std::string(".text.") + eco::kLazyBodyPrefix + n);
                    auto y = b.contents.find(std::string(".text.") + eco::kHotBodyPrefix + n);
                    if (x == a.contents.end() || y == b.contents.end())
                        p.fail(un + ": no function section for " + n);
                    if (x->second != y->second) p.fail(un + ": the code of " + n + " differs between lazy and tier 1");
                    if (x->second.empty()) p.fail(un + ": " + n + " has no code");
                    ++compared;
                }
                for (const auto &[name, size] : a.sizes) {
                    auto other = b.sizes.find(name);
                    // The string table holds the names of the bodies, which differ in length.
                    if (name == ".strtab" || other == b.sizes.end()) continue;
                    if (other->second != size) p.fail(un + ": section " + name + " differs in size");
                }
            }
        });
        std::printf("  JitHot/SameCodeAsLazyO2: %zu function sections compared\n", compared);
        if (compared == 0) TEST_FAIL("no function section was compared");
        return 0;
    });
}

#endif   // __linux__

/// Checks that `lowerUnitModule` refuses three requests, each with an error that has the expected
/// text: a body prefix that is neither tier's, the tier-1 prefix for the data unit, and a tier-1
/// lowering whose object has an initialiser.
///
/// The initialiser comes from the call census, a debugging aid that adds to an object with calls a
/// constructor that registers its counters. The unit is the one that holds `f0`. The same unit must
/// lower at tier 0 with the census on.
void testRefusedRequests() {
    inChild([] {
        // The backend reads this once per process, so it must be set before the first lowering.
        setenv("ECO_CALL_CENSUS", "1", 1);
        Program p("S", JitTestSupport::syntheticProgram(60), false, eco::kDefaultUnitMaxOps);
        eco::ObjectLoweringOptions lo;
        lo.optLevel = 0;
        auto expectError = [&](mlir::ModuleOp m, const eco::UnitRequest &request, const std::string &want) {
            auto l = eco::lowerUnitModule(m, request);
            if (l) p.fail("lowered a request that must be refused (" + want + ")");
            const std::string text = llvm::toString(l.takeError());
            if (text.find(want) == std::string::npos) p.fail("the refusal says \"" + text + "\", not \"" + want + "\"");
        };
        const uint32_t u = p.plan.index.functions[p.plan.index.byName.lookup("f0")].unit;
        auto tierModule = p.extract(u, *p.tier);
        eco::UnitRequest unknown = eco::hotUnitRequestFor(p.plan, u, lo);
        unknown.bodyPrefix = "__eco_x.";
        expectError(*tierModule, unknown, "unknown body prefix '__eco_x.'");
        auto data = eco::buildDataUnitModuleFor(*p.module, *p.base);
        if (!data) p.fail("data unit: " + llvm::toString(data.takeError()));
        eco::UnitRequest hotData = eco::dataUnitRequest(lo);
        hotData.bodyPrefix = eco::kHotBodyPrefix;
        expectError(**data, hotData, "the data unit has no tier 1");
        auto baseModule = p.extract(u, *p.base);
        p.lower(*baseModule, eco::unitRequestFor(p.plan, u, lo));
        expectError(*tierModule, eco::hotUnitRequestFor(p.plan, u, lo),
                    "tier-1 object refused (CGEN_107): initialiser section ");
        return 0;
    });
}

#endif   // !_WIN32

/// Checks which differences between functions change the text of `memberAbiSignature`.
///
/// The names in the IR tell what is expected. Each `d_` function differs from `base` in one thing
/// that must change the text: the return type, the calling convention, the GC strategy, or an
/// extension or `inreg` attribute. Each `e_` function has one more attribute that must not change
/// it: `noundef`, `nonnull`, `dereferenceable`, `align` on an ordinary pointer, or one of four
/// function attributes. The `m_` functions are compared with each other. `sret` and `byval` change
/// the text, and so do the type and the alignment of a `byval` argument, but not `noundef` beside it.
///
/// The text must also tell `noext` from no extension attribute, and show which parameter has `inreg`.
void testAbiSignature() {
    llvm::LLVMContext ctx;
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(R"ir(
define i64 @base(i32 zeroext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }

define i32 @d_type(i32 zeroext %a, ptr addrspace(1) %p) gc "eco" { ret i32 0 }
define fastcc i64 @d_conv(i32 zeroext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }
define i64 @d_nogc(i32 zeroext %a, ptr addrspace(1) %p) { ret i64 0 }
define i64 @d_othergc(i32 zeroext %a, ptr addrspace(1) %p) gc "statepoint-example" { ret i64 0 }
define i64 @d_signext(i32 signext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }
define i64 @d_plain(i32 %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }
define i64 @d_noext(i32 noext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }
define i64 @d_inreg(i32 inreg zeroext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }
define i64 @d_inreg_second(i32 zeroext %a, ptr addrspace(1) inreg %p) gc "eco" { ret i64 0 }
define signext i64 @d_ret(i32 zeroext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }

define i64 @e_noundef(i32 noundef zeroext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }
define i64 @e_nonnull(i32 zeroext %a, ptr addrspace(1) nonnull %p) gc "eco" { ret i64 0 }
define i64 @e_deref(i32 zeroext %a, ptr addrspace(1) dereferenceable(8) %p) gc "eco" { ret i64 0 }
define i64 @e_align(i32 zeroext %a, ptr addrspace(1) align 8 %p) gc "eco" { ret i64 0 }
define noundef i64 @e_ret(i32 zeroext %a, ptr addrspace(1) %p) gc "eco" { ret i64 0 }
define i64 @e_inline(i32 zeroext %a, ptr addrspace(1) %p) alwaysinline gc "eco" { ret i64 0 }
define i64 @e_fp(i32 zeroext %a, ptr addrspace(1) %p) "frame-pointer"="all" gc "eco" { ret i64 0 }
define i64 @e_solo(i32 zeroext %a, ptr addrspace(1) %p) "function-inline-threshold"="15225" gc "eco" { ret i64 0 }
define i64 @e_leaf(i32 zeroext %a, ptr addrspace(1) %p) "gc-leaf-function" gc "eco" { ret i64 0 }

define void @m_plain(ptr %s) { ret void }
define void @m_sret(ptr sret(i64) %s) { ret void }
define void @m_byval8(ptr byval(i64) align 8 %s) { ret void }
define void @m_byval16(ptr byval(i64) align 16 %s) { ret void }
define void @m_byval8_again(ptr noundef byval(i64) align 8 %s) { ret void }
define void @m_byval_other(ptr byval(i32) align 8 %s) { ret void }
)ir", diag, ctx);
    if (!m) {
        std::string text;
        llvm::raw_string_ostream os(text);
        diag.print("abi", os);
        TEST_FAIL("the test IR does not parse: " + text);
    }
    auto sig = [&](const char *name) {
        const llvm::Function *f = m->getFunction(name);
        if (!f) TEST_FAIL(std::string("no function ") + name);
        return eco::memberAbiSignature(*f);
    };
    const std::string base = sig("base");
    for (const char *n : {"d_type", "d_conv", "d_nogc", "d_othergc", "d_signext", "d_plain", "d_noext",
                          "d_inreg", "d_inreg_second", "d_ret"})
        if (sig(n) == base) TEST_FAIL(std::string(n) + " has the base's signature");
    if (sig("d_plain") == sig("d_noext")) TEST_FAIL("noext is not part of the signature");
    if (sig("d_inreg") == sig("d_inreg_second")) TEST_FAIL("the signature does not say which parameter an attribute is on");
    for (const char *n : {"e_noundef", "e_nonnull", "e_deref", "e_align", "e_ret", "e_inline", "e_fp", "e_solo",
                          "e_leaf"})
        if (sig(n) != base) TEST_FAIL(std::string(n) + " differs from the base: " + sig(n) + " / " + base);
    if (sig("m_plain") == sig("m_sret")) TEST_FAIL("sret is not part of the signature");
    if (sig("m_plain") == sig("m_byval8")) TEST_FAIL("byval is not part of the signature");
    if (sig("m_byval8") == sig("m_byval16")) TEST_FAIL("the alignment of a byval argument is not part of the signature");
    if (sig("m_byval8") != sig("m_byval8_again")) TEST_FAIL("noundef changes a byval signature");
    if (sig("m_byval8") == sig("m_byval_other")) TEST_FAIL("the byval type is not part of the signature");
}

/// Checks the answers of `hotObjectRefusal` for small objects compiled from LLVM IR at level 0.
///
/// Accepted are objects with one or two bodies, with a local constant and a local function, and with
/// a reference to a function they do not define. Refused, each with its reason, are a global
/// function or global data that is not in the list of bodies, an initialiser at two priorities,
/// bytes that are no object file and, on Linux only, local data that is writable.
void testHotObjectRefusal() {
    const std::string body = "define i64 @__eco_hot.f() { ret i64 7 }\n";
    const std::vector<std::string> bodies = {"__eco_hot.f"};
    auto refusal = [&](const std::string &ir, const std::vector<std::string> &names) {
        const std::string object = JitTestSupport::compileIR(ir);
        return eco::hotObjectRefusal(llvm::MemoryBufferRef(object, "hot"), names);
    };
    auto expect = [](const std::string &got, const std::string &want) {
        if (got != want) TEST_FAIL("hotObjectRefusal says \"" + got + "\", not \"" + want + "\"");
    };
    expect(refusal(body, bodies), "");
    expect(refusal(body + "define void @__eco_hot.g() { ret void }\n", {"__eco_hot.f", "__eco_hot.g"}), "");
    expect(refusal("@x = private unnamed_addr constant [4 x i64] [i64 1, i64 2, i64 3, i64 4]\n"
                   "define internal i64 @helper(i64 %i) noinline {\n"
                   "  %p = getelementptr [4 x i64], ptr @x, i64 0, i64 %i\n"
                   "  %v = load i64, ptr %p\n  ret i64 %v\n}\n"
                   "define i64 @__eco_hot.f() { %r = call i64 @helper(i64 2)\n  ret i64 %r }\n",
                   bodies),
           "");
    expect(refusal("declare i64 @elsewhere()\n"
                   "define i64 @__eco_hot.f() { %r = call i64 @elsewhere()\n  ret i64 %r }\n",
                   bodies),
           "");
    expect(refusal(body + "define void @other() { ret void }\n", bodies), "defines other, not a body");
    expect(refusal(body, {"__eco_hot.g"}), "defines __eco_hot.f, not a body");
    expect(refusal(body + "@g = global i64 0\n", bodies), "defines g, not a body");
    expect(refusal(body + "@c = constant i64 5\n", bodies), "defines c, not a body");
    expect(refusal(body + "@w = weak global i64 0\n", bodies), "defines w, not a body");
#if defined(__linux__)
    {
        const std::string got = refusal("@state = internal global i64 1\n"
                                        "define i64 @__eco_hot.f() {\n"
                                        "  %v = load volatile i64, ptr @state\n"
                                        "  store volatile i64 2, ptr @state\n  ret i64 %v\n}\n",
                                        bodies);
        if (!startsWith(got, "writable data section .")) TEST_FAIL("local state is not refused: \"" + got + "\"");
    }
#endif
    for (const char *priority : {"65535", "101"}) {
        const std::string got =
            refusal(body + "define internal void @init() { ret void }\n"
                           "@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] "
                           "[{ i32, ptr, ptr } { i32 " + priority + ", ptr @init, ptr null }]\n",
                    bodies);
        // Only the start is compared, because the section's name depends on the object format and
        // the target options, and can end in the priority.
        if (!startsWith(got, "initialiser section ")) TEST_FAIL("an initialiser is not refused: \"" + got + "\"");
    }
    const std::string garbage = "this is not an object file";
    if (!startsWith(eco::hotObjectRefusal(llvm::MemoryBufferRef(garbage, "hot"), bodies), "does not parse: "))
        TEST_FAIL("garbage bytes are not refused as unparsable");
}

}  // namespace

// The conditions repeat those around the definitions above.
void registerJitHotUnitsTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("JitHot/RequestNames", testRequestNames));
    suite.add(Testing::TestCase("JitHot/TierFactsImportCopies", testTierFactsImportCopies));
    suite.add(Testing::TestCase("JitHot/LowerBothTiers", testLowerBothTiers));
#if defined(__linux__)
    suite.add(Testing::TestCase("JitHot/SameCodeAsLazyO2", testSameCodeAsLazyO2));
#endif
    suite.add(Testing::TestCase("JitHot/RefusedRequests", testRefusedRequests));
#endif
    suite.add(Testing::TestCase("JitHot/AbiSignature", testAbiSignature));
    suite.add(Testing::TestCase("JitHot/HotObjectRefusal", testHotObjectRefusal));
}
