// Tests of how the modules of JIT units are extracted from a program.
//
// The lazy JIT keeps the whole program as one module of MLIR's LLVM dialect and clones each unit out of it when the
// unit is to be lowered. A unit is one or more functions lowered together; the data unit holds the global data and can
// be cut into slices. Several threads clone at once from the same module, and a cache finds a stored object by a key
// that is made from the digest of its unit's module, among other things. So a fault here could damage the program for
// later units, give a module that depends on timing, or, with nothing else to show it, make an edit recompile units
// that it did not touch.
//
// `Prepared` is the fixture: a program parsed from text and made ready for extraction. Three kinds of program are used:
//
// - `JitTestSupport::syntheticProgram`, functions that call each other and read globals, already in the LLVM dialect;
// - `manyGlobals`, thousands of globals and a `main`, also in the LLVM dialect;
// - twelve functions that each hold a string literal, and a `main`, in the eco, func and arith dialects.
//
// What the tests establish, in the order of the file:
//
// - Extracting every unit and the data unit leaves the printed program as it was. Each module extracted here passes the
//   checks of `Prepared::extract`.
// - Eight threads that extract at once get the modules, compared as text, that one thread gets.
// - The split facts of tier 1, the JIT's second and more optimised compilation of a unit, can be built while other
//   threads extract units with the facts of -O0. The extracted modules are the serial ones, and two such builds of the
//   facts give equal modules.
// - Data slices hold the globals that the hash of the name assigns to them, in name order, and adding one global
//   changes the digest of one slice.
// - Reversing the order of the program's top-level operations changes no unit's members and no unit's digest.
// - Adding a string literal to one function changes the digest of that function's unit and of no other code unit.
//
// Among what is not tested: a data race that has no effect on the compared text, since these tests only compare
// results; `cloneDataSliceModule`, because the slices here come from `buildDataUnitModuleFor`; and whether an extracted
// module can be lowered, linked or run. test/main.cpp leaves this suite out on macOS.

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

/// Returns `op` as MLIR prints it by default, which leaves out source locations.
std::string printed(mlir::Operation *op) {
    std::string out;
    llvm::raw_string_ostream os(out);
    op->print(os);
    return out;
}

/// A program prepared for the extraction of units, with its unit plan and its split facts.
///
/// `plan` and `facts` are those of `module`, which must not change after construction. Several threads may extract from
/// one `Prepared` at once. `ctx` is declared first so that it is destroyed after the members that use it.
struct Prepared {
    mlir::MLIRContext ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    eco::UnitPlan plan;
    std::unique_ptr<eco::SplitFacts> facts;

    /// Prepares `syntheticProgram(n)`, lowered by the closed-world pipeline, with the unit plan for the cap `cap` (0
    /// for one function per unit) and the split facts of optimization level `factsLevel`.
    explicit Prepared(int n, unsigned cap, unsigned factsLevel = 2)
        : Prepared(syntheticProgram(n), cap, factsLevel) {}

    /// Prepares the program `text`, with `cap` and `factsLevel` as above. Throws if any step fails.
    ///
    /// With `reverse`, the top-level operations are first put in the opposite order. With `pipeline`, the closed-world
    /// pipeline then lowers the program, so `text` may use any dialect that it takes. Without it, `text` must already
    /// be in the LLVM dialect, and symbols that `main` does not reach are kept.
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

    /// Builds the split facts of the module with the settings that `splitFactsParamsForLevel` gives for `level`. Throws
    /// if that fails.
    std::unique_ptr<eco::SplitFacts> factsFor(unsigned level) {
        eco::SplitFactsParams fp = eco::splitFactsParamsForLevel(level);
        auto f = eco::buildSplitFacts(*module, fp.imports, fp.leafMaxOps, fp.soloThreshold);
        if (!f) TEST_FAIL("buildSplitFacts: " + llvm::toString(f.takeError()));
        return std::move(*f);
    }

    /// Extracts unit `u`, or the data unit if `u` is -1, with the facts in the member `facts`, as the other overload
    /// does.
    std::string extract(int u) { return extract(u, *facts); }

    /// Returns the content digest of each unit's module, by the name of the unit's head, its first function. The data
    /// unit is not included. The digest covers source locations, unlike the text that `printed` returns.
    std::map<std::string, eco::jit::Digest> unitDigests() {
        std::map<std::string, eco::jit::Digest> out;
        for (uint32_t u = 0; u < plan.units.size(); ++u) {
            auto m = eco::buildUnitModuleFor(*module, *facts, plan, u);
            if (!m) TEST_FAIL("buildUnitModuleFor: " + llvm::toString(m.takeError()));
            out[plan.index.functions[plan.units[u].members[0]].name] = eco::jit::unitContentDigest(**m);
        }
        return out;
    }

    /// Returns the names of each unit's members, by the name of its head, in the order in which the plan holds them.
    std::map<std::string, std::vector<std::string>> unitMembers() {
        std::map<std::string, std::vector<std::string>> out;
        for (const eco::Unit &unit : plan.units) {
            std::vector<std::string> names;
            for (uint32_t m : unit.members) names.push_back(plan.index.functions[m].name);
            out[names[0]] = names;
        }
        return out;
    }

    /// Extracts unit `u`, or the data unit if `u` is -1, with `facts`, which must be facts of this module. Returns the
    /// extracted module as `printed` does.
    ///
    /// The symbols of the program that the unit only declares are to be hidden, as in a JIT. Throws if the extraction
    /// fails, the module does not verify, the number of exports is not the number of the unit's functions (not checked
    /// for the data unit), a late export is listed, or `checkDeclarations` throws.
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

