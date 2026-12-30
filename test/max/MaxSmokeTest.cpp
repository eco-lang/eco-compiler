// Checks, against the real library, that eco can use Modular MAX, an engine that compiles and runs tensor graphs.
//
// eco does not link MAX. `eco::max::load` opens its library at run time, and `eco::max::verifyModule` checks a graph
// file before MAX is given it, because MAX is assumed to crash the process on some files that it cannot read. A MAX
// release that no longer works with eco, or a check that lets such a file through, might not show when eco is built.
//
// The test is a program of its own, `max-smoke-test`, which exists only in a build where CMake turned MAX on. The
// target `run-max-smoke` builds and runs it:
//
//     max-smoke-test [FIXTURE_DIR]
//
// `FIXTURE_DIR` holds the two input files, and is by default test/max in the source tree. Both files hold, as MLIR
// text in generic form, a graph of 2x2 float32 tensors that computes in0 x in1 + in0, where x is the matrix product.
// They differ in how the ops' attributes are written. graph.mlir has only plain attributes. graph-properties.mlir has
// some as MLIR properties, which are data that MLIR stores apart from the plain attributes, written between `<` and
// `>`. The other inputs are written to a temporary directory.
//
// What is checked:
//   - `load` succeeds for the MAX package and version that CMake configured, and MAX makes a runtime context on the
//     CPU.
//   - eco's MLIR parses both files and writes them as bytecode.
//   - Three files pass `verifyModule`, and `compileAndRun` finds no fault when MAX compiles them and runs them on one
//     pair of inputs: graph.mlir, its bytecode, and graph-properties.mlir as text.
//   - `verifyModule` refuses four files, none of which is given to MAX: the bytecode of graph-properties.mlir, the
//     first half of the bytecode of graph.mlir, text that is not MLIR, and graph.mlir without its `argument_names`.
//
// Among what is not tested: the reason `verifyModule` gives for a refusal, which is printed but not compared; whether
// MAX would crash on the refused files; the other faults `verifyModule` looks for; how `load` fails; and any device
// but the CPU.
//
// Each check prints a line that starts with PASS or FAIL. The exit status is 0 if all passed and 1 if any failed. A
// failed check does not stop the later ones, with three exceptions: the program ends at once if MAX does not load or
// gives no runtime context, a file that `verifyModule` wrongly refuses is not run, and the case without
// `argument_names` is left out if graph.mlir does not hold the text to remove.
#include "MaxLoader.hpp"
#include "MaxVerify.hpp"

#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"

#include "llvm/Support/raw_ostream.h"

#include <unistd.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace eco::max;

namespace {

/// The number of checks that have failed so far.
int failures = 0;

/// Prints the result of the check described by `what`, followed by `detail` if that is not empty, and counts a failure
/// if `ok` is false.
void report(bool ok, const std::string &what, const std::string &detail = "") {
    std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : ": ",
                detail.c_str());
    std::fflush(stdout);
    if (!ok)
        ++failures;
}

/// Parses the MLIR text file `text` with eco's MLIR and writes the module to `out` as bytecode.
///
/// Ops of dialects that eco's MLIR does not know, as MAX's are, must be in generic form. Returns false if `text`
/// cannot be parsed, `out` cannot be opened or MLIR reports that it cannot encode the module.
bool writeBytecode(const fs::path &text, const fs::path &out) {
    mlir::MLIRContext context;
    context.allowUnregisteredDialects();
    auto module = mlir::parseSourceFile<mlir::ModuleOp>(text.string(), &context);
    if (!module)
        return false;
    std::error_code ec;
    llvm::raw_fd_ostream os(out.string(), ec);
    return !ec && mlir::succeeded(mlir::writeBytecodeToFile(*module, os));
}

/// Writes `bytes` to the file `path`, replacing what it held. A failure is not reported.
void writeFile(const fs::path &path, const std::string &bytes) {
    std::ofstream(path, std::ios::binary) << bytes;
}

