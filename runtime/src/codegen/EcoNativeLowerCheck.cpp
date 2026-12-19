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
// `--count-units` lowers the tier-0 object of every unit that may tier
// (`eco::jit::tierEligible`: not pinned, at most kTierMaxUnitOps ops) with
// entry counters, `--count-units=loops` with entry and loop counters
// (CGEN_108, plans/eco-run-tiering-06x5-counting-detector.md), as a test
// host's run with a counting detector requests them: `unit-<k>.o` is then the
// counted object, which leaves `__eco_count.<head>` undefined. One more line
// on stdout: `count: units <n> counted <n> form <entries|entries+loops>`.
// Tier-1 objects and the data unit are never counted.
//
// Units are lowered in parallel, as the engine's compile threads would. Two
// runs give byte-identical objects (13's R3).
//
//===----------------------------------------------------------------------===//

#include "EcoBackend.h"
#include "EcoObjectLowering.h"
#include "EcoPipeline.h"
#include "EcoSplit.h"
#include "EcoUnitLowering.h"
#include "EcoUnitPlan.h"
#include "EcoStubBlock.h"
#include "EcoTiering.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"

#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ThreadPool.h"
#include "llvm/Support/raw_ostream.h"

#include <atomic>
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
                    "[--hot-unit=<head>]... [--hot-all] [--count-units[=loops]]\n";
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
};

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
    if (input.empty() || out.empty() || !haveLevel)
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
    auto module = mlir::parseSourceFile<mlir::ModuleOp>(sm, &context);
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
    if (!hotUnits.empty()) {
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

    // The data unit, then the units, in parallel.
    std::atomic<int> failures{0};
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
    {
        llvm::DefaultThreadPool pool;
        // The tier-1 objects: each job writes its own files and its own slot
        // of `hotResults`.
        for (size_t h = 0; h < hotList.size(); ++h)
            pool.async([&, h] {
                const uint32_t u = hotList[h];
                const std::string what = "hot unit " + std::to_string(u);
                HotResult &r = hotResults[h];
                const eco::UnitRequest request = eco::hotUnitRequestFor(*plan, u, lowering);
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
                auto lowered = eco::lowerUnitModule(**tier, request);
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
                auto lowered = eco::lowerUnitModule(**m, request);
                if (!lowered) {
                    report("unit " + std::to_string(u), lowered.takeError());
                    return;
                }
                if (!writeFile(out + "/unit-" + std::to_string(u) + ".o",
                               (*lowered).object->getBuffer()))
                    ++failures;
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
    }
    return failures ? 1 : 0;
}
