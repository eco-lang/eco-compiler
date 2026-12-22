//===- EcoNativeLowerCheck.cpp - Dump the lazy JIT's unit objects ---------===//
//
// A developer tool (plans/eco-run-jit-05-lazy-engine.md, step 6; not shipped,
// EXCLUDE_FROM_ALL). It runs the lazy JIT's up-front steps on a whole-program
// eco MLIR file (parse, the closed-world MLIR pipeline, compact calls, the
// unit plan and the split facts) and writes what the engine would link, so
// the objects can be inspected with llvm-nm, llvm-readelf or llvm-objdump:
//
//   eco-native-lower-check <in.mlir> -O<l> --out=<dir>
//                          [--unit-max-ops=<n>] [--units=<k,...>]
//                          [--jit-inline-tls]
//                          [--hot-unit=<head>]... [--hot-all]
//                          [--count-units[=loops]]
//                          [--swap-census] [--swap-sites[=lazy]] [--loop-entries]
//                          [--lazy-entries] [--profile[=lower]]
//   eco-native-lower-check <in.mlir> -O<l> --data-slices-check[=<n>]
//   eco-native-lower-check <in.mlir> -O<l> --program-items-check [--twice]
//
// `--data-slices-check` (tiering 12, B1) builds every slice of the data unit
// of at most n global definitions (default: the JITLink default,
// kJITLinkDataSliceGlobals) both ways, as the engine before step 12 did
// (`buildDataUnitModuleFor`, the oracle) and directly (`cloneDataSliceModule`),
// and compares the two printed in generic form with locations, and the slice
// counts (the facts' against the oracle's). It prints `data-slices: identical
// (<k> slices)` and exits 0, or the first differing slice and line and exits 1.
// Nothing else is lowered and --out is not needed.
//
// `--program-items-check` (tiering 12, A2) prepares the program as eco-run does (the plan, the
// base facts of -O<l>, the tier facts of kTierUpLevel, the external names), writes every
// program-cache item (the module as bytecode, plan, facts, tierfacts, externs), reads them back
// into a fresh context and compares: the plan and both fact sets field by field, the external
// names (as decoded and as recomputed from the loaded module), and, for every code unit (base
// and tier facts) and every data slice (kJITLinkDataSliceGlobals), the BLAKE3 of the unit
// module's generic print with locations built from the loaded set against the fresh one. It
// prints each item's size and encode and decode times, the module's write and eager load times
// (information for the plan's A5 rule and Open decision 7; never asserted), then
// `program-items: identical (...)` and exits 0, or the first difference and exits 1. With
// `--twice` it also runs the pipeline a second time in another context and compares the two
// modules' printed digests (pipeline determinism; information).
//
// `--jit-inline-tls` lowers the units with inline TLS
// (ObjectLoweringOptions::jitInlineTls, CGEN_104), as eco-run does under
// JITLink on Linux x86-64; without it, the call form.
//
//   <dir>/plan.txt       the unit plan, as `ecoc -emit=unit-plan` prints it
//   <dir>/unit-<k>.o     the object of unit k (every unit, or those listed)
//   <dir>/data.o         the data unit's object
//   <dir>/stubs.bin      the stub block's bytes as written for a slab at
//                        address 0 (x86-64 layout; offsets, not addresses)
//   <dir>/stubs.txt      the stub block's parts and every symbol's offset
//
// `--hot-unit=<head>` (repeatable) also lowers the tier-1 object (CGEN_107,
// plans/eco-run-tiering.md) of the unit whose head has that public name, as
// plan.txt prints it (`eco_main` for main); `--hot-all` does so for every
// code unit that is not pinned. A tier-1 object is lowered at
// eco::jit::kTierUpLevel from the unit module extracted with that level's
// split facts, whatever `-O<l>` is (which stays the level of the tier-0
// objects, as in a tiering run):
//
//   <dir>/hot-<k>.o      the tier-1 object of unit k (not written when the
//                        lowering failed or the object was refused)
//   <dir>/hot-<k>.txt    `module`, `level`, one `body` line per member,
//                        `object_bytes`, `abi_stable 0|1`, `abi_changed`
//                        (member names), `import_copies_tier0` and
//                        `import_copies_tier1` (the available_externally
//                        functions of the two unit modules), and `refused
//                        <reason>` or `failed <text>` when there is no object
//
// and one line on stdout: `hot: units <n> lowered <n> refused <n>
// abi_unstable <n> import_copies tier0 <n> tier1 <n>`. The exit status is 1
// if a chosen unit failed to lower, was refused, or is not abi_stable.
//
// `--profile` (with `--hot-unit` or `--hot-all`; CGEN_112, plan
// jit-runtime-opt-01 Design 1 and 2a) numbers the branch points of each chosen
// unit that may tier twice, on the unit module extracted with the base facts
// (as tier 0 records) and on the tier-1 unit module (as tier 1 would read),
// and writes the first layout:
//
//   <dir>/profile-<k>.txt   `words <n> skipped <n>`, then per function
//                           `f <member> <hash> <blocks>` and its sites
//                           `e s<ordinal>:<n>[@word] ...`
//
// One more line on stdout: `profile: units <n> functions <n> words <n>
// skipped <n> differ <n>`; a unit whose two layouts differ is a failure.
// `--profile=lower` also lowers each such unit's tier-0 object with the
// profiling form `targets` (and count-loops counters and lazy swap sites, as
// a tiering run's tier-0 request has them) and checks what the engine's link checks: the
// object names its unit's block `__eco_prof.<head>` exactly when its layout
// has words. The line then ends `lowered <n> lost_sites <n> unnamed <n>`
// (units whose object names no block although its layout has words: failures).
//
// `--count-units` lowers the tier-0 object of every unit that may tier
// (`eco::jit::tierEligible`: not pinned, at most kTierMaxUnitOps ops) with
// entry counters, `--count-units=loops` with entry and loop counters
// (CGEN_108, plans/eco-run-tiering-06x5-counting-detector.md), as a test
// host's run with a counting detector requests them: `unit-<k>.o` is then the
// counted object, which leaves `__eco_count.<head>` undefined. One more line
// on stdout: `count: units <n> counted <n> form <entries|entries+loops>`.
// Tier-1 objects and the data unit are never counted.
//
// Loop swapping (CGEN_109, CGEN_110): `--swap-sites` lowers the tier-0
// objects of units that may tier with swap sites (`--swap-sites=lazy`: lazy
// sites) and writes `swap-<k>.txt` (`swap_digest`, one `loop_entry` per site
// and, for lazy sites, one `site_digest` per site); `--loop-entries` lowers
// the tier-1 objects with every loop entry. `--lazy-entries` (with
// `--hot-unit` or `--hot-all`) lowers, for each chosen unit that may tier,
// one entry object per admitted loop (`LoopSwap::Entry`) and writes
// `entry-<k>-<entry>.o` and one row per entry into `entries.txt`: `unit
// entry result bytes lower_ms unit_ms reason`, where result is lowered,
// failed or refused and unit_ms is that unit's tier-1 lowering time. With
// `--swap-sites=lazy` too, each lowered entry's digest is checked against its
// tier-0 site digest; one more stdout line counts the mismatches.
//
// Units are lowered in parallel, as the engine's compile threads would. Two
// runs give byte-identical objects (13's R3).
//
//===----------------------------------------------------------------------===//

