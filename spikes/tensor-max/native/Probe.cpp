// Asks an installed Modular MAX how it treats small tensor graphs, by running some and printing what happened.
//
// MAX is an engine that compiles and runs tensor graphs. MaxRun.hpp and MoGraph.hpp are the parts of the bridge from
// eco's `Tensor` to MAX that do not touch the eco heap, and the bridge rests on assumptions about MAX. This program
// tests some of them on the machine it runs on. It uses the bridge's own code to write the graphs and to run them, but
// no eco heap and no Elm program, and it needs an installed MAX. It takes no arguments. spikes/tensor-max/build.sh
// builds it, as `tensor-max-probe`.
//
// There are three questions. Each finding begins with the question's label, and takes one line unless an error message
// in it has line breaks:
//
//   Q2  Which element types (dtypes) does MAX take? A broadcasting `add`, a `matmul` and a `sum` are run in each eco
//       dtype. Except for Boolean, the results are compared with ones computed here. The data are small whole numbers,
//       for which every step is exact in each of the dtypes compared.
//   Q4  Does MAX write into memory that it borrows, and which alignment does it accept? MAX borrows its inputs. The
//       graphs add inputs of one shape or return an input as it is, so that MAX could reuse an input's memory for the
//       output, and they are run with 4, 4096 and 1048576 elements. The bridge normally lends MAX copies, but here it
//       lends the memory made by this program. The input bytes are compared before and after the run, and the address
//       of the output is compared with those of the inputs. Some inputs are aligned to only 8 or 4 bytes.
//   Q7  How long does compiling take? The bridge has a process cache, which keeps compiled graphs until the process
//       exits. One graph is compiled twice with that cache off, so that a faster second time may point to a cache of
//       MAX's own, and is then run with it on. To see whether MAX keeps anything between processes, run the program
//       twice.
//
// If the program reaches its end, the exit code is 1 if an F32 graph of Q2 did not run or gave a wrong result, which
// includes the case that MAX could not be loaded, and 0 otherwise. An exception, such as the one for a missing
// directory for temporary files, is not caught and ends the program before that. All other findings are only printed, a
// wrong result in Q4 included.
#include "MaxRun.hpp"
#include "MoGraph.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

/// The MAX package to use if the environment variable of the same name is unset or empty: the `modular` directory of an
/// installed `max` wheel. The build may define it. If it is empty and the variable gives no path, MAX is unavailable.
#ifndef ECO_MAX_PACKAGE_ROOT
#define ECO_MAX_PACKAGE_ROOT ""
#endif
/// The version that the MAX library must report. The build may define it. Empty accepts any version.
#ifndef ECO_MAX_VERSION
#define ECO_MAX_VERSION ""
#endif

using namespace eco::tensormax;

namespace {

/// The number of F32 graphs of Q2 that did not run or gave a wrong result. It decides the exit code.
int failures = 0;

/// Returns the MAX package to use, from the environment or else from the build. It is empty if neither names one.
std::filesystem::path root() { return packageRoot(ECO_MAX_PACKAGE_ROOT); }

/// Returns the numbers `xs` as the elements of a tensor of dtype `dtype`, in the machine's byte order.
///
/// Each number must be in the range of the dtype. The integer dtypes drop its fraction. Boolean is stored as U8 is, so
/// its numbers should be 0 or 1.
std::vector<uint8_t> encode(uint8_t dtype, const std::vector<double> &xs) {
    std::vector<uint8_t> out(xs.size() * elemWidth(dtype));
    for (size_t i = 0; i < xs.size(); i++) {
        switch (dtype) {
        case F64: { double v = xs[i]; std::memcpy(&out[i * 8], &v, 8); break; }
        case F32: { float v = static_cast<float>(xs[i]); std::memcpy(&out[i * 4], &v, 4); break; }
        case I64: { int64_t v = static_cast<int64_t>(xs[i]); std::memcpy(&out[i * 8], &v, 8); break; }
        case I32: { int32_t v = static_cast<int32_t>(xs[i]); std::memcpy(&out[i * 4], &v, 4); break; }
        default: out[i] = static_cast<uint8_t>(xs[i]); break;
        }
    }
    return out;
}

/// Returns the elements in `bytes`, a tensor of dtype `dtype` in the machine's byte order, as doubles.
///
/// Bytes after the last whole element are ignored. An I64 that a double cannot hold is rounded.
std::vector<double> decode(uint8_t dtype, const std::vector<uint8_t> &bytes) {
    const size_t n = bytes.size() / elemWidth(dtype);
    std::vector<double> out(n);
    for (size_t i = 0; i < n; i++) {
        switch (dtype) {
        case F64: { double v; std::memcpy(&v, &bytes[i * 8], 8); out[i] = v; break; }
        case F32: { float v; std::memcpy(&v, &bytes[i * 4], 4); out[i] = v; break; }
        case I64: { int64_t v; std::memcpy(&v, &bytes[i * 8], 8); out[i] = static_cast<double>(v); break; }
        case I32: { int32_t v; std::memcpy(&v, &bytes[i * 4], 4); out[i] = v; break; }
        default: out[i] = bytes[i]; break;
        }
    }
    return out;
}

/// Returns `xs` as text for the output, such as `[1,2.5]`, with at most six significant digits for each number.
std::string list(const std::vector<double> &xs) {
    std::string s = "[";
    for (size_t i = 0; i < xs.size(); i++) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", xs[i]);
        s += (i ? "," : "") + std::string(buf);
    }
    return s + "]";
}

