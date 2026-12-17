//===- TensorMaxExports.cpp - Eco.Kernel.TensorMax (spike, native only) ----===//
//
// The kernel behind the spike's `Tensor.Graph.run`
// (plans/eco-0.3.0-elm-explorations-13-tensor-max-study.md):
//
//     run : String -> List Tensor -> Task ( Int, String ) Tensor
//
// `run ops inputs` returns a Task; making it does nothing. Running it (on the eco thread, synchronously:
// a first compile blocks the scheduler for MAX's compile time, 10-30 s) does what MaxRun.hpp describes:
// parse and check the op list against the input tensors, write and verify the `mo` text, compile it or take
// it from the process cache, run it on COPIES of the tensors' elements (ruling M9), and copy the output into
// a new tensor. The failure is `( kind, message )`: kind 0 MAX unavailable, 1 refused, 2 failed;
// Tensor.Graph turns it into its `Error`.
//
// GC: the body reads each tensor's dtype, shape and element pointer without allocating, and MaxRun copies the
// elements before anything else happens, so no Elm-heap pointer is held across a GC point. The only
// allocations are the result tensor (after MAX has finished and its output was copied into a std::vector),
// the Task that carries it (`succeed` roots it), and the error string and tuple on failure.
//
// The compile and run times of every call go to stderr, one line, prefixed `tensor-max:`.
//
// MAX is found through $ECO_MAX_PACKAGE_ROOT, or the package root this file was compiled with
// (-DECO_MAX_PACKAGE_ROOT, set by build.sh to the build tree's max-env), and must be the version eco pins
// (-DECO_MAX_VERSION).
//
//===----------------------------------------------------------------------===//

#include "eco-system/Core/Core.hpp"
#include "MaxRun.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef ECO_MAX_PACKAGE_ROOT
#define ECO_MAX_PACKAGE_ROOT ""
#endif
#ifndef ECO_MAX_VERSION
#define ECO_MAX_VERSION ""
#endif

using namespace Eco::System;
namespace tmax = eco::tensormax;

namespace {

/// The Task body: `captured` is `( ops, inputs )`.
HPointer tensorMaxRunBody(HPointer captured) {
    ECO_SYSTEM_BODY_GUARD(SErr,
        HPointer opsHP, inputsHP;
        {
            Tuple2* t = asTuple2(captured);
            opsHP = t->a.p;
            inputsHP = t->b.p;
        }
        const std::string ops = toStdString(opsHP); // allocates no Elm value

        // Views of the tensors: dtype, shape, element pointer. No Elm allocation from here until MaxRun has
        // copied the elements.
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

        // The result: a new tensor of the logical shape, filled from the copy of MAX's output.
        i64 dims[kTensorMaxRank] = {};
        for (size_t i = 0; i < r.shape.size(); i++) dims[i] = static_cast<i64>(r.shape[i]);
        alloc::BlankTensor out = alloc::allocTensorBlank(r.dtype, static_cast<u32>(r.shape.size()), dims);
        if (!r.bytes.empty()) std::memcpy(out.data, r.bytes.data(), r.bytes.size());
        return succeed(out.hp);
    )
}

} // namespace

extern "C" {

/// `run ops inputs`: the Task above, with `( ops, inputs )` as its payload. Allocates the pair and the Task.
uint64_t Eco_Kernel_TensorMax_run(uint64_t ops, uint64_t inputs) {
    ECO_KERNEL_GUARD(
        HPointer payload = alloc::tuple2(alloc::boxed(dec(ops)), alloc::boxed(dec(inputs)), 0);
        return enc(makeBinding<tensorMaxRunBody>(payload));
    )
}

} // extern "C"
