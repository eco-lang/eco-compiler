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
                    "[--unit-max-ops=<n>] [--units=<k,...>] [--jit-inline-tls]\n";
    return 2;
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
    for (int i = 1; i < argc; ++i) {
        llvm::StringRef a(argv[i]);
        if (a.size() == 3 && a.starts_with("-O") && a[2] >= '0' && a[2] <= '3') {
            level = (unsigned)(a[2] - '0');
            haveLevel = true;
        } else if (a == "--jit-inline-tls") {
            jitInlineTls = true;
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
    eco::SplitFactsParams fp = eco::splitFactsParamsForLevel(level);
    auto facts = eco::buildSplitFacts(*module, fp.imports, fp.leafMaxOps, fp.soloThreshold);
    if (!facts) {
        llvm::errs() << "eco-native-lower-check: " << llvm::toString(facts.takeError()) << "\n";
        return 1;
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
    {
        llvm::DefaultThreadPool pool;
        for (uint32_t u : units)
            pool.async([&, u] {
                auto m = eco::buildUnitModuleFor(*module, **facts, *plan, u);
                if (!m) {
                    report("unit " + std::to_string(u), m.takeError());
                    return;
                }
                auto lowered =
                    eco::lowerUnitModule(**m, eco::unitRequestFor(*plan, u, lowering));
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
    return failures ? 1 : 0;
}
