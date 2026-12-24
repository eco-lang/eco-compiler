// A program that eco runs through its lazy JIT should start quickly. Three things help: the module of a part of the
// global data is built without cloning the rest, what was worked out about a program is stored and read back by a
// later run, and symbols are defined only when something needs them. A mistake in any of them could give a program
// other code or data than the slower way gives, or let a damaged file be taken for a good one. These tests look for
// such mistakes.
//
// Some terms. A *unit* is a group of functions that the JIT lowers together (EcoUnitPlan.h), and the *unit plan*
// lists them. The *split facts* are what is known about the whole program when a piece is cut out of it (EcoSplit.h).
// A *data slice* is a share of the program's global definitions, picked by a hash of the name.
// `buildDataUnitModuleFor` builds the module of a slice by cloning all the global data and then reducing it. It is
// the *oracle* that the quicker `cloneDataSliceModule` is compared with. The *program items* tested here are the
// program's module after the whole-program passes and `prepareSplitSource`, the unit plan, the split facts and the list
// of external names, each stored as bytes.
//
// The programs are MLIR text in the LLVM dialect. `globalsProgram` makes a ring of globals that refer to each other,
// to functions and to external symbols. `JitTestSupport::syntheticProgram` makes functions that call each other, and
// up to seven internal globals. Modules are compared as printed text with source locations. Nothing here runs Elm
// code or links an object, and all of it runs in the test process. `test/main.cpp` leaves this suite out on macOS.
//
// What the tests establish:
//
// - `testDataSliceModulesEqualGlobals` and `testDataSliceModulesEqualSynthetic`: for the slice sizes tried, each
//   slice built directly verifies, prints as the oracle's does, holds only definitions whose names hash to it, and
//   exports the names that the facts give. The facts alone give the same number of slices as the plan and the oracle.
// - `testProgramItemsRoundTrip`: the items of one program, read back into a new MLIR context, equal what was stored,
//   and each unit module and data slice built from them prints as the one built from the originals.
// - `testProgramItemsHostile`: decoding fails for each truncation of a plan, of split facts and of a list of names,
//   for a number of plans, facts and lists that are wrong in one way, for the facts of another program, and for four
//   bad module items.
// - `testAbsoluteGenerator`: lookups from eight threads at once find each name that a symbol source knows at the
//   address the source gives, and names defined beforehand keep theirs.
//
// Among what is not tested:
//
// - Units of more than one function. The plans are built with a cap of 4 operations. A defined function counts for at
//   least 3, so no two share a unit.
// - The round trip of a list of external names from a program that has some: `syntheticProgram` declares no external
//   symbol.
// - The module item cut at lengths other than the two tried, or with bytes changed.
// - The exported names of the synthetic program's slices, beyond there being none: its globals are internal.
// - Whether a symbol from a source is marked as code.
//
// The tool `eco-native-lower-check` makes the comparisons of slices and of program items on a program given to it,
// with `--data-slices-check` and `--program-items-check`.

#include "JitTests.hpp"
#include "JitTestSupport.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/allocator/StackMap.hpp"
#include "../../runtime/src/jit/EcoJIT.h"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/codegen/EcoUnitLowering.h"
#include "../../runtime/src/codegen/EcoUnitPlan.h"
#include "../../runtime/src/codegen/EcoByteCodec.h"
#include "../../runtime/src/jit/EcoProgramItems.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <functional>
#include <limits>
#include <string>