#include "EcoBackend.h"
#include "EcoLoopSwap.h"
#include "EcoObjectLowering.h"
#include "EcoPipeline.h"
#include "EcoProgramModule.h"
#include "EcoSplit.h"
#include "EcoUnitLowering.h"
#include "EcoUnitPlan.h"
#include "EcoStubBlock.h"
#include "EcoTiering.h"
#include "EcoProgramItems.h"
#include "EcoJITLink.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include <algorithm>

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/BLAKE3.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ThreadPool.h"
#include "llvm/Support/raw_ostream.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <cstdio>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace eco { void linkEcoGCStrategy(); }

namespace {

// Prints the usage text on stderr and returns 2.
int usage() {
    llvm::errs() << "usage: eco-native-lower-check <in.mlir> -O<0-3> --out=<dir> "
                    "[--unit-max-ops=<n>] [--units=<k,...>] [--jit-inline-tls] "
                    "[--hot-unit=<head>]... [--hot-all] [--count-units[=loops]] "
                    "[--swap-census] [--swap-sites[=lazy]] [--loop-entries] [--lazy-entries] "
                    "[--profile[=lower]]\n";
    return 2;
}

// Returns the number of import copies (available_externally functions) of a
// unit module.
uint64_t importCopies(mlir::ModuleOp unit) {
    uint64_t n = 0;
    for (auto f : unit.getOps<mlir::LLVM::LLVMFuncOp>())
        n += f.getLinkage() == mlir::LLVM::Linkage::AvailableExternally;
    return n;
}

/**
 * What the tier-1 lowering of one unit gave, for hot-<k>.txt and the summary.
 */
struct HotResult {
    bool lowered = false;
    bool refused = false;
    bool abiStable = false;
    uint64_t copiesTier0 = 0, copiesTier1 = 0;
    // --profile: whether the unit was numbered, and its layout's counts.
    bool profiled = false, profileDiffers = false;
    uint64_t profileFunctions = 0, profileWords = 0, profileSkipped = 0;
    // --profile=lower: the tier-0 object with the form.
    bool profileLowered = false, profileUnnamed = false;
    uint64_t profileLost = 0;
};

// The text of `--profile`'s profile-<k>.txt (file comment).
std::string profileLayoutText(const eco::ProfileLayout &l) {
    std::string t = "words " + std::to_string(l.words) + " skipped " + std::to_string(l.skipped) + "\n";
    for (const eco::ProfileFunction &f : l.functions) {
        t += "f " + std::to_string(f.member) + " " + f.hash + " " + std::to_string(f.blocks) + "\ne";
        for (const eco::ProfileSite &s : f.sites) {
            t += " s" + std::to_string(s.ordinal) + ":" + std::to_string(s.n);
            if (s.word >= 0)
                t += "@" + std::to_string(s.word);
        }
        t += "\n";
    }
    return t;
}

// Writes `bytes` to `path`; returns false after printing a message.
bool writeFile(const std::string &path, llvm::StringRef bytes) {
    std::error_code ec;
    llvm::raw_fd_ostream os(path, ec, llvm::sys::fs::OF_None);
    if (ec) {
        llvm::errs() << "eco-native-lower-check: cannot write " << path << ": "
                     << ec.message() << "\n";
        return false;
    }
    os << bytes;
    return true;
}

// `m`'s generic print with locations, never eliding (as unitContentDigest prints it).
std::string printGeneric(mlir::ModuleOp m) {
    std::string text;
    llvm::raw_string_ostream os(text);
    mlir::OpPrintingFlags flags;
    flags.printGenericOpForm(true).enableDebugInfo(true, false).assumeVerified(true)
        .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())
        .elideLargeResourceString(std::numeric_limits<int64_t>::max());
    m->print(os, flags);
    return text;
}

std::array<uint8_t, 32> printDigest(mlir::ModuleOp m) {
    return llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(printGeneric(m)));
}

// --items-dump=<dir>: where samePrint writes both prints of the first difference it finds.
std::string gItemsDump;
// --module-format=bytecode|text|generic (the module item's encoding).
eco::jit::ProgramModuleFormat gModuleFormat = eco::jit::ProgramModuleFormat::Bytecode;
std::once_flag gItemsDumped;

// Whether `a` and `b` print the same; if not, `why` gets `what` and the first differing line.
bool samePrint(mlir::ModuleOp a, mlir::ModuleOp b, const std::string &what, std::string &why) {
    const std::string x = printGeneric(a), y = printGeneric(b);
    if (x == y)
        return true;
    if (!gItemsDump.empty())
        std::call_once(gItemsDumped, [&] {
            writeFile(gItemsDump + "/fresh.mlir", x);
            writeFile(gItemsDump + "/loaded.mlir", y);
        });
    size_t at = 0, line = 1;
    while (at < x.size() && at < y.size() && x[at] == y[at])
        line += x[at++] == '\n';
    auto lineOf = [&](const std::string &t) {
        size_t s0 = t.rfind('\n', at ? at - 1 : 0);
        s0 = s0 == std::string::npos ? 0 : s0 + 1;
        size_t e = t.find('\n', at);
        return t.substr(s0, (e == std::string::npos ? t.size() : e) - s0).substr(0, 400);
    };
    why = what + " differs at line " + std::to_string(line) + "\n  fresh:  " + lineOf(x) +
          "\n  loaded: " + lineOf(y);
    return false;
}

double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// A context as eco-run's loader makes one, with the split translations registered.
std::unique_ptr<mlir::MLIRContext> loaderContext() {
    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    auto ctx = std::make_unique<mlir::MLIRContext>(registry);
    eco::loadRequiredDialects(*ctx);
    ctx->allowUnregisteredDialects();
    eco::registerSplitTranslations(*ctx);
    return ctx;
}

