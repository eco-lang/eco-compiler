//===- Probe.cpp - step 1 of sub-plan 13: what MAX 26.7's CPU path accepts ---===//
//
//   tensor-max-probe            (built by spikes/tensor-max/build.sh; needs MAX)
//
// Answers, on the machine it runs on, with the pinned MAX:
//   Q2  which of 04's dtypes compile and run `add` (broadcast), `matmul` and `sum`, with the numbers checked
//       against a reference computed here (small integer data: exact in every dtype);
//   Q4  whether MAX writes into a borrowed input (inputs borrowed directly, never a copy: their bytes compared
//       before and after, and the output pointer compared with the inputs' ranges), for in-place-friendly
//       graphs of several sizes; and whether MAX accepts inputs that are only 8- (and 4-) byte aligned;
//   Q7  compile times: the first compile of a graph, the same text compiled again in the same process with
//       eco's process cache off (MAX's own cache), and a cached run. Run it twice to see MAX's on-disk cache.
//
// Prints one line per finding. Exits 1 if a check that the bridge relies on fails (f32 add/matmul/sum).
//
//===----------------------------------------------------------------------===//
#include "MaxRun.hpp"
#include "MoGraph.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef ECO_MAX_PACKAGE_ROOT
#define ECO_MAX_PACKAGE_ROOT ""
#endif
#ifndef ECO_MAX_VERSION
#define ECO_MAX_VERSION ""
#endif

using namespace eco::tensormax;

namespace {

int failures = 0;

std::filesystem::path root() { return packageRoot(ECO_MAX_PACKAGE_ROOT); }

/// Elements as doubles, written in `dtype`'s storage.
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

std::string list(const std::vector<double> &xs) {
    std::string s = "[";
    for (size_t i = 0; i < xs.size(); i++) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", xs[i]);
        s += (i ? "," : "") + std::string(buf);
    }
    return s + "]";
}

const char *statusName(RunStatus s) {
    switch (s) {
    case RunStatus::Ok: return "ok";
    case RunStatus::Unavailable: return "unavailable";
    case RunStatus::Refused: return "refused";
    default: return "failed";
    }
}

/// Builds the graph `ops` over the given inputs (any dtype), runs it on copies, compares with `want`.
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

void probeDtypes() {
    // a : [4,3] = 0..11 mod 6, b : [3] = 1,2,3 (broadcast add), c : [3,2] = 1..6 (matmul).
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
    // Boolean: no reference (04 gives Boolean no arithmetic); only whether MAX takes it, and what it gives.
    std::vector<double> ba, bb{1, 0, 1}, bc{1, 0, 0, 1, 1, 1};
    for (int i = 0; i < 12; i++) ba.push_back(i % 2);
    probeOp("add [4,3] + [3] (broadcast)", Boolean, "input 0\ninput 1\nadd 0 1\n", {{4, 3}, {3}}, {ba, bb}, nullptr);
    probeOp("matmul [4,3] x [3,2]", Boolean, "input 0\ninput 1\nmatmul 0 1\n", {{4, 3}, {3, 2}}, {ba, bc}, nullptr);
    probeOp("sum [4,3] -> [1]", Boolean, "input 0\nsum 0\n", {{4, 3}}, {ba}, nullptr);
}

/// Q4: inputs borrowed directly (the callers' memory), the bytes compared before and after.
/// `form`: the reference, 0 for in0 + in0, 1 for in0 + in1, 2 for (in0 + in0) + in0, 3 for in0 itself.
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
    // The result, against the same graph computed here on the saved bytes.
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

void probeCompileTimes() {
    // The acceptance graph's shape: sum (matmul a[64,32] b[32,16]), F32.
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
