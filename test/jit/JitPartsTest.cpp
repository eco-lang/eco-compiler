//===- JitPartsTest.cpp - Tests of lowering a program in parts ------------===//
//
// `lowerProgramInParts` (EcoProgramParts.h) lowers each fragment of a program alone and can take the result for a
// fragment from an earlier run. What a fragment becomes also depends on facts about the others, such as the type of a
// function that it makes a closure of. If a result were used again after such a fact had changed, the program would be
// wrong although no fragment that changed was missed. These tests look for that.
//
// Each program here is a family of versions that differ in one function. Every top-level op is a fragment of its own, and
// source locations are removed, so all the other fragments have the same bytes in each version while one fact about them
// changes. A version is lowered with the results of another in the store and compared with the same version lowered
// whole, by `comparePrograms`.
//
// - `testChangedFacts`: every ordered pair of versions of each family. The program is right, and of the fragments with
//   unchanged bytes at least one was lowered again, so the change was seen. In a family whose versions differ in nothing
//   that the other fragments may depend on, none was.
// - `testNoChange`: nothing is parsed or lowered again when nothing has changed.
// - `testBadEntries`: entries that are cut off, or replaced by others, give the right program all the same.
//
// - `testTypeDescsOfOtherFragments`: a fragment may name a type descriptor that another fragment defines, also when the
//   module is verified between its passes, as a build with `ECO_HEAP_VALIDATE` does.
//
// The tests need no Elm code and run nothing. The tool `eco-native-lower-check` makes the same comparison on a program
// given to it, with `--split-check` and `--split-warm`.
//
//===----------------------------------------------------------------------===//

#include "JitTests.hpp"

#include "../allocator/TestHelpers.hpp"
#include "../../runtime/src/codegen/EcoPipeline.h"
#include "../../runtime/src/codegen/EcoProgramParts.h"
#include "../../runtime/src/codegen/Passes/EcoSymbolScan.h"
#include "../../runtime/src/codegen/EcoSplit.h"
#include "../../runtime/src/jit/EcoProgramCompare.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"

#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

/// The versions of one program, as MLIR text. `unrelated` says that the versions differ in nothing that the fragments with
/// the same bytes in each may depend on.
struct Family {
    std::string name;
    std::vector<std::string> versions;
    bool unrelated = false;
};

/// Returns a program that makes a closure of a function with the parameters `a` and `b`, which returns the first. The op
/// that makes the closure does not say what the types are.
std::string closureProgram(const std::string &a, const std::string &b) {
    return "module {\n  func.func @f(%a: " + a + ", %b: " + b + ") -> " + a + " {\n    eco.return %a : " + a +
           "\n  }\n"
           "  func.func @main() -> i64 {\n"
           "    %c = \"eco.papCreate\"() {slot_kinds = array<i8>, function = @f, arity = 2 : i64, num_captured = 0 : "
           "i64} : () -> !eco.value\n"
           "    eco.dbg %c : !eco.value\n"
           "    %z = arith.constant 0 : i64\n    return %z : i64\n  }\n}\n";
}

/// Returns a program whose `main` calls a constant and ignores the result, which allows the call to be erased if the
/// constant's body only computes. `attributes` are those of the constant, and `extra` is an op of its body.
std::string constantProgram(const std::string &attributes, const std::string &extra) {
    return "module {\n  eco.global @__eco_caf$val\n"
           "  func.func private @val() -> !eco.value " + attributes + " {\n"
           "    %c = arith.constant 111 : i64\n" + extra +
           "    %v = eco.box %c : i64 -> !eco.value\n    eco.return %v : !eco.value\n  }\n"
           "  func.func @main() -> i64 {\n"
           "    %a = \"eco.call\"() {callee = @val} : () -> !eco.value\n"
           "    %z = arith.constant 0 : i64\n    return %z : i64\n  }\n}\n";
}

