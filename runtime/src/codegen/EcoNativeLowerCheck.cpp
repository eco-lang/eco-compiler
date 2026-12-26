//===- EcoNativeLowerCheck.cpp - Dump the lazy JIT's unit objects ---------===//
//
// The lazy JIT compiles a program a piece at a time while the program runs, and links the objects in memory. That makes
// them hard to inspect, and a run need not make all of them. This developer tool makes the same kinds of object without
// running the program. It writes them to files, where llvm-nm, llvm-readelf or llvm-objdump can read them, and checks
// properties that the JIT relies on.
//
// The pieces are *units*: each is one or more functions that are lowered together, as EcoUnitPlan.h describes. The
// first function of a unit is its *head*. The program's global data is a separate *data unit*, which can be cut into
// *slices*. A unit can be lowered twice: its *tier-0* object has the optimization level that a run starts with, and
// its *tier-1* object has the level `eco::jit::kTierUpLevel`, which is the higher one in a run that tiers. Not every
// unit may be lowered again: one that `eco::jit::tierEligible` accepts is called *eligible* below.
// EcoObjectLowering.h describes the forms an object can have: counters, profiles, and the swap sites and loop entries
// of loop swapping.
//
// The tool first does what the JIT does before it lowers a unit. It loads the program, runs the closed-world MLIR
// pipeline, replaces plain calls to declared functions with compact ones (`prepareSplitSource`), and computes the unit
// plan and the split facts, which are the whole-program facts that extracting a unit needs. Then it does one of five
// things. If the options ask for more than one, the first in this list is done:
//
//   eco-native-lower-check <in.mlir> -O<l> --program-items-check [--twice]
//                          [--module-format=bytecode|text|generic] [--items-dump=<dir>]
//   eco-native-lower-check <in.mlir> -O<l> --split-check[=shatter] [--split-warm=<bundle>]...
//                          [--split-drop=<n>] [--items-dump=<dir>]
//   eco-native-lower-check <in.mlir> -O<l> --data-slices-check[=<n>]
//   eco-native-lower-check <in.mlir> -O<l> --out=<dir> --swap-census [--units=<k,...>]
//   eco-native-lower-check <in.mlir> -O<l> --out=<dir>
//                          [--units=<k,...>] [--jit-inline-tls]
//                          [--hot-unit=<head>]... [--hot-all]
//                          [--count-units[=loops]]
//                          [--swap-sites[=lazy]] [--loop-entries]
//                          [--lazy-entries] [--profile[=lower]]
//
// `<in.mlir>` is a module or a bundle of fragments. `-O<l>`, with a level from 0 to 3, is required and is the level of
// tier 0. `--unit-max-ops=<n>` is accepted in all five and sets the cap of the unit plan, which otherwise comes from
// `unitMaxOpsFromEnvironment`. The exit status is 0 on success, 1 on a failure and 2 for a wrong command line.
//
// Writing objects
// ---------------
//
// Without further options the last form writes:
//
//   <dir>/plan.txt       the unit plan, in the format of `ecoc -emit=unit-plan`
//   <dir>/unit-<k>.o     the tier-0 object of unit k, for every unit or for those that `--units` lists
//   <dir>/data.o         the object of the whole data unit, not cut into slices
//   <dir>/stubs.bin      the block of stubs through which functions are called, as `StubBlock::dump` writes it:
//                        the x86-64 block as it would be at address 0
//   <dir>/stubs.txt      the parts of that block and the offsets of each function's symbols
//
// `--jit-inline-tls` makes the objects access thread-local variables inline instead of through calls. The engine can
// link such objects only where `eco::jit::decideHostTls` gives it the host's thread-pointer offsets.
//
// Units are lowered on several threads. The objects are meant to be byte-identical from run to run, which the tool
// does not check.
//
// Tier-1 objects
// --------------
//
// `--hot-unit=<head>`, which can be repeated, chooses the unit whose head has that name in plan.txt (`eco_main` for
// `main`). `--hot-all` chooses every unit that is not pinned, those too large to be eligible included. A unit is
// *pinned* if it must be compiled before it is called (`Unit::pinned`). To name one with `--hot-unit`, or a function
// that is not a head, is an error that ends the run before anything is written. `--units` has no influence on the
// choice. A chosen unit is extracted with the split facts of `kTierUpLevel` and lowered at that level, whatever
// `-O<l>` is:
//
//   <dir>/hot-<k>.o      the tier-1 object of unit k. It is not written if the object was refused, if that lowering
//                        or a step before it failed, or if, with `--lazy-entries`, the module for one of the unit's
//                        loop entries could not be extracted (`hotObjectRefusal` says what a tier-1 object may not
//                        contain)
//   <dir>/hot-<k>.txt    lines that begin with `module`, `level`, `body` (one per member), `object_bytes`,
//                        `abi_stable` (0 or 1) and `abi_changed` (the names whose calling interface changed). With loop
//                        entries, also `swap_digest` and one `loop_entry` per entry. `import_copies_tier0` and
//                        `import_copies_tier1` count the import copies in the unit modules of the two tiers: functions
//                        that are present only so that they can be inlined. Without an object, a line
//                        `refused <reason>` or `failed <text>` takes the place of those that describe it.
//
// The summary on stdout is `hot: units <n> lowered <n> refused <n> abi_unstable <n> import_copies tier0 <n> tier1 <n>`.
// It is a failure if a chosen unit is not lowered, is refused, or has an unstable calling interface.
//
// Counters
// --------
//
// `--count-units` gives the tier-0 objects of eligible units entry counters, and `--count-units=loops` entry and loop
// counters. Such an object refers to its counter word `__eco_count.<head>` and does not define it. Tier-1 objects and
// the data unit are never counted. The summary is `count: units <n> counted <n> form <entries|entries+loops>`.
// `units` counts the units whose tier-0 objects were asked for, and `counted` those of them that are eligible and
// whose module could be extracted, whether or not the lowering then succeeded.
//
// Profiles
// --------
//
// Tier 0 can record which functions the closure calls of a unit reach, and tier 1 can use the record only if both
// tiers number the call sites alike. `--profile` numbers the sites of each chosen unit that is eligible, in the unit
// module of tier 0 and in that of tier 1. It is a failure if the two layouts differ. The layout of tier 0 is written:
//
//   <dir>/profile-<k>.txt   `words <n> skipped <n>`, then for each function of the layout a line
//                           `f <member> <hash> <blocks>` and a line `e` with its sites, each as
//                           `s<ordinal>:<n>@<word>`, where a site that has no word lacks the `@<word>`. `ProfileLayout`
//                           gives the meaning of these.
//
// The summary is `profile: units <n> functions <n> words <n> skipped <n> differ <n>`.
//
// `--profile=lower` also lowers the tier-0 object of each such unit at `-O<l>` with a profile, entry and loop
// counters, and lazy swap sites. That object is not written to a file. The summary then ends `lowered <n> lost_sites
// <n> unnamed <n>`. Lost sites are those whose recording code could not be placed. `unnamed` counts objects that do
// not name their profile block `__eco_prof.<head>` although their layout has words, which would be a failure, as
// would the reverse. Neither is expected: `lowerUnitModule` gives the layout of an object that names no block 0
// words, and an object names a block only for call sites that have words.
//
// Loop swapping
// -------------
//
// `--swap-census` lowers nothing. It writes plan.txt and swap-census.txt, which has one row for each loop of the
// eligible units and says whether the loop is admitted to loop swapping or why not. Stdout has the totals by that
// status. For an eligible unit that `--units` lists, the LLVM IR of its functions that have loops goes to
// `swap-ir-<k>.ll`. If the loops of a unit cannot be listed, its rows are missing and the exit status is 1, but the
// tool does not report which unit failed or why. MLIR may print an error of its own on stderr. If `swap-ir-<k>.ll`
// cannot be opened, there is a message on stderr, but the exit status does not change.
//
// `--swap-sites` gives the tier-0 objects of eligible units swap sites, and `--swap-sites=lazy` lazy ones. For each
// unit that has any, `swap-<k>.txt` has a `swap_digest`, a `loop_entry` for each admitted loop and, for lazy sites, a
// `site_digest` for each. `--loop-entries` makes the tier-1 objects of the chosen eligible units define all their loop
// entries. Each of the two prints a summary line.
//
// `--lazy-entries` lowers, for each chosen unit that is eligible, one more object per admitted loop, which defines
// only the entry of that loop: `entry-<k>-<entry>.o`. The file `entries.txt` has a row for each entry whose lowering
// was tried, with the columns `unit entry result bytes lower_ms unit_ms reason`. The result is `lowered`, `failed` or
// `refused`, and `unit_ms` is the time that the unit's own tier-1 lowering took. A row with a result other than
// `lowered` does not change the exit status, and nothing about it is printed on stderr. If the module for an entry
// cannot be extracted, the unit fails, and that entry and the unit's later ones have no row. The summary is `lazy
// entries: lowered <n> failed <n> refused <n>`. With `--swap-sites=lazy` too, the digest of each lowered entry is
// compared with the one that the tier-0 object has for the same entry name. A difference is a failure. An entry for
// which there is no tier-0 digest is passed over, and the line `lazy entry digests: checked <n> differ <n>` says how
// many were compared.
//
// Checking the lowering in parts
// ------------------------------
//
// `--split-check` lowers the program a second time, fragment by fragment (`lowerProgramInParts`), and compares the result
// with that of the whole-program pipeline: the unit plan, the external names, the module of every unit in both tiers and
// of every data slice, as printed text with source locations. It prints the times of the steps, then a line for each of
// the first differences, and then `split-check: identical (...)` or the number of differences, which is a failure. A
// program that cannot be lowered in parts is a failure too. `--items-dump` works as it does for program items.
//
// `--split-check=shatter` first cuts the program into fragments of its own, one for each top-level op, whatever form the
// input has. Every reference between functions then crosses fragments, which in a front end's bundle many do not.
//
// `--split-warm=<bundle>`, which can be repeated, first lowers that program in parts and keeps the results in memory, and the
// program under test then takes what it can from there. Naming the input itself tests a run in which everything is found.
// `--split-drop=<n>` throws away about one in `n` of what was kept, so that fragments are found only in part. How many were
// found is printed.
//
// Checking data slices
// --------------------
//
// `--data-slices-check` compares the two ways of building the module of a data slice: `cloneDataSliceModule`, and
// `buildDataUnitModuleFor`, which clones all the global data for each slice and serves as the reference. `<n>` is the
// most global definitions that a slice holds on average. It must not be 0, and is 2000 by default, which is the
// engine's `kJITLinkDataSliceGlobals`. The slices are compared as printed text with source locations. The numbers of
// slices that the two ways lead to are compared too. It prints `data-slices: identical (<k> slices)`, or the first
// difference found, which is a failure.
//
// Checking program items
// ----------------------
//
// The JIT can store a prepared program and load it again. `--program-items-check` encodes the items that are stored:
// the module, the unit plan, the split facts of tier 0 and of tier 1, and the external names. It decodes them in a new
// MLIR context and checks that what was loaded is equivalent to what was stored, down to the module of every unit in
// both tiers and of every data slice. It prints the size of each item and the times to encode and decode it, which are
// for information only, and then `program-items: identical (...)` or the first difference reported, which is a failure.
//
// `--module-format` sets the encoding of the module, which is bytecode by default. With `--items-dump=<dir>`, the two
// texts of one pair of modules that differ are written to `fresh.mlir` and `loaded.mlir` in that directory, which must
// exist. `--twice` also loads the input and runs the MLIR pipeline a second time in another context, and says whether
// the two modules print the same. A difference there is not a failure.
//
//===----------------------------------------------------------------------===//