    /// Throws unless each function and global that `unit` only declares is named somewhere in it, each such function is
    /// hidden exactly when the program defines it, and each such global is hidden.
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

/// Checks that extracting the data unit and then every unit of `syntheticProgram(60)`, with the default cap, passes the
/// checks of `Prepared::extract` and leaves the printed source as it was.
void testExtractionLeavesSourceUnchanged() {
    Prepared p(60, eco::kDefaultUnitMaxOps);
    const std::string before = printed(p.module->getOperation());
    p.extract(-1);
    for (uint32_t u = 0; u < p.plan.units.size(); ++u) p.extract((int)u);
    if (printed(p.module->getOperation()) != before) TEST_FAIL("cloneUnitModule changed the source module");
}

/// Checks that eight threads extracting at once get the text that one thread got for each unit, and that the printed
/// source is the same afterwards. Each thread extracts its own eighth of the units and then all of them.
void testConcurrentExtractionMatchesSerial() {
    Prepared p(200, 0);   // a cap of 0: one function per unit, so many units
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
                // Then all units, each thread starting at another one. The step of 7 reaches every unit only if `n`
                // is not a multiple of 7.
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

/// Checks that the split facts of tier 1 can be built from a module while other threads extract units from it, as a JIT
/// that recompiles hot code does.
///
/// Seven threads extract every unit over and over with the facts of -O0 while one thread builds the facts of
/// `eco::jit::kTierUpLevel` twice. Each extraction must give the serial text, the printed source must be the same
/// afterwards, and the two sets of tier facts must give equal modules for every unit. As a control, at least one of
/// those modules must differ from its -O0 one. Nothing is checked about which threads the build uses or what it costs,
/// nor that the build and an extraction really overlapped.
void testTierFactsBuildAlongsideExtraction() {
    Prepared p(200, 0, /*factsLevel=*/0);   // one function per unit, the facts of -O0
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
                // Unless an extraction throws: at least one whole pass, and passes until the builder sets `built`.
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
    // A difference is expected because `step$cap` is copied into the units that call it above -O0 only.
    if (!anyDiffers) TEST_FAIL("the tier modules equal the -O0 modules: the fixture shows nothing");
}


/// Returns the text of a program in the LLVM dialect with `n` internal globals, `@d0` and up, and a `main` that reads
/// `@d2`, so `n` must be at least 3.
///
/// Where `i` is a multiple of 10, `@d<i>` is an array of `i + 1` integers, and `@d<i+1>`, if there is one, holds its
/// address. The others are single integers. With `extra` there is one more integer global, `@extra`.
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

/// Checks how the global data is cut into slices, and that one more global changes one slice only.
///
/// First, `dataSliceCount` is checked on six counts. Then a program of 5,000 globals, and the same one with `@extra`
/// added, are cut into slices of at most 2,000 definitions on average. Both must give 4 slices, as any count from 4,001
/// to 8,000 does. Each slice must verify, define only globals that `dataSliceOf` puts there, in name order, and declare
/// other globals hidden, arrays among them with length 0. Between the two programs, the digest of the slice that holds
/// `@extra` must differ, and no other may.
///
/// In the larger program no global may be defined twice, and it must have one definition more than the smaller,
/// `@extra` among them. The total is not compared with 5,000, so a global missing from the slices of both programs
/// would go unnoticed.
void testDataSlicesByHash() {
    constexpr unsigned kPer = 2000;
    if (eco::dataSliceCount(0, kPer) != 1 || eco::dataSliceCount(2000, kPer) != 1 ||
        eco::dataSliceCount(2001, kPer) != 2 || eco::dataSliceCount(5000, kPer) != 4 ||
        eco::dataSliceCount(5001, kPer) != 4 || eco::dataSliceCount(8001, kPer) != 8)
        TEST_FAIL("dataSliceCount is not the least power of two with room");
    // Builds and checks every slice of `p`, and appends each slice's digest to `digests` and the names of the globals
    // it defines to `defs`.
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
    // Without the closed-world pipeline, which would erase the globals that `main` does not reach.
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

/// Checks that the plan and the units' modules do not depend on the order of the program's top-level operations.
///
/// `syntheticProgram(60)` and the same program reversed must give units with the same members in the same order, and
/// the same digest for each unit. In the first, the members after the head must be in name order. As a control, some
/// unit must have several members.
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

/// Checks that adding a string literal to one function changes the digest of that function's unit only.
///
/// The global that holds a literal is named by a hash of its content. If it were numbered instead, one more literal
/// could rename the others and so change the units that use them. The program has twelve functions, `@f0` to `@f11`,
/// each returning one of six texts, and a `main` that calls them, with one function per unit. With a literal added to
/// `@f0`, the number of units must stay the same, and `f0` must be the one unit whose digest changed. The data unit,
/// which holds the new text, is not compared.
void testStringLiteralLocality() {
    // Returns the text of the program, with the added literal in `@f0` if `extra`.
    auto program = [](bool extra) {
        std::string s = "module {\n";
        for (int i = 0; i < 12; ++i) {
            s += "  func.func @f" + std::to_string(i) + "() -> !eco.value {\n";
            // The added ops go at the end of a line, so that no later line moves: the digest covers source locations.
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

/// Adds the tests of this file to `suite`.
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