/// Returns a program with a function that builds a list by consing onto a call to itself. The function is rewritten only
/// if `mainAttributes` has `eco.list_chunks`. `other` is the body of a further function, which uses it.
std::string listProgram(const std::string &mainAttributes, const std::string &other) {
    return R"(module {
  func.func private @build(%n: i64) -> !eco.value attributes {eco.logical_param_types = ["i64"], eco.logical_result_types = ["cons:i:v"]} {
    %zero = arith.constant 0 : i64
    %done = eco.int.le %n, %zero : i64
    %r = eco.case %done : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      %e = eco.constant Empty : !eco.value
      eco.yield %e : !eco.value
    }, {
      %one = arith.constant 1 : i64
      %m = eco.int.sub %n, %one : i64
      %t = "eco.call"(%m) <{callee = @build}> : (i64) -> !eco.value
      %l = eco.construct.list %n, %t <head_unboxed = true, head_kind = 1> : i64, !eco.value -> !eco.value
      eco.yield %l : !eco.value
    }
    eco.return %r : !eco.value
  }
  func.func @other(%n: i64) -> !eco.value {
)" + other + R"(    eco.return %v : !eco.value
  }
  func.func @main() -> i64 )" + mainAttributes + R"( {
    %five = arith.constant 5 : i64
    %v = "eco.call"(%five) <{callee = @other}> : (i64) -> !eco.value
    eco.dbg %v : !eco.value
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
)";
}

/// Returns a program with four type descriptors, of which two name others, and a `main` that names three of them. As
/// every top-level op is a fragment, each of those names is of a descriptor in another fragment.
std::string typeDescProgram() {
    return R"(module {
  eco.type_desc @__eco_type_0000000000005_0000000000001 <{key = array<i64: 5, 1>, shape = 105 : i64, kind = 4 : i32, type_name = "Main.Tree",
      ctors = [[0, "Leaf", 0, []], [1, "Node", 0, [["field0", @__eco_type_0000000000005_0000000000001], ["field1", @__eco_type_0000000000001_0000000000001]]]]}>
  eco.type_desc @__eco_type_0000000000001_0000000000001 <{key = array<i64: 1, 1>, shape = 101 : i64, kind = 0 : i32, prim = 0 : i32}>
  eco.type_desc @__eco_type_0000000000003_0000000000001 <{key = array<i64: 3, 1>, shape = 103 : i64, kind = 0 : i32, prim = 4 : i32}>
  eco.type_desc @__eco_type_0000000000008_0000000000001 <{key = array<i64: 8, 1>, shape = 108 : i64, kind = 3 : i32,
      fields = [["x", @__eco_type_0000000000001_0000000000001], ["a", @__eco_type_0000000000003_0000000000001]], name_order = array<i32: 1, 0>}>
  func.func @main() -> i64 {
    %t = eco.type_id @__eco_type_0000000000005_0000000000001 : i64
    eco.dbg %t : i64
    %l = eco.string_literal "n" : !eco.value
    %n = arith.constant 7 : i64
    "eco.dbg"(%l, %n) {arg_types = [@__eco_type_0000000000003_0000000000001, @__eco_type_0000000000001_0000000000001]} : (!eco.value, i64) -> ()
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
)";
}

/// Returns the families that the tests use.
std::vector<Family> families() {
    const std::string chunks = "attributes {eco.list_chunks}";
    const std::string calls = "    %v = \"eco.call\"(%n) <{callee = @build}> : (i64) -> !eco.value\n";
    const std::string uses = "    %v = \"eco.papCreate\"() {slot_kinds = array<i8>, function = @build, arity = 1 : i64, "
                             "num_captured = 0 : i64} : () -> !eco.value\n";
    const std::string memo = "attributes {eco.caf_memo}";
    return {
        {"closure target's type",
         {closureProgram("i64", "i64"), closureProgram("i64", "!eco.value"), closureProgram("f64", "f64")}},
        {"constant",
         {constantProgram(memo, ""), constantProgram(memo, "    eco.dbg %c : i64\n"), constantProgram("", "")}},
        // Whether `@build` pushes its elements on the scratch stack follows from its body alone (HEAP_040), also when
        // another fragment uses it as a value.
        {"use of a list function", {listProgram(chunks, calls), listProgram(chunks, uses)}, true},
        {"list chunks", {listProgram(chunks, calls), listProgram("", calls)}},
    };
}

/// Returns a context with all that lowering needs.
std::unique_ptr<mlir::MLIRContext> newContext() {
    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    auto context = std::make_unique<mlir::MLIRContext>(registry);
    eco::loadRequiredDialects(*context);
    context->allowUnregisteredDialects();
    return context;
}

