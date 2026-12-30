//===- TestExports.cpp - elm-explorations/test's Test kernel ---------------===//
//
// Runs the test bodies of a native program that uses elm-explorations/test's `Test.Runner`.
//
// `Test.Runner` wraps a test's body in a function of `()`, called a thunk here, and passes it to the one kernel defined
// in this file, which calls it. `ExplorationsKernelExports.h` states the kernel's contract.
//
// The kernel's Elm type is `(() -> a) -> Result String a`, where the `Err` is for a body that crashes. The package's
// JavaScript kernel calls the thunk in a `try` and makes the `Err` from whatever was thrown. The JVM kernel does so for
// a crash of the Elm program and for a stack overflow. Here there is nothing to catch: `Debug.todo`, a runtime error
// (`eco_crash`) and an exhausted heap print a message and end the process, and a stack overflow is a memory fault that
// ends it too. The result is therefore always an `Ok`, and a crash in one test also ends the tests that would have run
// after it in the same process. The `eco-test` tool copes by running tests in worker processes: it normally reports the
// test in which a worker died as failed, and goes on with other tests.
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
    // `eco_apply_closure` returns a heap word, so it would have to box a raw Int, Float or Char, which by default
    // aborts the program (`BoxPolicy.hpp`). Checking first reports the cause by name, and before the thunk has run.
    if (void* p = Export::toPtr(thunk.toBits())) {
        if (alloc::getTag(p) == Tag_Closure && static_cast<Closure*>(p)->result_kind != 0) {
            std::fprintf(stderr,
                         "[eco] FATAL: Elm.Kernel.Test.runThunk: the thunk returns an unboxed "
                         "value (kind %u)\n",
                         static_cast<unsigned>(static_cast<Closure*>(p)->result_kind));
            std::abort();
        }
    }
    // The call may collect. `thunk` needs no root here, because it is not used afterwards.
    uint64_t unit = Export::encode(alloc::unit());
    HPtr result = eco_apply_closure(thunk, &unit, 1);
    // `result` needs no root either: `alloc::ok` roots its argument while it allocates.
    Unboxable v;
    v.p = Export::decode(result.toBits());
    return HPtr::fromBits(Export::encode(alloc::ok(v, /*is_boxed=*/true)));
}

} // extern "C"