#include "EcoBackend.h"
#include "EcoLoopSwap.h"
#include "EcoObjectLowering.h"
#include "EcoPipeline.h"
#include "EcoProgramCompare.h"
#include "EcoProgramModule.h"
#include "EcoProgramParts.h"
#include "EcoSplit.h"
#include "EcoUnitLowering.h"
#include "EcoUnitPlan.h"
#include "EcoStubBlock.h"
#include "EcoTiering.h"
#include "EcoProgramItems.h"
#include "EcoJITLink.h"

#include "Passes/EcoSymbolGraph.h"
#include "Passes/EcoSymbolScan.h"
#include "Passes/EcoDeferredBodies.h"

#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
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

// Defined in Passes/EcoGCStrategy.cpp. The call in `main` keeps that file, which registers the GC strategy `eco-gc`
// with LLVM, from being left out when this tool is linked.
namespace eco { void linkEcoGCStrategy(); }

namespace {

/// Prints the usage text on stderr and returns 2, the exit status for a wrong command line.
int usage() {
    llvm::errs() << "usage: eco-native-lower-check <in.mlir> -O<0-3> --out=<dir> "
                    "[--unit-max-ops=<n>] [--units=<k,...>] [--jit-inline-tls] "
                    "[--hot-unit=<head>]... [--hot-all] [--count-units[=loops]] "
                    "[--swap-census] [--swap-sites[=lazy]] [--loop-entries] [--lazy-entries] "
                    "[--profile[=lower]]\n";
    return 2;
}

/// Returns the number of import copies in the module `unit`, which are its `available_externally` functions.
uint64_t importCopies(mlir::ModuleOp unit) {
    uint64_t n = 0;
    for (auto f : unit.getOps<mlir::LLVM::LLVMFuncOp>())
        n += f.getLinkage() == mlir::LLVM::Linkage::AvailableExternally;
    return n;
}

/// The outcome of the work on one unit that was chosen for tier 1, as the `hot:` and `profile:` summary lines count it.
///
/// Work that was not done, or not reached because of a failure, leaves its members at their initial values.
struct HotResult {
    bool lowered = false;   ///< Whether there is a tier-1 object, even one whose calling interface changed.
    bool refused = false;   ///< Whether `hotObjectRefusal` refused the object. False for any other failure.
    bool abiStable = false; ///< `LoweredUnit::abiStable` of the tier-1 object. Means nothing unless `lowered`.
    uint64_t copiesTier0 = 0, copiesTier1 = 0; ///< The import copies in the unit module of each tier.