namespace {

/// Returns a module, as text in the LLVM dialect, that defines `n` globals, `@g0` to `@g<n-1>`, and three functions.
///
/// Every fourth global is an integer constant. Each of the others is initialized with an address: of the next global,
/// where the last is followed by `@g0`, of one of the functions, of the external global `@ext_g`, or of the external
/// function `@ext_fn`. Every third global has external linkage and the others internal. So a slice can need
/// declarations of functions, of external globals and of globals in other slices, and must leave out what only the
/// initializer of another slice's global names.
///
/// With `n` of 40, as used here, each of these kinds of target occurs.
std::string globalsProgram(int n) {
    std::string s = "module {\n";
    s += "  llvm.func @ext_fn(i64) -> i64\n";
    s += "  llvm.mlir.global external @ext_g() : i64\n";
    for (int f = 0; f < 3; ++f)
        s += "  llvm.func @f" + std::to_string(f) + "(%x: i64) -> i64 {\n    llvm.return %x : i64\n  }\n";
    for (int i = 0; i < n; ++i) {
        const std::string g = "@g" + std::to_string(i);
        const std::string link = i % 3 == 0 ? "external" : "internal";
        if (i % 4 == 0) {
            s += "  llvm.mlir.global " + link + " constant " + g + "(" + std::to_string(i) +
                 " : i64) : i64\n";
            continue;
        }
        std::string target = "@g" + std::to_string((i + 1) % n);
        if (i % 5 == 1)
            target = "@f" + std::to_string(i % 3);
        else if (i % 7 == 3)
            target = "@ext_g";
        else if (i % 11 == 2)
            target = "@ext_fn";
        s += "  llvm.mlir.global " + link + " " + g + "() : !llvm.ptr {\n" +
             "    %a = llvm.mlir.addressof " + target + " : !llvm.ptr\n" +
             "    llvm.return %a : !llvm.ptr\n  }\n";
    }
    s += "}\n";
    return s;
}

/// Returns `m` printed in generic form with source locations and with no attribute shortened, so that comparing two
/// texts compares the modules in full. `m` must be valid, because the printer is told not to check.
std::string generic(mlir::ModuleOp m) {
    std::string text;
    llvm::raw_string_ostream os(text);
    mlir::OpPrintingFlags flags;
    flags.printGenericOpForm(true)
        .enableDebugInfo(true, false)
        .assumeVerified(true)
        .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())
        .elideLargeResourceString(std::numeric_limits<int64_t>::max());
    m->print(os, flags);
    return text;
}

/// A program prepared as the JIT prepares one to build units from: its module, in an MLIR context of its own, and the
/// split facts of one optimization level. The facts refer to the module.
struct Source {
    mlir::MLIRContext ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    std::unique_ptr<eco::SplitFacts> facts;

    /// Parses `text`, runs the closed-world pipeline to the LLVM dialect on it if `pipeline` is set, prepares it with
    /// `prepareSplitSource`, and computes the facts with the settings for optimization level `level`. Fails the test
    /// if a step fails. Without `pipeline`, `text` must already be in the LLVM dialect.
    Source(const std::string &text, unsigned level, bool pipeline) {
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        ctx.appendDialectRegistry(registry);
        eco::loadRequiredDialects(ctx);
        module = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
        if (!module) TEST_FAIL("the program does not parse");
        if (pipeline &&
            mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)))
            TEST_FAIL("the closed-world pipeline failed");
        eco::prepareSplitSource(*module);
        eco::SplitFactsParams fp = eco::splitFactsParamsForLevel(level);
        auto f = eco::buildSplitFacts(*module, fp.imports, fp.leafMaxOps, fp.soloThreshold);
        if (!f) TEST_FAIL("buildSplitFacts: " + llvm::toString(f.takeError()));
        facts = std::move(*f);
    }

    /// Divides the global definitions into slices of at most `per` on average, checks each slice, and returns the
    /// number of slices. Fails the test at the first difference.
    ///
    /// The number of definitions in the facts must be that of the plan. The number of slices must be the same from
    /// the facts alone, from the plan, and from the definitions counted in the oracle's clone. Each slice built by
    /// `cloneDataSliceModule` must hold only definitions whose names hash to it, must verify, and must print as the
    /// oracle's does. The names of its definitions that are not private, internal or `available_externally` must be
    /// those that `dataSliceExportedNames` gives from the facts.
    unsigned compareSlices(unsigned per) {
        auto plan = eco::planDataSlices(*module, *facts, per);
        if (!plan) TEST_FAIL("planDataSlices: " + llvm::toString(plan.takeError()));
        const unsigned slices = plan->slices();
        TEST_ASSERT(eco::dataSliceCount(eco::splitFactsGlobalDefinitions(*facts), per) == slices);
        TEST_ASSERT(eco::splitFactsGlobalDefinitions(*facts) == plan->defs.size());
        for (unsigned part = 0; part < slices; ++part) {
            uint64_t defined = 0;
            auto want = eco::buildDataUnitModuleFor(*module, *facts, per, part, part == 0 ? &defined : nullptr);
            if (!want) TEST_FAIL("the oracle: " + llvm::toString(want.takeError()));
            if (part == 0) {
                const unsigned oracle = eco::dataSliceCount(defined, per);
                if (oracle != slices)
                    TEST_FAIL("slices: " + std::to_string(slices) + " from the facts, " +
                              std::to_string(oracle) + " from the clone");
            }
            auto got = eco::cloneDataSliceModule(*module, *facts, *plan, part);
            if (!got) TEST_FAIL("cloneDataSliceModule: " + llvm::toString(got.takeError()));
            for (auto g : (*got)->getOps<mlir::LLVM::GlobalOp>())
                if ((g.getValue() || !g.getInitializerRegion().empty()) &&
                    eco::dataSliceOf(g.getSymName(), slices) != part)
                    TEST_FAIL(g.getSymName().str() + " is in slice " + std::to_string(part) +
                              ", not the one its name hashes to");
            if (mlir::failed(mlir::verify(**got))) TEST_FAIL("a direct slice does not verify");
            const std::string a = generic(**want), b = generic(**got);
            if (a != b)
                TEST_FAIL("slice " + std::to_string(part) + " of " + std::to_string(per) +
                          " differs from the oracle:\n--- oracle\n" + a + "--- direct\n" + b);
            // A slice object read from the cache is checked against the names from the facts, with no module at hand.
            std::vector<std::string> fromModule;
            for (auto g : (*got)->getOps<mlir::LLVM::GlobalOp>()) {
                if (!g.getValue() && g.getInitializerRegion().empty())
                    continue;
                const mlir::LLVM::Linkage k = g.getLinkage();
                if (k == mlir::LLVM::Linkage::Private || k == mlir::LLVM::Linkage::Internal ||
                    k == mlir::LLVM::Linkage::AvailableExternally)
                    continue;
                fromModule.push_back(g.getSymName().str());
            }
            std::vector<std::string> fromFacts = eco::dataSliceExportedNames(*facts, per, part);
            std::sort(fromModule.begin(), fromModule.end());
            std::sort(fromFacts.begin(), fromFacts.end());
            if (fromModule != fromFacts)
                TEST_FAIL("slice " + std::to_string(part) + " of " + std::to_string(per) + ": " +
                          std::to_string(fromFacts.size()) + " exported names from the facts, " +
                          std::to_string(fromModule.size()) + " in the module");
        }
        return slices;
    }
};

