//===- EcoJvmDriver.cpp - eco MLIR file -> runnable jar ---------------------===//
//
// See EcoJvmDriver.h. This is the body eco-jvmc.cpp's main had before the
// in-process driver needed it too (plans/jvm-phase2-08-driver.md item 3).
//
//===----------------------------------------------------------------------===//

#include "EcoJvmDriver.h"

#include "JarWriter.h"
#include "JvmLowering.h"

#include "EcoDialect.h"
#include "EcoOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Support/FileUtilities.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <memory>
#include <optional>

namespace eco::jvm {

namespace {

constexpr const char *ManifestName = "META-INF/MANIFEST.MF";

// Copies the entries of the stored jar `runtime_jar` into `jar` (E10). Directory entries and the
// runtime's manifest are dropped; any other name the program already has is an error.
Status bundleRuntime(JarWriter &jar, const std::string &runtime_jar) {
    Result<std::vector<JarEntry>> entries = readStoredJar(runtime_jar);
    if (!entries) {
        return Error{"cannot bundle the runtime: " + entries.error().message};
    }
    for (JarEntry &e : *entries) {
        if (e.path.empty() || e.path.back() == '/' || e.path == ManifestName) {
            continue;
        }
        std::string name = e.path;
        if (Status s = jar.addEntry(name, std::move(e.data)); !s) {
            return Error{"cannot bundle the runtime: " + runtime_jar + " entry " + name + ": " + s.error().message};
        }
    }
    return Status();
}

} // namespace

bool lowerFileToJar(const JarJob &job, JarJobReport &report) {
    auto fail = [&](const std::string &msg) {
        report.errors.push_back(msg);
        return false;
    };
    if (job.output.empty() && job.classes_dir.empty()) {
        return fail("no output: give -o <out.jar> or --classes-dir <dir>");
    }

    mlir::MLIRContext context;
    context.getOrLoadDialect<eco::EcoDialect>();
    context.getOrLoadDialect<mlir::func::FuncDialect>();
    context.getOrLoadDialect<mlir::arith::ArithDialect>();
    context.getOrLoadDialect<mlir::scf::SCFDialect>();

    std::string err;
    auto file = mlir::openInputFile(job.input, &err);
    if (!file) {
        return fail(err);
    }
    llvm::SourceMgr source_mgr;
    source_mgr.AddNewSourceBuffer(std::move(file), llvm::SMLoc());

    // Parse and verifier diagnostics go to stderr through the default handler, unless the caller
    // collects them (the in-process driver hands them to the Elm Task).
    std::vector<std::string> diagnostics;
    std::optional<mlir::ScopedDiagnosticHandler> capture;
    if (job.capture_diagnostics) {
        capture.emplace(&context, [&](mlir::Diagnostic &d) {
            std::string text;
            llvm::raw_string_ostream os(text);
            os << d.getLocation() << ": " << d;
            diagnostics.push_back(os.str());
            return mlir::success();
        });
    }
    mlir::ParserConfig config(&context, /*verifyAfterParse=*/true);
    mlir::OwningOpRef<mlir::ModuleOp> module = mlir::parseSourceFile<mlir::ModuleOp>(source_mgr, config);
    if (!module) {
        report.errors.insert(report.errors.end(), diagnostics.begin(), diagnostics.end());
        return fail("failed to parse " + job.input);
    }

    std::string mc = job.main_class;
    std::replace(mc.begin(), mc.end(), '.', '/');
    JvmLowerOptions opts;
    opts.main_class = mc;
    JvmProgram prog;
    std::vector<std::string> errors;
    bool ok = lowerModule(*module, opts, prog, errors);
    report.warnings = prog.warnings;
    if (!ok) {
        report.errors.insert(report.errors.end(), errors.begin(), errors.end());
        if (report.errors.empty()) {
            report.errors.push_back("lowering failed");
        }
        return false;
    }

    if (job.method_stats) {
        std::vector<MethodSize> m = prog.methods;
        std::stable_sort(m.begin(), m.end(), [](auto &a, auto &b) { return a.code_length > b.code_length; });
        report.stats.push_back(std::to_string(prog.classes.size()) + " classes, " + std::to_string(prog.methods.size()) +
                               " functions");
        for (size_t i = 0; i < m.size() && i < 5; ++i) {
            report.stats.push_back("method " + m[i].method + " (@" + m[i].function +
                                   "): " + std::to_string(m[i].code_length) + " bytes");
        }
    }

    JarWriter jar;
    jar.setMainClass(mc);
    if (!job.class_path.empty()) {
        jar.setClassPath(job.class_path);
    }
    jar.setManifestAttribute("Enable-Native-Access", "ALL-UNNAMED");
    for (auto &[name, bytes] : prog.classes) {
        if (Status s = jar.addClass(name, bytes); !s) {
            return fail(s.error().message);
        }
    }
    if (!job.bundle_runtime.empty()) {
        if (Status s = bundleRuntime(jar, job.bundle_runtime); !s) {
            return fail(s.error().message);
        }
    }
    if (!job.emit_map.empty()) {
        std::vector<u8> bytes(prog.symbol_map.begin(), prog.symbol_map.end());
        if (Status s = writeFileAtomically(job.emit_map, bytes); !s) {
            return fail(s.error().message);
        }
    }
    if (!job.classes_dir.empty()) {
        if (Status s = jar.writeToDirectory(job.classes_dir); !s) {
            return fail(s.error().message);
        }
    }
    if (!job.output.empty()) {
        if (Status s = jar.writeFile(job.output); !s) {
            return fail(s.error().message);
        }
    }
    return true;
}

} // namespace eco::jvm
