// EcoSplit's unit extraction (plans/eco-run-jit-05-lazy-engine.md, Design 4 and step 4): see
// JitTests.hpp.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitPlan.h"
#include "../../runtime/src/jit/EcoTiering.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/raw_ostream.h"

#include <atomic>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using JitTestSupport::syntheticProgram;

std::string printed(mlir::Operation *op) {
    std::string out;
    llvm::raw_string_ostream os(out);
    op->print(os);
    return out;
}

/**
 * A synthetic program lowered closed world and prepared for extraction, with its unit plan and
 * split facts at `factsLevel` (-O2 unless given).
 */
struct Prepared {
    mlir::MLIRContext ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    eco::UnitPlan plan;
    std::unique_ptr<eco::SplitFacts> facts;

    explicit Prepared(int n, unsigned cap, unsigned factsLevel = 2) {
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        ctx.appendDialectRegistry(registry);
        eco::loadRequiredDialects(ctx);
        module = mlir::parseSourceString<mlir::ModuleOp>(syntheticProgram(n), &ctx);
        if (!module) TEST_FAIL("the synthetic program does not parse");
        if (mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)))
            TEST_FAIL("the closed-world pipeline failed");
        eco::prepareSplitSource(*module);
        auto p = eco::buildUnitPlan(*module, cap);
        if (!p) TEST_FAIL("buildUnitPlan: " + llvm::toString(p.takeError()));
        plan = std::move(*p);
        facts = factsFor(factsLevel);
    }

    // Builds the split facts of the module as a run at `level` builds them.
    std::unique_ptr<eco::SplitFacts> factsFor(unsigned level) {
        eco::SplitFactsParams fp = eco::splitFactsParamsForLevel(level);
        auto f = eco::buildSplitFacts(*module, fp.imports, fp.leafMaxOps, fp.soloThreshold);
        if (!f) TEST_FAIL("buildSplitFacts: " + llvm::toString(f.takeError()));
        return std::move(*f);
    }

    // Extracts unit `u` (hidden program declarations), or the data unit for u = -1, and returns
    // its printed form.
    std::string extract(int u) { return extract(u, *facts); }

    // The same with `facts`, another fact set of the same module.
    std::string extract(int u, const eco::SplitFacts &facts) {
        std::vector<llvm::StringRef> names;
        if (u >= 0)
            for (uint32_t m : plan.units[u].members) names.push_back(plan.index.functions[m].mlirName);
        std::vector<uint32_t> nodes = eco::splitFactsNodes(facts, names);
        eco::UnitModuleSpec spec;
        spec.owned = nodes;
        spec.withGlobals = u < 0;
        spec.hiddenProgramDecls = true;
        eco::PartitionWorkerInfo info;
        auto m = eco::cloneUnitModule(*module, facts, spec, info);
        if (!m) TEST_FAIL("cloneUnitModule: " + llvm::toString(m.takeError()));
        if (mlir::failed(mlir::verify(**m))) TEST_FAIL("a unit module does not verify");
        if (u >= 0 && info.exports.size() != plan.units[u].members.size())
            TEST_FAIL("exports must list every owned function");
        if (!info.exportsLate.empty()) TEST_FAIL("a unit exports nothing late");
        checkDeclarations(**m);
        return printed(m->get());
    }

    // Every declaration of `unit` is referenced in it, and is hidden exactly when the program
    // defines it.
    void checkDeclarations(mlir::ModuleOp unit) {
        std::set<std::string> defined;
        for (const eco::IndexedFunction &f : plan.index.functions) defined.insert(f.mlirName);
        for (auto g : module->getOps<mlir::LLVM::GlobalOp>()) defined.insert(g.getSymName().str());
        std::set<std::string> used;
        if (auto uses = mlir::SymbolTable::getSymbolUses(&unit.getBodyRegion()))
            for (const auto &use : *uses) used.insert(use.getSymbolRef().getRootReference().str());
        for (auto f : unit.getOps<mlir::LLVM::LLVMFuncOp>()) {
            if (!f.isExternal()) continue;
            std::string n = f.getSymName().str();
            if (!used.count(n)) TEST_FAIL("unreferenced declaration in a unit: " + n);
            bool hidden = f.getVisibility_() == mlir::LLVM::Visibility::Hidden;
            if (hidden != (defined.count(n) > 0)) TEST_FAIL("wrong visibility on the declaration of " + n);
        }
        for (auto g : unit.getOps<mlir::LLVM::GlobalOp>()) {
            if (g.getValueOrNull() || g.getInitializerBlock()) continue;
            std::string n = g.getSymName().str();
            if (!used.count(n)) TEST_FAIL("unreferenced global declaration in a unit: " + n);
            if (g.getVisibility_() != mlir::LLVM::Visibility::Hidden)
                TEST_FAIL("a program global is declared with default visibility: " + n);
        }
    }
};