// Runs `fn(k)` for k in [0, n) on up to 8 threads; returns false once any call did (the others
// still run). `fn` writes its message to `why` under the lock it is given.
bool forEachParallel(uint32_t n, const std::function<bool(uint32_t, std::string &)> &fn,
                     std::string &firstWhy) {
    std::atomic<uint32_t> next{0};
    std::mutex mu;
    uint32_t firstBad = UINT32_MAX;
    auto worker = [&] {
        for (;;) {
            const uint32_t k = next.fetch_add(1);
            if (k >= n)
                return;
            std::string why;
            if (!fn(k, why)) {
                std::lock_guard<std::mutex> lock(mu);
                if (k < firstBad) {
                    firstBad = k;
                    firstWhy = why;
                }
            }
        }
    };
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 8; ++t)
        threads.emplace_back(worker);
    for (std::thread &t : threads)
        t.join();
    return firstBad == UINT32_MAX;
}

// --program-items-check (file comment).
int programItemsCheck(const std::string &input, mlir::ModuleOp module, const eco::UnitPlan &plan,
                      const eco::SplitFacts &facts, const eco::SplitFacts &tierFacts, bool twice) {
    using Clock = std::chrono::steady_clock;
    auto fail = [](const std::string &why) {
        llvm::outs() << "program-items: " << why << "\n";
        return 1;
    };
    const std::vector<std::string> externs = eco::externalDeclarationNames(module, /*parallel=*/false);

    // Encode.
    std::string moduleBytes;
    auto t0 = Clock::now();
    {
        llvm::raw_string_ostream os(moduleBytes);
        if (llvm::Error e = eco::jit::writeProgramModule(module, os, gModuleFormat))
            return fail(llvm::toString(std::move(e)));
    }
    const double writeMs = msSince(t0);
    t0 = Clock::now();
    const std::string planBytes = eco::encodeUnitPlan(plan);
    const double planEnc = msSince(t0);
    t0 = Clock::now();
    const std::string factsBytes = eco::encodeSplitFacts(facts);
    const double factsEnc = msSince(t0);
    t0 = Clock::now();
    const std::string tierBytes = eco::encodeSplitFacts(tierFacts);
    const double tierEnc = msSince(t0);
    t0 = Clock::now();
    const std::string externBytes = eco::jit::encodeExternNames(externs);
    const double externEnc = msSince(t0);

    // Decode into a fresh context.
    std::unique_ptr<mlir::MLIRContext> ctx = loaderContext();
    t0 = Clock::now();
    auto loaded = eco::jit::readProgramModule(llvm::MemoryBufferRef(moduleBytes, "module"), *ctx);
    const double loadMs = msSince(t0);
    if (!loaded)
        return fail(llvm::toString(loaded.takeError()));
    mlir::ModuleOp lm = **loaded;
    t0 = Clock::now();
    auto plan2 = eco::decodeUnitPlan(planBytes);
    const double planDec = msSince(t0);
    if (!plan2)
        return fail(llvm::toString(plan2.takeError()));
    t0 = Clock::now();
    auto facts2 = eco::decodeSplitFacts(lm, factsBytes);
    const double factsDec = msSince(t0);
    if (!facts2)
        return fail(llvm::toString(facts2.takeError()));
    t0 = Clock::now();
    auto tier2 = eco::decodeSplitFacts(lm, tierBytes);
    const double tierDec = msSince(t0);
    if (!tier2)
        return fail("tier " + llvm::toString(tier2.takeError()));
    t0 = Clock::now();
    auto externs2 = eco::jit::decodeExternNames(externBytes);
    const double externDec = msSince(t0);
    if (!externs2)
        return fail(llvm::toString(externs2.takeError()));
    llvm::outs() << llvm::format("program-items: module %llu bytes, write %.1f ms, load %.1f ms\n",
                                 (unsigned long long)moduleBytes.size(), writeMs, loadMs);
    auto row = [](const char *name, const std::string &bytes, double enc, double dec) {
        llvm::outs() << llvm::format("program-items: %-9s %llu bytes, encode %.1f ms, decode %.1f ms\n",
                                     name, (unsigned long long)bytes.size(), enc, dec);
    };
    row("plan", planBytes, planEnc, planDec);
    row("facts", factsBytes, factsEnc, factsDec);
    row("tierfacts", tierBytes, tierEnc, tierDec);
    row("externs", externBytes, externEnc, externDec);

    // Compare the items.
    if (eco::encodeUnitPlan(*plan2) != planBytes || plan2->units.size() != plan.units.size() ||
        plan2->index.functions.size() != plan.index.functions.size())
        return fail("the plan differs");
    std::string why;
    if (!eco::splitFactsEqual(facts, **facts2, why))
        return fail("the facts differ: " + why);
    if (!eco::splitFactsEqual(tierFacts, **tier2, why))
        return fail("the tier facts differ: " + why);
    if (*externs2 != externs)
        return fail("the external names differ");
    if (eco::externalDeclarationNames(lm, /*parallel=*/false) != externs)
        return fail("the loaded module's external names differ");
    // R-B39: the parallel walk gives the serial walk's list, on both modules.
    if (eco::externalDeclarationNames(module, /*parallel=*/true) != externs ||
        eco::externalDeclarationNames(lm, /*parallel=*/true) != externs)
        return fail("the parallel walk's external names differ from the serial walk's");

    // Every unit module, both fact sets, and every data slice.
    const uint32_t units = (uint32_t)plan.units.size();
    for (int pass = 0; pass < 2; ++pass) {
        const eco::SplitFacts &fa = pass ? tierFacts : facts;
        const eco::SplitFacts &fb = pass ? **tier2 : **facts2;
        if (!forEachParallel(units, [&](uint32_t u, std::string &w) {
                auto a = eco::buildUnitModuleFor(module, fa, plan, u);
                auto b = eco::buildUnitModuleFor(lm, fb, *plan2, u);
                if (!a || !b) {
                    w = "unit " + std::to_string(u) + ": " +
                        (a ? llvm::toString(b.takeError()) : llvm::toString(a.takeError()));
                    if (a)
                        a->release()->erase();
                    else if (b)
                        b->release()->erase();
                    return false;
                }
                const bool same = samePrint(**a, **b, std::string(pass ? "tier-1 " : "") + "unit " +
                                          std::to_string(u) + " (" +
                                          plan.index.functions[plan.units[u].members[0]].name + ")",
                                          w);
                a->release()->erase();
                b->release()->erase();
                return same;
            }, why))
            return fail(why);
    }
    const unsigned per = eco::jit::kJITLinkDataSliceGlobals;
    auto sa = eco::planDataSlices(module, facts, per);
    auto sb = eco::planDataSlices(lm, **facts2, per);
    if (!sa || !sb)
        return fail("data slices: " + (sa ? llvm::toString(sb.takeError()) : llvm::toString(sa.takeError())));
    if (sa->slices() != sb->slices())
        return fail("the data slice counts differ");
    const unsigned slices = sa->slices();
    // Tiering 12, A5: the slice count and each slice's exported names from facts decoded without
    // their module (a warm start's manifest hits), against the module: the plan's count and the
    // exported global definitions of each slice module. Then the binding of those facts.
    {
        auto unbound = eco::decodeSplitFactsUnbound(lm.getContext(), factsBytes);
        if (!unbound)
            return fail("unbound facts: " + llvm::toString(unbound.takeError()));
        if (eco::dataSliceCount(**unbound, per) != slices)
            return fail("the data slice count from the facts differs");
        if (!forEachParallel(slices, [&](uint32_t k, std::string &w) {
                auto m = eco::cloneDataSliceModule(module, facts, *sa, k);
                if (!m) {
                    w = "slice " + std::to_string(k) + ": " + llvm::toString(m.takeError());
                    return false;
                }
                std::vector<std::string> fromModule;
                for (auto g : (*m)->getOps<mlir::LLVM::GlobalOp>()) {
                    if (!g.getValue() && g.getInitializerRegion().empty())
                        continue;
                    const mlir::LLVM::Linkage l = g.getLinkage();
                    if (l == mlir::LLVM::Linkage::Private || l == mlir::LLVM::Linkage::Internal ||
                        l == mlir::LLVM::Linkage::AvailableExternally)
                        continue;
                    fromModule.push_back(g.getSymName().str());
                }
                m->release()->erase();
                std::vector<std::string> fromFacts = eco::dataSliceExportedNames(**unbound, per, k);
                std::sort(fromModule.begin(), fromModule.end());
                std::sort(fromFacts.begin(), fromFacts.end());
                if (fromModule != fromFacts) {
                    w = "slice " + std::to_string(k) + ": " + std::to_string(fromFacts.size()) +
                        " exported names from the facts, " + std::to_string(fromModule.size()) +
                        " in the slice module";
                    return false;
                }
                return true;
            }, why))
            return fail(why);
        if (llvm::Error e = eco::bindSplitFacts(**unbound, lm))
            return fail("binding: " + llvm::toString(std::move(e)));
        if (!eco::splitFactsEqual(facts, **unbound, why))
            return fail("the bound facts differ: " + why);
    }
    if (!forEachParallel(slices, [&](uint32_t k, std::string &w) {
            auto a = eco::cloneDataSliceModule(module, facts, *sa, k);
            auto b = eco::cloneDataSliceModule(lm, **facts2, *sb, k);
            if (!a || !b) {
                w = "slice " + std::to_string(k) + " failed";
                if (a)
                    llvm::consumeError(b.takeError());
                else
                    llvm::consumeError(a.takeError());
                return false;
            }
            const bool same = samePrint(**a, **b, "data slice " + std::to_string(k), w);
            a->release()->erase();
            b->release()->erase();
            return same;
        }, why))
        return fail(why);
    llvm::outs() << "program-items: identical (" << units << " units at both levels, " << slices
                 << " data slices; slice count and exported names from unbound facts equal; "
                 << externs.size() << " external names, parallel walk equal)\n";

    if (twice) {
        std::unique_ptr<mlir::MLIRContext> c2 = loaderContext();
        auto file = llvm::MemoryBuffer::getFile(input);
        if (!file)
            return fail("cannot read the input again");
        llvm::SourceMgr sm;
        sm.AddNewSourceBuffer(std::move(*file), llvm::SMLoc());
        auto m2 = mlir::parseSourceFile<mlir::ModuleOp>(sm, c2.get());
        if (!m2 || mlir::failed(mlir::verify(*m2)) ||
            mlir::failed(eco::runEcoToLLVMPipeline(*m2, eco::closedWorldPipelineOptions(), nullptr)))
            return fail("the second pipeline run failed");
        eco::prepareSplitSource(*m2);
        const bool same = printDigest(module) == printDigest(*m2);
        llvm::outs() << "program-items: pipeline twice: " << (same ? "identical" : "differs") << "\n";
    }
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    llvm::InitLLVM initLLVM(argc, argv);
    eco::linkEcoGCStrategy();
    std::string input, out;
    unsigned level = 2;
    bool haveLevel = false;
    long long maxOps = -1;
    std::set<uint32_t> only;
    bool jitInlineTls = false;
    std::vector<std::string> hotHeads;
    bool hotAll = false;
    eco::UnitCounting counting = eco::UnitCounting::None;
    // Loop swapping (CGEN_109): the census of loops (no object is lowered);
    // tier-0 objects with swap sites; tier-1 objects with loop entries.
    bool swapCensus = false, swapSites = false, loopEntries = false;
    // CGEN_110: lazy sites at tier 0; one entry object per admitted loop.
    bool lazySites = false, lazyEntries = false;
    bool profile = false;   // --profile (CGEN_112)
    bool profileLower = false;   // --profile=lower
    unsigned dataSlicesCheck = 0;   // --data-slices-check: globals per slice, 0 off
    bool programItems = false, twice = false;   // --program-items-check [--twice]
    for (int i = 1; i < argc; ++i) {
        llvm::StringRef a(argv[i]);
        if (a.size() == 3 && a.starts_with("-O") && a[2] >= '0' && a[2] <= '3') {
            level = (unsigned)(a[2] - '0');
            haveLevel = true;
        } else if (a == "--jit-inline-tls") {
            jitInlineTls = true;
        } else if (a == "--hot-all") {
            hotAll = true;
        } else if (a == "--count-units") {
            counting = eco::UnitCounting::Entries;
        } else if (a == "--count-units=loops") {
            counting = eco::UnitCounting::EntriesAndLoops;
        } else if (a == "--swap-census") {
            swapCensus = true;
        } else if (a == "--swap-sites") {
            swapSites = true;
        } else if (a == "--loop-entries") {
            loopEntries = true;
        } else if (a == "--swap-sites=lazy") {
            swapSites = lazySites = true;
        } else if (a == "--lazy-entries") {
            lazyEntries = true;
        } else if (a == "--profile") {
            profile = true;
        } else if (a == "--profile=lower") {
            profile = true;
            profileLower = true;
        } else if (a == "--program-items-check") {
            programItems = true;
        } else if (a == "--module-format=text") {
            gModuleFormat = eco::jit::ProgramModuleFormat::Text;
        } else if (a == "--module-format=generic") {
            gModuleFormat = eco::jit::ProgramModuleFormat::GenericText;
        } else if (a == "--module-format=bytecode") {
            gModuleFormat = eco::jit::ProgramModuleFormat::Bytecode;
        } else if (a.consume_front("--items-dump=")) {
            gItemsDump = a.str();
        } else if (a == "--twice") {
            twice = true;
        } else if (a == "--data-slices-check") {
            dataSlicesCheck = 2000;
        } else if (a.consume_front("--data-slices-check=")) {
            if (a.getAsInteger(10, dataSlicesCheck) || dataSlicesCheck == 0)
                return usage();
        } else if (a.consume_front("--hot-unit=")) {
            if (a.empty())
                return usage();
            hotHeads.push_back(a.str());
        } else if (a.consume_front("--out=")) {
            out = a.str();
        } else if (a.consume_front("--unit-max-ops=")) {
            unsigned long long v;
            if (a.getAsInteger(10, v) || v > 4294967295ULL)
                return usage();
            maxOps = (long long)v;
        } else if (a.consume_front("--units=")) {
            llvm::SmallVector<llvm::StringRef, 16> parts;
            a.split(parts, ',', -1, false);
            for (llvm::StringRef p : parts) {
                unsigned v;
                if (p.getAsInteger(10, v))
                    return usage();
                only.insert(v);
            }
        } else if (!a.starts_with("-") && input.empty()) {
            input = a.str();
        } else {
            return usage();
        }
    }
    if (input.empty() || (out.empty() && !dataSlicesCheck && !programItems) || !haveLevel)
        return usage();

    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    llvm::InitializeNativeTargetAsmParser();
    eco::setDefaultCodegenOptions();

    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    mlir::MLIRContext context(registry);
    eco::loadRequiredDialects(context);
    context.allowUnregisteredDialects();

    auto file = llvm::MemoryBuffer::getFile(input);
    if (!file) {
        llvm::errs() << "eco-native-lower-check: cannot read " << input << "\n";
        return 1;
    }
    llvm::SourceMgr sm;
    sm.AddNewSourceBuffer(std::move(*file), llvm::SMLoc());
    auto module = eco::loadProgramModule(sm, mlir::ParserConfig(&context, /*verifyAfterParse=*/false));
    if (!module || mlir::failed(mlir::verify(*module))) {
        llvm::errs() << "eco-native-lower-check: invalid MLIR\n";
        return 1;
    }
    if (mlir::failed(eco::runEcoToLLVMPipeline(*module, eco::closedWorldPipelineOptions(),
                                               nullptr))) {
        llvm::errs() << "eco-native-lower-check: the MLIR pipeline failed\n";
        return 1;
    }
    eco::prepareSplitSource(*module);
    unsigned cap;
    if (maxOps >= 0) {
        cap = (unsigned)maxOps;
    } else {
        auto c = eco::unitMaxOpsFromEnvironment();
        if (!c) {
            llvm::errs() << "eco-native-lower-check: " << llvm::toString(c.takeError()) << "\n";
            return 1;
        }
        cap = *c;
    }
    auto plan = eco::buildUnitPlan(*module, cap);
    if (!plan) {
        llvm::errs() << "eco-native-lower-check: " << llvm::toString(plan.takeError()) << "\n";
        return 1;
    }
    // The units to lower at tier 1 too (ascending).
    std::set<uint32_t> hotUnits;
    for (const std::string &head : hotHeads) {
        auto it = plan->index.byName.find(head);
        if (it == plan->index.byName.end()) {
            llvm::errs() << "eco-native-lower-check: --hot-unit=" << head
                         << ": the program defines no such function\n";
            return 1;
        }
        const uint32_t u = plan->index.functions[it->second].unit;
        const std::string &unitHead = plan->index.functions[plan->units[u].members[0]].name;
        if (unitHead != head) {
            llvm::errs() << "eco-native-lower-check: --hot-unit=" << head
                         << ": not a unit head (it is in unit " << u << ", head " << unitHead
                         << ")\n";
            return 1;
        }
        if (plan->units[u].pinned) {
            llvm::errs() << "eco-native-lower-check: --hot-unit=" << head
                         << ": pinned: never re-lowered (CGEN_107)\n";
            return 1;
        }
        hotUnits.insert(u);
    }
    if (hotAll)
        for (uint32_t u = 0; u < plan->units.size(); ++u)
            if (!plan->units[u].pinned)
                hotUnits.insert(u);
    eco::SplitFactsParams fp = eco::splitFactsParamsForLevel(level);
    auto facts = eco::buildSplitFacts(*module, fp.imports, fp.leafMaxOps, fp.soloThreshold);
    if (!facts) {
        llvm::errs() << "eco-native-lower-check: " << llvm::toString(facts.takeError()) << "\n";
        return 1;
    }
    // The tier split facts (CGEN_107): those of kTierUpLevel over the same
    // module; the base facts when the two levels give the same parameters.
    std::unique_ptr<eco::SplitFacts> ownTierFacts;
    const eco::SplitFacts *tierFacts = facts->get();
    if (!hotUnits.empty() || programItems) {
        const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
        if (tp.imports != fp.imports || tp.leafMaxOps != fp.leafMaxOps ||
            tp.soloThreshold != fp.soloThreshold) {
            auto tf = eco::buildSplitFacts(*module, tp.imports, tp.leafMaxOps, tp.soloThreshold);
            if (!tf) {
                llvm::errs() << "eco-native-lower-check: tier facts: "
                             << llvm::toString(tf.takeError()) << "\n";
                return 1;
            }
            ownTierFacts = std::move(*tf);
            tierFacts = ownTierFacts.get();
        }
    }
    eco::installUnitDiagnosticRouting(context);

    if (programItems)
        return programItemsCheck(input, *module, *plan, **facts, *tierFacts, twice);

    if (dataSlicesCheck) {
        auto print = [](mlir::ModuleOp m) {
            std::string text;
            llvm::raw_string_ostream os(text);
            mlir::OpPrintingFlags flags;
            flags.printGenericOpForm(true).enableDebugInfo(true, false).assumeVerified(true)
                .elideLargeElementsAttrs(std::numeric_limits<int64_t>::max())
                .elideLargeResourceString(std::numeric_limits<int64_t>::max());
            m->print(os, flags);
            return text;
        };
        auto slicePlan = eco::planDataSlices(*module, **facts, dataSlicesCheck);
        if (!slicePlan) {
            llvm::errs() << "eco-native-lower-check: " << llvm::toString(slicePlan.takeError()) << "\n";
            return 1;
        }
        const unsigned slices = slicePlan->slices();
        if (eco::splitFactsGlobalDefinitions(**facts) != slicePlan->defs.size()) {
            llvm::outs() << "data-slices: the facts count " << eco::splitFactsGlobalDefinitions(**facts)
                         << " definitions, the plan " << slicePlan->defs.size() << "\n";
            return 1;
        }
        for (unsigned part = 0; part < slices; ++part) {
            uint64_t defined = 0;
            auto want = eco::buildDataUnitModuleFor(*module, **facts, dataSlicesCheck, part,
                                                    part == 0 ? &defined : nullptr);
            auto got = eco::cloneDataSliceModule(*module, **facts, *slicePlan, part);
            if (!want || !got) {
                llvm::outs() << "data-slices: slice " << part << " failed: "
                             << (want ? llvm::toString(got.takeError()) : llvm::toString(want.takeError()))
                             << "\n";
                return 1;
            }
            if (part == 0) {
                const unsigned oracle =
                    (unsigned)std::max<uint64_t>(1, (defined + dataSlicesCheck - 1) / dataSlicesCheck);
                if (oracle != slices) {
                    llvm::outs() << "data-slices: " << slices << " slices from the facts, " << oracle
                                 << " from the clone\n";
                    return 1;
                }
            }
            const std::string a = print(**want), b = print(**got);
            want->release()->erase();
            got->release()->erase();
            if (a != b) {
                size_t at = 0, line = 1;
                while (at < a.size() && at < b.size() && a[at] == b[at])
                    line += a[at++] == '\n';
                auto lineOf = [&](const std::string &t) {
                    size_t s0 = t.rfind('\n', at ? at - 1 : 0);
                    s0 = s0 == std::string::npos ? 0 : s0 + 1;
                    size_t e = t.find('\n', at);
                    return t.substr(s0, (e == std::string::npos ? t.size() : e) - s0).substr(0, 300);
                };
                llvm::outs() << "data-slices: slice " << part << " differs at line " << line
                             << "\n  oracle: " << lineOf(a) << "\n  direct: " << lineOf(b) << "\n";
                return 1;
            }
        }
        llvm::outs() << "data-slices: identical (" << slices << " slices)\n";
        return 0;
    }

    if (std::error_code ec = llvm::sys::fs::create_directories(out)) {
        llvm::errs() << "eco-native-lower-check: cannot create " << out << ": " << ec.message()
                     << "\n";
        return 1;
    }
    {
        std::string text;
        llvm::raw_string_ostream os(text);
        for (size_t k = 0; k < plan->units.size(); ++k) {
            os << "unit " << k << " ops " << plan->units[k].ops << ":";
            for (uint32_t m : plan->units[k].members)
                os << " " << plan->index.functions[m].name;
            os << "\n";
        }
        os << "units: " << plan->units.size() << "\n";
        if (!writeFile(out + "/plan.txt", text))
            return 1;
    }

    eco::ObjectLoweringOptions lowering;
    lowering.optLevel = level;
    lowering.flavour = eco::ObjectFlavour::Jit;
    lowering.unitMaxOps = cap;
    lowering.jitInlineTls = jitInlineTls;

    // The census of loops (--swap-census): swap-census.txt has one row per
    // loop of each unit that may tier, "unit ops function k depth liveins
    // slots allocas status", and stdout the totals by status. Nothing is
    // lowered.
    if (swapCensus) {
        std::vector<std::string> texts(plan->units.size());
        std::atomic<int> bad{0};
        {
            llvm::DefaultThreadPool pool;
            for (uint32_t u = 0; u < plan->units.size(); ++u)
                pool.async([&, u] {
                    if (!eco::jit::tierEligible(plan->units[u].ops, plan->units[u].pinned, false))
                        return;
                    auto m = eco::buildUnitModuleFor(*module, **facts, *plan, u);
                    if (!m) {
                        llvm::consumeError(m.takeError());
                        ++bad;
                        return;
                    }
                    // With --units=, the translated IR of the units' looping functions too.
                    std::string ir;
                    auto rows = eco::loopSwapCensus(**m, eco::unitRequestFor(*plan, u, lowering),
                                                    only.count(u) ? &ir : nullptr);
                    if (!ir.empty())
                        writeFile(out + "/swap-ir-" + std::to_string(u) + ".ll", ir);
                    if (!rows) {
                        llvm::consumeError(rows.takeError());
                        ++bad;
                        return;
                    }
                    llvm::raw_string_ostream os(texts[u]);
                    for (const eco::LoopCensusRow &r : *rows)
                        os << u << "\t" << plan->units[u].ops << "\t" << r.function << "\t"
                           << r.number << "\t" << r.depth << "\t" << r.liveIns << "\t" << r.slots
                           << "\t" << r.localAllocas << "\t"
                           << (r.refusal.empty() ? "admitted" : r.refusal) << "\n";
                });
            pool.wait();
        }
        std::string all = "unit\tops\tfunction\tk\tdepth\tliveins\tslots\tallocas\tstatus\n";
        std::map<std::string, uint64_t> byStatus;
        uint64_t loops = 0;
        for (const std::string &t : texts) {
            all += t;
            llvm::SmallVector<llvm::StringRef, 16> lines;
            llvm::StringRef(t).split(lines, '\n', -1, false);
            for (llvm::StringRef line : lines) {
                ++loops;
                ++byStatus[line.rsplit('\t').second.str()];
            }
        }
        if (!writeFile(out + "/swap-census.txt", all))
            return 1;
        llvm::outs() << "swap census: loops " << loops << "\n";
        for (const auto &kv : byStatus)
            llvm::outs() << "  " << kv.second << "\t" << kv.first << "\n";
        return bad ? 1 : 0;
    }

    // The data unit, then the units, in parallel.
    std::atomic<int> failures{0};
    std::atomic<uint64_t> sited{0}, siteCount{0}, entryCount{0};   // --swap-sites, --loop-entries
    std::atomic<uint64_t> counted{0};   // units lowered with a counting form (--count-units)
    std::mutex errMutex;
    auto report = [&](const std::string &what, llvm::Error err) {
        std::lock_guard<std::mutex> lock(errMutex);
        llvm::errs() << "eco-native-lower-check: " << what << ": "
                     << llvm::toString(std::move(err)) << "\n";
        ++failures;
    };
    {
        auto m = eco::buildDataUnitModuleFor(*module, **facts);
        if (!m)
            report("data unit", m.takeError());
        else if (auto lowered = eco::lowerUnitModule(**m, eco::dataUnitRequest(lowering)); !lowered)
            report("data unit", lowered.takeError());
        else if (!writeFile(out + "/data.o", (*lowered).object->getBuffer()))
            ++failures;
    }
    std::vector<uint32_t> units;
    for (uint32_t u = 0; u < plan->units.size(); ++u)
        if (only.empty() || only.count(u))
            units.push_back(u);
    std::vector<uint32_t> hotList(hotUnits.begin(), hotUnits.end());
    std::vector<HotResult> hotResults(hotList.size());
    // --lazy-entries: per chosen unit, its rows of entries.txt; the site
    // digests of the lazy tier-0 objects and the entries' digests, by entry.
    std::vector<std::string> entryRows(hotList.size());
    std::mutex digestMutex;
    std::map<std::string, std::string> siteDigestOf, entryDigestOf;
    std::atomic<uint64_t> entriesLowered{0}, entriesFailed{0}, entriesRefused{0};
    {
        llvm::DefaultThreadPool pool;
        // The tier-1 objects: each job writes its own files and its own slot
        // of `hotResults`.
        for (size_t h = 0; h < hotList.size(); ++h)
            pool.async([&, h] {
                const uint32_t u = hotList[h];
                const std::string what = "hot unit " + std::to_string(u);
                HotResult &r = hotResults[h];
                eco::UnitRequest request = eco::hotUnitRequestFor(*plan, u, lowering);
                if (loopEntries &&
                    eco::jit::tierEligible(plan->units[u].ops, plan->units[u].pinned, false))
                    request.loopSwap = eco::LoopSwap::Entries;
                std::string text;
                llvm::raw_string_ostream os(text);
                os << "module " << request.moduleName << "\n"
                   << "level " << request.lowering.optLevel << "\n";
                auto finish = [&] {
                    os << "import_copies_tier0 " << r.copiesTier0 << "\n"
                       << "import_copies_tier1 " << r.copiesTier1 << "\n";
                    if (!writeFile(out + "/hot-" + std::to_string(u) + ".txt", text))
                        ++failures;
                };
                // Writes a `failed` line and counts the failure.
                auto failed = [&](llvm::Error err) {
                    const std::string why = llvm::toString(std::move(err));
                    os << "failed " << why << "\n";
                    report(what, llvm::createStringError(why));
                    finish();
                };
                // The tier-0 module is extracted only to count its import copies.
                auto base = eco::buildUnitModuleFor(*module, **facts, *plan, u);
                if (!base)
                    return failed(base.takeError());
                r.copiesTier0 = importCopies(**base);
                auto tier = eco::buildUnitModuleFor(*module, *tierFacts, *plan, u);
                if (!tier)
                    return failed(tier.takeError());
                r.copiesTier1 = importCopies(**tier);
                // --profile: the two numberings of the unit (file comment).
                if (profile && eco::jit::tierEligible(plan->units[u].ops, plan->units[u].pinned, false)) {
                    auto l0 = eco::profileCensus(**base, eco::unitRequestFor(*plan, u, lowering));
                    if (!l0)
                        return failed(l0.takeError());
                    auto l1 = eco::profileCensus(**tier, eco::hotUnitRequestFor(*plan, u, lowering));
                    if (!l1)
                        return failed(l1.takeError());
                    r.profiled = true;
                    r.profileDiffers = !(*l0 == *l1);
                    r.profileFunctions = l0->functions.size();
                    r.profileWords = l0->words;
                    r.profileSkipped = l0->skipped;
                    if (!writeFile(out + "/profile-" + std::to_string(u) + ".txt", profileLayoutText(*l0)))
                        ++failures;
                    if (r.profileDiffers)
                        report(what, llvm::createStringError("its tier-0 and tier-1 profile layouts differ"));
                    if (profileLower) {
                        auto m0 = eco::buildUnitModuleFor(*module, **facts, *plan, u);
                        if (!m0)
                            return failed(m0.takeError());
                        eco::UnitRequest q = eco::unitRequestFor(*plan, u, lowering);
                        // As the engine's tier-0 request of a tiering run (count-loops,
                        // lazy swap sites: the defaults since U6 and U13).
                        q.profiling = eco::UnitProfiling::Targets;
                        q.counting = eco::UnitCounting::EntriesAndLoops;
                        q.loopSwap = eco::LoopSwap::LazySites;
                        auto lo = eco::lowerUnitModule(**m0, q);
                        if (!lo)
                            return failed(lo.takeError());
                        const std::string own =
                            std::string(eco::kUnitProfilePrefix) + q.owned.front();
                        const bool names = std::find(lo->externalNames.begin(), lo->externalNames.end(), own) !=
                                           lo->externalNames.end();
                        r.profileLowered = true;
                        for (const eco::ProfileFunction &f : lo->profile.functions)
                            for (const eco::ProfileSite &s : f.sites)
                                r.profileLost += s.lost;
                        r.profileUnnamed = lo->profile.words != 0 && !names;
                        if (r.profileUnnamed || (names && lo->profile.words == 0))
                            report(what, llvm::createStringError(
                                             std::string(names ? "its profiled tier-0 object names its block and its layout has no words ("
                                                               : "its profiled tier-0 layout has words and its object names no block (") +
                                             std::to_string(lo->profile.words) + " words, " +
                                             std::to_string(lo->profile.functions.size()) + " functions, " +
                                             std::to_string(r.profileLost) + " lost sites)"));
                    }
                }
                // The lazy entries (CGEN_110), before the unit's own lowering
                // consumes nothing: the census gives the admitted loops.
                std::vector<std::string> wanted;
                if (lazyEntries &&
                    eco::jit::tierEligible(plan->units[u].ops, plan->units[u].pinned, false)) {
                    auto rows = eco::loopSwapCensus(**tier, request, nullptr);
                    if (!rows)
                        return failed(rows.takeError());
                    for (const eco::LoopCensusRow &row : *rows)
                        if (row.refusal.empty())
                            wanted.push_back(eco::loopEntryName(row.number, row.function));
                }
                const auto t0 = std::chrono::steady_clock::now();
                auto lowered = eco::lowerUnitModule(**tier, request);
                const double unitMs =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                for (const std::string &e : wanted) {
                    auto em = eco::buildUnitModuleFor(*module, *tierFacts, *plan, u);
                    if (!em)
                        return failed(em.takeError());
                    eco::UnitRequest er = eco::hotUnitRequestFor(*plan, u, lowering);
                    er.loopSwap = eco::LoopSwap::Entry;
                    er.loopEntry = e;
                    er.moduleName = "eco-loop-" + e.substr(sizeof(eco::kLoopEntryPrefix) - 1);
                    const auto e0 = std::chrono::steady_clock::now();
                    auto el = eco::lowerUnitModule(**em, er);
                    const double ms =
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - e0).count();
                    char cells[96];
                    std::string result = "lowered", reason;
                    uint64_t bytes = 0;
                    if (!el) {
                        reason = llvm::toString(el.takeError());
                        result = reason.find("refused") != std::string::npos ? "refused" : "failed";
                        for (char &c : reason)
                            if (c == '\n' || c == '\t') c = ' ';
                    } else if (!el->abiStable) {
                        result = "failed";
                        reason = "abi changed";
                    } else {
                        bytes = el->object->getBufferSize();
                        if (!writeFile(out + "/entry-" + std::to_string(u) + "-" + e + ".o",
                                       el->object->getBuffer()))
                            ++failures;
                        std::lock_guard<std::mutex> lock(digestMutex);
                        entryDigestOf[e] = el->swap.digest;
                    }
                    (result == "lowered" ? entriesLowered : result == "refused" ? entriesRefused
                                                                                 : entriesFailed) += 1;
                    std::snprintf(cells, sizeof cells, "\t%s\t%llu\t%.3f\t%.3f\t", result.c_str(),
                                  (unsigned long long)bytes, ms, unitMs);
                    entryRows[h] += std::to_string(u) + "\t" + e + cells + reason + "\n";
                }
                if (!lowered) {
                    std::string why = llvm::toString(lowered.takeError());
                    static const char kRefused[] = "tier-1 object refused (CGEN_107): ";
                    const size_t at = why.find(kRefused);
                    r.refused = at != std::string::npos;
                    if (r.refused)
                        os << "refused " << why.substr(at + sizeof(kRefused) - 1) << "\n";
                    else
                        os << "failed " << why << "\n";
                    report(what, llvm::createStringError(why));
                    finish();
                    return;
                }
                r.lowered = true;
                r.abiStable = lowered->abiStable;
                for (const std::string &b : lowered->bodies)
                    os << "body " << b << "\n";
                if (!lowered->swap.empty()) {
                    os << "swap_digest " << lowered->swap.digest << "\n";
                    for (const std::string &e : lowered->swap.entries)
                        os << "loop_entry " << e << "\n";
                    entryCount += lowered->swap.entries.size();
                }
                os << "object_bytes " << lowered->object->getBufferSize() << "\n"
                   << "abi_stable " << (lowered->abiStable ? 1 : 0) << "\n"
                   << "abi_changed";
                for (const std::string &n : lowered->abiChanged)
                    os << " " << n;
                os << "\n";
                if (!lowered->abiStable)
                    report(what, llvm::createStringError("a member's ABI changed (CGEN_107)"));
                if (!writeFile(out + "/hot-" + std::to_string(u) + ".o",
                               lowered->object->getBuffer()))
                    ++failures;
                finish();
            });
        for (uint32_t u : units)
            pool.async([&, u] {
                auto m = eco::buildUnitModuleFor(*module, **facts, *plan, u);
                if (!m) {
                    report("unit " + std::to_string(u), m.takeError());
                    return;
                }
                eco::UnitRequest request = eco::unitRequestFor(*plan, u, lowering);
                if (counting != eco::UnitCounting::None &&
                    eco::jit::tierEligible(plan->units[u].ops, plan->units[u].pinned, false)) {
                    request.counting = counting;
                    ++counted;
                }
                if (swapSites &&
                    eco::jit::tierEligible(plan->units[u].ops, plan->units[u].pinned, false))
                    request.loopSwap = lazySites ? eco::LoopSwap::LazySites : eco::LoopSwap::Sites;
                auto lowered = eco::lowerUnitModule(**m, request);
                if (!lowered) {
                    report("unit " + std::to_string(u), lowered.takeError());
                    return;
                }
                if (!writeFile(out + "/unit-" + std::to_string(u) + ".o",
                               (*lowered).object->getBuffer()))
                    ++failures;
                if (!lowered->swap.empty()) {
                    std::string text = "swap_digest " + lowered->swap.digest + "\n";
                    for (const std::string &e : lowered->swap.entries)
                        text += "loop_entry " + e + "\n";
                    for (const std::string &d : lowered->swap.siteDigests)
                        text += "site_digest " + d + "\n";
                    if (!lowered->swap.siteDigests.empty()) {
                        std::lock_guard<std::mutex> lock(digestMutex);
                        for (size_t k = 0; k < lowered->swap.entries.size(); ++k)
                            siteDigestOf[lowered->swap.entries[k]] = lowered->swap.siteDigests[k];
                    }
                    ++sited;
                    siteCount += lowered->swap.entries.size();
                    if (!writeFile(out + "/swap-" + std::to_string(u) + ".txt", text))
                        ++failures;
                }
            });
        pool.wait();
    }

    // The stub block, laid out for a slab at address 0.
    {
        std::string bytes, text;
        eco::jit::StubBlock::dump(plan->index.functions, bytes, text);
        if (!writeFile(out + "/stubs.bin", bytes) || !writeFile(out + "/stubs.txt", text))
            ++failures;
    }
    if (counting != eco::UnitCounting::None)
        llvm::outs() << "count: units " << units.size() << " counted " << counted.load() << " form "
                     << eco::unitCountingName(counting) << "\n";
    if (swapSites)
        llvm::outs() << "swap sites: units " << sited.load() << " sites " << siteCount.load() << "\n";
    if (loopEntries)
        llvm::outs() << "loop entries: " << entryCount.load() << "\n";
    if (lazyEntries) {
        std::string all = "unit\tentry\tresult\tbytes\tlower_ms\tunit_ms\treason\n";
        for (const std::string &rows : entryRows)
            all += rows;
        if (!writeFile(out + "/entries.txt", all))
            ++failures;
        llvm::outs() << "lazy entries: lowered " << entriesLowered.load() << " failed "
                     << entriesFailed.load() << " refused " << entriesRefused.load() << "\n";
        if (lazySites) {
            uint64_t checked = 0, differ = 0;
            for (const auto &[e, d] : entryDigestOf)
                if (auto it = siteDigestOf.find(e); it != siteDigestOf.end()) {
                    ++checked;
                    differ += it->second != d;
                }
            llvm::outs() << "lazy entry digests: checked " << checked << " differ " << differ << "\n";
            if (differ)
                ++failures;
        }
    }
    if (!hotList.empty()) {
        uint64_t lowered = 0, refused = 0, unstable = 0, c0 = 0, c1 = 0;
        for (const HotResult &r : hotResults) {
            lowered += r.lowered;
            refused += r.refused;
            unstable += r.lowered && !r.abiStable;
            c0 += r.copiesTier0;
            c1 += r.copiesTier1;
        }
        llvm::outs() << "hot: units " << hotList.size() << " lowered " << lowered << " refused "
                     << refused << " abi_unstable " << unstable << " import_copies tier0 " << c0
                     << " tier1 " << c1 << "\n";
        if (profile) {
            uint64_t pu = 0, pf = 0, pw = 0, ps = 0, pd = 0, pl = 0, plost = 0, pn = 0;
            for (const HotResult &r : hotResults) {
                pl += r.profileLowered;
                plost += r.profileLost;
                pn += r.profileUnnamed;
                pu += r.profiled;
                pf += r.profileFunctions;
                pw += r.profileWords;
                ps += r.profileSkipped;
                pd += r.profileDiffers;
            }
            llvm::outs() << "profile: units " << pu << " functions " << pf << " words " << pw << " skipped "
                         << ps << " differ " << pd;
            if (profileLower)
                llvm::outs() << " lowered " << pl << " lost_sites " << plost << " unnamed " << pn;
            llvm::outs() << "\n";
        }
    }
    return failures ? 1 : 0;
}
