// EcoSplit's unit extraction (plans/eco-run-jit-05-lazy-engine.md, Design 4 and step 4): see
// JitTests.hpp.

#include "JitTests.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitPlan.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/raw_ostream.h"

#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

// A program of `n` functions in the LLVM dialect: f<i> calls f<i+1> and f<2i> when they exist,
// `step$cap` (a `$cap` body, import-copied at -O1 and above) in a loop, and reads global g<i mod 7>,
// whose initializer takes the address of f<i>. main calls f0.
std::string syntheticProgram(int n) {
    std::string s = "module {\n";
    s += "  llvm.func @step$cap(%x: i64) -> i64 {\n"
         "    %one = llvm.mlir.constant(1 : i64) : i64\n"
         "    %r = llvm.add %x, %one : i64\n"
         "    llvm.return %r : i64\n  }\n";
    for (int i = 0; i < 7 && i < n; ++i)
        s += "  llvm.mlir.global internal @g" + std::to_string(i) + "() : !llvm.ptr {\n"
             "    %a = llvm.mlir.addressof @f" + std::to_string(i) + " : !llvm.ptr\n"
             "    llvm.return %a : !llvm.ptr\n  }\n";
    for (int i = 0; i < n; ++i) {
        std::string f = "f" + std::to_string(i);
        s += "  llvm.func @" + f + "(%x: i64) -> i64 {\n";
        s += "    %p = llvm.mlir.addressof @g" + std::to_string(i % 7) + " : !llvm.ptr\n";
        s += "    %q = llvm.load %p : !llvm.ptr -> !llvm.ptr\n";
        s += "    %qi = llvm.ptrtoint %q : !llvm.ptr to i64\n";
        s += "    %v0 = llvm.call @step$cap(%x) : (i64) -> i64\n";
        s += "    %v1 = llvm.add %v0, %qi : i64\n";
        std::string last = "%v1";
        if (i + 1 < n) {
            s += "    %c1 = llvm.call @f" + std::to_string(i + 1) + "(%x) : (i64) -> i64\n";
            s += "    %v2 = llvm.add " + last + ", %c1 : i64\n";
            last = "%v2";
        }
        if (i > 0 && 2 * i < n) {
            s += "    %c2 = llvm.call @f" + std::to_string(2 * i) + "(%x) : (i64) -> i64\n";
            s += "    %v3 = llvm.add " + last + ", %c2 : i64\n";
            last = "%v3";
        }
        s += "    llvm.return " + last + " : i64\n  }\n";
    }
    s += "  llvm.func @main() -> i64 {\n"
         "    %z = llvm.mlir.constant(0 : i64) : i64\n"
         "    %r = llvm.call @f0(%z) : (i64) -> i64\n"
         "    llvm.return %r : i64\n  }\n}\n";
    return s;
}

std::string printed(mlir::Operation *op) {
    std::string out;
    llvm::raw_string_ostream os(out);
    op->print(os);
    return out;
}

/**
 * A synthetic program lowered closed world and prepared for extraction, with its unit plan and
 * split facts at -O2.
 */
struct Prepared {
    mlir::MLIRContext ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    eco::UnitPlan plan;
    std::unique_ptr<eco::SplitFacts> facts;

    explicit Prepared(int n, unsigned cap) {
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
        eco::SplitFactsParams fp = eco::splitFactsParamsForLevel(2);
        auto f = eco::buildSplitFacts(*module, fp.imports, fp.leafMaxOps, fp.soloThreshold);
        if (!f) TEST_FAIL("buildSplitFacts: " + llvm::toString(f.takeError()));
        facts = std::move(*f);
    }

    // Extracts unit `u` (hidden program declarations), or the data unit for u = -1, and returns
    // its printed form.
    std::string extract(int u) {
        std::vector<llvm::StringRef> names;
        if (u >= 0)
            for (uint32_t m : plan.units[u].members) names.push_back(plan.index.functions[m].mlirName);
        std::vector<uint32_t> nodes = eco::splitFactsNodes(*facts, names);
        eco::UnitModuleSpec spec;
        spec.owned = nodes;
        spec.withGlobals = u < 0;
        spec.hiddenProgramDecls = true;
        eco::PartitionWorkerInfo info;
        auto m = eco::cloneUnitModule(*module, *facts, spec, info);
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

}  // namespace

void registerEcoSplitUnitModuleTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoSplitUnitModule: extraction leaves the source unchanged",
                                testExtractionLeavesSourceUnchanged));
    suite.add(Testing::TestCase("EcoSplitUnitModule: eight threads extract what one thread does",
                                testConcurrentExtractionMatchesSerial));
}