/// Makes the checks of `Source::compareSlices` on `globalsProgram(40)`, without the pipeline, for slices of at most 1,
/// 2, 3, 7 and 2000 definitions on average. It does so with the split facts of levels 0 and 2. Also checks that there
/// are 64 slices for a size of 1.
void testDataSliceModulesEqualGlobals() {
    for (unsigned level : {0u, 2u}) {
        Source s(globalsProgram(40), level, /*pipeline=*/false);
        TEST_ASSERT(s.compareSlices(1) == 64);   // The least power of two with room for 40 definitions.
        for (unsigned per : {2u, 3u, 7u, 2000u})
            (void)s.compareSlices(per);
    }
}

/// Makes the checks of `Source::compareSlices` on two more programs, with the split facts of level 0.
///
/// The first is `syntheticProgram(60)` after the closed-world pipeline, which adds module flags that a slice holds as
/// well. The sizes are 1, 5 and 2000. The second defines no global, and must give exactly one slice.
void testDataSliceModulesEqualSynthetic() {
    Source s(JitTestSupport::syntheticProgram(60), 0, /*pipeline=*/true);
    for (unsigned per : {1u, 5u, 2000u})
        (void)s.compareSlices(per);
    Source empty("module {\n  llvm.func @f(%x: i64) -> i64 {\n    llvm.return %x : i64\n  }\n}\n", 0,
                 /*pipeline=*/false);
    TEST_ASSERT(empty.compareSlices(4) == 1);
}

/// A stored module read back into an MLIR context of its own. The context allows unregistered operations, which a
/// module can hold after `prepareSplitSource`, and has the translations for lowering its units.
struct Loaded {
    mlir::MLIRContext ctx;
    mlir::OwningOpRef<mlir::ModuleOp> module;
    /// Reads the module from `bytes`, which `writeProgramModule` wrote. Fails the test if they cannot be read.
    explicit Loaded(const std::string &bytes) {
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        ctx.appendDialectRegistry(registry);
        eco::loadRequiredDialects(ctx);
        ctx.allowUnregisteredDialects();
        eco::registerSplitTranslations(ctx);
        auto m = eco::jit::readProgramModule(llvm::MemoryBufferRef(bytes, "module"), ctx);
        if (!m) TEST_FAIL("readProgramModule: " + llvm::toString(m.takeError()));
        module = std::move(*m);
    }
};

