//===- EcoUnitDigestTest.cpp - Content digests and unit facts of the cache -===//
//
// The eco-run object cache keys a unit by BLAKE3 of its unit module printed
// in generic form, and stores the unit's facts as text
// (plans/eco-run-jit-13-warm-start-cache.md, Design 2, JITC_001). These cases
// check that the digest sees every change that can change an object, ignores
// the context, cannot be changed by MLIR's printing options, and that the
// facts round-trip and refuse malformed text.
//
//   usage: eco-unit-digest-test
//
// Prints PASS <case> or FAIL <case>: <why>, then the counts; exits 1 on a
// failure. The field-count assertions of EcoUnitLoweringKey.cpp are checked
// when that file compiles (KeyFieldCounts).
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

int passed = 0, failed = 0;

void result(const char *name, bool ok, const std::string &why = "") {
    if (ok) {
        std::printf("PASS %s\n", name);
        ++passed;
    } else {
        std::printf("FAIL %s: %s\n", name, why.c_str());
        ++failed;
    }
}

// The digest of `text` parsed into a fresh context; false if it does not parse.
bool digestOf(const std::string &text, Digest &out) {
    mlir::MLIRContext ctx;
    ctx.loadDialect<mlir::LLVM::LLVMDialect>();
    mlir::OwningOpRef<mlir::ModuleOp> m = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
    if (!m)
        return false;
    out = eco::jit::unitContentDigest(*m);
    return true;
}

// Whether `a` and `b` parse and have different digests.
bool differ(const std::string &a, const std::string &b, std::string &why) {
    Digest da, db;
    if (!digestOf(a, da) || !digestOf(b, db)) {
        why = "does not parse";
        return false;
    }
    if (da == db)
        why = "same digest";
    return da != db;
}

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

std::string replaced(std::string s, const std::string &from, const std::string &to) {
    size_t at = s.find(from);
    if (at != std::string::npos)
        s.replace(at, from.size(), to);
    return s;
}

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

bool sameFacts(const eco::LoweredUnit &a, const eco::LoweredUnit &b) {
    return a.bodies == b.bodies && a.gcReport.stampedDefs == b.gcReport.stampedDefs &&
           a.gcReport.allDefs == b.gcReport.allDefs && a.gcReport.leafDecls == b.gcReport.leafDecls &&
           a.externalNames == b.externalNames && a.diagnostics == b.diagnostics;
}

} // namespace

int main() {
    std::string why;
    {
        Digest a, b;
        bool ok = digestOf(kBase, a) && digestOf(kBase, b) && a == b;
        result("SameTextSameDigest", ok, "two contexts gave two digests");
    }
    result("ConstantChanges", differ(kBase, replaced(kBase, "37 : i64", "38 : i64"), why), why);
    result("AttributeChanges",
           differ(kBase,
                  replaced(kBase, "llvm.func @callee(i64) -> i64",
                           "llvm.func @callee(i64) -> i64 attributes {passthrough = [\"gc-leaf-function\"]}"),
                  why),
           why);
    {
        // Swap the two definitions.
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
        // Printing options a host may register must not elide the constant.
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
        // The static assertions of EcoUnitLoweringKey.cpp hold (it compiled); the lines are the
        // fields the plan keys.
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
        // A tier-1 request (CGEN_107) is the same request plus one `bodyPrefix` line, so its
        // key differs from tier 0's.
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
                  // the other eight lines are tier 0's, in order
                  hot.substr(0, at) + hot.substr(at + want.size()) == cold;
        result("HotRequestKey", ok, hot);
    }
    {
        // A counted request (CGEN_108) is the same request plus one `counting` line, different
        // for the two forms, so counted, loop-counted and uncounted objects never share a key.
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
        // The lines of a tier-0 request are byte for byte the ones written before
        // UnitRequest::bodyPrefix existed (plans/eco-run-tiering-02-hot-objects.md), so no
        // cached tier-0 entry changed key. A new line in tier-0 requests fails here: that is a
        // key change to make on purpose (with the key version), not by adding a field.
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
        // The request lines are injective in the owned names (13 review K10): a name holding the
        // separator 0x1f, or a newline, never gives the lines of another list.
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
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