    // For `--profile`: whether the call sites were numbered, whether the layouts of the two tiers differ, and the
    // counts of the tier-0 layout.
    bool profiled = false, profileDiffers = false;
    uint64_t profileFunctions = 0, profileWords = 0, profileSkipped = 0;

    // For `--profile=lower`: whether the profiled tier-0 object was made, whether it names no profile block although
    // its layout has words, and how many of its sites are lost.
    bool profileLowered = false, profileUnnamed = false;
    uint64_t profileLost = 0;
};

/// Returns `l` in the format of `profile-<k>.txt`, which the file comment gives.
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

/// Writes `bytes` to the file `path`, replacing any contents it had, and returns whether the file could be opened. If
/// not, prints a message on stderr. An error while writing ends the process, because the stream is destroyed with its
/// error set.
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

/// Returns the BLAKE3 hash of the text that `printModuleInFull` gives for `m`.
std::array<uint8_t, 32> printDigest(mlir::ModuleOp m) {
    return llvm::BLAKE3::hash(llvm::arrayRefFromStringRef(eco::printModuleInFull(m)));
}

/// The directory that `--items-dump` names, where `samePrint` writes two texts that differ. Empty for none. Set only
/// while the command line is read.
std::string gItemsDump;
/// The encoding of the module in `--program-items-check`, which `--module-format` sets.
eco::jit::ProgramModuleFormat gModuleFormat = eco::jit::ProgramModuleFormat::Bytecode;
/// The flag that makes `samePrint` write to `gItemsDump` at most once, whichever thread is first to find a difference.
std::once_flag gItemsDumped;

/// Returns whether `printModuleInFull` gives the same text for `a`, the fresh module, and `b`, the loaded one, which the message calls the first and the second.
///
/// If not, sets `why` to a message with `what`, the number of the first line that differs and that line in both texts,
/// each cut to 400 characters. The first call that finds a difference also writes both texts to `gItemsDump`, if that
/// is set. If the texts are the same, `why` is left alone. Several threads may call this at once with different
/// modules.
bool samePrint(mlir::ModuleOp a, mlir::ModuleOp b, const std::string &what, std::string &why) {
    const std::string x = eco::printModuleInFull(a), y = eco::printModuleInFull(b);
    if (x == y)
        return true;
    if (!gItemsDump.empty())
        std::call_once(gItemsDumped, [&] {
            writeFile(gItemsDump + "/fresh.mlir", x);
            writeFile(gItemsDump + "/loaded.mlir", y);
        });
    why = eco::firstDifference(x, y, what);
    return false;
}

/// Returns the time since `t0` in milliseconds.
double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

/// Creates an MLIR context into which the program can be loaded a second time. As in the JIT's loader, it has eco's
/// dialects, allows unregistered ones, and has the translations to LLVM IR that units need.
std::unique_ptr<mlir::MLIRContext> loaderContext() {
    mlir::DialectRegistry registry;
    eco::registerRequiredDialects(registry);
    auto ctx = std::make_unique<mlir::MLIRContext>(registry);
    eco::loadRequiredDialects(*ctx);
    ctx->allowUnregisteredDialects();
    eco::registerSplitTranslations(*ctx);
    return ctx;
}

/// Calls `fn` once for each number from 0 to `n - 1`, on 8 threads, and returns whether every call returned true.
///
/// `fn` runs on several threads at once. It gets the number and a string of its own, in which it leaves a message if it
/// returns false. A failure does not stop the other calls. If any call fails, `firstWhy` receives the message of the
/// failed call with the lowest number. Otherwise it is left alone.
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

/// Carries out `--program-items-check`, as the file comment describes it, on the prepared `module` with its `plan`, its
/// split facts `facts` and those of the tier-1 level, `tierFacts`. The two sets of facts may be one object.
///
/// Prints the results on stdout and returns the exit status: 0 if the loaded program is equivalent, or 1 after the
/// first failure. With `twice`, reads the file `input` again and runs the pipeline on it a second time. A failure to do
/// that returns 1, but a different result does not.
int programItemsCheck(const std::string &input, mlir::ModuleOp module, const eco::UnitPlan &plan,
                      const eco::SplitFacts &facts, const eco::SplitFacts &tierFacts, bool twice) {
    using Clock = std::chrono::steady_clock;
    auto fail = [](const std::string &why) {
        llvm::outs() << "program-items: " << why << "\n";
        return 1;
    };
    const std::vector<std::string> externs = eco::externalDeclarationNames(module, /*parallel=*/false, nullptr);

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
    if (eco::externalDeclarationNames(lm, /*parallel=*/false, nullptr) != externs)
        return fail("the loaded module's external names differ");
    // The lists so far come from the serial walk. The parallel one must give the same, on both modules.
    if (eco::externalDeclarationNames(module, /*parallel=*/true, nullptr) != externs ||
        eco::externalDeclarationNames(lm, /*parallel=*/true, nullptr) != externs)
        return fail("the parallel walk's external names differ from the serial walk's");

    // The first pass builds the unit modules with the facts of tier 0, the second with those of tier 1.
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
    // Facts can also be decoded before their module is there, and then give the number of slices and the names that
    // each slice exports. Both are compared with what the module gives, and then the facts are bound to the loaded
    // module.
    {
        auto unbound = eco::decodeSplitFactsUnbound(lm.getContext(), factsBytes);
        if (!unbound)
            return fail("unbound facts: " + llvm::toString(unbound.takeError()));
        if (eco::dataSliceCount(eco::splitFactsGlobalDefinitions(**unbound), per) != slices)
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
        auto m2 = eco::loadProgramModule(sm, c2.get());
        if (!m2 || mlir::failed(mlir::verify(*m2)) ||
            mlir::failed(eco::runEcoToLLVMPipeline(*m2, eco::closedWorldPipelineOptions(), nullptr)))
            return fail("the second pipeline run failed");
        eco::prepareSplitSource(*m2);
        const bool same = printDigest(module) == printDigest(*m2);
        llvm::outs() << "program-items: pipeline twice: " << (same ? "identical" : "differs") << "\n";
    }
    return 0;
}

/// The files of `--split-warm`, in order, and the number of `--split-drop`, or 0. Set only while the command line is read.
std::vector<std::string> gSplitWarm;
unsigned gSplitDrop = 0;

/// A store of lowered fragments in memory.
class MemoryPartStore : public eco::PartStore {
public:
    std::unique_ptr<llvm::MemoryBuffer> load(eco::PartEntry kind, const eco::PartKey &key) override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find({kind, key});
        return it == entries_.end() ? nullptr : llvm::MemoryBuffer::getMemBufferCopy(it->second);
    }
    void store(eco::PartEntry kind, const eco::PartKey &key, std::string bytes) override {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_[{kind, key}] = std::move(bytes);
    }
    /// Removes about one in `n` of the entries, chosen by their keys, or none if `n` is 0.
    void drop(unsigned n) {
        for (auto it = entries_.begin(); n && it != entries_.end();)
            it = it->first.second[0] % n == 0 ? entries_.erase(it) : std::next(it);
    }
    /// Returns the size of all the entries together.
    size_t bytes() const {
        size_t sum = 0;
        for (const auto &e : entries_)
            sum += e.second.size();
        return sum;
    }

private:
    std::mutex mutex_;   ///< Guards `entries_` while fragments are lowered.
    std::map<std::pair<eco::PartEntry, eco::PartKey>, std::string> entries_;
};