/// Returns the word for `s` in the output. The string is static.
const char *statusName(RunStatus s) {
    switch (s) {
    case RunStatus::Ok: return "ok";
    case RunStatus::Unavailable: return "unavailable";
    case RunStatus::Refused: return "refused";
    default: return "failed";
    }
}

/// Runs one graph for Q2 and prints whether it ran, its result or the reason for failure, and the compile time.
///
/// `ops` is an op list as MoGraph.hpp describes it. Input k has dtype `dtype`, shape `shapes[k]` and elements
/// `data[k]`, and `ops` must use every input. Boolean is allowed too, although the bridge refuses it elsewhere. `what`
/// names the graph in the output, and must not be null.
///
/// `want` holds the expected elements of the result. If it is null, the result is printed and not checked. A result
/// that differs is printed as "NO", as a failure to run is. For F32, either one adds to `failures`.
void probeOp(const char *what, uint8_t dtype, const std::string &ops, const std::vector<Shape> &shapes,
             const std::vector<std::vector<double>> &data, const std::vector<double> *want) {
    Graph g = parseOps(ops);
    std::vector<InputInfo> infos;
    for (const Shape &s : shapes) infos.push_back({dtype, s});
    infer(g, infos, /*anyDtype=*/true);
    std::vector<std::vector<uint8_t>> storage;
    std::vector<InputView> args;
    for (size_t i = 0; i < shapes.size(); i++) storage.push_back(encode(dtype, data[i]));
    for (size_t i = 0; i < shapes.size(); i++) args.push_back({infos[i], storage[i].data()});
    RunResult r = runText(writeMo(g), args, g.nodes.back().dtype, g.nodes.back().shape, root(), ECO_MAX_VERSION);
    std::string detail;
    bool ok = r.status == RunStatus::Ok;
    if (ok) {
        const std::vector<double> got = decode(dtype, r.bytes);
        detail = "= " + list(got);
        if (want && got != *want) {
            ok = false;
            detail += ", expected " + list(*want);
        }
    } else {
        detail = r.message;
    }
    std::printf("Q2 %-7s %-30s %s%s%s (compile %.0f ms)\n", dtypeName(dtype), what, ok ? "RUNS" : "NO", detail.empty() ? "" : ": ",
                detail.c_str(), r.times.compile);
    std::fflush(stdout);
    if (!ok && dtype == F32) failures++;
}