/// Returns `m` as `writeProgramModule` writes it, in bytecode. Fails the test if it cannot be written.
std::string moduleBytes(mlir::ModuleOp m) {
    std::string bytes;
    llvm::raw_string_ostream os(bytes);
    if (llvm::Error e = eco::jit::writeProgramModule(m, os)) TEST_FAIL(llvm::toString(std::move(e)));
    return bytes;
}

/// Checks that the program items of `syntheticProgram(40)`, after the closed-world pipeline, survive being stored and
/// read back into another MLIR context.
///
/// Writing the module twice must give the same bytes. The decoded unit plan must agree with the original in every
/// field and encode to the same bytes. The split facts of level 0 and of level 2, which is the level of tier-1 units,
/// bound to the module that was read back, must equal the originals, and those of level 0 must encode to the same
/// bytes. The list of external names must be the same after decoding, and when it is made again from the module that
/// was read back. Then each unit module, with the facts of both levels, and each data slice, of at most 3 definitions
/// on average, must print the same whether it is built from the originals or from what was read back.
void testProgramItemsRoundTrip() {
    Source s(JitTestSupport::syntheticProgram(40), 0, /*pipeline=*/true);
    auto plan = eco::buildUnitPlan(*s.module, 4);
    if (!plan) TEST_FAIL(llvm::toString(plan.takeError()));
    TEST_ASSERT(plan->units.size() > 3);
    const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(2);
    auto tier = eco::buildSplitFacts(*s.module, tp.imports, tp.leafMaxOps, tp.soloThreshold);
    if (!tier) TEST_FAIL(llvm::toString(tier.takeError()));
    const std::vector<std::string> externs = eco::externalDeclarationNames(*s.module);

    const std::string bytes = moduleBytes(*s.module);
    TEST_ASSERT(bytes == moduleBytes(*s.module));
    Loaded l(bytes);
    auto plan2 = eco::decodeUnitPlan(eco::encodeUnitPlan(*plan));
    if (!plan2) TEST_FAIL(llvm::toString(plan2.takeError()));
    TEST_ASSERT(eco::encodeUnitPlan(*plan2) == eco::encodeUnitPlan(*plan));
    TEST_ASSERT(plan2->maxOps == plan->maxOps && plan2->units.size() == plan->units.size());
    for (size_t i = 0; i < plan->index.functions.size(); ++i) {
        const eco::IndexedFunction &a = plan->index.functions[i], &b = plan2->index.functions[i];
        TEST_ASSERT(a.name == b.name && a.mlirName == b.mlirName && a.unit == b.unit && a.ops == b.ops &&
                    a.lazyCallable == b.lazyCallable && a.abiReason == b.abiReason);
        TEST_ASSERT(plan2->index.byName.lookup(a.name) == i);
    }
    for (size_t u = 0; u < plan->units.size(); ++u)
        TEST_ASSERT(plan->units[u].members == plan2->units[u].members &&
                    plan->units[u].ops == plan2->units[u].ops && plan->units[u].pinned == plan2->units[u].pinned);
    auto facts2 = eco::decodeSplitFacts(*l.module, eco::encodeSplitFacts(*s.facts));
    auto tier2 = eco::decodeSplitFacts(*l.module, eco::encodeSplitFacts(**tier));
    if (!facts2 || !tier2) TEST_FAIL("decodeSplitFacts failed");
    std::string why;
    if (!eco::splitFactsEqual(*s.facts, **facts2, why)) TEST_FAIL("facts differ: " + why);
    if (!eco::splitFactsEqual(**tier, **tier2, why)) TEST_FAIL("tier facts differ: " + why);
    TEST_ASSERT(eco::encodeSplitFacts(**facts2) == eco::encodeSplitFacts(*s.facts));
    auto externs2 = eco::jit::decodeExternNames(eco::jit::encodeExternNames(externs));
    if (!externs2) TEST_FAIL(llvm::toString(externs2.takeError()));
    TEST_ASSERT(*externs2 == externs && eco::externalDeclarationNames(*l.module) == externs);
    for (uint32_t u = 0; u < plan->units.size(); ++u)
        for (int pass = 0; pass < 2; ++pass) {
            auto a = eco::buildUnitModuleFor(*s.module, pass ? **tier : *s.facts, *plan, u);
            auto b = eco::buildUnitModuleFor(*l.module, pass ? **tier2 : **facts2, *plan2, u);
            if (!a || !b) TEST_FAIL("buildUnitModuleFor failed");
            if (generic(**a) != generic(**b))
                TEST_FAIL("unit " + std::to_string(u) + " differs after the round trip");
        }
    auto sa = eco::planDataSlices(*s.module, *s.facts, 3);
    auto sb = eco::planDataSlices(*l.module, **facts2, 3);
    if (!sa || !sb) TEST_FAIL("planDataSlices failed");
    TEST_ASSERT(sa->slices() == sb->slices());
    for (unsigned k = 0; k < sa->slices(); ++k) {
        auto a = eco::cloneDataSliceModule(*s.module, *s.facts, *sa, k);
        auto b = eco::cloneDataSliceModule(*l.module, **facts2, *sb, k);
        if (!a || !b) TEST_FAIL("cloneDataSliceModule failed");
        TEST_ASSERT(generic(**a) == generic(**b));
    }
}