/// Carries out `--split-check`, as the file comment describes it, on the prepared `module`, for the unit cap `unitMaxOps`
/// and the settings `fp` and `tp` of the two levels. `bundle` is the program as a bundle, and `input` the file it was read
/// from. With `shattered`, `bundle` was made by `bundleOfOperations`, and so are those of the earlier programs.
///
/// Returns the exit status.
int splitCheck(const std::string &input, llvm::StringRef bundle, mlir::ModuleOp module, bool shattered, uint64_t unitMaxOps,
               const eco::SplitFactsParams &fp, const eco::SplitFactsParams &tp) {
    auto fail = [&](llvm::Error e) {
        llvm::outs() << "split-check: " << llvm::toString(std::move(e)) << "\n";
        return 1;
    };
    eco::PartsStats st;
    MemoryPartStore store;
    for (const std::string &file : gSplitWarm) {
        auto earlier = llvm::MemoryBuffer::getFile(file);
        if (!earlier)
            return fail(llvm::createStringError("cannot read " + file));
        // In a context of its own, as an earlier run would.
        std::unique_ptr<mlir::MLIRContext> c = loaderContext();
        std::string own = file == input ? bundle.str() : (*earlier)->getBuffer().str();
        if (shattered && file != input) {
            llvm::SourceMgr sm;
            sm.AddNewSourceBuffer(std::move(*earlier), llvm::SMLoc());
            auto m = eco::loadProgramModule(sm, mlir::ParserConfig(c.get()));
            if (!m)
                return fail(llvm::createStringError("cannot parse " + file));
            own = eco::bundleOfOperations(*m);
        }
        auto done = eco::lowerProgramInParts(own, *c, &store);
        if (!done)
            return fail(done.takeError());
    }
    store.drop(gSplitDrop);
    auto scan = std::make_shared<eco::symscan::ProgramScan>();
    auto parts = eco::lowerProgramInParts(bundle, *module.getContext(), gSplitWarm.empty() ? nullptr : &store, &st, scan);
    if (!parts)
        return fail(parts.takeError());
    if (!gSplitWarm.empty())
        llvm::outs() << "split-check: found symbols " << st.symbolHits << ", facts " << st.factHits << ", lowered "
                     << st.loweredHits << "; parsed " << st.parsed << "; the store holds " << store.bytes() << " bytes\n";
    llvm::outs() << "split-check: " << st.parts << " parts, " << st.rerun << " lowered twice, " << st.duplicates
                 << " equal copies, " << st.interfaceBytes << " interface bytes; seconds: parse "
                 << llvm::format("%.2f, early %.2f, exchange %.2f, late %.2f, splice %.2f, link %.2f, program %.2f\n",
                                 st.parse, st.early, st.exchange, st.late, st.splice, st.link, st.program);
    mlir::ModuleOp other = **parts;
    eco::prepareSplitSource(other, scan.get());
    auto result = eco::comparePrograms(
        module, other, unitMaxOps, {fp, tp}, eco::jit::kJITLinkDataSliceGlobals,
        [](const std::string &what) { llvm::outs() << "split-check: " << what << "\n"; },
        [](const std::string &x, const std::string &y) {
            if (!gItemsDump.empty())
                std::call_once(gItemsDumped, [&] {
                    writeFile(gItemsDump + "/fresh.mlir", x);
                    writeFile(gItemsDump + "/loaded.mlir", y);
                });
        },
        scan.get());
    if (!result)
        return fail(result.takeError());
    if (scan->bodies && !scan->bodies->ensureAll())
        return fail(llvm::createStringError("the body of a function cannot be read"));
    // The scans that came with the parts, against new ones.
    const eco::symscan::ProgramScan fresh = eco::symscan::scanProgram(other);
    // The passes over the whole program add module flags, which refer to nothing.
    auto referring = [](const eco::symscan::ProgramScan &p) {
        std::vector<eco::symscan::SymbolScan> out;
        for (const eco::symscan::SymbolScan &s : p.others)
            if (!s.refs.empty())
                out.push_back(s);
        return out;
    };
    // The calls of outside functions have been made compact since the scan was made, and a new scan does not see them as
    // calls. What else it says of a function must be the same, but for the bytes that it allocates, which are counted at
    // such calls. The capacity stamps come from those, and the comparison above covers them.
    auto sameButCompact = [&](const eco::symscan::SymbolScan &a, const eco::symscan::SymbolScan &b) {
        auto calls = [&](const eco::symscan::SymbolScan &s) {
            std::vector<std::pair<llvm::StringRef, uint8_t>> out;
            for (const eco::symscan::Call &c : s.calls) {
                if (c.name == eco::symscan::kNoName) {
                    out.push_back({"", c.bits});
                    continue;
                }
                const eco::symscan::SymbolScan *callee = fresh.find(s.names[c.name]);
                if ((callee && callee->defined) || !(c.bits & eco::symscan::CallHasCallee))
                    out.push_back({s.names[c.name].getValue(), c.bits});
            }
            return out;
        };
        auto refs = [&](const eco::symscan::SymbolScan &s) {
            std::map<llvm::StringRef, int> out;
            for (const eco::symscan::Ref &r : s.refs) {
                const eco::symscan::SymbolScan *target = fresh.find(s.names[r.name]);
                out[s.names[r.name].getValue()] = target && target->defined ? r.bits : -1;
            }
            return out;
        };
        return a.defined == b.defined && a.ops == b.ops && a.instructions == b.instructions &&
               a.inlineAsm == b.inlineAsm && a.otherCalls == b.otherCalls && a.abiReason == b.abiReason &&
               calls(a) == calls(b) && refs(a) == refs(b);
    };
    const auto newOthers = referring(fresh), keptOthers = referring(*scan);
    unsigned scanDifferences = !std::equal(newOthers.begin(), newOthers.end(), keptOthers.begin(), keptOthers.end(), sameButCompact);
    for (auto &s : fresh.symbols) {
        const eco::symscan::SymbolScan *kept = scan->find(s.first);
        if (kept && sameButCompact(*kept, s.second))
            continue;
        if (++scanDifferences <= 5)
            llvm::outs() << "split-check: another scan of " << s.first.getValue() << "\n";
    }
    if (scanDifferences) {
        llvm::outs() << "split-check: " << scanDifferences << " scans differ\n";
        return 1;
    }
    if (result->movedFunctions)
        llvm::outs() << "split-check: note: " << result->movedFunctions << " functions have another index\n";
    if (result->differences) {
        llvm::outs() << "split-check: " << result->differences << " differences\n";
        return 1;
    }
    llvm::outs() << "split-check: identical (" << result->units << " units at both levels, " << result->dataSlices
                 << " data slices)\n";
    return 0;
}

} // namespace