/// Answers Q2: runs `add`, `matmul` and `sum` in each eco dtype, and prints the finding for each.
///
/// The Boolean results are printed but not checked, because eco's `Tensor` has no arithmetic on Booleans to compare
/// them with.
void probeDtypes() {
    // `a`, of shape [4,3], is added to `b`, of shape [3], and multiplied by `c`, of shape [3,2].
    std::vector<double> a, b{1, 2, 3}, c{1, 2, 3, 4, 5, 6};
    for (int i = 0; i < 12; i++) a.push_back(i % 6);
    std::vector<double> addWant, mmWant, sumWant{0};
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 3; j++) addWant.push_back(a[i * 3 + j] + b[j]);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 2; j++) {
            double s = 0;
            for (int k = 0; k < 3; k++) s += a[i * 3 + k] * c[k * 2 + j];
            mmWant.push_back(s);
        }
    for (double x : a) sumWant[0] += x;
    for (uint8_t dt : {F64, F32, I64, I32, U8}) {
        probeOp("add [4,3] + [3] (broadcast)", dt, "input 0\ninput 1\nadd 0 1\n", {{4, 3}, {3}}, {a, b}, &addWant);
        probeOp("matmul [4,3] x [3,2]", dt, "input 0\ninput 1\nmatmul 0 1\n", {{4, 3}, {3, 2}}, {a, c}, &mmWant);
        probeOp("sum [4,3] -> [1]", dt, "input 0\nsum 0\n", {{4, 3}}, {a}, &sumWant);
    }
    // The same shapes for Boolean, with elements of 0 and 1.
    std::vector<double> ba, bb{1, 0, 1}, bc{1, 0, 0, 1, 1, 1};
    for (int i = 0; i < 12; i++) ba.push_back(i % 2);
    probeOp("add [4,3] + [3] (broadcast)", Boolean, "input 0\ninput 1\nadd 0 1\n", {{4, 3}, {3}}, {ba, bb}, nullptr);
    probeOp("matmul [4,3] x [3,2]", Boolean, "input 0\ninput 1\nmatmul 0 1\n", {{4, 3}, {3, 2}}, {ba, bc}, nullptr);
    probeOp("sum [4,3] -> [1]", Boolean, "input 0\nsum 0\n", {{4, 3}}, {ba}, nullptr);
}

/// Runs one F32 graph for Q4 on inputs that MAX borrows directly, and prints what became of them.
///
/// The line says whether the graph ran, whether the bytes of any input differ after the run, whether the output's
/// address lay inside an input's memory, and whether the result is right. A write that left the same bytes behind is
/// not noticed. If the graph did not run, the result is printed as wrong, and "unchanged" and "is not in" then show
/// nothing about MAX. Nothing here adds to `failures`.
///
/// `ops` is an op list that uses input 0, or inputs 0 and 1, each of shape [`n`]. `form` says what it computes, so that
/// the result can be checked: 0 for in0 + in0, 1 for in0 + in1, 2 for (in0 + in0) + in0, and 3 for in0 itself. `what`
/// names the graph in the output, and must not be null.
///
/// The inputs start `misalign` bytes after an address that is a multiple of 64. `misalign` must be 0, 8 or 4, which
/// makes them aligned to 64, 8 or 4 bytes.
void probeInPlace(const char *what, const std::string &ops, int form, int64_t n, size_t misalign) {
    Graph g = parseOps(ops);
    std::vector<InputInfo> infos{{F32, {n}}, {F32, {n}}};
    infer(g, infos);
    const std::vector<int> argIdx = graphArguments(g);
    const size_t bytes = static_cast<size_t>(n) * 4;
    std::vector<uint8_t *> bases;
    std::vector<InputView> args;
    std::vector<std::vector<uint8_t>> before;
    for (size_t j = 0; j < argIdx.size(); j++) {
        uint8_t *base = static_cast<uint8_t *>(std::aligned_alloc(64, (bytes + misalign + 63) / 64 * 64));
        bases.push_back(base);
        float *p = reinterpret_cast<float *>(base + misalign);
        for (int64_t i = 0; i < n; i++) p[i] = static_cast<float>((i * 7 + static_cast<int64_t>(j) * 3) % 11 - 5);
        before.emplace_back(base + misalign, base + misalign + bytes);
        args.push_back({infos[argIdx[j]], base + misalign});
    }
    const void *outPtr = nullptr;
    RunResult r = runText(writeMo(g), args, F32, g.nodes.back().shape, root(), ECO_MAX_VERSION,
                          /*borrowDirect=*/true, &outPtr);
    bool changed = false, aliased = false;
    for (size_t j = 0; j < args.size(); j++) {
        const uint8_t *p = bases[j] + misalign;
        changed = changed || std::memcmp(p, before[j].data(), bytes) != 0;
        aliased = aliased || (outPtr >= p && outPtr < p + bytes);
    }
    // The expected result is computed from the saved bytes, because MAX may have changed the inputs.
    bool right = r.status == RunStatus::Ok;
    if (right) {
        std::vector<double> want(static_cast<size_t>(n));
        const float *x = reinterpret_cast<const float *>(before[0].data());
        const float *y = reinterpret_cast<const float *>(before[argIdx.size() > 1 ? 1 : 0].data());
        for (int64_t i = 0; i < n; i++)
            want[i] = form == 3   ? static_cast<double>(x[i])
                      : form == 2 ? static_cast<double>((x[i] + x[i]) + x[i])
                                  : static_cast<double>(x[i] + y[i]);
        right = decode(F32, r.bytes) == want;
    }
    std::printf("Q4 %-40s n=%-8lld align=%-3s %s; input bytes %s; output %s an input's buffer; result %s\n", what,
                static_cast<long long>(n), misalign == 0 ? "64" : misalign == 8 ? "8" : "4",
                r.status == RunStatus::Ok ? "runs" : ("FAILS: " + r.message).c_str(),
                changed ? "CHANGED" : "unchanged", aliased ? "IS IN" : "is not in", right ? "right" : "WRONG");
    std::fflush(stdout);
    for (uint8_t *b : bases) std::free(b);
}

