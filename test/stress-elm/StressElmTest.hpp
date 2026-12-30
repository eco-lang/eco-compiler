#pragma once

// A fault in the compiler, the collector or a kernel may show only after many allocations and collections, which a
// short end-to-end test does not reach. The stress suite runs Elm programs that do more work, most of them in loops
// whose length the command line of `stress-test` sets. This header makes that suite. `ElmE2ETestBase.hpp` finds,
// compiles and runs the programs, and says what makes one pass.
//
// The fixture is the Elm project `stress-elm`. All but one of its programs take a `StressFlags` record as their flags
// and log `True` or `False` under their own names; their CHECK lines ask for `True`. Most use the loops of their module
// `StressHarness`, which end after a count of cycles or, if a time limit is set, usually when it has passed. A loop
// also ends at a cycle that fails. Programs that do not use these loops ignore the time limit. The exception,
// `RecordUpdateRowPoly`, takes no flags and checks two values once.
//
// Among what the programs exercise:
//
// - Lists, arrays, dicts, sets, trees, records, tuples, custom types and closures that are built, mapped and folded.
// - Values encoded to Bytes or JSON and decoded again.
// - Long chains of tasks, and many spawned processes.
// - Values held in an `Eco.MVar`, from the eco/kernel package, while other work allocates.
// - Files, child processes, streams, sockets and HTTP servers, from the eco/system package.
//
// Among what is not tested:
//
// - That a program did any cycles. Many divide the loop count, by up to 200, and log `True` when the result is 0. When
//   a time limit is set, a `StressHarness` loop that starts only after it has passed also does none.
// - The results of the processes in `SpawnFanout`, `SpawnGCChurn` and `SpawnThenAndThenChain`. These log `True`
//   whatever the processes did, so they show only that the program did not crash or hang.

#include "../ElmE2ETestBase.hpp"

// The build defines `REPO_ROOT` as the root of the source tree. There is no default, because with a wrong path the
// mistake would show only later, as Elm programs that fail to compile.
#ifndef REPO_ROOT
#error "REPO_ROOT not defined — add it to target_compile_definitions in test/CMakeLists.txt for this target"
#endif

namespace StressElmTest {

/// Creates the suite of the programs in `stress-elm`. A test's name is `stress-elm/` followed by its file name.
///
/// `flags` are given to each program that has no `-- FLAGS:` line, with `startMs` set anew for each run of the suite.
/// Without them such a program gets no flags, though all but one of the programs take a `StressFlags` record. On
/// Windows the suite has no tests.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildStressElmTestSuite(
    std::optional<ElmE2EBase::StressFlags> flags = std::nullopt) {
    // The project's `elm.json` depends on both packages. These options make the compiler read them from this source
    // tree. The paths start at `REPO_ROOT` because the compiler runs in the fixture directory.
    std::string extraFlags =
        std::string(" --local-package eco/kernel=") + REPO_ROOT + "/eco-kernel" +
        " --local-package eco/system=" + REPO_ROOT + "/system-kernel";
    return ElmE2EBase::buildTestSuite("stress-elm", "Elm Stress E2E",
                                      "stress-elm/", extraFlags, flags);
}

}  // namespace StressElmTest