/// Checks that damaged program items of `syntheticProgram(12)` are refused with an error.
///
/// - Every proper prefix of a unit plan, of split facts and of a list of two names must fail to decode.
/// - A plan and facts with one thing wrong, encoded again, must fail to decode. The calls of `expectPlanFails` and
///   `expectFactsFails` name what is wrong. So must a plan with a function count of 2^32 - 1.
/// - Facts must not decode against the module of another program.
/// - Lists of names that are out of order, hold a name twice or hold an empty name must fail to decode.
/// - Two texts that are not modules, and the module's bytecode cut to half and to 12 bytes, must fail to read.
///
/// Only the failure is checked, not the message, so a case may be refused for another reason than the one it names.
void testProgramItemsHostile() {
    Source s(JitTestSupport::syntheticProgram(12), 0, /*pipeline=*/true);
    auto plan = eco::buildUnitPlan(*s.module, 4);
    if (!plan) TEST_FAIL(llvm::toString(plan.takeError()));
    const std::string planBytes = eco::encodeUnitPlan(*plan);
    const std::string factsBytes = eco::encodeSplitFacts(*s.facts);
    const std::string externBytes = eco::jit::encodeExternNames({"a", "b"});
    for (size_t k = 0; k < planBytes.size(); ++k) {
        auto p = eco::decodeUnitPlan(llvm::StringRef(planBytes).take_front(k));
        if (p) TEST_FAIL("a truncated plan decoded");
        llvm::consumeError(p.takeError());
    }
    for (size_t k = 0; k < factsBytes.size(); ++k) {
        auto f = eco::decodeSplitFacts(*s.module, llvm::StringRef(factsBytes).take_front(k));
        if (f) TEST_FAIL("truncated facts decoded");
        llvm::consumeError(f.takeError());
    }
    for (size_t k = 0; k < externBytes.size(); ++k) {
        auto e = eco::jit::decodeExternNames(llvm::StringRef(externBytes).take_front(k));
        if (e) TEST_FAIL("truncated externs decoded");
        llvm::consumeError(e.takeError());
    }
    auto expectPlanFails = [&](const char *what, const std::function<void(eco::UnitPlan &)> &edit) {
        auto p = eco::decodeUnitPlan(planBytes);
        if (!p) TEST_FAIL(llvm::toString(p.takeError()));
        edit(*p);
        auto q = eco::decodeUnitPlan(eco::encodeUnitPlan(*p));
        if (q) TEST_FAIL(std::string("a plan decoded with ") + what);
        llvm::consumeError(q.takeError());
    };
    expectPlanFails("a unit id out of range", [](eco::UnitPlan &p) { p.index.functions[0].unit = 1u << 30; });
    expectPlanFails("a member out of range", [](eco::UnitPlan &p) { p.units[0].members.push_back(1u << 30); });
    expectPlanFails("a member twice", [](eco::UnitPlan &p) { p.units[0].members.push_back(p.units[0].members[0]); });
    expectPlanFails("wrong unit ops", [](eco::UnitPlan &p) { p.units[0].ops += 1; });
    expectPlanFails("a renamed function", [](eco::UnitPlan &p) { p.index.functions[0].name += "x"; });
    // The cap leaves one function in each unit, so this empties the last unit.
    expectPlanFails("a function in no unit", [](eco::UnitPlan &p) {
        p.units.back().members.pop_back();
        p.units.back().ops = 0;
        for (uint32_t m : p.units.back().members) p.units.back().ops += p.index.functions[m].ops;
    });
    {
        std::string b = planBytes;
        const size_t at = std::string("eco-unit-plan=1\n").size() + 4;   // Past the cap, to the function count.
        b[at] = b[at + 1] = b[at + 2] = b[at + 3] = (char)0xff;
        auto p = eco::decodeUnitPlan(b);
        if (p) TEST_FAIL("a plan with a huge count decoded");
        llvm::consumeError(p.takeError());
    }
    // The fields that `encodeSplitFacts` writes, so that one can be changed and the rest written back as they were.
    // `read` and `write` below take them in the order of the encoding. `SplitFacts` itself cannot be edited here,
    // because it is complete only in EcoSplit.cpp. Each node is a name and a byte of flags.
    struct Mirror {
        uint8_t imports = 0, listChunks = 0;
        uint32_t leafMaxOps = 0, soloThreshold = 0, nonSymbol = 0;
        std::vector<std::pair<std::string, uint8_t>> nodes;
        std::vector<uint32_t> outBegin, outTarget, extraRoots, extraTakes, defFns;
        std::vector<uint8_t> outKind, solo, capTooBig, addressTaken;
        std::vector<uint64_t> cost;
    };
    const std::string magic = "eco-split-facts=2\n";
    auto read = [&](const std::string &b) {
        eco::bytes::Reader r(b);
        r.expect(magic);
        Mirror f;
        f.imports = r.u8();
        f.leafMaxOps = r.u32();
        f.soloThreshold = r.u32();
        f.listChunks = r.u8();
        const uint32_t n = r.u32();
        for (uint32_t i = 0; i < n; ++i) {
            std::string name = r.str();
            f.nodes.push_back({name, r.u8()});
        }
        f.outBegin = r.u32s();
        f.outTarget = r.u32s();
        f.outKind = r.u8s();
        f.extraRoots = r.u32s();
        f.extraTakes = r.u32s();
        f.defFns = r.u32s();
        f.cost = r.u64s();
        f.solo = r.u8s();
        f.capTooBig = r.u8s();
        f.addressTaken = r.u8s();
        f.nonSymbol = r.u32();
        TEST_ASSERT(r.atEnd());
        return f;
    };
    auto write = [&](const Mirror &f) {
        eco::bytes::Writer w;
        w.raw(magic);
        w.u8(f.imports);
        w.u32(f.leafMaxOps);
        w.u32(f.soloThreshold);
        w.u8(f.listChunks);
        w.u32((uint32_t)f.nodes.size());
        for (const auto &[name, bits] : f.nodes) {
            w.str(name);
            w.u8(bits);
        }
        w.u32s(f.outBegin);
        w.u32s(f.outTarget);
        w.u8s(f.outKind);
        w.u32s(f.extraRoots);
        w.u32s(f.extraTakes);
        w.u32s(f.defFns);
        w.u64s(f.cost);
        w.u8s(f.solo);
        w.u8s(f.capTooBig);
        w.u8s(f.addressTaken);
        w.u32(f.nonSymbol);
        return w.take();
    };
    TEST_ASSERT(write(read(factsBytes)) == factsBytes);
    auto expectFactsFails = [&](const char *what, const std::function<void(Mirror &)> &edit,
                                mlir::ModuleOp against) {
        Mirror f = read(factsBytes);
        edit(f);
        auto g = eco::decodeSplitFacts(against, write(f));
        if (g) TEST_FAIL(std::string("facts decoded with ") + what);
        llvm::consumeError(g.takeError());
    };
    const mlir::ModuleOp m = *s.module;
    const uint32_t n = (uint32_t)read(factsBytes).nodes.size();
    TEST_ASSERT(!read(factsBytes).outTarget.empty() && n > 2);
    expectFactsFails("an edge target out of range", [&](Mirror &f) { f.outTarget[0] = n; }, m);
    expectFactsFails("an edge kind of 0", [](Mirror &f) { f.outKind[0] = 0; }, m);
    expectFactsFails("decreasing edge offsets", [](Mirror &f) {
        f.outBegin[1] = (uint32_t)f.outTarget.size();
        f.outBegin[2] = 0;
    }, m);
    expectFactsFails("a short cost array", [](Mirror &f) { f.cost.pop_back(); }, m);
    expectFactsFails("a defined function out of range", [&](Mirror &f) { f.defFns.push_back(n); }, m);
    expectFactsFails("an extra root out of range", [&](Mirror &f) { f.extraRoots.push_back(n); }, m);
    expectFactsFails("a flag of 2", [](Mirror &f) { f.solo[0] = 2; }, m);
    // The flag with value 4 says that the symbol is defined.
    expectFactsFails("a node of another kind", [](Mirror &f) { f.nodes[0].second ^= 4; }, m);
    expectFactsFails("a renamed node", [](Mirror &f) { f.nodes[0].first += "x"; }, m);
    expectFactsFails("another non-symbol count", [](Mirror &f) { f.nonSymbol += 1; }, m);
    expectFactsFails("no nodes", [](Mirror &f) { f.nodes.resize(0); f.outBegin = {0}; }, m);
    Source other(JitTestSupport::syntheticProgram(13), 0, /*pipeline=*/true);
    expectFactsFails("another module", [](Mirror &) {}, *other.module);
    for (const std::vector<std::string> &bad : {std::vector<std::string>{"b", "a"},
                                                 std::vector<std::string>{"a", "a"},
                                                 std::vector<std::string>{""}}) {
        auto e = eco::jit::decodeExternNames(eco::jit::encodeExternNames(bad));
        if (e) TEST_FAIL("externs out of order or empty decoded");
        llvm::consumeError(e.takeError());
    }
    // `readProgramModule` reads MLIR text as well as bytecode, so the bad texts are ones that do not parse.
    const std::string bytes = moduleBytes(*s.module);
    mlir::MLIRContext ctx;
    ctx.allowUnregisteredDialects();
    {
        mlir::DialectRegistry registry;
        eco::registerRequiredDialects(registry);
        ctx.appendDialectRegistry(registry);
        eco::loadRequiredDialects(ctx);
    }
    for (const std::string &bad : {std::string("module {"), std::string("eco-not-mlir"), bytes.substr(0, bytes.size() / 2),
                                   bytes.substr(0, 12)}) {
        auto r = eco::jit::readProgramModule(llvm::MemoryBufferRef(bad, "bad"), ctx);
        if (r) TEST_FAIL("a bad module item read (" + std::to_string(bad.size()) + " of " +
                         std::to_string(bytes.size()) + " bytes)");
        llvm::consumeError(r.takeError());
    }
}