/// Runs the tool as the file comment describes, and returns the exit status.
///
/// A wrong option or a failure of the preparation ends the run at once. When objects are written, a failure in one
/// unit is reported on stderr and the other units are still lowered. The exception is a loop entry of
/// `--lazy-entries` that fails to lower, which is reported only in `entries.txt` and in the counts on stdout. A
/// difference between the digests of a loop entry is a failure that shows only in a count on stdout.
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
    bool swapCensus = false, swapSites = false, loopEntries = false;
    bool lazySites = false, lazyEntries = false;
    bool profile = false;
    bool profileLower = false;
    unsigned dataSlicesCheck = 0;   // The global definitions per slice, or 0 when the check is not asked for.
    bool programItems = false, twice = false, split = false, shattered = false;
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
        } else if (a == "--split-check") {
            split = true;
        } else if (a.consume_front("--split-warm=")) {
            gSplitWarm.push_back(a.str());
        } else if (a.consume_front("--split-drop=")) {
            if (a.getAsInteger(10, gSplitDrop))
                return usage();
        } else if (a == "--split-check=shatter") {
            split = shattered = true;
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
            // The value of `eco::jit::kJITLinkDataSliceGlobals`, written out here.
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
    if (input.empty() || (out.empty() && !dataSlicesCheck && !programItems && !split) || !haveLevel)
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
    // The program as `--split-check` lowers it in parts. Taken now, because the pipeline changes the module.
    std::string bundle;
    if (split)
        bundle = shattered ? eco::bundleOfOperations(*module) : sm.getMemoryBuffer(sm.getMainFileID())->getBuffer().str();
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
    // The split facts of `kTierUpLevel`, built only if a unit was chosen or the program items are to be checked. When
    // that level has the same settings as `-O<l>`, they would equal `facts`, which then serve for both.
    std::unique_ptr<eco::SplitFacts> ownTierFacts;
    const eco::SplitFacts *tierFacts = facts->get();
    const eco::SplitFactsParams tp = eco::splitFactsParamsForLevel(eco::jit::kTierUpLevel);
    if (!hotUnits.empty() || programItems || split) {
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
    if (split)
        return splitCheck(input, bundle, *module, shattered, plan->maxOps, fp, tp);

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
                const unsigned oracle = eco::dataSliceCount(defined, dataSlicesCheck);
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

    std::atomic<int> failures{0};
    std::atomic<uint64_t> sited{0}, siteCount{0}, entryCount{0};
    std::atomic<uint64_t> counted{0};
    std::mutex errMutex;   // Held while `report` writes to stderr.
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
    std::vector<std::string> entryRows(hotList.size());   // The rows of entries.txt, by position in `hotList`.
    // The digest of each loop by the name of its loop entry: as the tier-0 object with lazy sites has it, and as the
    // object of the entry has it. `digestMutex` guards both maps while the pool runs.
    std::mutex digestMutex;
    std::map<std::string, std::string> siteDigestOf, entryDigestOf;
    std::atomic<uint64_t> entriesLowered{0}, entriesFailed{0}, entriesRefused{0};
    {
        llvm::DefaultThreadPool pool;
        // Each job writes its own files and its own elements of `hotResults` and `entryRows`. Anything else that the
        // jobs write is atomic or guarded by a mutex, and the module, the plan and the facts are only read.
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
                // Writes hot-<k>.txt. Each way out of the job calls it once, as the last step.
                auto finish = [&] {
                    os << "import_copies_tier0 " << r.copiesTier0 << "\n"
                       << "import_copies_tier1 " << r.copiesTier1 << "\n";
                    if (!writeFile(out + "/hot-" + std::to_string(u) + ".txt", text))
                        ++failures;
                };
                // Ends the job with a `failed` line, after reporting and counting the failure.
                auto failed = [&](llvm::Error err) {
                    const std::string why = llvm::toString(std::move(err));
                    os << "failed " << why << "\n";
                    report(what, llvm::createStringError(why));
                    finish();
                };
                // Not lowered. It serves to count the import copies and to number the call sites.
                auto base = eco::buildUnitModuleFor(*module, **facts, *plan, u);
                if (!base)
                    return failed(base.takeError());
                r.copiesTier0 = importCopies(**base);
                auto tier = eco::buildUnitModuleFor(*module, *tierFacts, *plan, u);
                if (!tier)
                    return failed(tier.takeError());
                r.copiesTier1 = importCopies(**tier);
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
                        // The forms that `eco-run` gives the tier-0 objects of eligible units by default, when it
                        // tiers from base level 0. They are repeated here and do not follow the defaults in
                        // EcoTiering.h by themselves.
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
                // The names of the loop entries to lower: those of the loops that the census admits.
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
                    // The text that `lowerUnitModule` puts before the reason when it refuses a tier-1 object.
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
