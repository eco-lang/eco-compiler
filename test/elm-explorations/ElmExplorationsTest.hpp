#pragma once

// Registers the end-to-end tests of plain Elm programs over the elm-explorations packages: linear-algebra, webgl, test,
// markdown and benchmark. eco has its own native and JVM kernels for these packages, and without these tests a program
// could compile under eco and yet print something other than it does under stock Elm 0.19.1.
//
// The tests are the Elm programs in `src` beside this file that have a `main`. Each lists in `-- CHECK:` lines what it
// must print. `test/scripts/run-elm-e2e.js` runs the same programs, compiled by stock Elm, against the same lines, and
// its `--record` option prints a program's output under stock Elm as CHECK lines. The packages come from the Elm
// package registry, so the compiler downloads those it does not have yet. Programs over these packages that need eco's
// own packages are in other suites, such as `eco-elm-explorations`. That suite and `eco-divergence` hold programs that
// show where eco differs from stock Elm.
//
// By the start of their names, the programs check:
// - `ExplorationsPackagesSmoke`: the project compiles, and a constant or simple value from each package but
//   linear-algebra prints as expected.
// - `LinearAlgebra`: the results of the vector and matrix functions, `==` on vectors and matrices, and how `Debug`
//   prints them. The results of `makePerspective`, `makeRotate` and `rotate` are compared after rounding to 12 decimal
//   places, because eco's may differ from JavaScript's.
// - `TestRunThunk`, `TestRunnerSuite` and `TestFuzzSmoke`: the outcome of passing and failing tests run through
//   `Test.Runner`. `TestRunThunkFail` also checks the failure texts. For fuzz tests only pass or fail is checked, not
//   the inputs, which differ between back ends.
// - `TestHtmlQuery` and `TestHtmlEvent`: what `Test.Html` finds in a tree of nodes, and the messages that simulated
//   events give. `TestHtmlEventMapPrimitiveHandler` records a known fault: `Html.map` over a `stopPropagationOn` or
//   `custom` handler with an Int message fails natively. It is marked as an expected failure, so here a failed run of
//   it counts as a pass, whatever the reason, and a successful run as a failure. A crash in the `stopPropagationOn`
//   case, which runs first, ends the program before the `custom` case.
// - `TestHtmlSelector`: that each of ten queries by attribute fails with the message that a node has both a `class`
//   attribute and a `className` property.
// - `Benchmark`: how many times a sample calls the measured function, that the time of 100,000 calls is above zero and
//   no less than that of 1,000, and that a benchmark runs to completion without a measurement error. The times are
//   real ones.
// - `MarkdownBuilds`, `ShaderLiteral` and `WebGLValues`: programs that build markdown nodes, shaders and WebGL scenes
//   run to the end. They print little but counts and, for WebGL, three settings.
//
// The suite built here runs the programs in the JIT. The ahead-of-time, JVM and JavaScript runners read the same
// programs. The JVM one skips `TestHtmlEventMapPrimitiveHandler`.
//
// Among what is not tested: the HTML that markdown gives, any drawing by WebGL, and whether `Selector.attribute`
// matches a class, a boolean property, a style or a namespaced attribute, since the conflict above ends every
// `TestHtmlSelector` query first. On Windows the suite is empty and passes. On macOS the main test program does not add
// it. An edit to `TestRunnerHelp.elm` does not by itself make the suite compile the programs that import it again, as
// `ElmE2EBase::needsRecompile` explains, so a run can pass on MLIR older than the edit.

#include "../ElmE2ETestBase.hpp"

namespace ElmExplorationsTest {

/// Builds the suite, with one test for each program found at the time of the call. Nothing is compiled or run until the
/// suite is.
///
/// The suite runs in the test mode that `ElmE2ETestBase.hpp` describes. The CHECK lines are matched against what the
/// runtime prints for the program, such as its `Debug.log` output, and not against what the process writes to stdout or
/// stderr by other means.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildElmExplorationsTestSuite() {
    return ElmE2EBase::buildTestSuite("elm-explorations", "Elm Explorations E2E", "elm-explorations/");
}

}  // namespace ElmExplorationsTest
