//===- EcoJvmDriver.cpp - eco MLIR file -> runnable jar ---------------------===//
//
// See EcoJvmDriver.h. This is the body eco-jvmc.cpp's main had before the
// in-process driver needed it too (plans/jvm-phase2-08-driver.md item 3).
//
//===----------------------------------------------------------------------===//

#include "EcoJvmDriver.h"

#include <cstdlib>
#include <fstream>

#include "JarWriter.h"
#include "EcoToJvmFunction.h"
#include "JvmConversion.h"
#include "dialect/JvmDialect.h"
#include "dialect/JvmEmitter.h"
#include "dialect/JvmPeephole.h"
#include "dialect/JvmStackify.h"

#include "../dialect/EcoDialect.h"
#include "../dialect/EcoOps.h"
#include "../dialect/EcoTypeKeys.h"
#include "../EcoProgramModule.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/ThreadPool.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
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

// The resource name of the kernel twin table inside a runtime jar.
constexpr const char *TwinsResource = "META-INF/eco/kernel-twins.tsv";

// Loads the kernel twin table of `job` (closures-and-calls.md §14.4): from --kernel-twins (a TSV, or a jar with
// the resource), else from the bundled runtime jar when it holds the resource; nullptr when none.
Result<std::shared_ptr<const ir::KernelTwinTable>> loadTwins(const JarJob &job) {
    std::string src = job.kernel_twins;
    if (src == "none") {
        return std::shared_ptr<const ir::KernelTwinTable>();
    }
    if (src.empty()) {
        if (job.bundle_runtime.empty()) {
            return std::shared_ptr<const ir::KernelTwinTable>();
        }
        src = job.bundle_runtime;
    }
    std::string text;
    if (llvm::StringRef(src).ends_with(".jar")) {
        Result<std::vector<JarEntry>> entries = readStoredJar(src);
        if (!entries) {
            return Error{"kernel twins: " + entries.error().message};
        }
        bool found = false;
        for (JarEntry &e : *entries) {
            if (e.path == TwinsResource) {
                text.assign(e.data.begin(), e.data.end());
                found = true;
            }
        }
        if (!found) {
            // A runtime without twins (built before them): no twins, as for the bundled runtime.
            return std::shared_ptr<const ir::KernelTwinTable>();
        }
    } else {
        auto buf = llvm::MemoryBuffer::getFile(src);
        if (!buf) {
            return Error{"kernel twins: cannot read " + src + ": " + buf.getError().message()};
        }
        text = (*buf)->getBuffer().str();
    }
    auto table = std::make_shared<ir::KernelTwinTable>();
    std::string err;
    if (!table->parse(text, err)) {
        return Error{src + ": " + err};
    }
    return std::shared_ptr<const ir::KernelTwinTable>(table);
}

// Writes `module` as MLIR text to `path` ("" or "-": stdout).
Status printModule(mlir::ModuleOp module, const std::string &path) {
    if (path.empty() || path == "-") {
        module->print(llvm::outs());
        llvm::outs() << "\n";
        return Status();
    }
    std::string err;
    auto out = mlir::openOutputFile(path, &err);
    if (!out) {
        return Error{err};
    }
    module->print(out->os());
    out->os() << "\n";
    out->keep();
    return Status();
}

} // namespace

