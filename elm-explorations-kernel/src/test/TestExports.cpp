//===- TestExports.cpp - elm-explorations/test's Test kernel ---------------===//
//
// The C export of `Elm.Kernel.Test`, the kernel behind elm-explorations/test 2.2.1's
// `Test.Runner.runThunk` (plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Design 1). Its one
// caller is `Test.Runner.run (Thunk fn)`, so every test of a `Test.Runner`-driven program passes
// through it.
//
// The package's `src/Elm/Kernel/Test.js` calls the thunk inside a `try` and turns a thrown
// exception into `Err (err.toString())`. Natively nothing can be caught: `Debug.todo`, a runtime
// crash (`eco_crash`) and an out-of-memory end the process, and a stack overflow is a SIGSEGV. So
// here the kernel calls the thunk and wraps its result in `Ok`; a crash ends the process, and the
// eco-test runner isolates tests by process instead (decision D8). The JVM twin
// (`eco.kernel.explorations.test.Test`) does catch (ruling M1).
//
// The behaviour is that of Test.js (BSD-3-Clause, elm-explorations); the code is new.
//
//===----------------------------------------------------------------------===//

#include "ExplorationsKernelExports.h"
#include "ExportHelpers.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RuntimeExports.h"

#include <cstdio>
#include <cstdlib>

using namespace Elm;
using namespace Elm::Kernel;

extern "C" {

HPtr Elm_Kernel_Test_runThunk(HPtr thunk) {
    // The thunk is `() -> a`, and its one caller makes `a` a `List Expectation`, so the result is a
    // pointer. A closure returning an unboxed Int, Float or Char would be boxed by eco_apply_closure,
    // which is forbidden (REP_BOX_002), so that is refused here before the call.
    if (void* p = Export::toPtr(thunk.toBits())) {
        if (alloc::getTag(p) == Tag_Closure && static_cast<Closure*>(p)->result_kind != 0) {
            std::fprintf(stderr,
                         "[eco] FATAL: Elm.Kernel.Test.runThunk: the thunk returns an unboxed "
                         "value (kind %u)\n",
                         static_cast<unsigned>(static_cast<Closure*>(p)->result_kind));
            std::abort();
        }
    }
    // As VirtualDom's lazyThunk: apply the thunk to unit. Nothing is held across the call: `thunk` is
    // not used after it.
    uint64_t unit = Export::encode(alloc::unit());
    HPtr result = eco_apply_closure(thunk, &unit, 1);
    // `Ok result`: built after the call returns; `alloc::ok` roots its boxed field across its one
    // allocation.
    Unboxable v;
    v.p = Export::decode(result.toBits());
    return HPtr::fromBits(Export::encode(alloc::ok(v, /*is_boxed=*/true)));
}

} // extern "C"
