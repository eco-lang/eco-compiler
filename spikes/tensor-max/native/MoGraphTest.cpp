// Tests of the step that turns a list of tensor operations into a graph for Modular MAX, an engine that compiles and
// runs tensor graphs.
//
// MAX is assumed to crash on some faulty graphs instead of reporting an error, and a graph that is well formed but
// wrong gives a wrong result. These tests are there to find a fault in the conversion (MoGraph.hpp) without MAX, and,
// if asked, to run a few graphs on MAX (MaxRun.hpp) and compare the results.
//
//     tensor-max-unit [--with-max]
//
// The program is built by spikes/tensor-max/build.sh. Each check prints a line that starts with PASS or FAIL, and a
// failed check does not stop the run.
//
// The graphs are op lists, the text form described in MoGraph.hpp, and the inputs are given by dtype and shape alone,
// except in the runs on MAX, which need elements. One fixture is read, `graph.mlir` in the directory
// `ECO_MAX_FIXTURES`: a module with a graph that adds the first of two 2x2 F32 inputs to the matrix product of both. It
// is also the graph that `max-smoke-test` runs.
//
// The tests establish:
//
//   - `parseOps` refuses five malformed lists with the expected messages: an empty one, an unknown op, an operand that
//     is not an earlier node, a negative input and an extra word. It reads a list of four nodes in order, with the
//     expected kinds for its `matmul` and `sum` and the expected operands.
//   - `graphArguments` gives the inputs 0 and 1 in ascending order for a list that names 1 first.
//   - `infer` refuses, with the expected messages, operands of `matmul` and `add` whose shapes do not fit, two dtypes
//     in one graph, a Boolean tensor, an empty tensor and an input that was not given.
//   - `infer` accepts a `matmul` with a `sum`, and an `add` with a `sum` for each of F64, F32, I64, I32 and U8.
//   - `infer` broadcasts [] with [3], [] with [], and [4,1,3] with [5,1] to the expected logical shapes, and `maxShape`
//     gives [1] for rank 0.
//   - `writeMo` gives exactly the text of the fixture, less its comment lines, for the same graph.
//   - The text of `writeMo` has the expected parts for a `sum` over ranks 1 and 2, for an input of rank 0, and for a
//     graph that uses only the last of three inputs.
//   - Four graphs from `writeMo` pass `eco::max::verifyModule`, both as text and as bytecode written by eco's MLIR.
//   - With `--with-max`, MAX gives the expected elements for three `add` graphs on F32 and one `sum` on I32, one of the
//     `add` graphs leaves the caller's input unchanged, and `run` reports `Refused` for a `matmul` of rank 1 tensors.
//
// Among what is not tested: a `matmul` run on MAX, MAX on dtypes other than F32 and I32, the limits on rank and on the
// number of elements, negative dimensions (which `infer` accepts), empty lines in an op list, numbers that are missing
// or too large, and the process cache of `run`.
#include "MaxRun.hpp"
#include "MaxVerify.hpp"
#include "MoGraph.hpp"

#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "llvm/Support/raw_ostream.h"

#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

/// The MAX package that the runs on MAX use if the environment variable `ECO_MAX_PACKAGE_ROOT` is unset or empty: the
/// `modular` directory of an installed `max` wheel. `build.sh` sets it. If both are empty, MAX counts as not
/// configured.
#ifndef ECO_MAX_PACKAGE_ROOT
#define ECO_MAX_PACKAGE_ROOT ""
#endif
/// The version that the MAX package must have, or an empty string to accept any. `build.sh` sets it.
#ifndef ECO_MAX_VERSION
#define ECO_MAX_VERSION ""
#endif
/// The directory that holds the fixture `graph.mlir`. `build.sh` sets it. The fallback is relative to the
/// working directory, and is right only in the root of the repository.
#ifndef ECO_MAX_FIXTURES
#define ECO_MAX_FIXTURES "test/max"
#endif

using namespace eco::tensormax;
namespace fs = std::filesystem;

