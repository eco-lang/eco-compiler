// EcoSplit's unit extraction (plans/eco-run-jit-05-lazy-engine.md, Design 4 and step 4): see
// JitTests.hpp.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/codegen/EcoUnitPlan.h"
#include "../../runtime/src/jit/EcoTiering.h"
#include "../../runtime/src/jit/EcoUnitDigest.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <map>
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

    explicit Prepared(int n, unsigned cap, unsigned factsLevel = 2)
        : Prepared(syntheticProgram(n), cap, factsLevel) {}

    // `text`, a program in any dialect the closed-world pipeline takes; with `reverse` the
    // top-level operations are put in the opposite order before the pipeline runs.
    Prepared(const std::string &text, unsigned cap, unsigned factsLevel, bool reverse = false,
             bool pipeline = true) {
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        ctx.appendDialectRegistry(registry);
        eco::loadRequiredDialects(ctx);
        module = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
        if (!module) TEST_FAIL("the program does not parse");
        if (reverse) {
            std::vector<mlir::Operation *> ops;
            for (mlir::Operation &op : *module->getBody()) ops.push_back(&op);
            for (mlir::Operation *op : ops) op->moveBefore(module->getBody(), module->getBody()->begin());
        }
        if (pipeline &&
            mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)))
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

    // The content digest (JITC_001) of every unit, by head name.
    std::map<std::string, eco::jit::Digest> unitDigests() {
        std::map<std::string, eco::jit::Digest> out;
        for (uint32_t u = 0; u < plan.units.size(); ++u) {
            auto m = eco::buildUnitModuleFor(*module, *facts, plan, u);
            if (!m) TEST_FAIL("buildUnitModuleFor: " + llvm::toString(m.takeError()));
            out[plan.index.functions[plan.units[u].members[0]].name] = eco::jit::unitContentDigest(**m);
        }
        return out;
    }

    // The members of every unit by head name, each list as the plan holds it.
    std::map<std::string, std::vector<std::string>> unitMembers() {
        std::map<std::string, std::vector<std::string>> out;
        for (const eco::Unit &unit : plan.units) {
            std::vector<std::string> names;
            for (uint32_t m : unit.members) names.push_back(plan.index.functions[m].name);
            out[names[0]] = names;
        }
        return out;
    }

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


// A program of `n` LLVM-dialect globals `@d<i>` (i64, and every tenth an `[i x i64]` array the
// next one points at), plus `@extra` when `extra`, and a main that reads `@d2`.
std::string manyGlobals(int n, bool extra) {
    std::string s = "module {\n";
    for (int i = 0; i < n; ++i) {
        const std::string d = "d" + std::to_string(i);
        if (i % 10 == 0)
            s += "  llvm.mlir.global internal constant @" + d + "(dense<7> : tensor<" + std::to_string(i + 1) +
                 "xi64>) {addr_space = 0 : i32} : !llvm.array<" + std::to_string(i + 1) + " x i64>\n";
        else if (i % 10 == 1)
            s += "  llvm.mlir.global internal @" + d + "() {addr_space = 0 : i32} : !llvm.ptr {\n"
                 "    %a = llvm.mlir.addressof @d" + std::to_string(i - 1) + " : !llvm.ptr\n"
                 "    llvm.return %a : !llvm.ptr\n  }\n";
        else
            s += "  llvm.mlir.global internal @" + d + "(" + std::to_string(i) + " : i64) {addr_space = 0 : i32} : i64\n";
    }
    if (extra)
        s += "  llvm.mlir.global internal @extra(5 : i64) {addr_space = 0 : i32} : i64\n";
    s += "  llvm.func @main() -> i64 {\n"
         "    %p = llvm.mlir.addressof @d2 : !llvm.ptr\n"
         "    %v = llvm.load %p : !llvm.ptr -> i64\n"
         "    llvm.return %v : i64\n  }\n}\n";
    return s;
}

