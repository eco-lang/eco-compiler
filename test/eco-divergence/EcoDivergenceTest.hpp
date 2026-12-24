#pragma once

// Eco means to run Elm programs as Elm 0.19.1 does, but in some places it differs, by decision or through a known
// fault. A program whose CHECK lines state such a difference would fail in a runner that uses the stock Elm compiler,
// so many of the end-to-end tests of those places are kept apart, in the project `test/eco-divergence`. Without them, a
// change to one of these behaviours could pass unnoticed. This header makes the suite that runs them.
//
// The fixture is that project's Elm programs, compiled and run as `ElmE2ETestBase.hpp` describes. Its `elm.json` names
// the elm-explorations packages, so programs that show a difference in those packages' kernels are here too. It also
// names `eco/system`, which comes from the source tree: programs print the HTML of a view with its module `Html.Dom`.
//
// The CHECK lines of a program state what Eco does. Most programs also have a `-- DIVERGENCE:` line that says how Elm
// behaves instead. It is documentation, which no test reads. What the programs check includes:
//
// - `Int` has 64 bits and wraps, and `modBy 0` and `remainderBy 0` give 0;
// - `<`, `>`, `<=` and `>=` on `Float`s follow IEEE 754 when an operand is NaN;
// - `Char` and `String` change case by Unicode's simple mapping, one code point to one code point;
// - decoding a string from `Bytes` refuses malformed UTF-8;
// - ports carry types that Elm refuses there, such as `Bytes`, `Char`, `Dict` and custom types, and flags carry `Char`,
//   `Dict`, `Set` and custom types; a program with `Bytes` in its flags type is only started without flags;
// - some Markdown, such as a bare URL or raw HTML, is rendered differently from the JavaScript library that the Elm
//   package uses;
// - some programs that Elm accepts are refused by the compiler: one with polymorphic recursion, and one that is
//   ill-typed and that Elm accepts through a fault of its own;
// - deep recursion, and very wide closures and constructors, work where the JavaScript that Elm generates overflows the
//   stack of Node.js.
//
// `BrowserEventsWorkerSubscriptionCrashTest` records a known fault: it passes as long as the compiler crashes on a
// valid program with the message in its CHECK line. `ShaderInLambdasReturnedByCaseTest` shows no difference from Elm.
//
// The JVM and ahead-of-time runners run these programs too, except those that a directive such as `SKIP-JVM` or
// `SKIP-AOT` leaves out. The ahead-of-time runner also skips the programs with a `-- COMPILE-ERROR:` line. The
// stock-Elm runner and the runner for Eco's JavaScript output run none of them.
//
// On Windows the suite is empty. On macOS the main test program does not add it.
//
// Among what is not tested: what Elm does. What is said of Elm here, in the DIVERGENCE lines and in the `-- ELM:` lines
// that some programs have is not compared with a run of Elm.

#include "../ElmE2ETestBase.hpp"

#include <memory>
#include <string>

// `REPO_ROOT`, the root directory of the source tree, is a compile definition that the build must supply.
#ifndef REPO_ROOT
#error "REPO_ROOT not defined — add it to target_compile_definitions in test/CMakeLists.txt for this target"
#endif

namespace EcoDivergenceTest {

/// Creates the suite of the programs in `test/eco-divergence`. The names of its tests start with `eco-divergence/`, and
/// the programs are compiled against the `eco/system` package in the source tree.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildEcoDivergenceTestSuite() {
    return ElmE2EBase::buildTestSuite("eco-divergence", "Eco Divergence E2E", "eco-divergence/",
                                      std::string(" --local-package eco/system=") + REPO_ROOT + "/system-kernel");
}

}  // namespace EcoDivergenceTest