bool lowerFileToJar(const JarJob &job, JarJobReport &report) {
    auto fail = [&](const std::string &msg) {
        report.errors.push_back(msg);
        return false;
    };
    bool emit_eco = job.emit == "eco-mlir";
    bool emit_mlir = job.emit == "jvm-mlir" || job.emit == "jvm-stack-mlir";
    if (!emit_mlir && !emit_eco && job.emit != "jar" && job.emit != "classes") {
        return fail("--emit must be jar, classes, eco-mlir, jvm-mlir or jvm-stack-mlir");
    }
    if (!emit_mlir && !emit_eco && job.output.empty() && job.classes_dir.empty()) {
        return fail("no output: give -o <out.jar> or --classes-dir <dir>");
    }

    mlir::MLIRContext context;
    context.getOrLoadDialect<eco::EcoDialect>();
    context.getOrLoadDialect<mlir::func::FuncDialect>();
    context.getOrLoadDialect<mlir::arith::ArithDialect>();
    context.getOrLoadDialect<mlir::scf::SCFDialect>();
    context.getOrLoadDialect<ir::JvmDialect>();

    std::string err;
    auto file = mlir::openInputFile(job.input, &err);
    if (!file) {
        return fail(err);
    }
    llvm::SourceMgr source_mgr;
    source_mgr.AddNewSourceBuffer(std::move(file), llvm::SMLoc());

    // Parse and verifier diagnostics go to stderr through the default handler, unless the caller
    // collects them (the in-process driver hands them to the Elm Task).
    // (The per-class workers below may report concurrently.)
    std::vector<std::string> diagnostics;
    std::mutex diagnostics_mutex;
    std::optional<mlir::ScopedDiagnosticHandler> capture;
    if (job.capture_diagnostics) {
        capture.emplace(&context, [&](mlir::Diagnostic &d) {
            std::string text;
            llvm::raw_string_ostream os(text);
            os << d.getLocation() << ": " << d;
            std::lock_guard<std::mutex> lock(diagnostics_mutex);
            diagnostics.push_back(os.str());
            return mlir::success();
        });
    }
    mlir::ParserConfig config(&context, /*verifyAfterParse=*/true);
    mlir::OwningOpRef<mlir::ModuleOp> module = eco::loadProgramModule(source_mgr, config);
    if (!module) {
        report.errors.insert(report.errors.end(), diagnostics.begin(), diagnostics.end());
        return fail("failed to parse " + job.input);
    }

    std::string mc = job.main_class;
    std::replace(mc.begin(), mc.end(), '.', '/');

    // The pipeline (README.md, "Pipeline"): convert-eco-to-jvm (eco input only), then per class
    // jvm-peephole, jvm-stackify, verification and the emitter. For a jar, each class goes on as soon
    // as the conversion finishes it: it is taken out of the module and handed to a worker of a
    // thread pool, which runs the per-class passes, verifies, emits and erases it, so the
    // whole jvm module never exists at once (only the eco module and the classes in flight).
    bool eco_input = module->getOps<ir::ClassOp>().empty();
    if (!eco_input) {
        for (mlir::Operation &op : module->getBody()->getOperations()) {
            if (!mlir::isa<ir::ClassOp>(op)) {
                return fail("a jvm-dialect module holds only jvm.class ops at the top level, not '" +
                            op.getName().getStringRef().str() + "'");
            }
        }
        if (!job.emit_map.empty()) {
            return fail("--emit-map needs an eco-dialect input");
        }
        if (auto main = (*module)->getAttrOfType<mlir::StringAttr>("jvm.main_class")) {
            mc = main.getValue().str();
        }
    }
    using Clock = std::chrono::steady_clock;
    auto secs = [](Clock::time_point t0) { return std::chrono::duration<double>(Clock::now() - t0).count(); };

    Result<std::shared_ptr<const ir::KernelTwinTable>> twins = loadTwins(job);
    if (!twins) {
        return fail(twins.error().message);
    }
    // The per-class passes, on one jvm.class (SSA form in, stack form out).
    auto classPasses = [&](mlir::OpPassManager &pm) {
        pm.addPass(ir::createJvmPeepholePass(*twins));
        if (job.emit != "jvm-mlir") {
            pm.addPass(ir::createJvmStackifyPass());
        }
    };

    // Eco-level rewrites before the conversion: H9 uncons fusion and tuple scrutinee forwarding
    // (EcoToJvmUncons.cpp).
    if (eco_input) {
        // First: type descriptors to the dense table with compile-time ranks (CGEN_109; the jar has no per-unit
        // caching, so ranks cost no locality), then stable type keys to type-table indices (CGEN_099), before
        // every reader of type ids (eq$<id>, the type-table payload, eco.dbg; JVM_EQ_002, JVM_DBG_001) and before
        // the rewrites below. A module holds one form or the other.
        if (mlir::failed(eco::lowerTypeDescsToTable(*module))) {
            report.errors.insert(report.errors.end(), diagnostics.begin(), diagnostics.end());
            return fail("type descriptor lowering failed for " + job.input);
        }
        if (mlir::failed(eco::densifyTypeIds(*module))) {
            report.errors.insert(report.errors.end(), diagnostics.begin(), diagnostics.end());
            return fail("type key densification failed for " + job.input);
        }
        fuseUncons(*module);
        forwardTupleProjections(*module);
    }
    if (emit_eco) {
        // The eco module as the conversion will see it (after the rewrites above).
        std::string text;
        llvm::raw_string_ostream os(text);
        module->print(os);
        os.flush();
        if (job.output.empty() || job.output == "-") {
            llvm::outs() << text;
            return true;
        }
        std::ofstream out(job.output, std::ios::binary);
        out << text;
        return out.good() || fail("cannot write " + job.output);
    }
    ConvertOptions convertOptions;
    convertOptions.main_class = mc;
    if (job.literal_split_bytes > 0) {
        convertOptions.literal_split_bytes = job.literal_split_bytes;
    }
    convertOptions.arm_budget = job.arm_budget;
    ConversionResult cr;
    if (emit_mlir) {
        // The whole module, printed: no streaming.
        mlir::PassManager pm(&context);
        ConvertOptions opts = convertOptions;
        if (eco_input) {
            pm.addPass(createEcoToJvmPass(opts, &cr));
        }
        classPasses(pm);
        mlir::LogicalResult r = pm.run(*module);
        report.warnings = cr.program.warnings;
        if (mlir::failed(r)) {
            report.errors.insert(report.errors.end(), cr.errors.begin(), cr.errors.end());
            report.errors.insert(report.errors.end(), diagnostics.begin(), diagnostics.end());
            return fail(eco_input ? "the eco -> jvm conversion failed" : "the jvm pipeline failed");
        }
        if (Status s = printModule(*module, job.output); !s) {
            return fail(s.error().message);
        }
        if (!job.emit_map.empty()) {
            std::vector<u8> bytes(cr.program.symbol_map.begin(), cr.program.symbol_map.end());
            if (Status s = writeFileAtomically(job.emit_map, bytes); !s) {
                return fail(s.error().message);
            }
        }
        return true;
    }

    // One class: its slot in the jar order, its result, and where its time went.
    struct ClassResult {
        std::optional<ir::EmittedClass> emitted;
        std::string error;
    };
    std::mutex times_mutex;
    double t_peep_stack = 0, t_verify = 0, t_emit = 0;
    // The class tasks run on a pool of their own, not the context's: a task waiting on a nested
    // parallel loop (the verifier's) may run other tasks of its pool meanwhile, which would nest
    // whole classes inside each other. Without multithreading each class is processed at hand-off.
    bool threaded = context.isMultithreadingEnabled();
    std::optional<llvm::StdThreadPool> class_pool;
    std::optional<llvm::ThreadPoolTaskGroup> tasks;
    if (threaded) {
        class_pool.emplace(llvm::hardware_concurrency());
        tasks.emplace(*class_pool);
    }
    std::deque<ClassResult> slots;     // Stable addresses for the workers.
    auto processClass = [&](mlir::Operation *op, ClassResult &res) {
        ir::ClassOp cls = mlir::cast<ir::ClassOp>(op);
        auto t0 = Clock::now();
        mlir::PassManager pm(&context, ir::ClassOp::getOperationName());
        pm.enableVerifier(false);
        classPasses(pm);
        bool ok = mlir::succeeded(pm.run(cls));
        double d_pass = secs(t0);
        auto t1 = Clock::now();
        // The class op, then each member on this thread: mlir::verify of the whole class would hand its
        // isolated methods to the context's thread pool, which for the many small closure classes costs
        // far more in scheduling than the verification itself.
        auto verifyClass = [&]() {
            if (mlir::failed(mlir::verify(cls, /*verifyRecursively=*/false))) {
                return false;
            }
            for (mlir::Operation &member : cls.getMembers()) {
                if (mlir::failed(mlir::verify(&member))) {
                    return false;
                }
            }
            return true;
        };
        if (ok && !verifyClass()) {
            res.error = "class " + cls.getSymName().str() + " does not verify after jvm-stackify";
            ok = false;
        }
        double d_verify = secs(t1);
        auto t2 = Clock::now();
        if (ok) {
            Result<ir::EmittedClass> c = ir::emitClass(cls);
            if (c) {
                res.emitted = std::move(*c);
            } else {
                res.error = "class " + cls.getSymName().str() + ": " + c.error().message;
            }
        } else if (res.error.empty()) {
            res.error = "class " + cls.getSymName().str() + ": the per-class passes failed";
        }
        double d_emit = secs(t2);
        op->erase();
        std::lock_guard<std::mutex> lock(times_mutex);
        t_peep_stack += d_pass;
        t_verify += d_verify;
        t_emit += d_emit;
    };
    auto handOff = [&](mlir::Operation *op) {
        op->remove();
        ClassResult &res = slots.emplace_back();
        if (threaded) {
            tasks->async([&processClass, op, &res] { processClass(op, res); });
        } else {
            processClass(op, res);
        }
    };

    auto t_all = Clock::now();
    if (eco_input) {
        mlir::PassManager pm(&context);
        ConvertOptions opts = convertOptions;
        pm.addPass(createEcoToJvmPass(opts, &cr, handOff));
        mlir::LogicalResult r = pm.run(*module);
        report.warnings = cr.program.warnings;
        if (mlir::failed(r)) {
            if (threaded) {
                tasks->wait();
            }
            report.errors.insert(report.errors.end(), cr.errors.begin(), cr.errors.end());
            report.errors.insert(report.errors.end(), diagnostics.begin(), diagnostics.end());
            return fail("the eco -> jvm conversion failed");
        }
    } else {
        std::vector<mlir::Operation *> classes;
        for (mlir::Operation &op : module->getBody()->getOperations()) {
            classes.push_back(&op);
        }
        for (mlir::Operation *op : classes) {
            handOff(op);
        }
    }
    double t_convert = secs(t_all);
    if (threaded) {
        tasks->wait();
    }
    double t_total = secs(t_all);

    std::vector<std::pair<std::string, std::vector<u8>>> classes;
    struct MethodSize {
        std::string method;
        u32 code_length;
    };
    std::vector<MethodSize> methods;
    for (ClassResult &res : slots) {
        if (!res.error.empty()) {
            report.errors.push_back(res.error);
            continue;
        }
        for (const ir::EmittedMethod &m : res.emitted->methods) {
            methods.push_back(MethodSize{res.emitted->name + "." + m.name, m.code_length});
        }
        classes.emplace_back(res.emitted->name, std::move(res.emitted->bytes));
    }
    if (!report.errors.empty()) {
        report.errors.insert(report.errors.end(), diagnostics.begin(), diagnostics.end());
        return false;
    }

    if (job.method_stats) {
        auto f = [](double d) { return std::to_string(d) + " s"; };
        report.stats.push_back(std::to_string(classes.size()) + " classes, " + std::to_string(methods.size()) +
                               " methods");
        if (!cr.program.closure_stats.empty()) {
            report.stats.push_back(cr.program.closure_stats);
        }
        report.stats.push_back("wall: " + f(t_total) + " (conversion, with emission overlapping: " + f(t_convert) +
                               ")");
        report.stats.push_back("summed over classes on " +
                               std::to_string(threaded ? class_pool->getMaxConcurrency() : 1) +
                               " threads: peephole+stackify " + f(t_peep_stack) + ", verify " + f(t_verify) +
                               ", emit " + f(t_emit));
        std::vector<MethodSize> m = methods;
        std::stable_sort(m.begin(), m.end(), [](auto &a, auto &b) { return a.code_length > b.code_length; });
        for (size_t i = 0; i < m.size() && i < 5; ++i) {
            report.stats.push_back("method " + m[i].method + ": " + std::to_string(m[i].code_length) + " bytes");
        }
    }

    JarWriter jar;
    jar.setMainClass(mc);
    if (!job.class_path.empty()) {
        jar.setClassPath(job.class_path);
    }
    for (auto &[name, bytes] : classes) {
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
        std::vector<u8> bytes(cr.program.symbol_map.begin(), cr.program.symbol_map.end());
        if (Status s = writeFileAtomically(job.emit_map, bytes); !s) {
            return fail(s.error().message);
        }
    }
    if (!job.classes_dir.empty()) {
        if (Status s = jar.writeToDirectory(job.classes_dir); !s) {
            return fail(s.error().message);
        }
    }
    if (!job.output.empty() && job.emit == "classes") {
        if (Status s = jar.writeToDirectory(job.output); !s) {
            return fail(s.error().message);
        }
    } else if (!job.output.empty()) {
        if (Status s = jar.writeFile(job.output); !s) {
            return fail(s.error().message);
        }
    }
    return true;
}

} // namespace eco::jvm
