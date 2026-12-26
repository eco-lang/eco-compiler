//===- EcoUnitDigestTest.cpp - Content digests and unit facts of the cache -===//
//
// Tests for the texts and digests that decide whether `eco-run` may reuse a cached object.
//
// The JIT compiles a program in units and can keep each unit's object for a later run. Three things about a unit take
// part. The *content digest* identifies the unit's MLIR module. The *request key lines* are text that describes how
// the unit is to be lowered: at tier 0, which is quick code, or tier 1, which is optimised code, and with which
// optional forms. Both go into the key the object is stored under. The *unit facts* are what the engine has to know
// about the object, kept beside it as text. If a digest or a key line missed a difference, a run could silently use an
// object made from other code or with other options. If the facts were read back wrongly, the engine would work from
// wrong names.
//
// The fixture. This is a program of its own, `eco-unit-digest-test`, which takes no arguments and uses no test
// framework. The target `run-eco-unit-digest-test` runs it. It prints `PASS <case>` or `FAIL <case>: <why>` for each
// case, then the counts, and exits with 1 if a case failed. Nothing is lowered and no cache is opened. The digest cases
// parse LLVM dialect modules, each into a context of its own, and most edit the text `kBase`. The other cases fill in
// `UnitRequest` and `LoweredUnit` objects by hand.
//
// What the cases establish, by the names they print:
// All digest cases are about both digests, that of the text and that of the structure.
// - SameTextSameDigest: the same text parsed in two contexts has the same digest.
// - EachPartOfTheStructureCounts, DistinctAttributesCount: the digests change with one attribute, type, operand, operand
//   order, successor, operation name, symbol or declaration, and with which of two alias scopes an operation names.
// - ConstantChanges, AttributeChanges, HiddenDeclChanges, LocationCounts: the digest changes with the value of a
//   constant, an attribute on a declaration, hidden visibility on a declaration, and the source location of one
//   operation.
// - OrderChanges: the digest changes when two function definitions are swapped, which also moves their lines.
// - LargeConstantNotElided: two constants of 100,000 elements that differ in the last one have different digests, also
//   after a command line that asks MLIR's printer to leave out large constants.
// - FactsRoundTrip: the facts of `sampleUnit` and of an empty unit are read back equal, and encoding the same unit
//   twice gives the same text.
// - FactsHostile: nine malformed texts are refused, and `bodies` of the unit given to the decoder keeps its value.
// - KeyFieldCounts: default options give 6 lines for the object lowering, 4 for code generation and 8 for a request,
//   and the first set does not mention `verbose`.
// - Tier0RequestLinesUnchanged: the lines of a default request, exactly.
// - HotRequestKey, CountingRequestKey, LoopSwapRequestKey, LoopEntryRequestKey, ProfilingRequestKey,
//   FeedbackRequestKey: a request for tier 1, or for an optional form, has the text of the request without it and one
//   line more. A request for one loop entry has two more. The two counting forms, `Sites` against `Entries` and
//   against `LazySites`, two loop entries, and two feedback digests give different texts.
// - RequestKeyInjective: in two examples, a function name that holds the separator of the name list, or a newline, does
//   not give the text of another list or an extra line.
// - LoopSwapRequestKey also, and SwapSitesFacts: the facts about loop swapping, the move of a running loop from tier-0
//   to tier-1 code, are read back equal. They are sections after the text of the unit without them. A second `swap`
//   section is refused, and so is a `swap-sites` section that has the wrong count, comes twice or has no `swap` before
//   it.
// - ProfileSectionAlone, ProfileAfterSwap: the profile layout, which says what the words that count call targets mean,
//   is read back equal, alone and together with both swap sections. Alone, its text is compared exactly.
// - ProfileBeforeSwapRefused: a `profile` section before `swap`, a second one, and five malformed layouts are refused.
//
// Among what is not tested: that a different key makes the cache miss; the reason for which a malformed text is
// refused; that a refused text leaves members other than `bodies` alone; a section count larger than the number of
// lines left; and a request in which a lowering option differs from its default.
//
//===----------------------------------------------------------------------===//

#include "EcoUnitDigest.h"
#include "EcoUnitLoweringKey.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/AsmState.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/CommandLine.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