// Every unit (and the data unit) extracts into a module that verifies, with only hidden,
// referenced program declarations, and the source's printed form is the same afterwards.
void testExtractionLeavesSourceUnchanged() {
    Prepared p(60, eco::kDefaultUnitMaxOps);
    const std::string before = printed(p.module->getOperation());
    p.extract(-1);
    for (uint32_t u = 0; u < p.plan.units.size(); ++u) p.extract((int)u);
    if (printed(p.module->getOperation()) != before) TEST_FAIL("cloneUnitModule changed the source module");
}

// Eight threads extracting every unit at once give the modules one thread gives, and the source
// is unchanged.
void testConcurrentExtractionMatchesSerial() {
    Prepared p(200, 0);   // one function per unit: many units
    const std::string before = printed(p.module->getOperation());
    const size_t n = p.plan.units.size();
    std::vector<std::string> serial(n);
    for (size_t u = 0; u < n; ++u) serial[u] = p.extract((int)u);
    std::vector<std::string> parallel(n);
    std::vector<std::thread> threads;
    std::vector<std::string> errors(8);
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&, t] {
            try {
                for (size_t u = t; u < n; u += 8) parallel[u] = p.extract((int)u);
                // and the whole set again, in another order, at the same time as the others
                for (size_t k = 0; k < n; ++k) {
                    size_t u = (k * 7 + t) % n;
                    if (p.extract((int)u) != serial[u]) errors[t] = "unit " + std::to_string(u) + " differs";
                }
            } catch (const std::exception &e) {
                errors[t] = e.what();
            }
        });
    for (auto &t : threads) t.join();
    for (const std::string &e : errors)
        if (!e.empty()) TEST_FAIL("concurrent extraction: " + e);
    for (size_t u = 0; u < n; ++u)
        if (parallel[u] != serial[u]) TEST_FAIL("unit " + std::to_string(u) + " differs from the serial extraction");
    if (printed(p.module->getOperation()) != before) TEST_FAIL("concurrent extraction changed the source module");
}

// The tier split facts (those of eco::jit::kTierUpLevel, CGEN_107) can be built from a module
// while other threads extract units from it with the base facts: seven threads extract every unit
// over and over while one builds the tier facts twice. Every extraction equals the serial one,
// the source is unchanged, and the two tier fact sets give equal tier modules. This pins what the
// tiering engine relies on (plans/eco-run-tiering.md, 3.3 rule 12): thread safety only, nothing
// about where the build's work runs or what it costs.
void testTierFactsBuildAlongsideExtraction() {
    Prepared p(200, 0, /*factsLevel=*/0);   // one function per unit, the facts of a -O0 run
    const std::string before = printed(p.module->getOperation());
    const size_t n = p.plan.units.size();
    std::vector<std::string> serial(n);
    for (size_t u = 0; u < n; ++u) serial[u] = p.extract((int)u);

    std::atomic<bool> built{false};
    std::unique_ptr<eco::SplitFacts> tierA, tierB;
    std::string buildError;
    std::vector<std::string> errors(7);
    std::vector<std::thread> threads;
    for (int t = 0; t < 7; ++t)
        threads.emplace_back([&, t] {
            try {
                // At least one whole pass, and passes until both fact sets are built.
                do {
                    for (size_t k = 0; k < n; ++k) {
                        size_t u = (k * 7 + t) % n;
                        if (p.extract((int)u) != serial[u]) errors[t] = "unit " + std::to_string(u) + " differs";
                    }
                } while (!built.load());
            } catch (const std::exception &e) {
                errors[t] = e.what();
            }
        });
    std::thread builder([&] {
        try {
            tierA = p.factsFor(eco::jit::kTierUpLevel);
            tierB = p.factsFor(eco::jit::kTierUpLevel);
        } catch (const std::exception &e) {
            buildError = e.what();
        }
        built.store(true);
    });
    builder.join();
    for (auto &t : threads) t.join();
    if (!buildError.empty()) TEST_FAIL("tier facts: " + buildError);
    for (const std::string &e : errors)
        if (!e.empty()) TEST_FAIL("extraction beside the tier facts build: " + e);
    if (printed(p.module->getOperation()) != before) TEST_FAIL("the tier facts build changed the source module");
    bool anyDiffers = false;
    for (size_t u = 0; u < n; ++u) {
        const std::string a = p.extract((int)u, *tierA);
        if (a != p.extract((int)u, *tierB))
            TEST_FAIL("the two tier fact sets give different modules for unit " + std::to_string(u));
        anyDiffers = anyDiffers || a != serial[u];
    }
    // The control: the tier facts are not the base facts (step$cap is import-copied above -O0).
    if (!anyDiffers) TEST_FAIL("the tier modules equal the -O0 modules: the fixture shows nothing");
}

}  // namespace

void registerEcoSplitUnitModuleTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoSplitUnitModule: extraction leaves the source unchanged",
                                testExtractionLeavesSourceUnchanged));
    suite.add(Testing::TestCase("EcoSplitUnitModule: eight threads extract what one thread does",
                                testConcurrentExtractionMatchesSerial));
    suite.add(Testing::TestCase("EcoSplitUnitModule: tier facts build alongside extraction",
                                testTierFactsBuildAlongsideExtraction));
}