// Data slices are hash buckets of the symbol (B8a): 5,000 global definitions, then the same plus
// one (both 4 slices of 2,000 on average, away from a size-class boundary), and exactly one slice
// digest changes, the one `@extra` is in. Every definition is in exactly one slice, in name order;
// a definition from another slice is declared hidden, an array one with length 0 (B8c).
void testDataSlicesByHash() {
    constexpr unsigned kPer = 2000;
    if (eco::dataSliceCount(0, kPer) != 1 || eco::dataSliceCount(2000, kPer) != 1 ||
        eco::dataSliceCount(2001, kPer) != 2 || eco::dataSliceCount(5000, kPer) != 4 ||
        eco::dataSliceCount(5001, kPer) != 4 || eco::dataSliceCount(8001, kPer) != 8)
        TEST_FAIL("dataSliceCount is not the least power of two with room");
    auto slicesOf = [&](Prepared &p, std::vector<eco::jit::Digest> &digests, std::vector<std::string> &defs) {
        uint64_t defined = 0;
        auto first = eco::buildDataUnitModuleFor(*p.module, *p.facts, kPer, 0, &defined);
        if (!first) TEST_FAIL("data slice 0: " + llvm::toString(first.takeError()));
        const unsigned slices = eco::dataSliceCount(defined, kPer);
        if (slices != 4) TEST_FAIL("expected 4 slices, got " + std::to_string(slices));
        for (unsigned part = 0; part < slices; ++part) {
            auto m = eco::buildDataUnitModuleFor(*p.module, *p.facts, kPer, part);
            if (!m) TEST_FAIL("data slice: " + llvm::toString(m.takeError()));
            if (mlir::failed(mlir::verify(**m))) TEST_FAIL("a data slice does not verify");
            digests.push_back(eco::jit::unitContentDigest(**m));
            std::string last;
            for (auto g : (*m)->getOps<mlir::LLVM::GlobalOp>()) {
                const std::string n = g.getSymName().str();
                const bool def = g.getValueOrNull() || g.getInitializerBlock();
                if (!def) {
                    if (g.getVisibility_() != mlir::LLVM::Visibility::Hidden)
                        TEST_FAIL("a declaration in a slice is not hidden: " + n);
                    if (auto at = llvm::dyn_cast<mlir::LLVM::LLVMArrayType>(g.getGlobalType()))
                        if (at.getNumElements() != 0) TEST_FAIL("an array declared with a length: " + n);
                    continue;
                }
                if (eco::dataSliceOf(n, slices) != part) TEST_FAIL(n + " is in the wrong slice");
                if (!last.empty() && !(last < n)) TEST_FAIL("a slice is not in name order at " + n);
                last = n;
                defs.push_back(n);
            }
            m->release()->erase();
        }
        first->release()->erase();
    };
    // Already LLVM dialect: the closed-world pipeline would erase what main does not reach.
    Prepared base(manyGlobals(5000, false), 0, 2, false, false), more(manyGlobals(5000, true), 0, 2, false, false);
    std::vector<eco::jit::Digest> a, b;
    std::vector<std::string> da, db;
    slicesOf(base, a, da);
    slicesOf(more, b, db);
    std::sort(da.begin(), da.end());
    std::sort(db.begin(), db.end());
    if (std::adjacent_find(db.begin(), db.end()) != db.end()) TEST_FAIL("a global is defined in two slices");
    if (db.size() != da.size() + 1 || !std::binary_search(db.begin(), db.end(), "extra"))
        TEST_FAIL("the slices do not define every global once");
    unsigned changed = 0, at = 99;
    for (unsigned k = 0; k < a.size(); ++k)
        if (a[k] != b[k]) {
            ++changed;
            at = k;
        }
    if (changed != 1 || at != eco::dataSliceOf("extra", 4))
        TEST_FAIL("one added global changed " + std::to_string(changed) + " slice digests");
}

// A lazy unit's module does not depend on the source's module order (B8b): the same program
// with its top-level operations reversed gives the same plan (members by head, in the same
// order) and the same content digest for every unit. A unit's members are its head, then the
// rest in name order.
void testUnitModuleOrderFree() {
    Prepared fwd(syntheticProgram(60), eco::kDefaultUnitMaxOps, 2), rev(syntheticProgram(60), eco::kDefaultUnitMaxOps, 2, true);
    if (fwd.unitMembers() != rev.unitMembers()) TEST_FAIL("module order changed the unit plan");
    for (const auto &[head, members] : fwd.unitMembers())
        if (!std::is_sorted(members.begin() + 1, members.end()))
            TEST_FAIL("the members of " + head + " are not in name order after the head");
    if (fwd.unitDigests() != rev.unitDigests()) TEST_FAIL("module order changed a unit digest");
    bool multi = false;
    for (const eco::Unit &u : fwd.plan.units) multi = multi || u.members.size() > 1;
    if (!multi) TEST_FAIL("the fixture has no unit of several members: it shows nothing");
}

// String globals are named by content (B7, CGEN_111): a program whose functions each hold a
// literal, then the same with one more literal in @f0. One function per unit; the only code unit
// whose digest changes is @f0's.
void testStringLiteralLocality() {
    auto program = [](bool extra) {
        std::string s = "module {\n";
        for (int i = 0; i < 12; ++i) {
            s += "  func.func @f" + std::to_string(i) + "() -> !eco.value {\n";
            // The added op goes at the end of a line, so no later op's location moves (the
            // digest covers locations).
            s += "    %s = eco.string_literal \"text " + std::to_string(i % 6) + "\" : !eco.value";
            if (i == 0 && extra)
                s += " %x = eco.string_literal \"added\" : !eco.value eco.dbg %x : !eco.value";
            s += "\n    return %s : !eco.value\n  }\n";
        }
        s += "  func.func @main() -> i64 {\n";
        for (int i = 0; i < 12; ++i)
            s += "    %r" + std::to_string(i) + " = func.call @f" + std::to_string(i) + "() : () -> !eco.value\n";
        s += "    %z = arith.constant 0 : i64\n    return %z : i64\n  }\n}\n";
        return s;
    };
    Prepared base(program(false), 0, 2), edit(program(true), 0, 2);
    std::map<std::string, eco::jit::Digest> a = base.unitDigests(), b = edit.unitDigests();
    if (a.size() != b.size()) TEST_FAIL("the edit changed the number of units");
    std::vector<std::string> changed;
    for (const auto &[head, d] : a)
        if (!b.count(head) || b[head] != d) changed.push_back(head);
    if (changed != std::vector<std::string>{"f0"}) {
        std::string list;
        for (const std::string &c : changed) list += " " + c;
        TEST_FAIL("one added literal changed the units of" + list);
    }
}

}  // namespace

void registerEcoSplitUnitModuleTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("EcoSplitUnitModule: extraction leaves the source unchanged",
                                testExtractionLeavesSourceUnchanged));
    suite.add(Testing::TestCase("EcoSplitUnitModule: eight threads extract what one thread does",
                                testConcurrentExtractionMatchesSerial));
    suite.add(Testing::TestCase("EcoSplitUnitModule: tier facts build alongside extraction",
                                testTierFactsBuildAlongsideExtraction));
    suite.add(Testing::TestCase("EcoSplitUnitModule: data slices are hash buckets of the symbol",
                                testDataSlicesByHash));
    suite.add(Testing::TestCase("EcoSplitUnitModule: unit modules do not depend on module order",
                                testUnitModuleOrderFree));
    suite.add(Testing::TestCase("EcoSplitUnitModule: one added literal changes one unit",
                                testStringLiteralLocality));
}