/// Returns the program `text`, parsed and without its source locations.
mlir::OwningOpRef<mlir::ModuleOp> parse(const std::string &text, mlir::MLIRContext &context) {
    auto module = mlir::parseSourceString<mlir::ModuleOp>(text, &context);
    if (module)
        module->walk([&](mlir::Operation *op) {
            op->setLoc(mlir::UnknownLoc::get(&context));
            for (mlir::Region &region : op->getRegions())
                for (mlir::Block &block : region)
                    for (mlir::BlockArgument arg : block.getArguments())
                        arg.setLoc(mlir::UnknownLoc::get(&context));
        });
    return module;
}

/// A store in memory.
class MemoryStore final : public eco::PartStore {
public:
    std::unique_ptr<llvm::MemoryBuffer> load(eco::PartEntry kind, const eco::PartKey &key) override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries.find({kind, key});
        return it == entries.end() ? nullptr : llvm::MemoryBuffer::getMemBufferCopy(it->second);
    }
    void store(eco::PartEntry kind, const eco::PartKey &key, std::string bytes) override {
        std::lock_guard<std::mutex> lock(mutex_);
        entries[{kind, key}] = std::move(bytes);
    }
    std::map<std::pair<eco::PartEntry, eco::PartKey>, std::string> entries;

private:
    std::mutex mutex_;   ///< Guards `entries` while a program is lowered.
};

/// Lowers `text` in parts, in a context of its own, with `store`. With `check`, the result is compared with the program
/// lowered whole. Fails the test, naming `what`, if anything goes wrong or differs.
eco::PartsStats lower(const std::string &text, MemoryStore &store, bool check, const std::string &what) {
    auto context = newContext();
    // An entry that does not decode is expected in one test, and parsing it reports errors.
    mlir::ScopedDiagnosticHandler quiet(context.get(), [](mlir::Diagnostic &) { return mlir::success(); });
    auto module = parse(text, *context);
    if (!module)
        TEST_FAIL(what + ": the program does not parse");
    const std::string bundle = eco::bundleOfOperations(*module);
    eco::PartsStats stats;
    // As a run does it, with the bodies of functions from the store read when they are needed.
    auto scan = std::make_shared<eco::symscan::ProgramScan>();
    auto parts = eco::lowerProgramInParts(bundle, *context, &store, &stats, scan);
    if (!parts)
        TEST_FAIL(what + ": " + llvm::toString(parts.takeError()));
    if (!check)
        return stats;
    if (mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(), nullptr)))
        TEST_FAIL(what + ": the program cannot be lowered whole");
    eco::prepareSplitSource(*module);
    eco::prepareSplitSource(**parts, scan.get());
    std::string text2;
    auto same = eco::comparePrograms(*module, **parts, 4,
                                     {eco::splitFactsParamsForLevel(0), eco::splitFactsParamsForLevel(2)}, 16,
                                     [&](const std::string &difference) { text2 += "\n" + difference; }, nullptr, scan.get());
    if (!same)
        TEST_FAIL(what + ": " + llvm::toString(same.takeError()));
    if (same->differences)
        TEST_FAIL(what + ": differs from the program lowered whole:" + text2);
    // Facts that are stored bind to the module, with functions still unread, and are the same as before.
    const auto params = eco::splitFactsParamsForLevel(2);
    auto facts = eco::buildSplitFacts(**parts, params.imports, params.leafMaxOps, nullptr, false, scan.get());
    if (!facts)
        TEST_FAIL(what + ": " + llvm::toString(facts.takeError()));
    auto readBack = eco::decodeSplitFacts(**parts, eco::encodeSplitFacts(**facts), scan.get());
    if (!readBack)
        TEST_FAIL(what + ": " + llvm::toString(readBack.takeError()));
    std::string why;
    if (!eco::splitFactsEqual(**facts, **readBack, why))
        TEST_FAIL(what + ": the facts read back differ: " + why);
    // Without a scan the module must come complete.
    mlir::OwningOpRef<mlir::ModuleOp> again;
    {
        auto complete = eco::lowerProgramInParts(bundle, *context, &store);
        if (!complete)
            TEST_FAIL(what + ", without a scan: " + llvm::toString(complete.takeError()));
        again = std::move(*complete);
    }
    eco::prepareSplitSource(*again);
    auto sameAgain = eco::comparePrograms(*module, *again, 4, {eco::splitFactsParamsForLevel(0)}, 16,
                                          [&](const std::string &difference) { text2 += "\n" + difference; });
    if (!sameAgain)
        TEST_FAIL(what + ", without a scan: " + llvm::toString(sameAgain.takeError()));
    if (sameAgain->differences)
        TEST_FAIL(what + ", without a scan: differs from the program lowered whole:" + text2);
    return stats;
}

