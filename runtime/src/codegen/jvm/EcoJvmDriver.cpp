//===- EcoJvmDriver.cpp - eco MLIR file -> runnable jar ---------------------===//
//
// The `jvm` form of a program is large, so when class files are wanted the
// classes need not all exist at once. The conversion runs on the calling thread
// and hands over each class as it finishes it. The hand-off takes the class out
// of the module and gives it to a task of a thread pool, or deals with it at once
// if the MLIR context has multithreading off. Either way the per-class passes are
// run, and the class is verified, encoded and erased. An input in the `jvm`
// dialect is already whole in memory, and its classes are handed over one after
// another.
//
// Each task writes its result to a slot of its own. The slots are in the order of
// the hand-offs, so the errors of classes are reported in that order and not in
// the order in which tasks happen to end. If the conversion fails, they are not
// reported. Collected MLIR diagnostics are not so ordered.
//
// To print MLIR the module must be whole, so nothing is handed over. The passes
// run on the module, or not at all if the `eco` form is wanted.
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

/// The entry name of a jar's manifest. The runtime's is not copied, because the output jar has its own.
constexpr const char *ManifestName = "META-INF/MANIFEST.MF";

/// Adds the entries of the uncompressed jar `runtime_jar` to `jar`, except directories and the manifest.
///
/// Fails if the jar cannot be read or if `JarWriter::addEntry` refuses an entry, as it does one whose name `jar`
/// already has. The entries added before the failure stay in `jar`.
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

/// The entry name of the kernel twin table inside a runtime jar.
constexpr const char *TwinsResource = "META-INF/eco/kernel-twins.tsv";

/// Loads the kernel twin table from the place that `JarJob::kernel_twins` describes. Returns a null pointer if the job
/// is to use no twins, and an error if the file cannot be read or the table is malformed.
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
            // Not an error: without twins, calls keep using the kernel methods that take boxed values.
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

/// Writes `module` as MLIR text to the file `path`, or to standard output if `path` is empty or `-`.
///
/// Returns an error if the file cannot be opened. An error while writing is not returned. After one, the LLVM stream
/// of a file ends the process when it is closed, and for standard output success is returned all the same.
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

    // Class tasks can emit diagnostics from several threads, so a mutex guards the list.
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

    // A module without classes, an empty one included, is taken to be in the eco dialect.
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
    // Adds the passes that turn a class into the form wanted. They run on one class or on a whole module.
    auto classPasses = [&](mlir::OpPassManager &pm) {
        pm.addPass(ir::createJvmPeepholePass(*twins));
        if (job.emit != "jvm-mlir") {
            pm.addPass(ir::createJvmStackifyPass());
        }
    };

    if (eco_input) {
        // Type ids become indices into the type table first, because the conversion reads them as such: in the names
        // of the equality methods, in the type table it writes out and in `eco.dbg`. A step changes nothing in a
        // module that does not use its form of type name, a descriptor or a key.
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

    // What became of one class: the class file if `error` is empty, otherwise the reason there is none.
    struct ClassResult {
        std::optional<ir::EmittedClass> emitted;
        std::string error;
    };
    std::mutex times_mutex; // Guards the three sums below while tasks run.
    double t_peep_stack = 0, t_verify = 0, t_emit = 0;
    // The class tasks have a pool of their own, not the context's. A task that waits for a parallel loop may run other
    // pending tasks of the loop's pool meanwhile, and if those were class tasks, whole classes would be nested inside
    // each other. If the context has multithreading off, each class is processed during its hand-off.
    bool threaded = context.isMultithreadingEnabled();
    std::optional<llvm::StdThreadPool> class_pool;
    std::optional<llvm::ThreadPoolTaskGroup> tasks;
    if (threaded) {
        class_pool.emplace(llvm::hardware_concurrency());
        tasks.emplace(*class_pool);
    }
    std::deque<ClassResult> slots;     // A deque, because tasks hold references to earlier slots while it grows.
    // Turns the detached class `op` into a class file in `res`, or sets the error there, and erases `op`.
    auto processClass = [&](mlir::Operation *op, ClassResult &res) {
        ir::ClassOp cls = mlir::cast<ir::ClassOp>(op);
        auto t0 = Clock::now();
        mlir::PassManager pm(&context, ir::ClassOp::getOperationName());
        pm.enableVerifier(false);
        classPasses(pm);
        bool ok = mlir::succeeded(pm.run(cls));
        double d_pass = secs(t0);
        auto t1 = Clock::now();
        // Verifies the class op and then its members one at a time. One call for the whole class would let MLIR spread
        // the methods over the context's thread pool, which is not worth the scheduling for the many small closure
        // classes. The class is in no module here, so its references to members of any class are not checked.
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
    // Takes the class `op` out of its module and has it processed, in a task if there is a pool.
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
        // Listed first, because a hand-off removes the class from the block.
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
