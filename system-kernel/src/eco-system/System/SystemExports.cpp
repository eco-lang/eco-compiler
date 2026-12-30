//===- SystemExports.cpp - C exports of Eco.Kernel.System -----------------===//
//
// Natively compiled Elm code calls a kernel function through a C symbol. This file defines those symbols for
// `Eco.Kernel.System`, the kernel module that tells a program about its own process and lets it end that process. The
// work itself is in System.hpp.
//
// `environmentNow` acts when called and returns its value. Each of the others only makes a Task, whose body, a
// function of System.hpp, does the work each time the Task is run.
//
// Every function here must be called on the eco thread, the one that runs Elm code, and is a GC point, meaning that it
// may collect. A `uint64_t` argument or result is an encoded heap word, which the caller must root to use it after
// another GC point. An `int64_t` is a raw Int. A C++ exception inside one of these functions ends the process, through
// `ECO_KERNEL_GUARD`. That guard does not cover the later run of a Task's body, for which see System.hpp.
//
// Two functions that System.elm names, `attachEmptyEventLoopListener` and `attachSignalListener`, are absent, because
// only the JavaScript kernel has them. In a native program `SystemManager` does that work, and it is registered by a
// symbol of its own, declared in SystemManager.hpp.
//
//===----------------------------------------------------------------------===//

#include "eco-system/System/System.hpp"

using namespace Eco::System;

extern "C" {

/// `environmentNow : Json.Value -> ( ( String, String, String ), ( List String, Int ), ( Int, Int, Int ) )`
///
/// Returns the startup environment at once, not a Task, as `systemEnvironmentNow` describes. The argument is ignored.
uint64_t Eco_Kernel_System_environmentNow(uint64_t /*json*/) {
    ECO_KERNEL_GUARD(
        return enc(systemEnvironmentNow());
    )
}

/// `environment : Task Never ( ( String, String, String ), ( List String, Int ), ( Int, Int, Int ) )`
///
/// Returns a Task that, each time it is run, succeeds with a newly built startup environment, as
/// `systemEnvironmentBody` describes.
uint64_t Eco_Kernel_System_environment() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<systemEnvironmentBody>(alloc::unit()));
    )
}

/// `getEnvironmentVariables : Task Never (List ( String, String ))`
///
/// Returns a Task that, each time it is run, reads the process's environment variables and succeeds with their names
/// and values, as `systemGetEnvironmentVariablesBody` describes.
uint64_t Eco_Kernel_System_getEnvironmentVariables() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<systemGetEnvironmentVariablesBody>(alloc::unit()));
    )
}

/// `exitWithCode : Int -> Task Never ()`
///
/// Returns a Task that, when run, sets the exit code to `code`, truncated to `int`, and ends the program. Where a host
/// owns the process, the Task asks the event loop to stop and succeeds instead, as `systemExitWithCodeBody` describes.
uint64_t Eco_Kernel_System_exitWithCode(int64_t code) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<systemExitWithCodeBody>(static_cast<uint64_t>(code), Elm::PK_Int));
    )
}

/// `setExitCode : Int -> Task Never ()`
///
/// Returns a Task that, when run, sets the exit code to `code`, truncated to `int`, and lets the program go on.
uint64_t Eco_Kernel_System_setExitCode(int64_t code) {
    ECO_KERNEL_GUARD(
        return enc(makeBindingRaw<systemSetExitCodeBody>(static_cast<uint64_t>(code), Elm::PK_Int));
    )
}

/// `rearmEmptyEventLoop : Task Never ()`
///
/// Returns a Task that, when run, arms the empty-event-loop subscription again, as
/// `SystemManager::rearmEmptyEventLoop` describes.
uint64_t Eco_Kernel_System_rearmEmptyEventLoop() {
    ECO_KERNEL_GUARD(
        return enc(makeBinding<systemRearmEmptyEventLoopBody>(alloc::unit()));
    )
}

} // extern "C"