/// Returns the contents of the file `path`, or an empty string if it cannot be opened.
std::string readFile(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// What every run of a graph shares: the loaded MAX library, and one runtime context on the host CPU.
///
/// An `Engine` owns nothing. `main` fills it in and frees the context after the last run. The device is not freed.
struct Engine {
    /// The table that `load` returned. Not null, and valid until the process exits.
    const Api *m;
    /// The device the input tensors are on. Null until `main` creates it.
    M_Device *host = nullptr;
    /// Null until `main` creates it, and not to be used once `main` has freed it.
    M_RuntimeContext *context = nullptr;
};

/// Compiles the graph in the file `graph` with MAX, runs it once on fixed inputs, and compares `output0` with
/// the values of in0 x in1 + in0 written out below.
///
/// Returns an empty string if no fault was found. Otherwise it returns the step that failed with MAX's message, or the
/// last element that differs from the expected value by more than 1e-4. It does not notice an element that is NaN, or a
/// run for which MAX returns no output map, even if MAX reported an error for that run. The shape and element type of
/// `output0` are not checked. `graph` should have passed `verifyModule`, since MAX may crash on a file that it cannot
/// read.
std::string compileAndRun(const Engine &e, const fs::path &graph) {
    const Api &m = *e.m;
    M_Status *st = m.M_newStatus();
    std::string error;
    // Returns whether `st` holds an error, and if so records it in `error` as a failure of `step`.
    auto failed = [&](const char *step) {
        if (!m.M_isError(st))
            return false;
        const char *why = m.M_getError(st);
        error = std::string(step) + ": " + (why && *why ? why : "MAX gave no error text");
        return true;
    };

    M_CompileConfig *config = m.M_newCompileConfig();
    m.M_setModelPath(config, graph.c_str());
    // This takes ownership of `config`, whether or not it succeeds.
    M_AsyncCompiledModel *compiled = m.M_compileModelSync(e.context, &config, st);
    M_AsyncModel *model = nullptr;
    if (!failed("compile")) {
        model = m.M_initModel(e.context, compiled, nullptr, st);
        if (!failed("init"))
            m.M_waitForModel(model, st);
    }
    // `st` is tested again because `M_waitForModel` may have set it.
    if (error.empty() && !failed("init")) {
        int64_t shape[2] = {2, 2};
        // MAX borrows these arrays, so they must outlive the run.
        std::array<float, 4> a{1, 2, 3, 4}, b{5, 6, 7, 8};
        M_TensorSpec *sa = m.M_newTensorSpec(shape, 2, M_FLOAT32, "input0", e.host);
        M_TensorSpec *sb = m.M_newTensorSpec(shape, 2, M_FLOAT32, "input1", e.host);
        M_AsyncTensorMap *inputs = m.M_newAsyncTensorMap(e.context);
        m.M_borrowTensorInto(inputs, a.data(), sa, st);
        m.M_borrowTensorInto(inputs, b.data(), sb, st);
        M_AsyncTensorMap *outputs = nullptr;
        if (!failed("inputs"))
            outputs = m.M_executeModelSync(e.context, model, inputs, st);
        if (outputs && !failed("run")) {
            M_AsyncTensor *out = m.M_getTensorByNameFrom(outputs, "output0", st);
            if (!failed("output0")) {
                const auto *r = static_cast<const float *>(m.M_getTensorData(out));
                const std::array<float, 4> want{20, 24, 46, 54};
                for (size_t i = 0; i < 4; ++i)
                    if (std::fabs(r[i] - want[i]) > 1e-4f)
                        error = "output0[" + std::to_string(i) + "] = " + std::to_string(r[i]) +
                                ", expected " + std::to_string(want[i]);
                m.M_freeTensor(out);
            }
        }
        if (outputs)
            m.M_freeAsyncTensorMap(outputs);
        m.M_freeAsyncTensorMap(inputs);
        m.M_freeTensorSpec(sa);
        m.M_freeTensorSpec(sb);
    }
    if (model)
        m.M_freeModel(model);
    if (compiled)
        m.M_freeCompiledModel(compiled);
    m.M_freeStatus(st);
    return error;
}

/// Checks that `graph` passes `verifyModule`, and then that `compileAndRun` finds no fault in it.
///
/// The two are reported as separate checks. If `verifyModule` refuses the file, that is reported as one failure and the
/// file is not given to MAX. `what` describes the file in the printed lines.
void expectRuns(const Engine &e, const fs::path &graph, const std::string &what) {
    const std::string problem = verifyModule(graph);
    if (!problem.empty()) {
        report(false, what, "refused: " + problem);
        return;
    }
    report(true, what + " passes the check");
    const std::string error = compileAndRun(e, graph);
    report(error.empty(), what + " compiles and computes in0 x in1 + in0", error);
}

/// Checks that `verifyModule` refuses `graph`, for whatever reason, and prints the reason. The file is not given to
/// MAX.
///
/// A file that is missing or cannot be read counts as refused. `what` describes the file in the printed line.
void expectRefused(const fs::path &graph, const std::string &what) {
    const std::string problem = verifyModule(graph);
    report(!problem.empty(), what + " is refused before MAX sees it",
           problem.empty() ? "it passed the check" : problem);
}

} // namespace

