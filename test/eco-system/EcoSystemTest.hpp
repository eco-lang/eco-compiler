#pragma once

// Much of the public packages `eco/system` and `eco/experimental` is Elm over C++ kernels, and tests of the kernels
// alone do not show that the two work together. This suite compiles and runs Elm programs that use the packages.
//
// `ElmE2ETestBase.hpp` finds the programs, compiles them, runs them through the JIT and judges them. This header
// chooses what is particular to the suite:
//
// - The programs are those of `test/eco-system/src`. Each states what it checks in its own directives, such as
//   `-- CHECK:`.
// - The compiler takes both packages from this repository, `eco/system` from `system-kernel` and `eco/experimental`,
//   which has `Dynamic` and `Json.Auto`, from `experimental-kernel`.
// - The suite checks process output. Programs that use `eco/system` can write to the stdout and stderr descriptors
//   directly, and can end their own process. So the parent checks the output and the exit status, after the process has
//   exited. For a program's run to succeed, its CHECK lines must match what the runtime printed for it, cut to about
//   8 KiB, followed by everything the process wrote to those descriptors, and the exit status must be that of the
//   `-- EXIT:` line, or 0 if there is none. The program's stdin is the null device, unless a directive such as
//   `-- STDIN:` supplies input.
// - `TestServerConfig::prepare` starts an HTTP server for the programs that test HTTP clients. They read its URLs from
//   the environment.
// - A program with a `-- COMPILE-ERROR:` line is the exception to the above: it is only compiled, and the compiler must
//   reject it.
//
// Among what is not tested: the packages' JavaScript and JVM kernels, because the programs run as native code; and
// anything at all on Windows, where the suite has no tests. An edit to a package's Elm, or to a helper module in
// `src`, does not by itself make the suite compile again a program that it has MLIR for, as
// `ElmE2EBase::needsRecompile` explains, so a run can pass on MLIR older than the edit.

#include "../ElmE2ETestBase.hpp"
#if !defined(_WIN32)
#include "../TestServerConfig.hpp"
#endif

#include <memory>
#include <string>

// The root directory of the source tree, which holds both packages. The build defines it.
#ifndef REPO_ROOT
#error "REPO_ROOT not defined — add it to target_compile_definitions in test/CMakeLists.txt for this target"
#endif

namespace EcoSystemTest {

/// Builds the suite, with one test for each program found. Nothing is compiled or run until the suite is run.
///
/// Except on Windows, this also calls `TestServerConfig::prepare`, which starts the process's HTTP test server if it is
/// not running and sets environment variables of this process, which the programs inherit. That happens whether or not
/// any test of the suite is run later.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildEcoSystemTestSuite() {
#if !defined(_WIN32)
    TestServerConfig::prepare();
#endif
    std::string extraFlags =
        std::string(" --local-package eco/system=") + REPO_ROOT + "/system-kernel" +
        " --local-package eco/experimental=" + REPO_ROOT + "/experimental-kernel";
    return ElmE2EBase::buildTestSuite("eco-system", "Eco System E2E", "eco-system/",
                                      extraFlags, std::nullopt,
                                      /*checkProcessOutput=*/true);
}

}  // namespace EcoSystemTest