using eco::jit::Digest;

/// The number of cases that have passed and that have failed so far.
int passed = 0, failed = 0;

/// Prints the result of the case `name` and counts it. `why` is printed only if `ok` is false.
void result(const char *name, bool ok, const std::string &why = "") {
    if (ok) {
        std::printf("PASS %s\n", name);
        ++passed;
    } else {
        std::printf("FAIL %s: %s\n", name, why.c_str());
        ++failed;
    }
}

/// The two digests of one module.
struct Digests {
    Digest content{}, structure{};
    bool operator==(const Digests &) const = default;
};

/// Writes to `out` the content digest and the structure digest of `text`, parsed into a context of its own, and returns
/// whether it parsed. If it did not, `out` is unchanged. With `locations` false, all source locations are removed first.
bool digestOf(const std::string &text, Digests &out, bool locations = true) {
    mlir::MLIRContext ctx;
    ctx.loadDialect<mlir::LLVM::LLVMDialect>();
    mlir::OwningOpRef<mlir::ModuleOp> m = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
    if (!m)
        return false;
    if (!locations)
        m->walk([&](mlir::Operation *op) {
            op->setLoc(mlir::UnknownLoc::get(&ctx));
            for (mlir::Region &region : op->getRegions())
                for (mlir::Block &block : region)
                    for (mlir::BlockArgument arg : block.getArguments())
                        arg.setLoc(mlir::UnknownLoc::get(&ctx));
        });
    out = {eco::jit::unitContentDigest(*m), eco::jit::moduleStructureDigest(*m)};
    return true;
}

/// Returns whether `a` and `b` both parse and differ in both digests. If not, `why` receives the reason. Otherwise it is
/// unchanged. `locations` is as for `digestOf`.
bool differ(const std::string &a, const std::string &b, std::string &why, bool locations = true) {
    Digests da, db;
    if (!digestOf(a, da, locations) || !digestOf(b, db, locations)) {
        why = "does not parse";
        return false;
    }
    if (da.content == db.content)
        why = "same content digest";
    else if (da.structure == db.structure)
        why = "same structure digest";
    else
        return true;
    return false;
}

/// A module with a declaration, `callee`, and two definitions, `f` and `g`. Four of the digest cases edit it as text,
/// so the strings they search for must stay in it.
const char *kBase = R"(module {
  llvm.func @callee(i64) -> i64
  llvm.func @f(%arg0: i64) -> i64 {
    %0 = llvm.mlir.constant(37 : i64) : i64
    %1 = llvm.mul %arg0, %0 : i64
    %2 = llvm.call @callee(%1) : (i64) -> i64
    llvm.return %2 : i64
  }
  llvm.func @g() -> i64 {
    %0 = llvm.mlir.constant(1 : i64) : i64
    llvm.return %0 : i64
  }
}
)";

/// Returns `s` with the first `from` in it replaced by `to`, or `s` as it is if `from` does not occur.
std::string replaced(std::string s, const std::string &from, const std::string &to) {
    size_t at = s.find(from);
    if (at != std::string::npos)
        s.replace(at, from.size(), to);
    return s;
}

/// Returns a module with one global constant of 100,000 integers, the last of which is `last`.
std::string largeGlobal(int last) {
    std::string s = "module {\n  llvm.mlir.global internal constant @big(dense<[";
    for (int i = 0; i < 100000; ++i) {
        if (i)
            s += ", ";
        s += std::to_string(i == 99999 ? last : i % 1000);
    }
    s += "]> : tensor<100000xi32>) {addr_space = 0 : i32} : !llvm.array<100000 x i32>\n}\n";
    return s;
}

/// Returns a unit with facts in all sections that are always written, except `leafDecls`, which is empty. Some of its
/// strings hold a backslash, a newline, or the bytes 0x01 and 0xff, which the text form has to escape. It has no swap
/// facts and no profile layout.
eco::LoweredUnit sampleUnit() {
    eco::LoweredUnit u;
    u.bodies = {"__eco_body.a", "__eco_body.b\\c", std::string("__eco_body.x\ny\x01z")};
    u.gcReport.stampedDefs = {"a"};
    u.gcReport.allDefs = {"a", "b\\c"};
    u.gcReport.leafDecls = {};
    u.externalNames = {"eco_alloc", std::string("w\xff")};
    u.diagnostics = "warning: one\nwarning: two\\x\n";
    return u;
}

