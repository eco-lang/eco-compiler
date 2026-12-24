// Lets an Elm program run a small tensor graph on Modular MAX, an engine that compiles and runs tensor graphs.
//
// This is the native kernel behind `run` in the Elm module `Tensor.Graph`. Elm sees it as
//
//     run : String -> List Tensor -> Task ( Int, String ) Tensor
//
// where the String is an op list, the text form of a graph described in MoGraph.hpp, and `input <k>` in it names the
// element of the List at index k, counted from 0. MaxRun does the work of checking, compiling and running the graph,
// and knows nothing of the eco heap. This file is the other half: it gives MaxRun views of the Elm tensors, and makes
// an Elm tensor of the bytes that come back. MAX itself is given copies of the elements, for the reason that MaxRun.hpp
// gives, so it cannot write into the Elm tensors.
//
// A failure is `( kind, message )`, and `Tensor.Graph` turns the kind into a constructor of its `Error`:
//
//   0  `MaxUnavailable`: MAX could not be used.
//   1  `Refused`: the op list is malformed, or its graph is not supported. A C++ exception that reaches the
//      `ECO_SYSTEM_BODY_GUARD` around the Task's body is also given this kind, by that macro.
//   2  `Failed`: any other failure that MaxRun reports.
//
// The JavaScript twin, `src/Eco/Kernel/TensorMax.js`, does not use MAX, and always fails with kind 0.
//
// The views point straight into the Elm heap and are not rooted, so nothing may allocate there while they are in use.
// That holds because MaxRun does not use that heap, and the Task's body does not allocate on it until it has finished
// with the views.

#include "eco-system/Core/Core.hpp"
#include "MaxRun.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef ECO_MAX_PACKAGE_ROOT
/// The MAX package to use if the environment variable of the same name is unset or empty: the `modular` directory of an
/// installed `max` wheel, normally given on the compiler's command line. Empty means that there is none, and the
/// variable then has to name one for MAX to be found.
#define ECO_MAX_PACKAGE_ROOT ""
#endif
#ifndef ECO_MAX_VERSION
/// The version that MAX must report, normally given on the compiler's command line. Empty accepts any version.
#define ECO_MAX_VERSION ""
#endif

using namespace Eco::System;
namespace tmax = eco::tensormax;

namespace {

/// Runs the graph once and returns a Task that succeeds with its output, a new tensor, or fails with
/// `( kind, message )` as the file comment describes. This is the body of the Task that `Eco_Kernel_TensorMax_run`
/// makes.
///
/// `captured` is the pair `( ops, inputs )` and need not be rooted. The call blocks the eco thread, and with it every
/// Elm process, until `tmax::run` returns. That includes loading MAX, if this run is the one that does, and compiling
/// the graph, which is expected to take many seconds, unless the model comes from MaxRun's process cache.
///
/// When `tmax::run` returns, whatever the status, one line starting with `tensor-max:` is written to stderr with the
/// times of its steps. A GC point.
HPointer tensorMaxRunBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(SErr,
        HPointer opsHP, inputsHP;
        {
            Tuple2* t = asTuple2(captured);
            opsHP = t->a.p;
            inputsHP = t->b.p;
        }
        const std::string ops = toStdString(opsHP);

        // `inputsHP` and the element pointers in the views are not rooted, so nothing may allocate on the Elm heap
        // while they are in use.
        std::vector<tmax::InputView> inputs;
        for (alloc::ListCursor c(inputsHP); !c.done(); c.next()) {
            const ElmTensor* t = alloc::tensorOf(c.current().p);
            tmax::InputView v;
            v.info.dtype = t->dtype;
            v.info.shape.assign(t->dims, t->dims + t->rank);
            v.data = tensorData(t);
            inputs.push_back(v);
        }

        tmax::RunResult r = tmax::run(ops, inputs, tmax::packageRoot(ECO_MAX_PACKAGE_ROOT), ECO_MAX_VERSION);
        std::fprintf(stderr,
                     "tensor-max: %s, write+verify %.1f ms, compile %.1f ms%s, copy-in %.3f ms, execute %.3f ms, "
                     "copy-out %.3f ms\n",
                     r.status == tmax::RunStatus::Ok ? "ok" : "error", r.times.writeVerify, r.times.compile,
                     r.times.cached ? " (process cache)" : "", r.times.copyIn, r.times.execute, r.times.copyOut);
        std::fflush(stderr);

        switch (r.status) {
        case tmax::RunStatus::Unavailable: return failSErr(0, r.message);
        case tmax::RunStatus::Refused: return failSErr(1, r.message);
        case tmax::RunStatus::Failed: return failSErr(2, r.message);
        case tmax::RunStatus::Ok: break;
        }

        i64 dims[kTensorMaxRank] = {};
        for (size_t i = 0; i < r.shape.size(); i++) dims[i] = static_cast<i64>(r.shape[i]);
        alloc::BlankTensor out = alloc::allocTensorBlank(r.dtype, static_cast<u32>(r.shape.size()), dims);
        if (!r.bytes.empty()) std::memcpy(out.data, r.bytes.data(), r.bytes.size());
        return succeed(out.hp);
    )
}

} // namespace

extern "C" {

/// Returns a Task that, each time it runs, runs the graph of the op list `ops`, an Elm String, on `inputs`, a List of
/// tensors. The file comment gives its Elm type and its failures.
///
/// Making the Task checks nothing and does not use MAX. A GC point, for the eco thread only.
uint64_t Eco_Kernel_TensorMax_run(uint64_t ops, uint64_t inputs) {
    ECO_KERNEL_GUARD(
        HPointer payload = alloc::tuple2(alloc::boxed(dec(ops)), alloc::boxed(dec(inputs)), 0);
        return enc(makeBinding<tensorMaxRunBody>(payload));
    )
}

} // extern "C"