/// Answers Q7: runs one F32 graph, the sum of a matrix product, five times and prints how long compiling and executing
/// took, and for the last three runs also the copying.
///
/// The first two runs have the bridge's process cache off, and the other three have it on. Each of the first three
/// compiles the graph, unless it fails before it gets that far. If the third compiles it successfully, the last two use
/// the model it left in the cache. The results are not checked, and only those of the first two runs are printed.
///
/// The cache is switched through the environment variable `ECO_TENSOR_MAX_NO_PROCESS_CACHE`, which is left set to `0`.
void probeCompileTimes() {
    Graph g = parseOps("input 0\ninput 1\nmatmul 0 1\nsum 2\n");
    std::vector<InputInfo> infos{{F32, {64, 32}}, {F32, {32, 16}}};
    infer(g, infos);
    const std::string text = writeMo(g);
    std::vector<float> a(64 * 32, 1.0f), b(32 * 16, 1.0f);
    std::vector<InputView> args{{infos[0], a.data()}, {infos[1], b.data()}};
    ::setenv("ECO_TENSOR_MAX_NO_PROCESS_CACHE", "1", 1);
    for (int i = 1; i <= 2; i++) {
        RunResult r = runText(text, args, F32, {1}, root(), ECO_MAX_VERSION);
        std::printf("Q7 compile #%d of the same graph text in this process, eco cache off: %s, compile %.1f ms, "
                    "execute %.3f ms, result %s\n",
                    i, statusName(r.status), r.times.compile, r.times.execute,
                    r.status == RunStatus::Ok ? list(decode(F32, r.bytes)).c_str() : r.message.c_str());
    }
    ::setenv("ECO_TENSOR_MAX_NO_PROCESS_CACHE", "0", 1);
    for (int i = 1; i <= 3; i++) {
        RunResult r = runText(text, args, F32, {1}, root(), ECO_MAX_VERSION);
        std::printf("Q7 run #%d with eco's process cache: %s, cached %s, compile %.1f ms, copy-in %.3f ms, "
                    "execute %.3f ms, copy-out %.3f ms\n",
                    i, statusName(r.status), r.times.cached ? "yes" : "no", r.times.compile, r.times.copyIn,
                    r.times.execute, r.times.copyOut);
    }
    std::fflush(stdout);
}

} // namespace

/// Prints the path configured for the MAX package, which may be empty, the findings for Q2, Q4 and Q7, and the number
/// of F32 graphs of Q2 that failed, and returns the exit code described at the top of this file.
int main() {
    std::printf("MAX package root: %s\n", root().string().c_str());
    probeDtypes();
    for (int64_t n : {4LL, 4096LL, 1LL << 20}) {
        probeInPlace("out = in0 + in0", "input 0\nadd 0 0\n", 0, n, 0);
        probeInPlace("out = in0 + in1", "input 0\ninput 1\nadd 0 1\n", 1, n, 0);
        probeInPlace("out = (in0 + in0) + in0", "input 0\nadd 0 0\nadd 1 0\n", 2, n, 0);
        probeInPlace("out = in0 (identity)", "input 0\n", 3, n, 0);
    }
    probeInPlace("out = in0 + in1 (8-byte aligned inputs)", "input 0\ninput 1\nadd 0 1\n", 1, 4096, 8);
    probeInPlace("out = in0 + in1 (4-byte aligned inputs)", "input 0\ninput 1\nadd 0 1\n", 1, 4096, 4);
    probeInPlace("out = in0 + in1 (8-byte aligned inputs)", "input 0\ninput 1\nadd 0 1\n", 1, 1 << 20, 8);
    probeCompileTimes();
    std::printf("%s: %d failure(s) in the F32 checks\n", failures ? "FAILED" : "OK", failures);
    return failures ? 1 : 0;
}