/// Returns whether `a` and `b` agree in the facts that are always written. The swap facts and the profile layout are
/// not compared.
bool sameFacts(const eco::LoweredUnit &a, const eco::LoweredUnit &b) {
    return a.bodies == b.bodies && a.gcReport.stampedDefs == b.gcReport.stampedDefs &&
           a.gcReport.allDefs == b.gcReport.allDefs && a.gcReport.leafDecls == b.gcReport.leafDecls &&
           a.externalNames == b.externalNames && a.diagnostics == b.diagnostics;
}

} // namespace

/// Runs the cases in order, prints the counts, and returns 1 if a case failed and 0 otherwise.
int main() {
    std::string why;
    {
        Digests a, b;
        bool ok = digestOf(kBase, a) && digestOf(kBase, b) && a == b;
        result("SameTextSameDigest", ok, "two contexts gave two digests");
    }
    {
        // Each edit changes one thing of a module without locations, and nothing else would show it.
        const std::string base = R"(module attributes {llvm.target_triple = "a"} {
  llvm.mlir.global internal constant @t() {addr_space = 0 : i32} : !llvm.struct<(ptr, i64)> {
    %0 = llvm.mlir.undef : !llvm.struct<(ptr, i64)>
    %1 = llvm.mlir.addressof @f : !llvm.ptr
    %2 = llvm.mlir.constant(4 : i64) : i64
    %3 = llvm.insertvalue %1, %0[0] : !llvm.struct<(ptr, i64)>
    %4 = llvm.insertvalue %2, %3[1] : !llvm.struct<(ptr, i64)>
    llvm.return %4 : !llvm.struct<(ptr, i64)>
  }
  llvm.func @g(i64, i64) -> i64
  llvm.func @f(%a: i64, %b: i64, %c: i1) -> i64 {
    %0 = llvm.sub %a, %b : i64
    llvm.cond_br %c, ^bb1(%0 : i64), ^bb2(%a : i64)
  ^bb1(%x: i64):
    llvm.return %x : i64
  ^bb2(%y: i64):
    %1 = llvm.add %y, %b {llvm.note = "n"} : i64
    llvm.return %1 : i64
  }
}
)";
        const std::vector<std::pair<std::string, std::string>> edits = {
            {"triple = \"a\"", "triple = \"b\""},
            {"internal constant @t", "constant @t"},
            {"constant(4 : i64)", "constant(5 : i64)"},
            {"@f : !llvm.ptr", "@g : !llvm.ptr"},
            {"llvm.return %4", "llvm.return %3"},
            {"@g(i64, i64)", "@g(i64, i32)"},
            {"@g(i64, i64) -> i64\n", "@g(i64, i64) -> i64\n  llvm.func @h()\n"},
            {"llvm.sub %a, %b", "llvm.sub %b, %a"},
            {"llvm.sub %a", "llvm.mul %a"},
            {"^bb1(%0 : i64), ^bb2(%a : i64)", "^bb2(%0 : i64), ^bb1(%a : i64)"},
            {"^bb1(%0 : i64), ^bb2(%a : i64)", "^bb1(%0 : i64), ^bb2(%b : i64)"},
            {"note = \"n\"", "note = \"m\""},
            {"note = \"n\"", "nota = \"n\""},
            {"{llvm.note = \"n\"} ", ""},
        };
        Digests x, y;
        std::string all;
        if (!digestOf(base, x, false) || !digestOf("\n\n" + base, y, false) || !(x == y))
            all = "the locations were not removed; ";
        for (const auto &[from, to] : edits) {
            std::string w;
            if (replaced(base, from, to) == base || !differ(base, replaced(base, from, to), w, false))
                all += "'" + from + "' to '" + to + "': " + w + "; ";
        }
        result("EachPartOfTheStructureCounts", all.empty(), all);
    }
    {
        // Two scopes that print alike when each is printed alone. The function names the first or the second.
        const std::string base = R"(#d = #llvm.alias_scope_domain<id = distinct[0]<>>
#a = #llvm.alias_scope<id = distinct[1]<>, domain = #d>
#b = #llvm.alias_scope<id = distinct[2]<>, domain = #d>
module {
  llvm.func @f(%p: !llvm.ptr) {
    %0 = "llvm.load"(%p) <{alias_scopes = [#a], ordering = 0 : i64}> : (!llvm.ptr) -> i64
    %1 = "llvm.load"(%p) <{alias_scopes = [#b], ordering = 0 : i64}> : (!llvm.ptr) -> i64
    %2 = "llvm.load"(%p) <{alias_scopes = [#a], ordering = 0 : i64}> : (!llvm.ptr) -> i64
    llvm.return
  }
}
)";
        std::string w;
        const bool ok = differ(base, replaced(base, "%2 = \"llvm.load\"(%p) <{alias_scopes = [#a]",
                                              "%2 = \"llvm.load\"(%p) <{alias_scopes = [#b]"), w, false);
        result("DistinctAttributesCount", ok, w);
    }
    result("ConstantChanges", differ(kBase, replaced(kBase, "37 : i64", "38 : i64"), why), why);
    result("AttributeChanges",
           differ(kBase,
                  replaced(kBase, "llvm.func @callee(i64) -> i64",
                           "llvm.func @callee(i64) -> i64 attributes {passthrough = [\"gc-leaf-function\"]}"),
                  why),
           why);
    {
        // The two definitions are swapped. The parser gives each operation its line and column as its location, so the
        // locations of the definitions differ from those in `kBase` too.
        std::string swapped = R"(module {
  llvm.func @callee(i64) -> i64
  llvm.func @g() -> i64 {
    %0 = llvm.mlir.constant(1 : i64) : i64
    llvm.return %0 : i64
  }
  llvm.func @f(%arg0: i64) -> i64 {
    %0 = llvm.mlir.constant(37 : i64) : i64
    %1 = llvm.mul %arg0, %0 : i64
    %2 = llvm.call @callee(%1) : (i64) -> i64
    llvm.return %2 : i64
  }
}
)";
        result("OrderChanges", differ(kBase, swapped, why), why);
    }
    {
        const std::string a = largeGlobal(7), b = largeGlobal(8);
        bool ok = differ(a, b, why);
        // The option sets a default that applies to every later print in this process, unless the caller overrides it.
        // Whether it was accepted is not checked.
        mlir::registerAsmPrinterCLOptions();
        const char *argv[] = {"eco-unit-digest-test", "--mlir-elide-elementsattrs-if-larger=4"};
        llvm::cl::ParseCommandLineOptions(2, argv, "", &llvm::nulls());
        std::string why2;
        bool ok2 = differ(a, b, why2);
        result("LargeConstantNotElided", ok && ok2, ok ? "with the option: " + why2 : why);
    }
    result("LocationCounts",
           differ(kBase, replaced(kBase, "llvm.return %0 : i64\n  }\n}", "llvm.return %0 : i64 loc(\"a.elm\":1:1)\n  }\n}"),
                  why),
           why);
    result("HiddenDeclChanges",
           differ(kBase, replaced(kBase, "llvm.func @callee(i64) -> i64", "llvm.func hidden @callee(i64) -> i64"),
                  why),
           why);
    {
        eco::LoweredUnit u = sampleUnit();
        const std::string e1 = eco::jit::encodeUnitFacts(u), e2 = eco::jit::encodeUnitFacts(u);
        eco::LoweredUnit back;
        llvm::Error err = eco::jit::decodeUnitFacts(e1, back);
        bool ok = !err && sameFacts(u, back) && e1 == e2;
        std::string w = err ? llvm::toString(std::move(err)) : "facts differ or encoding unstable";
        eco::LoweredUnit empty, emptyBack;
        llvm::Error err2 = eco::jit::decodeUnitFacts(eco::jit::encodeUnitFacts(empty), emptyBack);
        ok = ok && !err2 && sameFacts(empty, emptyBack);
        if (err2)
            w = llvm::toString(std::move(err2));
        result("FactsRoundTrip", ok, w);
    }
    {
        const std::string good = eco::jit::encodeUnitFacts(sampleUnit());
        // Two names say more than the texts do. "section out of order" has an unknown section name where `stamped-defs`
        // is expected. In "count beyond the lines" the count is one too high but not more than the lines that are left,
        // so the next section's header is read as a name, and that section is then missing.
        std::vector<std::pair<const char *, std::string>> hostile = {
            {"wrong header", replaced(good, "eco-unit-facts=2", "eco-unit-facts=1")},
            {"two diagnostics lines", replaced(good, "diagnostics=1\n", "diagnostics=2\nx\n")},
            {"no diagnostics section", good.substr(0, good.find("diagnostics="))},
            {"section out of order", replaced(replaced(good, "stamped-defs=", "XX="), "all-defs=", "stamped-defs=")},
            {"count beyond the lines", replaced(good, "external-names=2", "external-names=3")},
            {"count of 10 digits", replaced(good, "external-names=2", "external-names=0000000002")},
            {"trailing bytes", good + "extra\n"},
            {"no final newline", good.substr(0, good.size() - 1)},
            {"bad escape", replaced(good, "__eco_body.a\n", "__eco_body.a\\q\n")},
        };
        bool ok = true;
        std::string w;
        for (auto &[name, text] : hostile) {
            eco::LoweredUnit u = sampleUnit();
            u.bodies = {"keep"};
            llvm::Error err = eco::jit::decodeUnitFacts(text, u);
            if (!err) {
                ok = false;
                w += std::string(name) + " accepted; ";
            } else {
                llvm::consumeError(std::move(err));
            }
            if (u.bodies != std::vector<std::string>{"keep"}) {
                ok = false;
                w += std::string(name) + " changed the unit; ";
            }
        }
        result("FactsHostile", ok, w);
    }
    {
        // The number of fields in each struct is checked when EcoUnitLoweringKey.cpp is compiled, not here.
        std::string lines, codegen, request;
        eco::ObjectLoweringOptions o;
        bool ok = eco::jit::appendObjectLoweringKey(o, lines);
        eco::jit::appendCodegenKey({}, codegen);
        eco::UnitRequest r;
        r.moduleName = "eco-unit-x";
        r.owned = {"x", "y"};
        eco::jit::appendUnitRequestKey(r, request);
        auto count = [](const std::string &s) { return std::count(s.begin(), s.end(), '\n'); };
        std::printf("  object lowering lines %ld, codegen lines %ld, request lines %ld\n",
                    (long)count(lines), (long)count(codegen), (long)count(request));
        ok = ok && count(lines) == 6 && count(codegen) == 4 && count(request) == 8 &&
             lines.find("verbose") == std::string::npos;
        result("KeyFieldCounts", ok, lines + codegen + request);
    }
    {
        // The prefix of the body names is what makes this a tier-1 request.
        eco::UnitRequest r;
        r.moduleName = "eco-unit-x";
        r.owned = {"x", "y"};
        std::string cold, hot;
        eco::jit::appendUnitRequestKey(r, cold);
        r.bodyPrefix = eco::kHotBodyPrefix;
        eco::jit::appendUnitRequestKey(r, hot);
        auto count = [](const std::string &s) { return std::count(s.begin(), s.end(), '\n'); };
        const std::string want = "bodyPrefix=__eco_hot.\n";
        const size_t at = hot.find(want);
        bool ok = count(hot) == 9 && at != std::string::npos &&
                  hot.find("bodyPrefix=", at + 1) == std::string::npos &&
                  (at == 0 || hot[at - 1] == '\n') && hot != cold &&
                  cold.find("bodyPrefix") == std::string::npos &&
                  // Without that line, the text is that of tier 0.
                  hot.substr(0, at) + hot.substr(at + want.size()) == cold;
        result("HotRequestKey", ok, hot);
    }
    {
        // The forms are to count entries to functions, and to count passes through loops as well.
        eco::UnitRequest r;
        r.moduleName = "eco-unit-x";
        r.owned = {"x", "y"};
        std::string plain, entries, loops;
        eco::jit::appendUnitRequestKey(r, plain);
        r.counting = eco::UnitCounting::Entries;
        eco::jit::appendUnitRequestKey(r, entries);
        r.counting = eco::UnitCounting::EntriesAndLoops;
        eco::jit::appendUnitRequestKey(r, loops);
        auto count = [](const std::string &s) { return std::count(s.begin(), s.end(), '\n'); };
        // A line that is missing gives "?", which is not the text of any request.
        auto without = [](std::string s, const std::string &line) {
            const size_t at = s.find(line);
            return at == std::string::npos ? std::string("?") : s.erase(at, line.size());
        };
        bool ok = plain.find("counting") == std::string::npos && count(entries) == 9 &&
                  count(loops) == 9 && entries != loops &&
                  without(entries, "counting=entries\n") == plain &&
                  without(loops, "counting=entries+loops\n") == plain;
        result("CountingRequestKey", ok, entries + loops);
    }
    {
        // `Sites` is a tier-0 form and `Entries` a tier-1 form. The key lines do not depend on that, so one request
        // stands for both.
        eco::UnitRequest r;
        r.moduleName = "eco-unit-x";
        r.owned = {"x", "y"};
        std::string plain, sites, entries;
        eco::jit::appendUnitRequestKey(r, plain);
        r.loopSwap = eco::LoopSwap::Sites;
        eco::jit::appendUnitRequestKey(r, sites);
        r.loopSwap = eco::LoopSwap::Entries;
        eco::jit::appendUnitRequestKey(r, entries);
        auto without = [](std::string s, const std::string &line) {
            const size_t at = s.find(line);
            return at == std::string::npos ? std::string("?") : s.erase(at, line.size());
        };
        bool ok = plain.find("loopSwap") == std::string::npos && sites != entries &&
                  without(sites, "loopSwap=sites\n") == plain &&
                  without(entries, "loopSwap=entries\n") == plain;
        eco::LoweredUnit u = sampleUnit(), back;
        const std::string before = eco::jit::encodeUnitFacts(u);
        u.swap.digest = "0123456789abcdef";
        u.swap.entries = {"__eco_loop.0.a", std::string("__eco_loop.1.b\\c")};
        const std::string with = eco::jit::encodeUnitFacts(u);
        llvm::Error err = eco::jit::decodeUnitFacts(with, back);
        ok = ok && !err && back.swap == u.swap && sameFacts(u, back) &&
             with.substr(0, before.size()) == before && before.find("swap=") == std::string::npos;
        if (err) llvm::consumeError(std::move(err));
        eco::LoweredUnit bad;
        llvm::Error err2 = eco::jit::decodeUnitFacts(with + "swap=2\nx\ny\n", bad);
        ok = ok && !!err2;
        if (err2) llvm::consumeError(std::move(err2));
        result("LoopSwapRequestKey", ok, sites + entries + with);
    }
    {
        // In the lazy scheme each loop entry is an object of its own, so two entries of one unit need different keys.
        eco::UnitRequest r;
        r.moduleName = "eco-hot-x";
        r.owned = {"x", "y"};
        r.bodyPrefix = eco::kHotBodyPrefix;
        std::string plain, lazy, sites, e0, e1;
        eco::jit::appendUnitRequestKey(r, plain);
        r.loopSwap = eco::LoopSwap::LazySites;
        eco::jit::appendUnitRequestKey(r, lazy);
        r.loopSwap = eco::LoopSwap::Sites;
        eco::jit::appendUnitRequestKey(r, sites);
        r.loopSwap = eco::LoopSwap::Entry;
        r.loopEntry = "__eco_loop.0.x";
        eco::jit::appendUnitRequestKey(r, e0);
        r.loopEntry = "__eco_loop.1.x";
        eco::jit::appendUnitRequestKey(r, e1);
        auto without = [](std::string s, const std::string &line) {
            const size_t at = s.find(line);
            return at == std::string::npos ? std::string("?") : s.erase(at, line.size());
        };
        bool ok = plain.find("loopEntry") == std::string::npos && lazy != sites && e0 != e1 &&
                  without(lazy, "loopSwap=lazy-sites\n") == plain &&
                  without(without(e0, "loopSwap=entry\n"), "loopEntry=__eco_loop.0.x\n") == plain &&
                  without(without(e1, "loopSwap=entry\n"), "loopEntry=__eco_loop.1.x\n") == plain;
        result("LoopEntryRequestKey", ok, lazy + e0 + e1);
    }
    {
        // The lazy scheme adds a digest for each loop entry. They go into a section `swap-sites` directly after `swap`.
        eco::LoweredUnit u = sampleUnit(), back;
        u.swap.digest = "0123456789abcdef";
        u.swap.entries = {"__eco_loop.0.a", "__eco_loop.1.b"};
        const std::string eager = eco::jit::encodeUnitFacts(u);
        const std::string golden = eco::jit::encodeUnitFacts(sampleUnit()) +
                                   "swap=3\n0123456789abcdef\n__eco_loop.0.a\n__eco_loop.1.b\n";
        bool ok = eager == golden;
        u.swap.siteDigests = {"1111111111111111", "2222222222222222"};
        const std::string lazy = eco::jit::encodeUnitFacts(u);
        llvm::Error err = eco::jit::decodeUnitFacts(lazy, back);
        ok = ok && !err && back.swap == u.swap && sameFacts(u, back) &&
             lazy == eager + "swap-sites=2\n1111111111111111\n2222222222222222\n";
        if (err) llvm::consumeError(std::move(err));
        const std::string base = eco::jit::encodeUnitFacts(sampleUnit());
        for (const std::string &text : {eager + "swap-sites=1\n1111111111111111\n",
                                        eager + "swap-sites=3\na\nb\nc\n",
                                        base + "swap-sites=2\na\nb\n", lazy + "swap-sites=2\na\nb\n"}) {
            eco::LoweredUnit bad;
            llvm::Error e = eco::jit::decodeUnitFacts(text, bad);
            ok = ok && !!e;
            if (e) llvm::consumeError(std::move(e));
        }
        result("SwapSitesFacts", ok, lazy);
    }
    {
        // Lines like these are part of the key of a cached tier-0 object. A line added to all requests fails here, so
        // that such a change is made only on purpose. When the same text would come to stand for different objects,
        // the number in the first line of the engine key must be raised as well (see
        // `eco::run::cache::computeEngineKey`).
        eco::UnitRequest r;
        r.moduleName = "eco-unit-x";
        r.owned = {"x", "y"};
        std::string lines;
        eco::jit::appendUnitRequestKey(r, lines);
        const std::string golden = "moduleName=eco-unit-x\n"
                                   "owned=x\x1fy\n"
                                   "lowering.optLevel=2\n"
                                   "lowering.flavour=Jit\n"
                                   "lowering.unitMaxOps=1024\n"
                                   "lowering.functionSections=1\n"
                                   "lowering.dataSliceGlobals=0\n"
                                   "lowering.jitInlineTls=0\n";
        result("Tier0RequestLinesUnchanged", lines == golden, lines);
    }
    {
        // The names are joined with the byte 0x1f.
        auto linesOf = [](std::vector<std::string> owned) {
            eco::UnitRequest r;
            r.moduleName = "eco-unit-x";
            r.owned = std::move(owned);
            std::string out;
            eco::jit::appendUnitRequestKey(r, out);
            return out;
        };
        const std::string one = linesOf({std::string("a\x1f" "b")}), two = linesOf({"a", "b"});
        const std::string nl = linesOf({"a\nmoduleName=y"});
        auto count = [](const std::string &s) { return std::count(s.begin(), s.end(), '\n'); };
        bool ok = one != two && count(nl) == count(two) && nl.find("\nmoduleName=y\n") == std::string::npos;
        result("RequestKeyInjective", ok, one + "|" + two + "|" + nl);
    }
    {
        // ProfilingRequestKey.
        eco::UnitRequest r;
        r.moduleName = "eco-unit-x";
        r.owned = {"x", "y"};
        std::string plain, targets;
        eco::jit::appendUnitRequestKey(r, plain);
        r.profiling = eco::UnitProfiling::Targets;
        eco::jit::appendUnitRequestKey(r, targets);
        auto without = [](std::string s, const std::string &line) {
            const size_t at = s.find(line);
            return at == std::string::npos ? std::string("?") : s.erase(at, line.size());
        };
        result("ProfilingRequestKey",
               plain.find("profiling") == std::string::npos &&
                   without(targets, "profiling=targets\n") == plain,
               targets);
        // FeedbackRequestKey. Only the digest decides the line, so the two feedbacks can have the same text.
        eco::UnitRequest h;
        h.moduleName = "eco-hot-x";
        h.owned = {"x"};
        h.bodyPrefix = eco::kHotBodyPrefix;
        std::string hot, f1, f2;
        eco::jit::appendUnitRequestKey(h, hot);
        auto fb = std::make_shared<eco::UnitFeedback>();
        fb->text = "m 0 0123456789abcdef\ns 0 __eco_evaldesc_a\n";
        fb->digest = std::string(64, 'a');
        h.feedback = fb;
        eco::jit::appendUnitRequestKey(h, f1);
        auto fb2 = std::make_shared<eco::UnitFeedback>(*fb);
        fb2->digest = std::string(64, 'b');
        h.feedback = fb2;
        eco::jit::appendUnitRequestKey(h, f2);
        result("FeedbackRequestKey",
               hot.find("feedback") == std::string::npos && f1 != f2 &&
                   without(f1, "feedback=" + std::string(64, 'a') + "\n") == hot &&
                   without(f2, "feedback=" + std::string(64, 'b') + "\n") == hot,
               f1);
    }
    {
        // The second function has a lost site, one whose counting code could not be placed, and no words for it.
        eco::LoweredUnit u = sampleUnit(), back;
        const std::string base = eco::jit::encodeUnitFacts(u);
        u.profile.words = 22;
        u.profile.skipped = 1;
        eco::ProfileFunction f;
        f.member = 1;
        f.hash = "00112233445566ff";
        f.blocks = 3;
        f.sites = {eco::ProfileSite{0, 1, 0, false}, eco::ProfileSite{1, 2, 11, false}};
        u.profile.functions.push_back(f);
        f.member = 2;
        f.lost = true;
        f.sites = {eco::ProfileSite{0, 3, -1, true}};
        f.blocks = 1;
        u.profile.functions.push_back(f);
        const std::string alone = eco::jit::encodeUnitFacts(u);
        llvm::Error err = eco::jit::decodeUnitFacts(alone, back);
        bool ok = !err && back.profile == u.profile && sameFacts(u, back) &&
                  alone.substr(0, base.size()) == base && base.find("profile=") == std::string::npos &&
                  alone == base + "profile=5\nwords 22 skipped 1\nf 1 00112233445566ff 3 0\n"
                                  "e s0:1@0 s1:2@11\nf 2 00112233445566ff 1 1\ne s0:3!\n";
        if (err) llvm::consumeError(std::move(err));
        result("ProfileSectionAlone", ok, alone);
        u.swap.digest = "0123456789abcdef";
        u.swap.entries = {"__eco_loop.0.a"};
        u.swap.siteDigests = {"1111111111111111"};
        const std::string after = eco::jit::encodeUnitFacts(u);
        eco::LoweredUnit back2;
        llvm::Error err2 = eco::jit::decodeUnitFacts(after, back2);
        ok = !err2 && back2.profile == u.profile && back2.swap == u.swap;
        if (err2) llvm::consumeError(std::move(err2));
        result("ProfileAfterSwap", ok, after);
        const std::string prof = alone.substr(base.size());
        ok = true;
        // In order: `profile` before `swap`; `profile` twice; a function without the line of its sites; a site whose
        // words end beyond the block; two sites whose words overlap; a function with no site; a token that does not
        // begin with `s`, as a site does.
        for (const std::string &text :
             {base + prof + "swap=2\nx\ny\n", alone + prof,
              base + "profile=2\nwords 1 skipped 0\nf 0 00112233445566ff 2 0\n",
              base + "profile=3\nwords 11 skipped 0\nf 0 00112233445566ff 2 0\ne s0:1@1\n",
              base + "profile=3\nwords 22 skipped 0\nf 0 00112233445566ff 2 0\ne s0:1@0 s1:1@5\n",
              base + "profile=3\nwords 11 skipped 0\nf 0 00112233445566ff 2 0\ne\n",
              base + "profile=3\nwords 12 skipped 0\nf 0 00112233445566ff 2 0\ne v-0 0-1@11 s0:1@0\n"}) {
            eco::LoweredUnit bad;
            llvm::Error e = eco::jit::decodeUnitFacts(text, bad);
            ok = ok && !!e;
            if (e) llvm::consumeError(std::move(e));
        }
        result("ProfileBeforeSwapRefused", ok);
    }
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
