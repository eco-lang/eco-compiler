#pragma once

// Registers the end-to-end tests of eco's own behaviour with the elm-explorations packages. Without them a fault
// could go unnoticed where stock Elm cannot serve as the reference: in programs that need eco's own packages, and where
// eco differs from JavaScript on purpose.
//
// The tests are the Elm programs in `src` beside this file that have a `main`. Each says in comment lines, such as
// `-- CHECK:`, what the program must print, or the compiler if the program must be rejected. The project's `elm.json`
// depends on `eco/system`, on `eco/experimental`, which holds `Tensor`, and on `eco/test`, and the compiler is given
// the sources of all three in this repository. The `elm-explorations` suite holds programs over the elm-explorations
// packages that stock Elm runs too.
//
// By the start of their names, the programs check:
// - `EcoExplorationsSmoke`: the project compiles, writes to stdout, and prints an Html node with `Html.Dom`.
// - `EcoTestWorker`: the replies of the eco/test worker to commands given on stdin.
// - `Markdown`: the HTML text of rendered markdown, and what `Test.Html` queries find in it. For the large document,
//   the length, a hash and the start of the text.
// - `Tensor`: the results of `Tensor` and `Tensor.Math`, and how `Json.Auto` treats a tensor. The four `TensorCrash`
//   programs must end with exit code 1 and a message. `TensorPortType` must be rejected by the compiler.
// - `TestRunThunk`: `TestRunThunkTodoNative` checks that a `Debug.todo` in a test's code ends the program with exit
//   code 1 and its message. The other two expect a crash to be caught, which native code does not do. They are marked
//   as expected failures, so here a failed run of them counts as a pass, whatever the reason, and a successful run as a
//   failure.
// - `WebGL`: the canvas element that a scene prints as, and the `LoadError` of a texture load.
//
// The two `JsWidget` programs describe JavaScript output and are skipped here.
//
// The suite built here runs the programs in the JIT. The ahead-of-time, JVM and JavaScript runners read the same
// programs and have their own lists of the local packages, which must be kept in step with the one below.
//
// Among what is not tested: `elm-explorations/benchmark`, which no program imports, any drawing by WebGL, and the
// properties in `tests/TensorProps.elm`, which this suite does not run. On Windows the suite is empty and passes. On
// macOS the main test program does not add it. An edit to a local package or to `TensorTestHelp.elm` does not by itself
// make the suite compile the programs it runs again, as `ElmE2EBase::needsRecompile` explains, so a run can pass on
// MLIR older than the edit.

#include "../ElmE2ETestBase.hpp"

#include <memory>
#include <string>

// The root of the source tree, defined by `test/CMakeLists.txt`. The local packages are found under it.
#ifndef REPO_ROOT
#error "REPO_ROOT not defined — add it to target_compile_definitions in test/CMakeLists.txt for this target"
#endif

namespace EcoElmExplorationsTest {

/// Builds the suite, with one test for each program found at the time of the call. Nothing is compiled or run until the
/// suite is.
///
/// The suite runs in process-output mode. The CHECK lines are matched against what the program writes to stdout and
/// stderr as well as its `Debug.log` output, and its exit code must be the one its `-- EXIT:` line gives, or 0 without
/// such a line. Stdin is the null device unless the program has `-- STDIN:` lines.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildEcoElmExplorationsTestSuite() {
    std::string extraFlags =
        std::string(" --local-package eco/system=") + REPO_ROOT + "/system-kernel" +
        " --local-package eco/experimental=" + REPO_ROOT + "/experimental-kernel" +
        " --local-package eco/test=" + REPO_ROOT + "/eco-test/package";
    return ElmE2EBase::buildTestSuite("eco-elm-explorations", "Eco Elm Explorations E2E",
                                      "eco-elm-explorations/", extraFlags, std::nullopt,
                                      /*checkProcessOutput=*/true);
}

}  // namespace EcoElmExplorationsTest