/// Checks the symbols that `EcoJIT::addAbsoluteGenerator` defines on demand, beside two defined beforehand with
/// `registerSymbols` and `defineAbsolute`.
///
/// `firstEagerlyDefined` must report the first of the names it is given that was defined beforehand, and must not
/// report one that only the symbol source knows. That is asked before any lookup has made the source's symbols.
///
/// Then eight threads look up names out of 2,000 that the source knows, each in an order of its own. Every lookup
/// must succeed with the address the source gives, and the source must have been asked for each name at least once.
/// Defining a name twice would make a lookup fail, so this also guards against that when two lookups need a name at
/// once. Whether they do depends on timing.
///
/// Afterwards the two names defined beforehand must still have their addresses, and a lookup that includes a name
/// nobody knows must fail with a message that contains it.
void testAbsoluteGenerator() {
    JitTestSupport::initNativeTarget();
    Elm::StackMap map;
    eco::EcoJITOptions o;
    o.codeSlabBytes = 16u << 20;
    o.stackMap = &map;
    auto created = eco::EcoJIT::create(o);
    if (!created) TEST_FAIL("EcoJIT::create: " + llvm::toString(created.takeError()));
    auto &e = **created;
    if (llvm::Error err = e.registerSymbols([](llvm::orc::MangleAndInterner mangle) {
            llvm::orc::SymbolMap m;
            m[mangle("eco_test_eager")] = llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr(0x1000), llvm::JITSymbolFlags::Exported);
            return m;
        }))
        TEST_FAIL(llvm::toString(std::move(err)));
    if (llvm::Error err = e.defineAbsolute({{"eco_test_swap", 0x2000}}, false))
        TEST_FAIL(llvm::toString(std::move(err)));

    auto first = [&](std::vector<std::string> names) {
        return e.firstEagerlyDefined([&](llvm::function_ref<bool(llvm::StringRef)> eager) {
            for (const std::string &n : names)
                if (eager(n)) return;
        });
    };
    const std::string px = e.globalPrefix() ? std::string(1, e.globalPrefix()) : std::string();
    TEST_ASSERT(first({"a", "b"}).empty());
    TEST_ASSERT(first({"a", "eco_test_swap", "eco_test_eager"}) == px + "eco_test_swap");
    TEST_ASSERT(first({"eco_test_eager"}) == px + "eco_test_eager");

    constexpr uint32_t kNames = 2000;
    auto addressOf = [](uint32_t i) { return 0x100000ull + 16ull * i; };
    std::vector<std::atomic<uint32_t>> calls(kNames);
    e.addAbsoluteGenerator([&](llvm::StringRef name, uint64_t &address, bool &callable) {
        uint32_t i = 0;
        if (!name.consume_front("g") || name.getAsInteger(10, i) || i >= kNames) return false;
        calls[i].fetch_add(1);
        address = addressOf(i);
        callable = i % 2 == 0;
        return true;
    });
    TEST_ASSERT(first({"g1"}).empty());

    constexpr unsigned kThreads = 8;
    std::vector<std::string> failures(kThreads);
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            std::vector<std::string> names;
            std::vector<uint32_t> order;
            for (uint32_t k = 0; k < kNames; ++k) {
                // This visits every name, except in threads 2 and 7. There the step has the factor 5 in common with
                // 2000, and the thread looks up 400 names five times each.
                const uint32_t i = (k * (2 * t + 1) + 97 * t) % kNames;
                order.push_back(i);
                names.push_back("g" + std::to_string(i));
            }
            // Many small lookups give the threads more chances to need the same names at once than one big one would.
            for (uint32_t b = 0; b < kNames; b += 50) {
                std::vector<std::string> batch(names.begin() + b, names.begin() + b + 50);
                auto got = e.lookupAll(batch);
                if (!got) { failures[t] = llvm::toString(got.takeError()); return; }
                for (uint32_t k = 0; k < 50; ++k)
                    if ((*got)[k] != addressOf(order[b + k])) {
                        failures[t] = "wrong address for " + batch[k];
                        return;
                    }
            }
        });
    for (auto &th : threads) th.join();
    for (const std::string &f : failures)
        if (!f.empty()) TEST_FAIL("concurrent lookup: " + f);
    for (uint32_t i = 0; i < kNames; ++i)
        TEST_ASSERT(calls[i].load() >= 1);

    auto eager = e.lookupAll({"eco_test_eager", "eco_test_swap", "g7"});
    if (!eager) TEST_FAIL(llvm::toString(eager.takeError()));
    TEST_ASSERT((*eager)[0] == 0x1000 && (*eager)[1] == 0x2000 && (*eager)[2] == addressOf(7));
    auto missing = e.lookupAll({"g5", "eco_test_unknown"});
    TEST_ASSERT(!missing);
    const std::string text = llvm::toString(missing.takeError());
    if (text.find("eco_test_unknown") == std::string::npos) TEST_FAIL("wrong error: " + text);
}

} // namespace

void registerJitStartupTests(Testing::TestSuite &suite) {
    suite.add(Testing::TestCase("JitStartup: AbsoluteGenerator (concurrent lookups, eager names)",
                                testAbsoluteGenerator));
    suite.add(Testing::TestCase("JitProgramItems: round trip (plan, facts, externs, unit modules)",
                                testProgramItemsRoundTrip));
    suite.add(Testing::TestCase("JitProgramItems: hostile bytes fail cleanly", testProgramItemsHostile));
    suite.add(Testing::TestCase("JitStartup: DataSliceModulesEqual (globals; count from facts)",
                                testDataSliceModulesEqualGlobals));
    suite.add(Testing::TestCase("JitStartup: DataSliceModulesEqual (synthetic program; no globals)",
                                testDataSliceModulesEqualSynthetic));
}
