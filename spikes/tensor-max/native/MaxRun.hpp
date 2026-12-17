//===- MaxRun.hpp - compile and run a MoGraph on MAX (spike) ---------------===//
//
// Sub-plan 13 of the eco 0.3.0 explorations: the MAX side of the Tensor -> MAX bridge, over the in-tree
// loader and verifier (runtime/src/max/: eco::max::load, eco::max::verifyModule). It needs no eco heap:
// the kernel (TensorMaxExports.cpp) copies the inputs out of the Elm tensors before calling `run`, and
// allocates the result tensor after it returns.
//
// Memory (ruling M9): every input is COPIED into a 64-byte aligned buffer this file owns, and only that
// copy is borrowed by MAX (`M_borrowTensorInto`). MAX may write into a borrowed input (its own tensor.h
// speaks of "in-place mutations the model makes to its device input"; plans/tensor-api-round2.md saw it
// put an output in an input's buffer), so an Elm tensor is never handed to it. The output is copied out
// of MAX's buffer (`M_getTensorData`) into `RunResult::bytes` before the output map is freed.
//
// Compiled models are cached for the life of the process, keyed by the graph text (which holds every
// shape and the dtype). MAX's compile takes seconds; a cached run only executes.
//
//===----------------------------------------------------------------------===//
#pragma once

#include "MoGraph.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace eco::tensormax {

/// One input of `run`: a view of its elements (row-major, little-endian), the caller's memory. `run` copies it.
struct InputView {
    InputInfo info;
    const void *data;
};

enum class RunStatus { Ok, Unavailable, Refused, Failed };

/// Wall times of one `run`, in milliseconds.
struct RunTimes {
    bool cached = false;   // the compiled model came from the process cache
    double writeVerify = 0; // writing the graph file and eco::max::verifyModule
    double compile = 0;     // M_compileModelSync + M_initModel + M_waitForModel (0 when cached)
    double copyIn = 0;      // copying the inputs into MAX-borrowed buffers
    double execute = 0;     // M_executeModelSync
    double copyOut = 0;     // copying the output out of MAX's buffer
};

struct RunResult {
    RunStatus status = RunStatus::Failed;
    std::string message;        // for every status but Ok
    uint8_t dtype = F32;        // the output's dtype
    Shape shape;                // the output's logical shape
    std::vector<uint8_t> bytes; // the output's elements
    RunTimes times;
};

/// Where MAX is: $ECO_MAX_PACKAGE_ROOT, else `fallbackRoot` (the spike's build bakes in the build tree's
/// max-env), else none (Unavailable).
std::filesystem::path packageRoot(const char *fallbackRoot);

/// Parses `ops`, infers it against `inputs`, writes and verifies the `mo` text, compiles it (or takes it from
/// the process cache), runs it on copies of the inputs and copies the output out. Never throws; MAX that cannot
/// be loaded gives Unavailable, a graph outside what is supported Refused, a MAX error Failed.
///
/// `root` and `expectedVersion` are used by the first call only (MAX is loaded once per process).
RunResult run(const std::string &ops, const std::vector<InputView> &inputs, const std::filesystem::path &root,
              const std::string &expectedVersion);

/// For the probe and the tests: compiles and runs the `mo` text `moText` directly (no op list), with `args` as
/// the graph arguments in order and an output of `outDtype`/`outShape`. `borrowDirect` hands MAX the callers'
/// pointers themselves instead of copies (the Q4 probe of in-place writes and alignment; never used by the
/// kernel). `outPointer` receives MAX's output data pointer (valid only during the call; for the probe's
/// "does the output live in an input's buffer" check).
RunResult runText(const std::string &moText, const std::vector<InputView> &args, uint8_t outDtype,
                  const Shape &outShape, const std::filesystem::path &root, const std::string &expectedVersion,
                  bool borrowDirect = false, const void **outPointer = nullptr);

} // namespace eco::tensormax
