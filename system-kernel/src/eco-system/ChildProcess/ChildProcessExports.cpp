//===- ChildProcessExports.cpp - C exports of Eco.Kernel.ChildProcess -----===//
//
// Natively compiled Elm code calls a kernel function by its C symbol, and this file defines the one behind
// `ChildProcess.run`, which runs a child process and collects its output. The function makes a Task and does no more:
// the work is `childProcessRunBody`, which the Task calls each time it runs. So a Task that is never run starts no
// child, and one that is run twice asks for two.
//
// Spawned children do not come through here: the `ChildProcess` effect manager, in ChildProcessManager.cpp, starts
// them.
//
//===----------------------------------------------------------------------===//

#include "eco-system/ChildProcess/ChildProcess.hpp"

using namespace Eco::System;

extern "C" {

/// Returns a new Task that, each time it runs, runs one child process as `childProcessRunBody` describes. Its Elm type
/// is
///
///     run : String -> List String -> ( Int, String ) -> ( Bool, String )
///           -> ( Int, List ( String, String ) ) -> ( Int, Int )
///           -> Task ( Int, String, ( Int, Bytes, Bytes ) ) ( Bytes, Bytes )
///
/// The arguments and the result are encoded words, and the arguments must have the shapes above, which nothing checks.
/// `limits` is `( maxBytes, runDurationMs )`, where a value that is not positive means no limit. A binding captures a
/// single payload, so the six are packed as `( ( program, args ), ( shell, cwd ), ( env, limits ) )`, the shape the
/// body takes. A C++ exception while the Task is being built ends the process, as `ECO_KERNEL_GUARD` describes.
uint64_t Eco_Kernel_ChildProcess_run(uint64_t program, uint64_t args, uint64_t shell,
                                     uint64_t cwd, uint64_t env, uint64_t limits) {
    ECO_KERNEL_GUARD(
        HPointer programHP = dec(program);
        HPointer argsHP = dec(args);
        HPointer shellHP = dec(shell);
        HPointer cwdHP = dec(cwd);
        HPointer envHP = dec(env);
        HPointer limitsHP = dec(limits);
        HPointer a = alloc::listNil();
        HPointer b = alloc::listNil();
        HPointer c = alloc::listNil();
        Elm::StackRootGuard g({&programHP, &argsHP, &shellHP, &cwdHP, &envHP, &limitsHP,
                               &a, &b, &c});
        a = alloc::tuple2(alloc::boxed(programHP), alloc::boxed(argsHP), 0);
        b = alloc::tuple2(alloc::boxed(shellHP), alloc::boxed(cwdHP), 0);
        c = alloc::tuple2(alloc::boxed(envHP), alloc::boxed(limitsHP), 0);
        HPointer payload = alloc::tuple3(alloc::boxed(a), alloc::boxed(b), alloc::boxed(c), 0);
        return enc(makeAsyncBinding<childProcessRunBody>(payload));
    )
}

} // extern "C"