namespace {

/// The numbers of checks that have failed and passed so far. `check` counts them.
int failures = 0, passes = 0;

/// Counts one check, which passed if `ok` is true, and prints its outcome with its description `what`. `detail` is
/// printed after it unless it is empty, whether or not the check passed.
void check(bool ok, const std::string &what, const std::string &detail = "") {
    std::printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
    if (ok) passes++;
    else failures++;
}

/// Returns the message with which `parseOps` or `infer` refuses the op list `ops` for inputs described by `inputs`, or
/// an empty string if both accept it.
std::string refusal(const std::string &ops, const std::vector<InputInfo> &inputs) {
    try {
        Graph g = parseOps(ops);
        infer(g, inputs);
        return "";
    } catch (const Refusal &r) {
        return r.message;
    }
}

/// Checks that `parseOps` or `infer` refuses `ops` for `inputs` with exactly the message `want`. `what` describes the
/// check.
void expectRefused(const std::string &what, const std::string &ops, const std::vector<InputInfo> &inputs,
                   const std::string &want) {
    const std::string got = refusal(ops, inputs);
    check(got == want, what, got == want ? "" : "got '" + got + "', expected '" + want + "'");
}

/// Returns the contents of the file `p`, or an empty string if it cannot be opened.
std::string readFile(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// Returns `text` without the lines that start with `//`, wherever they are. A comment that is indented or that follows
/// code stays.
std::string withoutComments(const std::string &text) {
    std::string out;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size() - 1;
        const std::string line = text.substr(at, end - at + 1);
        if (line.rfind("//", 0) != 0) out += line;
        at = end + 1;
    }
    return out;
}

/// The directory for the files that `expectVerifies` writes, under the system's directory for temporary files. The
/// process id in its name keeps apart runs that overlap. `unitTests` creates it and `main` removes it, so it is left
/// behind if an exception ends the program.
const fs::path work = fs::temp_directory_path() / ("eco-tensor-max-unit-" + std::to_string(::getpid()));

/// Checks that the MLIR module `text` passes `eco::max::verifyModule` as it is, that eco's MLIR can parse it and write
/// it as bytecode, and that the bytecode passes as well. `what` names the module in the descriptions.
///
/// These are three checks, or two if no bytecode could be written. The files are written to `work`, which must exist,
/// and replace those of the call before.
void expectVerifies(const std::string &what, const std::string &text) {
    const fs::path file = work / "g.mlir";
    std::ofstream(file, std::ios::binary) << text;
    const std::string problem = eco::max::verifyModule(file);
    check(problem.empty(), what + " passes verifyModule as text", problem);

    mlir::MLIRContext context;
    context.allowUnregisteredDialects();
    auto module = mlir::parseSourceFile<mlir::ModuleOp>(file.string(), &context);
    bool written = false;
    const fs::path bc = work / "g.mlirbc";
    if (module) {
        std::error_code ec;
        llvm::raw_fd_ostream os(bc.string(), ec);
        written = !ec && mlir::succeeded(mlir::writeBytecodeToFile(*module, os));
    }
    check(written, what + " is written as bytecode by eco's MLIR");
    if (written) {
        const std::string p2 = eco::max::verifyModule(bc);
        check(p2.empty(), what + " passes verifyModule as bytecode", p2);
    }
}

/// Returns the MLIR text that `writeMo` gives for the op list `ops` and inputs described by `inputs`. A `Refusal` is
/// not caught, and no caller here catches it, so `ops` must be a list that is accepted.
std::string written(const std::string &ops, const std::vector<InputInfo> &inputs) {
    Graph g = parseOps(ops);
    infer(g, inputs);
    return writeMo(g);
}

/// Runs the checks that do not need MAX, and creates the directory `work`.
void unitTests() {
    // ---- parseOps

    // Returns the message with which `parseOps` refuses `ops`, or an empty string if it accepts it.
    auto parseRefusal = [](const std::string &ops) {
        try {
            parseOps(ops);
            return std::string();
        } catch (const Refusal &r) {
            return r.message;
        }
    };
    check(parseRefusal("") == "empty op list", "an empty op list is refused");
    check(parseRefusal("input 0\nmul 0 0") == "unknown op 'mul' at line 1", "an unknown op is refused");
    check(parseRefusal("input 0\nadd 0 1") == "malformed op list at line 1: 'add 0 1'",
          "a forward operand is refused");
    check(parseRefusal("input -1") == "malformed op list at line 0: 'input -1'", "a negative input is refused");
    check(parseRefusal("input 0 7") == "malformed op list at line 0: 'input 0 7'", "trailing words are refused");
    {
        Graph g = parseOps("input 1\ninput 0\nmatmul 0 1\nsum 2");
        check(g.nodes.size() == 4 && g.nodes[2].kind == Kind::Matmul && g.nodes[2].a == 0 && g.nodes[2].b == 1 &&
                  g.nodes[3].kind == Kind::Sum && g.nodes[3].a == 2,
              "an op list parses into nodes in order");
        check((graphArguments(g) == std::vector<int>{0, 1}), "graph arguments are the used inputs, ascending");
    }

    // ---- infer
    const InputInfo m23{F32, {2, 3}}, m32{F32, {3, 2}}, v3{F32, {3}}, s0{F32, {}};
    check(refusal("input 0\ninput 1\nmatmul 0 1\nsum 2", {m23, m32}).empty(), "matmul [2,3] x [3,2] then sum");
    expectRefused("matmul of mismatched shapes", "input 0\ninput 1\nmatmul 0 1", {m23, m23},
                  "matmul: shapes [2,3] and [2,3] do not match");
    expectRefused("matmul of a rank-1 tensor", "input 0\ninput 1\nmatmul 0 1", {v3, m32},
                  "matmul: shapes [3] and [3,2] do not match");
    expectRefused("add of shapes that do not broadcast", "input 0\ninput 1\nadd 0 1", {m32, v3},
                  "add: shapes [3,2] and [3] do not broadcast");
    expectRefused("mixed dtypes", "input 0\ninput 1\nadd 0 1", {m23, {F64, {3}}},
                  "inputs 0 and 1 have dtypes F32 and F64; a graph has one dtype");
    expectRefused("Boolean tensors", "input 0\nsum 0", {{Boolean, {3}}},
                  "input 0 is a Boolean tensor; MAX graphs take F64, F32, I64, I32 and U8 tensors");
    expectRefused("an empty tensor", "input 0\nsum 0", {{F32, {3, 0}}},
                  "input 0 has shape [3,0]; MAX graphs take no empty tensors");
    expectRefused("a missing input", "input 0\ninput 2\nadd 0 1", {m23, m23},
                  "input 2 is used, but run was given 2 tensor(s)");
    for (uint8_t d : {F64, F32, I64, I32, U8})
        check(refusal("input 0\ninput 0\nadd 0 1\nsum 2", {{d, {2, 3}}}).empty(),
              std::string("dtype ") + dtypeName(d) + " is accepted");
    {
        Graph g = parseOps("input 0\ninput 1\nadd 0 1\ninput 0\nadd 3 3");
        infer(g, {s0, v3});
        check(g.nodes[2].shape == Shape{3}, "rank 0 + [3] broadcasts to [3]");
        check(g.nodes[4].shape.empty(), "rank 0 + rank 0 stays rank 0 logically");
        check(maxShape(g.nodes[4].shape) == Shape{1} && maxShape(g.nodes[2].shape) == Shape{3},
              "MAX sees rank 0 as [1]");
    }
    {
        Graph g = parseOps("input 0\ninput 1\nadd 0 1");
        infer(g, {{F32, {4, 1, 3}}, {F32, {5, 1}}});
        check(g.nodes[2].shape == Shape({4, 5, 3}), "numpy broadcasting [4,1,3] + [5,1] = [4,5,3]");
    }

    // ---- writeMo
    {
        Graph g = parseOps("input 0\ninput 1\nmatmul 0 1\nadd 2 0");
        infer(g, {{F32, {2, 2}}, {F32, {2, 2}}});
        const std::string mine = writeMo(g, "eco_max_smoke");
        const std::string fixture = withoutComments(readFile(fs::path(ECO_MAX_FIXTURES) / "graph.mlir"));
        check(!fixture.empty() && mine == fixture, "writeMo reproduces test/max/graph.mlir (max-smoke-test's graph)",
              mine == fixture ? "" : "\n--- written\n" + mine + "--- fixture\n" + fixture);
    }
    {
        const std::string t = written("input 0\nsum 0", {{F64, {2, 3}}});
        check(t.find("\"rmo.reshape\"(%arg0) {newShape = #mosh<ape[6]> : !mosh.ape} : (!mo.tensor<[2, 3], f64>) "
                     "-> !mo.tensor<[6], f64>") != std::string::npos,
              "sum of a rank-2 tensor reshapes it to [6] first");
        check(t.find("\"rmo.mo.reduce.add\"(%1) {axis = 0 : index, outputParamDecls = #kgen<param.decls[]>} : "
                     "(!mo.tensor<[6], f64>) -> !mo.tensor<[1], f64>") != std::string::npos,
              "then reduces axis 0 to [1]");
        const std::string t1 = written("input 0\nsum 0", {{I32, {5}}});
        check(t1.find("rmo.reshape") == std::string::npos &&
                  t1.find("\"rmo.mo.reduce.add\"(%arg0)") != std::string::npos &&
                  t1.find("!mo.tensor<[5], si32>") != std::string::npos,
              "sum of a rank-1 tensor reduces it directly");
        const std::string t0 = written("input 0\ninput 1\nadd 0 1", {{U8, {}}, {U8, {3}}});
        check(t0.find("^bb0(%arg0: !mo.tensor<[1], ui8>, %arg1: !mo.tensor<[3], ui8>)") != std::string::npos,
              "a rank-0 input is declared [1]");
        const std::string tu = written("input 2\ninput 2\nadd 0 1", {m23, m23, {I64, {4}}});
        check(tu.find("argument_names = [\"input0\"]") != std::string::npos &&
                  tu.find("(%arg0, %arg0)") != std::string::npos && tu.find("si64") != std::string::npos,
              "only used inputs become arguments, renumbered");
    }

    // ---- verifyModule on the output of writeMo
    fs::create_directories(work);
    expectVerifies("matmul+sum F32", written("input 0\ninput 1\nmatmul 0 1\nsum 2", {m23, m32}));
    expectVerifies("broadcast add with a rank-0 input I64",
                   written("input 0\ninput 1\nadd 0 1", {{I64, {}}, {I64, {2, 3}}}));
    expectVerifies("sum of rank 3 U8", written("input 0\nsum 0", {{U8, {2, 2, 2}}}));
    expectVerifies("an input as the result", written("input 0", {m23}));
}

/// Returns the F32 elements whose bytes, in the machine's byte order, are `b`. The size of `b` must be a multiple of 4.
std::vector<float> f32s(const std::vector<uint8_t> &b) {
    std::vector<float> xs(b.size() / 4);
    std::memcpy(xs.data(), b.data(), b.size());
    return xs;
}

/// Runs the checks that need MAX, each of which gives one op list to `run`.
///
/// If MAX cannot be used, these checks are not skipped: all but the last, whose graph is refused before MAX is needed,
/// fail. The shapes compared are those that `infer` computed, because `run` does not ask MAX for the shape of its
/// output.
void maxTests() {
    const fs::path root = packageRoot(ECO_MAX_PACKAGE_ROOT);
    {
        std::vector<float> s{10}, v{1, 2, 3};
        RunResult r = run("input 0\ninput 1\nadd 0 1", {{{F32, {}}, s.data()}, {{F32, {3}}, v.data()}}, root,
                          ECO_MAX_VERSION);
        check(r.status == RunStatus::Ok && r.shape == Shape{3} && f32s(r.bytes) == std::vector<float>({11, 12, 13}),
              "MAX: rank-0 + [3] = [11,12,13], logical shape [3]", r.message);
    }
    {
        std::vector<float> s{2.5f};
        RunResult r = run("input 0\nadd 0 0", {{{F32, {}}, s.data()}}, root, ECO_MAX_VERSION);
        check(r.status == RunStatus::Ok && r.shape.empty() && f32s(r.bytes) == std::vector<float>({5}),
              "MAX: rank-0 + itself = rank-0 5", r.message);
    }
    {
        std::vector<int32_t> x{1, -2, 3, -4, 5, -6, 7, 100};
        RunResult r = run("input 0\nsum 0", {{{I32, {2, 2, 2}}, x.data()}}, root, ECO_MAX_VERSION);
        int32_t got = 0;
        if (r.bytes.size() == 4) std::memcpy(&got, r.bytes.data(), 4);
        check(r.status == RunStatus::Ok && r.shape == Shape{1} && got == 104, "MAX: I32 sum of rank 3 = 104",
              r.message);
    }
    {
        // MAX could put the output of this graph in the memory of its input, which `run` guards against by giving it a
        // copy. The check passes as well if MAX does not write into its inputs at all.
        std::vector<float> x{1, 2, 3, 4};
        const std::vector<float> before = x;
        RunResult r = run("input 0\nadd 0 0", {{{F32, {4}}, x.data()}}, root, ECO_MAX_VERSION);
        check(r.status == RunStatus::Ok && x == before && f32s(r.bytes) == std::vector<float>({2, 4, 6, 8}),
              "MAX: in0 + in0 leaves the caller's input as it was", r.message);
    }
    {
        // This shows the status and the message only, not that MAX was left alone.
        std::vector<float> x{1, 2, 3};
        RunResult r = run("input 0\ninput 0\nmatmul 0 1", {{{F32, {3}}, x.data()}}, root, ECO_MAX_VERSION);
        check(r.status == RunStatus::Refused && r.message == "matmul: shapes [3] and [3] do not match",
              "MAX: a refused graph gives Refused", r.message);
    }
}

} // namespace

/// Runs the checks, with those that need MAX if the first argument is `--with-max`, and prints how many passed and
/// failed. Returns 1 if any failed, and otherwise 0. Other arguments are ignored.
int main(int argc, char **argv) {
    const bool withMax = argc > 1 && std::strcmp(argv[1], "--with-max") == 0;
    unitTests();
    if (withMax) maxTests();
    std::error_code ec;
    fs::remove_all(work, ec);
    std::printf("%s: %d passed, %d failed%s\n", failures ? "FAILED" : "OK", passes, failures,
                withMax ? "" : " (without MAX; --with-max also runs the graphs)");
    return failures ? 1 : 0;
}
