#pragma once
// The end-to-end suite for `eco/kernel`, the Elm package that gives a program MVars (boxes that are either empty or
// hold one value, on which an Elm process can wait), crashes, explicit garbage collections, string hashes and the
// in-process native back end. Each of these is a thin Elm module over C++ functions, so a fault may lie in the Elm
// module, in the compiler's choice of C++ function, or in how that function keeps an Elm value. Compiling and running
// whole programs covers all three together.
//
// The tests are the Elm programs in `src` beside this file. `ElmE2ETestBase.hpp` finds them, compiles them to MLIR,
// runs each in a child process through the JIT, and checks it against the `-- CHECK:` lines and other directives in its
// source. This header says where they are and which local packages they are compiled against.
//
// What the programs check:
// - MVars hand back what was put in them: an Int, a Float, a Char, a partially applied function, a Task and another
//   MVar. One take waits for a put made by another Elm process of the same program.
// - Five reads leave an MVar full, and a take empties it, so that put and take can alternate.
// - Running one `MVar.new` task twice gives two MVars: the second works after the first is dropped. An MVar made by a
//   separate `new` after a drop works too.
// - `put` and `read` of a dropped MVar fail with an `OtherIOError` that says the MVar was not found.
// - `Eco.Crash.crash` prints its message and ends the program with status 1, once while a timer is pending and once
//   where an Int is expected.
// - A crash that is not reached leaves the other branch's Int, Float or Char correct and unboxed (not moved to a heap
//   object of its own). A crash given more arguments than it takes is not compiled as if it returned an Int.
// - `Eco.GC` gives a report of a minor and then of a major collection, and the second counts at least one major
//   collection. Nothing checks that the minor one ran.
// - After those two calls, closures that hold 27 Ints each still give the right total, which uses all 27. Of records
//   with 40 fields and constructors with 60, six fields each are read afterwards, a String only by its length, and the
//   total is right.
// - `Eco.Hash.stringWithSeed` gives fixed values for four pairs of a negative seed and a string, all at least 0 and
//   less than 2^26, and for one pair with a positive seed.
// - `Eco.NativeDriver.lowerAndLinkBytes` fails cleanly on empty input. The test cannot tell which part refused the
//   input, because the stand-in for the driver that the test binary links always fails too.
//
// Among what is not tested: a `put` into a full MVar; a `take` of a dropped one; whether `drop` frees anything; the
// other hash functions; and, in `Eco.NativeDriver`, a lowering that succeeds, `lowerToJar` and `runJit`.
//
// On Windows the suite is empty, and nothing here is checked.

#include "../ElmE2ETestBase.hpp"
#if !defined(_WIN32)
#include "../TestServerConfig.hpp"
#endif

#include <string>

// `REPO_ROOT` is the root of the source tree, which `test/CMakeLists.txt` defines for each target that includes this
// header. There is no fallback, because a wrong root would show only later, when a test program is compiled.
#ifndef REPO_ROOT
#error "REPO_ROOT not defined — add it to target_compile_definitions in test/CMakeLists.txt for this target"
#endif

namespace EcoKernelTest {

#if defined(_WIN32)
// The HTTP server that the other branch starts needs POSIX sockets and OpenSSL, so its header is not included here.

/// Does nothing. There is no HTTP server on Windows.
inline void prepareServer() {}

/// Creates a suite with no tests, of the same type as on other platforms, so that a caller needs no Windows case.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildEcoKernelTestSuite() {
    // `buildTestSuite` is what leaves the suite empty: on Windows it looks in a directory that does not exist. The last
    // argument is only a prefix for test names.
    return ElmE2EBase::buildTestSuite("eco-kernel", "Eco Kernel E2E (skipped on Windows)",
                                       "win-skipped-eco-kernel/");
}
}  // namespace EcoKernelTest
#else

/// Starts the HTTP server that this process's end-to-end suites share, if it is not running yet, and puts its addresses
/// in the environment, where test children inherit them.
///
/// It sets environment variables, so no other thread may be using the environment during the call.
inline void prepareServer() {
    TestServerConfig::prepare();
}

/// Creates the suite, with one test for each file in `src` that has a `main`, named `eco-kernel/<file>.elm`. No program
/// is compiled or run until the suite is run.
///
/// Calls `prepareServer` first, whichever tests are later selected.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildEcoKernelTestSuite() {
    // The compiler is given both packages from the source tree. The programs import `eco/kernel`, and one also imports
    // `eco/system`, to write and read a file.
    prepareServer();
    std::string extraFlags =
        std::string(" --local-package eco/kernel=") + REPO_ROOT + "/eco-kernel" +
        " --local-package eco/system=" + REPO_ROOT + "/system-kernel";
    return ElmE2EBase::buildTestSuite("eco-kernel", "Eco Kernel E2E",
                                      "eco-kernel/", extraFlags);
}

}  // namespace EcoKernelTest
#endif  // !_WIN32