void testChangedFacts() {
    for (const Family &family : families())
        for (size_t from = 0; from < family.versions.size(); ++from)
            for (size_t to = 0; to < family.versions.size(); ++to) {
                if (from == to)
                    continue;
                const std::string what = family.name + " " + std::to_string(from) + " -> " + std::to_string(to);
                MemoryStore store;
                lower(family.versions[from], store, false, what);
                const eco::PartsStats s = lower(family.versions[to], store, true, what);
                // `symbolHits` counts the fragments whose bytes have not changed.
                if (s.symbolHits == 0 || s.symbolHits == s.parts)
                    TEST_FAIL(what + ": the versions do not share some fragments, so nothing was tested");
                if (!family.unrelated && s.loweredHits >= s.symbolHits)
                    TEST_FAIL(what + ": no unchanged fragment was lowered again");
                if (family.unrelated && s.loweredHits != s.symbolHits)
                    TEST_FAIL(what + ": an unchanged fragment was lowered again");
            }
}

void testNoChange() {
    for (const Family &family : families()) {
        MemoryStore store;
        lower(family.versions[0], store, false, family.name);
        const eco::PartsStats s = lower(family.versions[0], store, true, family.name);
        TEST_ASSERT(s.parsed == 0 && s.loweredHits == s.parts && s.factHits == s.parts && s.symbolHits == s.parts);
    }
}

void testBadEntries() {
    for (const Family &family : families()) {
        MemoryStore good;
        lower(family.versions[0], good, false, family.name);
        for (size_t eighths = 0; eighths < 8; ++eighths) {
            MemoryStore cut;
            for (const auto &[key, bytes] : good.entries)
                cut.entries[key] = bytes.substr(0, bytes.size() * eighths / 8);
            const eco::PartsStats s = lower(family.versions[0], cut, true, family.name + ", entries cut off");
            TEST_ASSERT(s.loweredHits == 0);
        }
        // An entry of one kind in the place of another.
        MemoryStore mixed;
        for (const auto &[key, bytes] : good.entries)
            mixed.entries[key] = good.entries.begin()->first == key ? bytes : good.entries.begin()->second;
        for (auto &[key, bytes] : mixed.entries)
            if (key.first == eco::PartEntry::Symbols)
                bytes = good.entries.at(key);
        lower(family.versions[0], mixed, true, family.name + ", entries of another kind");
    }
}

/// Sets `ECO_VERIFY_AFTER_PAPSIMPLIFY`, which makes the pipeline verify the module after `EcoPAPSimplify` as a build
/// with `ECO_HEAP_VALIDATE` always does, and puts back what was there when it goes.
struct VerifyAfterPAPSimplify {
    std::string before;
    bool was = false;
    VerifyAfterPAPSimplify() {
        if (const char *e = std::getenv("ECO_VERIFY_AFTER_PAPSIMPLIFY")) {
            was = true;
            before = e;
        }
        setenv("ECO_VERIFY_AFTER_PAPSIMPLIFY", "1", 1);
    }
    ~VerifyAfterPAPSimplify() {
        if (was)
            setenv("ECO_VERIFY_AFTER_PAPSIMPLIFY", before.c_str(), 1);
        else
            unsetenv("ECO_VERIFY_AFTER_PAPSIMPLIFY");
    }
};

void testTypeDescsOfOtherFragments() {
    const std::string program = typeDescProgram();
    {
        MemoryStore store;
        const eco::PartsStats s = lower(program, store, true, "type descriptors");
        TEST_ASSERT(s.parts == 5);
    }
    VerifyAfterPAPSimplify verify;
    MemoryStore store;
    lower(program, store, true, "type descriptors, verified after EcoPAPSimplify");
}

} // namespace

void registerJitPartsTests(Testing::TestSuite &suite) {
    suite.add(Testing::TestCase("JitParts: a fact about an unchanged fragment changes", testChangedFacts));
    suite.add(Testing::TestCase("JitParts: nothing changes", testNoChange));
    suite.add(Testing::TestCase("JitParts: bad entries", testBadEntries));
    suite.add(Testing::TestCase("JitParts: type descriptors of other fragments", testTypeDescsOfOtherFragments));
}