/// Runs the checks in the order the file comment lists them, and returns the exit status.
///
/// Files made on the way go in a directory of this process's own under the system's temporary directory. It is removed
/// at the end, but is left behind if the program ends early because MAX did not load or gave no runtime context.
int main(int argc, char **argv) {
    const fs::path fixtures = argc > 1 ? fs::path(argv[1]) : fs::path(ECO_MAX_FIXTURES);
    const fs::path work = fs::temp_directory_path() / ("eco-max-smoke-" + std::to_string(::getpid()));
    fs::create_directories(work);

    std::string error;
    const Api *api = load({ECO_MAX_PACKAGE_ROOT, ECO_MAX_VERSION}, error);
    report(api != nullptr, std::string("MAX ") + ECO_MAX_VERSION + " loads from " + ECO_MAX_PACKAGE_ROOT,
           error);
    if (!api)
        return 1;

    Engine e{api};
    {
        M_Status *st = api->M_newStatus();
        M_RuntimeConfig *config = api->M_newRuntimeConfig();
        e.host = api->M_newDevice(M_HOST, 0, st);
        api->M_runtimeConfigAddDevice(config, e.host);
        e.context = api->M_newRuntimeContext(config, st);
        const bool ok = !api->M_isError(st);
        report(ok, "MAX runtime context on the host CPU", ok ? "" : api->M_getError(st));
        api->M_freeStatus(st);
        if (!ok)
            return 1;
    }

    const fs::path text = fixtures / "graph.mlir";
    const fs::path bytecode = work / "graph.mlirbc";
    const fs::path propsBytecode = work / "graph-properties.mlirbc";
    report(writeBytecode(text, bytecode), "eco's MLIR writes graph.mlir as bytecode");
    report(writeBytecode(fixtures / "graph-properties.mlir", propsBytecode),
           "eco's MLIR writes graph-properties.mlir as bytecode");

    expectRuns(e, text, "graph.mlir (generic text)");
    expectRuns(e, bytecode, "graph.mlir as eco-written bytecode");
    expectRuns(e, fixtures / "graph-properties.mlir", "graph-properties.mlir (text with properties)");

    expectRefused(propsBytecode, "eco-written bytecode whose MAX ops carry properties");
    const std::string whole = readFile(bytecode);
    writeFile(work / "truncated.mlirbc", whole.substr(0, whole.size() / 2));
    expectRefused(work / "truncated.mlirbc", "truncated bytecode");
    writeFile(work / "not-mlir.mlir", "this is not MLIR\n");
    expectRefused(work / "not-mlir.mlir", "text that is not MLIR");
    std::string unnamed = readFile(text);
    const std::string names = "argument_names = [\"input0\", \"input1\"], ";
    const size_t at = unnamed.find(names);
    report(at != std::string::npos, "graph.mlir has the argument_names this test removes");
    if (at != std::string::npos) {
        unnamed.erase(at, names.size());
        writeFile(work / "unnamed.mlir", unnamed);
        expectRefused(work / "unnamed.mlir", "a graph without argument_names");
    }

    api->M_freeRuntimeContext(e.context);
    std::error_code ec;
    fs::remove_all(work, ec);
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "OK", failures);
    return failures ? 1 : 0;
}
