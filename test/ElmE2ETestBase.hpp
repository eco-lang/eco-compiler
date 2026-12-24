#pragma once

// The compiler, the back end, the runtime and the kernels each have tests of their own. Those do not show that an Elm
// program, compiled by the one and run by the others, does what it should. The end-to-end suites do, and this header
// is their machinery. A suite names a directory of Elm programs through `buildTestSuite`, and everything else happens
// here: finding the programs, compiling them to MLIR, running each one through the JIT, and checking what it did.
//
// The fixture of a suite is the directory `<BUILD_DIR>/test/<dirName>`, in the build tree. Each file directly in its
// `src` that declares a top-level `main`, or has a `-- COMPILE-ERROR:` line, is one test. What the test expects is
// written in the file, as directives: comment lines such as `-- CHECK: <text>`. `CheckPatterns.hpp` parses them and
// says what each one means, except for `-- FLAGS:`, which `extractFlagsDirective` below reads. The compiled programs
// are kept in the fixture directory, in `eco-stuff/mlir`, and used again until the test's own file is newer
// (`needsRecompile`).
//
// The process that runs the suites, the parent, compiles the programs and then spawns a new process, the child, for
// each. A program that crashes or hangs therefore fails one test. The child is the test binary itself, started in a
// mode in which it calls `runElmChild`. It discards any heap the process has, runs one program, and reports through a
// file that both processes see as an `ElmSharedTestResult`.
//
// What makes a test pass depends on its kind:
//
// - A test with a `-- COMPILE-ERROR:` line is only compiled. The compiler must refuse it, and what the compiler prints
//   must match the CHECK lines, of which there must be at least one.
// - A test in *test mode*, the usual one, must run to the end of `main`. The child matches the CHECK lines against the
//   output that the runtime printed for the program, such as the text of `Debug.log`. A program that ends its process
//   itself, by `std::exit` for example, fails.
// - A test in *process mode* is one in a suite made with `checkProcessOutput`, or one with a well-formed `-- EXIT:`
//   line. The program may end its process with `std::exit`. The parent matches the CHECK lines against the start of
//   that same output, as much as `ElmSharedTestResult::output` holds, followed by everything the process wrote to
//   stdout and stderr, and compares the exit status with that of the EXIT line, or with 0 if there is none.
// - In both modes the child matches the CHECK-MLIR lines, where `mlirChecksApply`, against the text of the compiled
//   MLIR before it runs the program.
// - A test that `-- JS-ONLY:` or, on another system, `-- LINUX-ONLY:` excludes is listed as skipped, and counts as
//   neither a pass nor a failure.
// - A `-- BOXES:` line limits how many Ints, Floats and Chars the child may put in heap objects of their own. In a
//   build with `ECO_FORBID_PRIMITIVE_BOXES`, which is the default, the first such object aborts the child instead,
//   whatever the limit, and `-- XFAIL-BOXES:` does not excuse that.
// - An `-- XFAIL-NATIVE:` line turns a failed run into a pass, a crash or a timeout included, and a successful run into
//   a failure. `runMlirTestsParallel` lists the failures it does not excuse, and a test that does not compile still
//   fails. `-- XFAIL-BOXES:` does the same for the BOXES limit alone.
//
// Among what is not tested: the order of the output, except where a CHECK-SAME or CHECK-NEXT line ties a match to the
// one before it; the exit code of a program in test mode; the output of a program with neither CHECK lines nor an
// `Expected output:` text; and anything at all on Windows, where `buildTestSuite` makes suites with no tests.

#include "CheckPatterns.hpp"
#include "ChildStdin.hpp"
#include "TestPort.hpp"
#include "NodeBigStack.hpp"
#include "RegionNurseryGuard.hpp"
#include "IsolatedTestRunner.hpp"
#include "TestSuite.hpp"
#include "../runtime/src/codegen/EcoRunner.hpp"
#include "../runtime/src/allocator/GCStats.hpp"
#include "../runtime/src/allocator/Allocator.hpp"
#include "../runtime/src/allocator/RuntimeExports.h"
#include "../runtime/src/platform/PlatformRuntime.hpp"
#include "../runtime/src/platform/PortRuntime.hpp"
#include "support/EcoJsonDriver.hpp"
#include "support/DirectHarness.hpp"

/// Subscribes a host function to the outgoing port `directNoCfiOut`. On Linux x86-64 the function's frame has no unwind
/// information, so that a stack walk cannot unwind through it. Defined in `test/support/NoCfiThunk.cpp`.
void ecoTestInstallNoCfiHost();
#include <eco/eco_embed.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <regex>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace ElmE2EBase {

/// Returns how many bytes of a program's output the message of a failed CHECK or exit status check shows:
/// `ECO_TEST_OUTPUT_LIMIT` if that is set to a positive number, otherwise 500. The variable is read once.
inline size_t e2eOutputLimit() {
    static const size_t limit = [] {
        const char* env = std::getenv("ECO_TEST_OUTPUT_LIMIT");
        if (env && *env) {
            long long v = std::atoll(env);
            if (v > 0) return static_cast<size_t>(v);
        }
        return static_cast<size_t>(500);
    }();
    return limit;
}

/// The flags given to the programs of the stress suite, which take a record with these fields as their flags.
///
/// The programs decide what most of the fields mean. This header uses two of them: it adds `timeoutMs` to the time a
/// child may run, and sets `startMs` when a suite is run.
struct StressFlags {
    int64_t numLoops = 0;
    int64_t maxSize = 0;
    int64_t timeoutMs = 0;  ///< In milliseconds.
    int64_t seed = 0;
    int64_t startMs = 0;    ///< The time the programs were started, in milliseconds since the Unix epoch.
    bool    verbose = false;

    /// Returns the flags as a JSON object with one field for each member, under the member's name.
    std::string toJson() const {
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "{\"maxSize\":%lld,\"numLoops\":%lld,\"seed\":%lld,"
                      "\"startMs\":%lld,\"timeoutMs\":%lld,\"verbose\":%s}",
                      static_cast<long long>(maxSize),
                      static_cast<long long>(numLoops),
                      static_cast<long long>(seed),
                      static_cast<long long>(startMs),
                      static_cast<long long>(timeoutMs),
                      verbose ? "true" : "false");
        return std::string(buf);
    }
};

// ============================================================================
// Limits
// ============================================================================

/// Returns how many compiler processes may run at once: the number of hardware threads, or 4 if that is not known.
inline size_t getMaxParallelCompilations() {
    unsigned int cores = std::thread::hardware_concurrency();
    return cores > 0 ? static_cast<size_t>(cores) : 4;
}

// ============================================================================
// What a child reports to its parent
// ============================================================================

/// What a child process reports about the program it ran.
///
/// The parent makes a file of this size filled with zeros. The child maps it and writes to it directly, so what it
/// wrote before a crash is kept. The parent reads the record once the child has ended, as raw bytes, so every member
/// must be trivially copyable.
///
/// The statistics are a selection of the members of `Elm::GCStats`, under the same names. They are zero in a build
/// without GC statistics, and if the process ended before the child could copy them, as when the program calls
/// `std::exit`.
struct ElmSharedTestResult {
    /// Whether the child got to its verdict, which is `passed`. False if the process ended early, also when a program
    /// in process mode ended it on purpose.
    bool completed;
    bool passed;            ///< In process mode, only that the program ran; the parent does the checks.
    char error[4096];       ///< Why `passed` is false, cut to fit. Ends with a null character.
    char output[8192];      ///< What the program printed through the runtime, cut to fit. Ends with a null character.

    // The end of the program, in process mode only. `output` belongs to this group.

    /// Whether the program ended, either by returning from `main` or by calling `std::exit`. Until it is true, the rest
    /// of the group is not filled in.
    bool programExited;
    int  programExitCode;   ///< The code the runtime recorded. The parent checks the process's exit status instead.
    bool outputTruncated;   ///< Whether `output` was cut.

    // Counts, sizes and times of the collections and allocations.
    uint64_t objects_allocated;
    uint64_t bytes_allocated;
    uint64_t minor_gc_count;
    uint64_t objects_survived;
    uint64_t objects_promoted;
    uint64_t bytes_freed;
    uint64_t total_minor_gc_time_ns;
    uint64_t min_minor_gc_time_ns;
    uint64_t max_minor_gc_time_ns;
    uint64_t minor_time_histogram[Elm::GCStats::HISTOGRAM_BUCKETS];
    uint64_t major_gc_count;
    uint64_t total_major_gc_time_ns;
    uint64_t min_major_gc_time_ns;
    uint64_t max_major_gc_time_ns;
    uint64_t major_time_histogram[Elm::GCStats::HISTOGRAM_BUCKETS];
    uint64_t buffers_allocated;
    uint64_t buffers_filled;
    uint64_t concurrent_marks_started;
    uint64_t mark_sweeps_completed;
    uint64_t incremental_mark_calls;
    uint64_t total_incremental_mark_work_units;
    uint64_t nursery_alloc_size_histogram[Elm::GCStats::NURSERY_ALLOC_BUCKETS];
    uint64_t oldgen_alloc_size_histogram[Elm::GCStats::OLDGEN_ALLOC_BUCKETS];

    // How full the blocks of the old generation were, summed over the snapshots that the child's major collections
    // took. The bytes of a block are divided into live, garbage and free ones.
    uint64_t residency_pages[Elm::GCStats::RESIDENCY_BUCKETS];
    uint64_t residency_page_bytes[Elm::GCStats::RESIDENCY_BUCKETS];
    uint64_t residency_live_bytes[Elm::GCStats::RESIDENCY_BUCKETS];
    uint64_t residency_garbage_bytes[Elm::GCStats::RESIDENCY_BUCKETS];
    uint64_t residency_free_bytes[Elm::GCStats::RESIDENCY_BUCKETS];
    uint64_t residency_pinned_pages;
    uint64_t residency_pinned_page_bytes;
    uint64_t residency_pinned_live_bytes;
    uint64_t residency_pinned_garbage_bytes;
    uint64_t residency_pinned_free_bytes;
    uint64_t residency_snapshots;
    Elm::IncrMarkStats im;    ///< Incremental marking.
    Elm::ParMarkStats pm;     ///< Parallel marking.
    Elm::ConcMarkStats cm;    ///< Concurrent marking.
    Elm::ParMinorStats pmin;  ///< Parallel minor collections.
    Elm::RegionTenureCounters rg;  ///< Tenuring out of the region nursery, without the samples `Elm::GCStats` also has.

    // The free memory of the old generation by size class, summed over the same kind of snapshots. Whole free blocks,
    // which have no size class, are counted separately.
    uint64_t freelist_cells_by_class[Elm::GCStats::FREELIST_CLASS_BUCKETS];
    uint64_t freelist_bytes_by_class[Elm::GCStats::FREELIST_CLASS_BUCKETS];
    uint64_t freelist_large_block_count;
    uint64_t freelist_large_block_bytes;
    uint64_t freelist_snapshots;

    // The box census: how many Ints, Floats and Chars, in that order, the child put in heap objects of their own.

    /// Whether `boxes` was filled in, which needs the census to be on in the child (`ECO_BOX_CENSUS_OUT`).
    bool boxesRecorded;
    uint64_t boxes[3];
};

/// Returns the GC statistics of the children whose reports have been added so far, over all suites in this process. The
/// reference is valid for the rest of the process. Nothing here is synchronised.
inline Elm::GCStats& getAccumulatedStats() {
    static Elm::GCStats accumulated;
    return accumulated;
}

/// Copies the GC statistics of this process's heaps, those already destroyed included, to `shared`. Does nothing in a
/// build without GC statistics. `shared` must not be null.
inline void copyStatsToShared(ElmSharedTestResult* shared) {
#if ENABLE_GC_STATS
    Elm::GCStats stats = Elm::Allocator::instance().getCombinedStats();
    shared->objects_allocated = stats.objects_allocated;
    shared->bytes_allocated = stats.bytes_allocated;
    shared->minor_gc_count = stats.minor_gc_count;
    shared->objects_survived = stats.objects_survived;
    shared->objects_promoted = stats.objects_promoted;
    shared->bytes_freed = stats.bytes_freed;
    shared->total_minor_gc_time_ns = stats.total_minor_gc_time_ns;
    shared->min_minor_gc_time_ns = stats.min_minor_gc_time_ns;
    shared->max_minor_gc_time_ns = stats.max_minor_gc_time_ns;
    for (int i = 0; i < Elm::GCStats::HISTOGRAM_BUCKETS; i++) {
        shared->minor_time_histogram[i] = stats.minor_time_histogram[i];
    }
    shared->major_gc_count = stats.major_gc_count;
    shared->total_major_gc_time_ns = stats.total_major_gc_time_ns;
    shared->min_major_gc_time_ns = stats.min_major_gc_time_ns;
    shared->max_major_gc_time_ns = stats.max_major_gc_time_ns;
    for (int i = 0; i < Elm::GCStats::HISTOGRAM_BUCKETS; i++) {
        shared->major_time_histogram[i] = stats.major_time_histogram[i];
    }
    shared->buffers_allocated = stats.buffers_allocated;
    shared->buffers_filled = stats.buffers_filled;
    shared->concurrent_marks_started = stats.concurrent_marks_started;
    shared->mark_sweeps_completed = stats.mark_sweeps_completed;
    shared->incremental_mark_calls = stats.incremental_mark_calls;
    shared->total_incremental_mark_work_units = stats.total_incremental_mark_work_units;
    for (int i = 0; i < Elm::GCStats::NURSERY_ALLOC_BUCKETS; i++) {
        shared->nursery_alloc_size_histogram[i] = stats.nursery_alloc_size_histogram[i];
    }
    for (int i = 0; i < Elm::GCStats::OLDGEN_ALLOC_BUCKETS; i++) {
        shared->oldgen_alloc_size_histogram[i] = stats.oldgen_alloc_size_histogram[i];
    }
    for (int i = 0; i < Elm::GCStats::RESIDENCY_BUCKETS; i++) {
        shared->residency_pages[i]         = stats.residency_pages[i];
        shared->residency_page_bytes[i]    = stats.residency_page_bytes[i];
        shared->residency_live_bytes[i]    = stats.residency_live_bytes[i];
        shared->residency_garbage_bytes[i] = stats.residency_garbage_bytes[i];
        shared->residency_free_bytes[i]    = stats.residency_free_bytes[i];
    }
    shared->residency_pinned_pages         = stats.residency_pinned_pages;
    shared->residency_pinned_page_bytes    = stats.residency_pinned_page_bytes;
    shared->residency_pinned_live_bytes    = stats.residency_pinned_live_bytes;
    shared->residency_pinned_garbage_bytes = stats.residency_pinned_garbage_bytes;
    shared->residency_pinned_free_bytes    = stats.residency_pinned_free_bytes;
    shared->residency_snapshots            = stats.residency_snapshots;
    shared->im                             = stats.im;
    shared->pm                             = stats.pm;
    shared->cm                             = stats.cm;
    shared->pmin                           = stats.pmin;
    shared->rg                             = static_cast<const Elm::RegionTenureCounters&>(stats.rg);
    for (int i = 0; i < Elm::GCStats::FREELIST_CLASS_BUCKETS; i++) {
        shared->freelist_cells_by_class[i] = stats.freelist_cells_by_class[i];
        shared->freelist_bytes_by_class[i] = stats.freelist_bytes_by_class[i];
    }
    shared->freelist_large_block_count = stats.freelist_large_block_count;
    shared->freelist_large_block_bytes = stats.freelist_large_block_bytes;
    shared->freelist_snapshots         = stats.freelist_snapshots;
#endif
}

/// Adds the GC statistics in `shared`, which must not be null, to `getAccumulatedStats()`. Members of `Elm::GCStats`
/// that the record does not have are not added.
inline void accumulateFromShared(const ElmSharedTestResult* shared) {
    Elm::GCStats childStats;
    childStats.objects_allocated = shared->objects_allocated;
    childStats.bytes_allocated = shared->bytes_allocated;
    childStats.minor_gc_count = shared->minor_gc_count;
    childStats.objects_survived = shared->objects_survived;
    childStats.objects_promoted = shared->objects_promoted;
    childStats.bytes_freed = shared->bytes_freed;
    childStats.total_minor_gc_time_ns = shared->total_minor_gc_time_ns;
    childStats.min_minor_gc_time_ns = shared->min_minor_gc_time_ns;
    childStats.max_minor_gc_time_ns = shared->max_minor_gc_time_ns;
    for (int i = 0; i < Elm::GCStats::HISTOGRAM_BUCKETS; i++) {
        childStats.minor_time_histogram[i] = shared->minor_time_histogram[i];
    }
    childStats.major_gc_count = shared->major_gc_count;
    childStats.total_major_gc_time_ns = shared->total_major_gc_time_ns;
    childStats.min_major_gc_time_ns = shared->min_major_gc_time_ns;
    childStats.max_major_gc_time_ns = shared->max_major_gc_time_ns;
    for (int i = 0; i < Elm::GCStats::HISTOGRAM_BUCKETS; i++) {
        childStats.major_time_histogram[i] = shared->major_time_histogram[i];
    }
    childStats.buffers_allocated = shared->buffers_allocated;
    childStats.buffers_filled = shared->buffers_filled;
    childStats.concurrent_marks_started = shared->concurrent_marks_started;
    childStats.mark_sweeps_completed = shared->mark_sweeps_completed;
    childStats.incremental_mark_calls = shared->incremental_mark_calls;
    childStats.total_incremental_mark_work_units = shared->total_incremental_mark_work_units;
    for (int i = 0; i < Elm::GCStats::NURSERY_ALLOC_BUCKETS; i++) {
        childStats.nursery_alloc_size_histogram[i] = shared->nursery_alloc_size_histogram[i];
    }
    for (int i = 0; i < Elm::GCStats::OLDGEN_ALLOC_BUCKETS; i++) {
        childStats.oldgen_alloc_size_histogram[i] = shared->oldgen_alloc_size_histogram[i];
    }
    for (int i = 0; i < Elm::GCStats::RESIDENCY_BUCKETS; i++) {
        childStats.residency_pages[i]         = shared->residency_pages[i];
        childStats.residency_page_bytes[i]    = shared->residency_page_bytes[i];
        childStats.residency_live_bytes[i]    = shared->residency_live_bytes[i];
        childStats.residency_garbage_bytes[i] = shared->residency_garbage_bytes[i];
        childStats.residency_free_bytes[i]    = shared->residency_free_bytes[i];
    }
    childStats.residency_pinned_pages         = shared->residency_pinned_pages;
    childStats.residency_pinned_page_bytes    = shared->residency_pinned_page_bytes;
    childStats.residency_pinned_live_bytes    = shared->residency_pinned_live_bytes;
    childStats.residency_pinned_garbage_bytes = shared->residency_pinned_garbage_bytes;
    childStats.residency_pinned_free_bytes    = shared->residency_pinned_free_bytes;
    childStats.residency_snapshots            = shared->residency_snapshots;
    childStats.im                             = shared->im;
    childStats.pm                             = shared->pm;
    childStats.cm                             = shared->cm;
    childStats.pmin                           = shared->pmin;
    static_cast<Elm::RegionTenureCounters&>(childStats.rg) = shared->rg;
    for (int i = 0; i < Elm::GCStats::FREELIST_CLASS_BUCKETS; i++) {
        childStats.freelist_cells_by_class[i] = shared->freelist_cells_by_class[i];
        childStats.freelist_bytes_by_class[i] = shared->freelist_bytes_by_class[i];
    }
    childStats.freelist_large_block_count = shared->freelist_large_block_count;
    childStats.freelist_large_block_bytes = shared->freelist_large_block_bytes;
    childStats.freelist_snapshots         = shared->freelist_snapshots;

    getAccumulatedStats().combine(childStats);
}

// ============================================================================
// Helper Functions
// ============================================================================

/// Runs `cmd` in a shell and returns its exit code and output. Blocks until it has ended.
///
/// The output is what it wrote to stdout, together with the stderr of the last command in `cmd`. Except on Windows, the
/// exit code is -1 if the shell was ended by a signal. Throws `std::runtime_error` if the shell cannot be started.
inline std::pair<int, std::string> executeCommand(const std::string& cmd) {
    std::array<char, 4096> buffer;
    std::string result;

#if defined(_WIN32)
#  define _eco_popen  ::_popen
#  define _eco_pclose ::_pclose
#else
#  define _eco_popen  ::popen
#  define _eco_pclose ::pclose
#endif

    std::string fullCmd = cmd + " 2>&1";
    std::unique_ptr<FILE, decltype(&_eco_pclose)> pipe(_eco_popen(fullCmd.c_str(), "r"), _eco_pclose);

    if (!pipe) {
        throw std::runtime_error("popen() failed for command: " + cmd);
    }

    while (fgets(buffer.data(), buffer.size(), pipe.get()) != nullptr) {
        result += buffer.data();
    }

    int status = _eco_pclose(pipe.release());
#if defined(_WIN32)
    int exitCode = status;
#else
    int exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
#undef _eco_popen
#undef _eco_pclose

    return {exitCode, result};
}

/// Returns the contents of the file at `path`. Throws `std::runtime_error` if it cannot be opened.
inline std::string readFile(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open file: " + path);
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

/// Prints the lines of the compiler output `output` that start with `Registry:`, indented, and drops the rest.
inline void printCompilerDiagnostics(const std::string& output) {
    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.rfind("Registry:", 0) == 0) {
            std::cout << "  " << line << std::endl;
        }
    }
}

/// Returns the absolute path of `compiler/bin/index.js`, the script that runs the Stage 1 compiler under node.
///
/// Stage 1 is the eco compiler compiled to JavaScript by the stock Elm compiler, so these suites need no eco compiler
/// that eco itself has built. The script is looked for relative to the working directory and the two directories above
/// it. If it is in none of them, the result is a fixed path under `/work`, which may not exist.
inline std::string getGuidaPath() {
    std::vector<std::string> candidates = {
        "compiler/bin/index.js",
        "../compiler/bin/index.js",
        "../../compiler/bin/index.js",
    };

    for (const auto& path : candidates) {
        if (std::filesystem::exists(path)) {
            return std::filesystem::absolute(path).string();
        }
    }

    return "/work/compiler/bin/index.js";
}

/// Returns the shell assignment, with a space after it, that makes `compiler/bin/index.js` load the compiler built in
/// this build tree. Without it the script could load the one in the `build` directory of the source tree, so a test
/// binary built elsewhere could test another compiler. Empty if `BUILD_DIR` was not defined for the build.
inline std::string getGuidaEnv() {
#ifdef BUILD_DIR
    return "GUIDA_JS_PATH=\"" + std::string(BUILD_DIR) + "/compiler/build-xhr/bin/guida.js\" ";
#else
    return "";
#endif
}

/// Returns the text between the quotes of the first `Expected output: "..."` in `content`, or an empty string if there
/// is none. It stands in for a CHECK line in a test that has no CHECK lines.
inline std::string extractExpectedOutput(const std::string& content) {
    std::regex pattern(R"(Expected output:\s*\"([^\"]+)\")");
    std::smatch match;
    if (std::regex_search(content, match, pattern)) {
        return match[1].str();
    }
    return "";
}

using eco_test::CheckPattern;
using eco_test::trimCheckPattern;
using eco_test::patternMatches;

/// Matches `patterns` against `output` and returns the first failure, or an empty string if there is none.
///
/// The patterns may match in any order, except that a CHECK-SAME or CHECK-NEXT must match after the match before it, on
/// the same or the next line. The Elm programs' CHECK lines have not been checked for order, so a failure to match in
/// order would not show a fault.
inline std::string verifyE2EPatterns(const std::string& output,
                                     const std::vector<CheckPattern>& patterns) {
    return eco_test::verifyPatterns(output, patterns, eco_test::CheckOrder::Unordered);
}

/// Returns the patterns of the CHECK lines in the Elm source `content`: `-- CHECK:`, `-- CHECK-NOT:` and the other
/// forms that `CheckPatterns.hpp` lists. Throws `std::runtime_error` on an unknown form.
inline std::vector<CheckPattern> extractCheckPatterns(const std::string& content) {
    return eco_test::extractCheckPatterns(content,
                                           "-- CHECK:",
                                           "-- CHECK-NOT:");
}

/// Returns the patterns of the CHECK-MLIR lines in the Elm source `content`: `-- CHECK-MLIR:`, `-- CHECK-MLIR-NOT:` and
/// the other forms. They are for the MLIR the compiler makes of the test, not for the program's output. A test can use
/// them to show that an optimisation was applied, when the program prints the same with and without it. Throws
/// `std::runtime_error` on an unknown form.
inline std::vector<CheckPattern> extractCheckMlirPatterns(const std::string& content) {
    return eco_test::extractCheckPatterns(content,
                                           "-- CHECK-MLIR:",
                                           "-- CHECK-MLIR-NOT:");
}

/// Returns the path of `ecoc`, the tool that `readMlirAsText` prints MLIR with.
///
/// It is looked for in the working directory's build tree, taking the directory and the two above it as the tree's root
/// in turn, and then in this build's tree. If it is in none of them, the result is where this build puts it, so that an
/// error message can name the place.
inline std::string getEcocPath() {
    std::vector<std::string> candidates = {
        "runtime/src/codegen/ecoc",
        "../runtime/src/codegen/ecoc",
        "../../runtime/src/codegen/ecoc",
#ifdef BUILD_DIR
        std::string(BUILD_DIR) + "/runtime/src/codegen/ecoc",
#endif
    };

    for (const auto& path : candidates) {
        if (std::filesystem::exists(path)) {
            return std::filesystem::absolute(path).string();
        }
    }

#ifdef BUILD_DIR
    return std::string(BUILD_DIR) + "/runtime/src/codegen/ecoc";
#else
    return "runtime/src/codegen/ecoc";
#endif
}

/// Returns the MLIR module in the file at `mlirPath` as text, whether the file holds bytecode or text.
///
/// The text is what `ecoc` prints, anything it writes to stderr included. Throws `std::runtime_error` if `ecoc` fails.
inline std::string readMlirAsText(const std::string& mlirPath) {
    std::string ecoc = getEcocPath();
    std::string cmd = "\"" + ecoc + "\" --emit=mlir \"" + mlirPath + "\"";
    auto [exitCode, output] = executeCommand(cmd);
    if (exitCode != 0) {
        throw std::runtime_error(
            "ecoc --emit=mlir failed for " + mlirPath +
            " (exit " + std::to_string(exitCode) + "): " + output.substr(0, 400));
    }
    return output;
}

// ============================================================================
// Compilation
// ============================================================================

/// The outcome of compiling one test to MLIR. If `success`, the MLIR is in the file at `mlirPath`.
struct CompileResult {
    std::string elmPath;
    std::string mlirPath;
    bool success;
    std::string errorMessage;  ///< Empty if `success`.
};

/// Returns whether the MLIR file at `mlirPath` is missing or older than the Elm file at `elmPath`.
///
/// Nothing but the two times is looked at. A change to a module that the test imports, to the compiler, or to the flags
/// or environment of the compile goes unnoticed, and the old MLIR is used until it is deleted, which the build's
/// `clean` target does.
inline bool needsRecompile(const std::string& elmPath, const std::string& mlirPath) {
    if (!std::filesystem::exists(mlirPath)) {
        return true;
    }
    auto elmTime = std::filesystem::last_write_time(elmPath);
    auto mlirTime = std::filesystem::last_write_time(mlirPath);
    return elmTime > mlirTime;
}

/// Returns where the MLIR of the test at `elmPath` is kept under the fixture directory `testDir`. Only the name of the
/// Elm file matters, not its directory.
inline std::string getMlirPath(const std::string& testDir, const std::string& elmPath) {
    std::string filename = std::filesystem::path(elmPath).stem().string();
    return testDir + "/eco-stuff/mlir/" + filename + ".mlir";
}

/// Creates the directory that `getMlirPath` puts files in, if it does not exist.
inline void ensureMlirDirExists(const std::string& testDir) {
    std::string mlirDir = testDir + "/eco-stuff/mlir";
    std::filesystem::create_directories(mlirDir);
}

/// Returns whether `ECO_E2E_DEV_MODE` asks for dev mode, by being set to something other than an empty string or `0`.
inline bool e2eDevMode() {
    const char* e = std::getenv("ECO_E2E_DEV_MODE");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

/// Returns the build-mode flags of a compile, with a space before each. The string is a literal.
///
/// They normally select optimized mode, so that the suites test what standard builds use whatever the defaults of dev
/// mode are, and allow `Debug`, which the test programs print with. If `e2eDevMode()`, there are no flags, which
/// selects dev mode; `Debug` is allowed there. The kept MLIR files do not record the mode, so delete them when changing
/// it.
inline const char* e2eModeFlags() {
    return e2eDevMode() ? "" : " --optimize --debug";
}

/// Returns whether the CHECK-MLIR lines of the test with source `content` apply in this run. They do unless dev mode is
/// asked for and the test has the line `-- CHECK-MODE: optimized`. In dev mode, throws `std::runtime_error` if a
/// `-- CHECK-MODE:` line has another value.
inline bool mlirChecksApply(const std::string& content) {
    return !(e2eDevMode() && eco_test::checkModeOptimizedDirective(content));
}

/// Compiles the test at `elmPath`, in the fixture directory `testDir`, to MLIR with the Stage 1 compiler, unless
/// `needsRecompile` says that the MLIR it has is current.
///
/// `buildDir` names a cache directory of the compiler's own. Compiles that run at the same time must have different
/// ones. `extraFlags` is added to the command line as it is, and must start with a space unless it is empty. The test's
/// `-- TEXT-MLIR:` and `-- CONFIG:` lines add the flags they call for.
///
/// A failed compile is reported in the result, and so is a malformed `-- CONFIG:` line. Throws `std::runtime_error` if
/// the compiler's shell cannot be started, and may do so if the test cannot be read.
inline CompileResult compileElmToMlir(const std::string& testDir, const std::string& elmPath, const std::string& buildDir = "", const std::string& extraFlags = "") {
    CompileResult result;
    result.elmPath = elmPath;
    result.mlirPath = getMlirPath(testDir, elmPath);
    result.success = false;

    if (!needsRecompile(elmPath, result.mlirPath)) {
        result.success = true;
        return result;
    }

    std::string guidaPath = getGuidaPath();
    std::string textMlirFlag = getTextMlirFlag();
    if (textMlirFlag.empty() && eco_test::textMlirDirective(readFile(elmPath))) textMlirFlag = " --text-mlir";

    std::string configFlag;
    try {
        if (auto json = eco_test::configDirective(readFile(elmPath))) {
            const std::string configPath = result.mlirPath + ".config.json";
            std::ofstream(configPath, std::ios::binary) << *json << "\n";
            configFlag = " --config=\"" + configPath + "\"";
        }
    } catch (const std::exception& e) {
        result.errorMessage = std::string("bad test directive: ") + e.what();
        return result;
    }

    // The script gives node a big stack. The compiler recurses deeply on very wide programs, and with the usual stack
    // it can overflow, write a truncated file and still exit with 0.
    std::string compileCmd = "cd \"" + testDir + "\" && " + getGuidaEnv() + "sh -c '" + kNodeBigStackScript + "' sh \"" + guidaPath +
                             "\" make \"" + elmPath + "\" --output=\"" + result.mlirPath + "\"" + e2eModeFlags() + textMlirFlag + configFlag;
    if (!buildDir.empty()) {
        compileCmd += " --builddir=\"" + buildDir + "\"";
    }
    if (!extraFlags.empty()) {
        compileCmd += extraFlags;
    }

    auto [exitCode, output] = executeCommand(compileCmd);
    printCompilerDiagnostics(output);

    if (exitCode != 0) {
        std::filesystem::remove(result.mlirPath);

        std::ostringstream msg;
        msg << "Guida compilation failed (exit code " << exitCode << ")\n";
        msg << "Command: " << compileCmd << "\n";
        msg << "Output:\n" << output.substr(0, 1000);
        result.errorMessage = msg.str();
        return result;
    }

    if (!std::filesystem::exists(result.mlirPath)) {
        std::ostringstream msg;
        msg << "MLIR file not generated: " << result.mlirPath << "\n";
        msg << "Compiler output:\n" << output;
        result.errorMessage = msg.str();
        return result;
    }

    result.success = true;
    return result;
}

/// Returns the start of the shell command that compiles a `-- COMPILE-ERROR:` test: the executable that
/// `ECO_E2E_COMPILER` names, such as a native `eco`, or by default the Stage 1 compiler.
///
/// The variable has no effect on the tests that are run. Their MLIR is kept by file time alone, so the output of two
/// compilers would be mixed.
inline std::string compileErrorCompilerCommand() {
    if (const char* c = std::getenv("ECO_E2E_COMPILER"); c && *c) {
        return "\"" + std::string(c) + "\"";
    }
    return getGuidaEnv() + "sh -c '" + kNodeBigStackScript + "' sh \"" + getGuidaPath() + "\"";
}

/// Compiles the `-- COMPILE-ERROR:` test at `elmPath` and returns why it fails, or an empty string if it passes.
///
/// It passes if the compiler exits with a code other than 0, leaves no MLIR file, and prints something that matches the
/// test's CHECK lines, as `verifyE2EPatterns` matches them. A test without CHECK lines fails. The compile is made each
/// time. `buildDir` and `extraFlags` are as for `compileElmToMlir`, but `buildDir` must not be empty. `-- CONFIG:` and
/// `-- TEXT-MLIR:` lines have no effect.
inline std::string runCompileErrorTest(const std::string& testDir, const std::string& elmPath,
                                       const std::string& buildDir, const std::string& extraFlags) {
    std::vector<CheckPattern> patterns;
    try {
        patterns = extractCheckPatterns(readFile(elmPath));
    } catch (const std::exception& e) {
        return std::string("bad test directive: ") + e.what();
    }
    if (patterns.empty()) {
        return "a COMPILE-ERROR test needs CHECK lines describing the error report";
    }
    const std::string out = testDir + "/eco-stuff/mlir/" + buildDir + ".compile-error.mlir";
    std::string cmd = "cd \"" + testDir + "\" && " + compileErrorCompilerCommand() +
                      " make \"" + elmPath + "\" --output=\"" + out + "\" --builddir=\"" + buildDir + "\"" + e2eModeFlags() + extraFlags;
    auto [exitCode, output] = executeCommand(cmd);
    const bool produced = std::filesystem::exists(out);
    std::filesystem::remove(out);
    if (exitCode == 0 || produced) {
        return "compiled, but a compile error was expected\nOutput:\n" + output.substr(0, 2000);
    }
    std::string err = verifyE2EPatterns(output, patterns);
    if (!err.empty()) {
        err += "\nCompiler output (exit code " + std::to_string(exitCode) + "):\n" + output.substr(0, 4000);
    }
    return err;
}

/// Runs the `-- COMPILE-ERROR:` tests at `elmPaths` and returns what `runCompileErrorTest` gives for each, in the same
/// order.
///
/// The first runs alone, because it may have to fill the package caches that the compiles share. The rest run in groups
/// of `getMaxParallelCompilations()`, each group starting when the one before has ended.
inline std::vector<std::string> runCompileErrorTests(const std::string& testDir,
                                                     const std::vector<std::string>& elmPaths,
                                                     const std::string& extraFlags) {
    std::vector<std::string> errors(elmPaths.size());
    if (elmPaths.empty()) return errors;
    ensureMlirDirExists(testDir);
    auto stem = [](const std::string& p) { return std::filesystem::path(p).stem().string(); };
    errors[0] = runCompileErrorTest(testDir, elmPaths[0], stem(elmPaths[0]), extraFlags);
    for (size_t start = 1; start < elmPaths.size(); start += getMaxParallelCompilations()) {
        const size_t end = std::min(elmPaths.size(), start + getMaxParallelCompilations());
        std::vector<std::future<std::string>> batch;
        for (size_t i = start; i < end; i++) {
            const std::string elmPath = elmPaths[i];
            batch.push_back(std::async(std::launch::async, [testDir, elmPath, extraFlags, stem]() {
                return runCompileErrorTest(testDir, elmPath, stem(elmPath), extraFlags);
            }));
        }
        for (size_t i = start; i < end; i++) errors[i] = batch[i - start].get();
    }
    return errors;
}

/// Compiles the tests at `elmPaths` whose MLIR is not current, printing progress, and returns a result for each test in
/// `elmPaths`, in the same order. `suiteName` is only printed.
///
/// The first compile runs alone, because it may have to fill the package caches that the compiles share. The rest run
/// up to `getMaxParallelCompilations()` at a time, each with a compiler cache directory named after its test. An
/// exception from `compileElmToMlir` is passed on.
inline std::vector<CompileResult> compileAllElmTests(const std::string& testDir,
                                                       const std::string& suiteName,
                                                       const std::vector<std::string>& elmPaths,
                                                       const std::string& extraFlags = "") {
    std::vector<CompileResult> results;
    results.resize(elmPaths.size());

    ensureMlirDirExists(testDir);

    size_t total = elmPaths.size();
    size_t compiled = 0;
    size_t skipped = 0;
    size_t failed = 0;

    std::cout << "Compiling " << total << " " << suiteName << " tests (parallel with --builddir)..." << std::endl;

    std::vector<size_t> needsCompile;
    for (size_t i = 0; i < elmPaths.size(); i++) {
        const auto& elmPath = elmPaths[i];
        std::string mlirPath = getMlirPath(testDir, elmPath);

        if (!needsRecompile(elmPath, mlirPath)) {
            skipped++;
            CompileResult result;
            result.elmPath = elmPath;
            result.mlirPath = mlirPath;
            result.success = true;
            results[i] = result;
        } else {
            needsCompile.push_back(i);
        }
    }

    if (needsCompile.empty()) {
        std::cout << "  All " << skipped << " tests cached, nothing to compile" << std::endl;
        return results;
    }

    std::cout << "  " << skipped << " cached, " << needsCompile.size() << " to compile" << std::endl;

    if (!needsCompile.empty()) {
        size_t firstIdx = needsCompile[0];
        const auto& firstPath = elmPaths[firstIdx];
        std::string filename = std::filesystem::path(firstPath).stem().string();

        std::cout << "  [1/" << needsCompile.size() << "] " << filename << " (initial)" << std::flush;
        auto result = compileElmToMlir(testDir, firstPath, filename, extraFlags);
        results[firstIdx] = result;

        if (result.success) {
            std::cout << " ok" << std::endl;
            compiled++;
        } else {
            std::cout << " FAILED" << std::endl;
            failed++;
        }
    }

    if (needsCompile.size() > 1) {
        std::cout << "  Compiling remaining " << (needsCompile.size() - 1)
                  << " tests (max " << getMaxParallelCompilations() << " parallel)..." << std::endl;

        // A compile that is running.
        struct ActiveCompile {
            std::future<CompileResult> future;
            size_t resultIdx;
            std::string filename;
        };
        std::vector<ActiveCompile> active;

        size_t nextToStart = 1;
        size_t progressCount = 2;

        auto startNext = [&]() {
            if (nextToStart < needsCompile.size()) {
                size_t idx = needsCompile[nextToStart];
                const auto& elmPath = elmPaths[idx];
                std::string filename = std::filesystem::path(elmPath).stem().string();
                std::string td = testDir;
                std::string ef = extraFlags;

                active.push_back({
                    std::async(std::launch::async, [td, elmPath, filename, ef]() {
                        return compileElmToMlir(td, elmPath, filename, ef);
                    }),
                    idx,
                    filename
                });
                nextToStart++;
            }
        };

        while (active.size() < getMaxParallelCompilations() && nextToStart < needsCompile.size()) {
            startNext();
        }

        while (!active.empty()) {
            size_t completedIdx = 0;
            while (true) {
                for (size_t i = 0; i < active.size(); i++) {
                    if (active[i].future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
                        completedIdx = i;
                        goto found;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            found:

            auto& done = active[completedIdx];
            auto result = done.future.get();
            results[done.resultIdx] = result;

            std::cout << "  [" << progressCount << "/" << needsCompile.size() << "] " << done.filename;
            if (result.success) {
                std::cout << " ok" << std::endl;
                compiled++;
            } else {
                std::cout << " FAILED" << std::endl;
                failed++;
            }
            progressCount++;

            active.erase(active.begin() + completedIdx);
            startNext();
        }
    }

    std::cout << "Compilation complete: " << compiled << " compiled, "
              << skipped << " cached, " << failed << " failed" << std::endl;

    return results;
}

// ============================================================================
// Running a program in the child
// ============================================================================

/// Returns the calling thread's JIT runner, made on the first call. The reference is valid until the thread ends.
inline eco::EcoRunner& getRunner() {
    static thread_local eco::EcoRunner runner;
    return runner;
}

/// Sends a payload of the outgoing port `echoOut` back to the program on the incoming port `echoIn`. It is the
/// subscriber of `echoOut`, called on the program's thread. The value is queued, and the program receives it later.
///
/// If the two ports have the same payload type, the value goes back as it is. If they differ, as in a test of what a
/// wrong value does, it goes through JSON text, as it would with a JavaScript host. A value that `echoIn` refuses ends
/// the process with status 1 and the reason on stderr, to match what a port does in a program compiled to JavaScript.
inline void portEchoBounce(const eco_value* payload, void* /*user*/) {
    eco_port* in = eco_port_get("echoIn");
    const eco_type want = eco_port_type(in);
    eco_owned_value* value = nullptr;
    if (eco_value_type(payload) == want) {
        value = eco_value_retain(payload);
    } else {
        std::string error;
        value = ecojson::fromJson(want, ecojson::toJson(payload), &error, {"echoIn"});
        if (!value) {
            std::fprintf(stderr, "%s\n", error.c_str());
            std::fflush(stderr);
            std::exit(1);
        }
    }
    if (eco_port_send_value(in, value) == 2) {
        std::fprintf(stderr, "%s\n", eco_last_error());
        std::fflush(stderr);
        std::exit(1);
    }
}

/// Returns the text that `setRunFlags` was last given, for `produceFlags` to read. The reference is valid for the rest
/// of the process.
inline std::string& pendingFlagsText() {
    static std::string text;
    return text;
}

/// Builds the program's flags, of the type `flagsType`, from the JSON of `pendingFlagsText()`, and returns them with
/// one reference for the caller. Returns null, meaning no flags, if the text is empty.
///
/// This is the `PlatformRuntime::FlagsProducer` of these tests. JSON that does not fit the type ends the process with
/// status 1 and the reason on stderr, to match what the start of a program compiled to JavaScript does.
inline Elm::snapshot::Snapshot* produceFlags(uint32_t flagsType, void* /*user*/) {
    const std::string& text = pendingFlagsText();
    if (text.empty()) return nullptr;
    std::string error;
    eco_owned_value* o = ecojson::fromJson(flagsType, text, &error);
    if (!o) {
        std::fprintf(stderr, "%s\n", error.c_str());
        std::fflush(stderr);
        std::exit(1);
    }
    return reinterpret_cast<Elm::snapshot::Snapshot*>(o);
}

/// Makes the JSON in `text` the flags of the programs this process runs from now on. An empty string means none.
///
/// The value is built when a program starts, because only then is the type of its flags known.
inline void setRunFlags(const std::string& text) {
    pendingFlagsText() = text;
    auto& platform = Elm::Platform::PlatformRuntime::instance();
    platform.clearPendingFlags();
    platform.setFlagsProducer(&produceFlags, nullptr);
}

// The host side of `eco-divergence/src/PortBytesEmitTest.elm`, which tests emits: a host sending Bytes on a port by
// writing them into memory that the runtime gives it. The program sends requests on `emitOut`. The host answers each
// one on `emitIn` with the Bytes that the request asks for, and on `emitVerdict` with 1 or 0: whether the emit did what
// was expected of it, on the path that was expected. The paths are told apart by the runtime's emit counters.
// `onRequest` lists the requests.
namespace emit_harness {

/// Returns the thread that answers the last request of kind 6, or a thread object with no thread. The reference is
/// valid for the rest of the process.
inline std::thread& worker() {
    static std::thread t;
    return t;
}

/// Waits until `worker()` has ended, if there is one.
inline void joinWorker() {
    if (worker().joinable()) worker().join();
}

/// Returns the port `emitIn`. The reference is valid for the rest of the process.
inline const eco::Port& emitIn() {
    static const eco::Port port{"emitIn"};
    return port;
}

/// Returns the port `emitVerdict`. The reference is valid for the rest of the process.
inline const eco::Port& emitVerdict() {
    static const eco::Port port{"emitVerdict"};
    return port;
}

/// Emits the bytes of `body` on `emitIn` in reverse order, asking for `capacity` bytes, which must be at least the size
/// of `body`.
inline eco::EmitResult emitReversed(std::span<const std::byte> body, std::size_t capacity) {
    return emitIn().emit(capacity, [body](std::span<std::byte> out) {
        const std::size_t n = body.size();
        for (std::size_t i = 0; i < n; ++i) out[i] = body[n - 1 - i];
        return n;
    });
}

/// Emits the one byte `b` on `port`, ignoring any failure.
inline void emitByte(const eco::Port& port, std::uint8_t b) {
    port.emit(1, [b](std::span<std::byte> out) {
        out[0] = std::byte{b};
        return std::size_t{1};
    });
}

/// The runtime's emit counters at one moment, named as in `PortRuntime::EmitStats`. They count since the process
/// started.
struct Counts {
    std::uint64_t direct, offHeap, fallback, shrunk;
};

/// Returns the emit counters now. Each is read separately, so an emit on another thread may show in only some.
inline Counts counts() {
    const auto& s = Elm::Platform::PortRuntime::instance().emitStats();
    return Counts{s.direct.load(), s.offHeap.load(), s.fallback.load(), s.shrunk.load()};
}

/// The ways an emitted value can be made, for `tookPath`. `Direct` is in the program's heap, during a delivery.
/// `OffHeap` is off the heap, outside a delivery or on another thread. `Fallback` is off the heap in a delivery,
/// because the heap could not supply the memory. `DirectOrFallback` is not a way of its own but accepts either of the
/// two.
enum Path { Direct, OffHeap, Fallback, DirectOrFallback };

/// Returns whether the counters show exactly one emit since `before` was taken, made by `path`.
///
/// An emit during a delivery is direct unless the heap cannot supply the memory without a collection, or is made to
/// refuse it, when falling back is correct too. A request that only needs an emit during a delivery should therefore
/// ask for `DirectOrFallback`.
inline bool tookPath(const Counts& before, Path path) {
    const Counts now = counts();
    const std::uint64_t d = now.direct - before.direct, o = now.offHeap - before.offHeap,
                        f = now.fallback - before.fallback;
    if (d + o + f != 1) return false;
    switch (path) {
        case Direct: return d == 1;
        case OffHeap: return o == 1;
        case Fallback: return f == 1;
        default: return d == 1 || f == 1;
    }
}

/// Answers one request from the program. It is the subscriber of `emitOut`, called on the program's thread.
///
/// The first byte of a request says what is asked for, and the rest is its body. The answer is the reversed body,
/// unless said otherwise, and the verdict is 1 if the emit is queued and is made as described:
///
/// - 0: an emit with exactly the capacity needed, direct or fallen back.
/// - 1: the same with more than half as much capacity again. If the body has 20000 bytes or more and the emit is
///   direct, the runtime must also have kept the large value and shortened it in place.
/// - 2: the same with more than four times the capacity needed.
/// - 3: an emit whose fill function cancels. It must be reported as cancelled and not be counted. The answer is the
///   result code.
/// - 4: an emit whose fill function emits again. The inner one must be refused as nested. The answer is its result
///   code.
/// - 5: an emit from another thread, off the heap, while this function waits for it.
/// - 6: an emit from another thread, off the heap, which reads the body from a retained copy of the request. The thread
///   starts it when this function is about to return, or later, and sends the verdict itself.
/// - 7: an emit for which the heap is made to supply no memory. It must fall back.
/// - 8: as 0, but the emit must be direct, and a collection is forced before the value is delivered. The runtime aborts
///   the process if that does not move the value.
///
/// Any other first byte gets the verdict 0 and no answer. An empty request gets neither.
inline void onRequest(const eco::Value& request) {
    joinWorker();
    const std::span<const uint8_t> raw = request.asBytes();
    const std::span<const std::byte> all(reinterpret_cast<const std::byte*>(raw.data()), raw.size());
    if (all.empty()) return;
    const int op = static_cast<int>(all[0]);
    const std::span<const std::byte> body = all.subspan(1);
    const std::size_t len = body.size();
    const Counts before = counts();
    bool ok = false;
    switch (op) {
        case 0:
            ok = emitReversed(body, len) == eco::EmitResult::Queued && tookPath(before, DirectOrFallback);
            break;
        case 8:
            Elm::Platform::PortRuntime::instance().setCollectAtNextDrainForTest(true);
            ok = emitReversed(body, len) == eco::EmitResult::Queued && tookPath(before, Direct);
            break;
        case 1: {
            ok = emitReversed(body, len + len / 2 + 1) == eco::EmitResult::Queued && tookPath(before, DirectOrFallback);
            const Counts now = counts();
            if (len >= 20000 && now.direct != before.direct) ok = ok && now.shrunk == before.shrunk + 1;
            break;
        }
        case 2:
            ok = emitReversed(body, 4 * len + 64) == eco::EmitResult::Queued && tookPath(before, DirectOrFallback);
            break;
        case 3: {
            const eco::EmitResult rc = emitIn().emit(len, [](std::span<std::byte>) {
                return std::optional<std::size_t>();
            });
            const Counts now = counts();
            ok = rc == eco::EmitResult::Cancelled && now.direct == before.direct && now.fallback == before.fallback &&
                 now.offHeap == before.offHeap;
            emitByte(emitIn(), static_cast<std::uint8_t>(rc));
            break;
        }
        case 4: {
            eco::EmitResult inner = eco::EmitResult::Queued;
            const eco::EmitResult outer = emitIn().emit(1, [&inner](std::span<std::byte> out) {
                inner = emitIn().emit(1, [](std::span<std::byte>) { return std::size_t{0}; });
                out[0] = std::byte{static_cast<std::uint8_t>(inner)};
                return std::size_t{1};
            });
            ok = outer == eco::EmitResult::Queued && inner == eco::EmitResult::Nested &&
                 tookPath(before, DirectOrFallback);
            break;
        }
        case 5: {
            std::vector<std::byte> copy(body.begin(), body.end());
            eco::EmitResult rc = eco::EmitResult::NotAPort;
            std::thread t([&] { rc = emitReversed(copy, copy.size()); });
            t.join();
            ok = rc == eco::EmitResult::Queued && tookPath(before, OffHeap);
            break;
        }
        case 6: {
            eco::Owned owned = request.retain();
            static std::atomic<bool> returned{false};
            returned.store(false);
            worker() = std::thread([owned = std::move(owned)] {
                while (!returned.load()) std::this_thread::yield();
                const Counts mine = counts();
                const std::span<const uint8_t> kept = owned.root().asBytes();
                const std::span<const std::byte> b =
                    std::span<const std::byte>(reinterpret_cast<const std::byte*>(kept.data()), kept.size()).subspan(1);
                const bool good = emitReversed(b, b.size()) == eco::EmitResult::Queued && tookPath(mine, OffHeap);
                emitByte(emitVerdict(), good ? 1 : 0);
            });
            returned.store(true);  // Everything this function needs has been done.
            return;
        }
        case 7: {
            Elm::Platform::PortRuntime::instance().setEmitForceOffHeapForTest(true);
            const eco::EmitResult rc = emitReversed(body, len);
            Elm::Platform::PortRuntime::instance().setEmitForceOffHeapForTest(false);
            ok = rc == eco::EmitResult::Queued && tookPath(before, Fallback);
            break;
        }
        default:
            break;
    }
    emitByte(emitVerdict(), ok ? 1 : 0);
}

}  // namespace emit_harness

/// Subscribes the hosts of the port tests to their outgoing ports: the echo from `echoOut` to `echoIn`, the direct
/// builders and lent buffers of `DirectHarness.hpp`, the host without unwind information, and the emit host. Only the
/// first call in a process does anything.
///
/// A program that has none of these ports is not affected. It is called before the program has registered its ports,
/// which also tests that a host may subscribe that early.
inline void installPortEchoBounce() {
    static bool installed = false;
    if (!installed) {
        installed = true;
        eco_port_subscribe_value(eco_port_get("echoOut"), portEchoBounce, nullptr, nullptr);
        directharness::install();
        ecoTestInstallNoCfiHost();
        static const eco::Port emitOut{"emitOut"};
        static eco::Subscription emitSub = emitOut.subscribe(&emit_harness::onRequest);
        (void)emitSub;
    }
}

/// Returns the JSON after the first `-- FLAGS:` in the Elm source `elmContent` that is at the start of a line, without
/// the spaces around it, or an empty string if there is none. The JSON is not checked.
inline std::string extractFlagsDirective(const std::string& elmContent) {
    // Elsewhere in a line it may be prose that mentions the directive, as in a module's doc comment.
    const std::string marker = "-- FLAGS:";
    size_t pos = 0;
    while (true) {
        pos = elmContent.find(marker, pos);
        if (pos == std::string::npos) return std::string();
        if (pos == 0 || elmContent[pos - 1] == '\n') break;
        pos += marker.size();
    }
    size_t start = pos + marker.size();
    size_t end = elmContent.find('\n', start);
    if (end == std::string::npos) end = elmContent.size();
    std::string json = elmContent.substr(start, end - start);
    size_t b = json.find_first_not_of(" \t\r");
    size_t e = json.find_last_not_of(" \t\r");
    if (b == std::string::npos) return std::string();
    return json.substr(b, e - b + 1);
}

/// Returns `opts` with the changes made for each program that is run: `main` runs on a new thread with the big stack
/// that a native executable gives it, and `eager` is on if `ECO_JIT_EAGER` is `1`.
///
/// The JIT loader obeys that variable itself. Setting the option too states the mode the tests run in.
inline eco::EcoRunner::Options programRunOptions(eco::EcoRunner::Options opts) {
    opts.programThread = true;
    if (const char* e = std::getenv("ECO_JIT_EAGER"); e && std::string(e) == "1")
        opts.eager = true;
    return opts;
}

/// Runs a test in test mode, in this process, and returns if it passes. Throws `std::runtime_error` with the reason if
/// it does not, or if a file cannot be read.
///
/// The test at `elmPath` was compiled to `mlirPath`. It passes if its CHECK-MLIR lines match the MLIR, where they
/// apply; the program is loaded and runs to the end of `main`; and its CHECK lines match what it printed through the
/// runtime. Without CHECK lines, an `Expected output:` text must appear in the output instead. A test with neither
/// passes when `main` returns. The program's exit code is not checked. The test also fails if the heap does not use the
/// region nursery, unless the environment asks for the legacy one (`eco_test::requireRegionNursery`).
///
/// The program's flags are its `-- FLAGS:` line, or else `flags`, or else none. The call discards every heap in the
/// process, so no program may be running. A program that ends the process does not return here.
inline void runElmTestFromMlir(const std::string& mlirPath,
                               const std::string& elmPath,
                               const std::optional<ElmE2EBase::StressFlags>& flags = std::nullopt) {
    std::string elmContent = readFile(elmPath);
    auto checkPatterns = extractCheckPatterns(elmContent);
    auto checkMlirPatterns = extractCheckMlirPatterns(elmContent);
    std::string expectedOutput = extractExpectedOutput(elmContent);

    if (checkPatterns.empty() && !expectedOutput.empty()) {
        checkPatterns.push_back({expectedOutput, /*negated=*/false});
    }

    if (!std::filesystem::exists(mlirPath)) {
        throw std::runtime_error("MLIR file not found: " + mlirPath +
                                 " (should have been compiled in Phase 1)");
    }

    // Checked before the program runs, so that wrong MLIR is reported as such and not as the crash or the wrong output
    // that it may lead to.
    if (!checkMlirPatterns.empty() && mlirChecksApply(elmContent)) {
        std::string mlirText = readMlirAsText(mlirPath);
        std::string error = verifyE2EPatterns(mlirText, checkMlirPatterns);
        if (!error.empty()) {
            std::ostringstream msg;
            msg << "MLIR-shape check failed: " << error << "\n";
            msg << "MLIR file: " << mlirPath;
            throw std::runtime_error(msg.str());
        }
    }

    {
        std::string flagsDirective = extractFlagsDirective(elmContent);
        setRunFlags(!flagsDirective.empty() ? flagsDirective : flags.has_value() ? flags->toJson() : std::string());
    }

    installPortEchoBounce();

    // The reset must come after the two calls above. They register GC roots, which gives this thread a heap, and only
    // one thread of a process may have one. The reset destroys that heap, so the program's own thread can have the only
    // one. The flags, the hosts and their subscriptions are kept across a reset, and the runtime registers its roots
    // again on the program's heap.
    auto& runner = getRunner();
    runner.reset();
    eco_test::requireRegionNursery();
    runner.setOptions(programRunOptions(runner.getOptions()));

    auto result = runner.runFile(mlirPath);

    if (!result.success) {
        std::ostringstream msg;
        msg << "JIT execution failed: " << result.errorMessage << "\n";
        msg << "Output:\n" << result.output.substr(0, 500);
        throw std::runtime_error(msg.str());
    }

    if (!checkPatterns.empty()) {
        std::string error = verifyE2EPatterns(result.output, checkPatterns);
        if (!error.empty()) {
            std::ostringstream msg;
            msg << error << "\n";
            msg << "Actual output:\n" << result.output.substr(0, e2eOutputLimit());
            if (result.output.length() > e2eOutputLimit()) {
                msg << "\n... (truncated)";
            }
            throw std::runtime_error(msg.str());
        }
    }
}

// ============================================================================
// Running a program in process mode
// ============================================================================
namespace detail {

/// What the exit handler of a child in process mode needs to report the program's end.
struct ProcessOutputState {
    /// The child's report, mapped for the rest of the process, or null before a program is run.
    ElmSharedTestResult* shared = nullptr;
    /// What the program has printed through the runtime, or null before a program is run. Never freed, because the
    /// exit handler reads it. A thread-local buffer, such as the runner's own, would not do: `std::exit` destroys those
    /// of the thread that calls it before it runs the handlers.
    std::ostringstream* stream = nullptr;
};

/// Returns the process's state, which is never destroyed, so an exit handler may use it.
inline ProcessOutputState& processOutputState() {
    static ProcessOutputState* st = new ProcessOutputState();
    return *st;
}

/// Writes the program's output so far and `exitCode` to the child's report, and marks the program as ended. Does
/// nothing if there is no report or this has been done.
inline void publishProcessOutput(int exitCode) {
    auto& st = processOutputState();
    if (!st.shared || st.shared->programExited) return;
    std::string out = st.stream ? st.stream->str() : std::string();
    const size_t cap = sizeof(st.shared->output) - 1;
    if (out.size() > cap) {
        st.shared->outputTruncated = true;
        out.resize(cap);
    }
    std::memcpy(st.shared->output, out.data(), out.size());
    st.shared->output[out.size()] = '\0';
    st.shared->programExitCode = exitCode;
    st.shared->programExited = true;
}

/// Copies the counts of the box census to `shared` and, if any box was counted, writes the census's table to the file
/// that `ECO_BOX_CENSUS_OUT` names, except on Windows. A file that cannot be opened is reported on stderr only. Does
/// nothing if the census is off or `shared` is null.
///
/// The runtime would write the table when the process exits, but a child normally ends with `std::_Exit`, which runs no
/// exit handlers.
inline void recordBoxCensus(ElmSharedTestResult* shared) {
    if (!shared || !eco_box_census_on) return;
    eco_box_census_totals(shared->boxes);
    shared->boxesRecorded = true;
    (void)eco_box_census_write(std::getenv("ECO_BOX_CENSUS_OUT"));
}

/// Reports the end of the program from an exit handler, for a program that calls `std::exit`. GC statistics are not
/// copied.
inline void processOutputAtExit() {
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    publishProcessOutput(eco_get_exit_code());
    recordBoxCensus(processOutputState().shared);
}

} // namespace detail

/// Runs a test in process mode, in this process, and returns the program's exit code if `main` returns. If the program
/// calls `std::exit`, this never returns, and an exit handler makes the report.
///
/// The program's output and exit code are written to `shared`, which must not be null and must last as long as the
/// process. CHECK and EXIT lines are left to the parent (`verifyProcessOutcome`). Throws `std::runtime_error` if a file
/// is missing, the CHECK-MLIR lines do not match, or the program cannot be loaded or started. It also throws if the
/// heap does not use the region nursery, unless the environment asks for the legacy one
/// (`eco_test::requireRegionNursery`). The flags, and what the call does to the process's heaps, are as for
/// `runElmTestFromMlir`. May be called once in a process.
inline int runElmProgramForProcessCheck(const std::string& mlirPath,
                                        const std::string& elmPath,
                                        ElmSharedTestResult* shared,
                                        const std::optional<ElmE2EBase::StressFlags>& flags) {
    std::string elmContent = readFile(elmPath);
    auto checkMlirPatterns = extractCheckMlirPatterns(elmContent);

    if (!std::filesystem::exists(mlirPath)) {
        throw std::runtime_error("MLIR file not found: " + mlirPath +
                                 " (should have been compiled in Phase 1)");
    }
    if (!checkMlirPatterns.empty() && mlirChecksApply(elmContent)) {
        std::string mlirText = readMlirAsText(mlirPath);
        std::string error = verifyE2EPatterns(mlirText, checkMlirPatterns);
        if (!error.empty()) {
            throw std::runtime_error("MLIR-shape check failed: " + error +
                                     "\nMLIR file: " + mlirPath);
        }
    }

    {
        std::string flagsDirective = extractFlagsDirective(elmContent);
        setRunFlags(!flagsDirective.empty() ? flagsDirective : flags.has_value() ? flags->toJson() : std::string());
    }
    installPortEchoBounce();

    // After the two calls above, for the reason given in `runElmTestFromMlir`.
    auto& runner = getRunner();
    runner.reset();
    eco_test::requireRegionNursery();
    eco::EcoRunner::Options opts = programRunOptions(runner.getOptions());
    opts.captureOutput = false;
    runner.setOptions(opts);

    auto& st = detail::processOutputState();
    st.shared = shared;
    st.stream = new std::ostringstream();
    std::atexit(detail::processOutputAtExit);

    eco_set_output_stream(st.stream);
    auto result = runner.runFile(mlirPath);
    eco_set_output_stream(nullptr);

    if (!result.success) {
        throw std::runtime_error("JIT execution failed: " + result.errorMessage +
                                 "\nOutput:\n" + st.stream->str().substr(0, 500));
    }
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    detail::publishProcessOutput(result.exitCode);
    return result.exitCode;
}

/// Checks, in the parent, the outcome of a test in process mode whose process ended by exiting. Returns the reason why
/// the test fails, or an empty string if it passes.
///
/// `pipeOutput` is what the process wrote to stdout and stderr, and `exitStatus` its exit status. `combinedOut` is set
/// to the program's output in `shared` followed by `pipeOutput`. The CHECK lines of the test at `elmPath`, or else its
/// `Expected output:` text, must match that, and the exit status must be that of its EXIT line, or 0 if it has none. A
/// failure that the child reported is returned as it is. Throws `std::runtime_error` if the test cannot be read or has
/// a malformed CHECK or EXIT line. `shared` must not be null.
inline std::string verifyProcessOutcome(const std::string& elmPath,
                                        const ElmSharedTestResult* shared,
                                        const std::string& pipeOutput,
                                        int exitStatus,
                                        std::string& combinedOut) {
    combinedOut = std::string(shared->output) + pipeOutput;
    if (shared->completed && !shared->passed) {
        return shared->error;  // harness error in the child
    }
    if (!shared->programExited) {
        return "Program did not finish (process exit code " +
               std::to_string(exitStatus) + ")";
    }
    std::string elmContent = readFile(elmPath);
    auto checkPatterns = extractCheckPatterns(elmContent);
    std::string expectedOutput = extractExpectedOutput(elmContent);
    if (checkPatterns.empty() && !expectedOutput.empty()) {
        checkPatterns.push_back({expectedOutput, /*negated=*/false});
    }
    const int expectedExit = eco_test::extractExitDirective(elmContent).value_or(0);

    std::string error;
    if (!checkPatterns.empty()) {
        error = verifyE2EPatterns(combinedOut, checkPatterns);
    }
    if (error.empty() && exitStatus != expectedExit) {
        error = "Exit code " + std::to_string(exitStatus) + ", expected " +
                std::to_string(expectedExit) + " (-- EXIT:)";
    }
    if (error.empty()) return "";

    std::ostringstream msg;
    msg << error << "\n";
    if (shared->outputTruncated) {
        msg << "(eco-thread output was truncated to " << (sizeof(shared->output) - 1)
            << " bytes)\n";
    }
    msg << "Actual output:\n" << combinedOut.substr(0, e2eOutputLimit());
    if (combinedOut.length() > e2eOutputLimit()) msg << "\n... (truncated)";
    return msg.str();
}

// ============================================================================
// The child process and the parent
// ============================================================================

/// Returns `flags` as one command line argument for a child, which `decodeStressFlags` reads. `-` stands for no flags.
inline std::string encodeStressFlags(const std::optional<ElmE2EBase::StressFlags>& flags) {
    if (!flags.has_value()) return "-";
    const auto& f = *flags;
    return std::to_string(f.numLoops) + "," + std::to_string(f.maxSize) + "," +
           std::to_string(f.timeoutMs) + "," + std::to_string(f.seed) + "," +
           std::to_string(f.startMs) + "," + (f.verbose ? "1" : "0");
}

/// Returns the flags that `encodeStressFlags` wrote as `s`, or no value if `s` is `-`. Numbers missing from a malformed
/// `s` are 0.
inline std::optional<ElmE2EBase::StressFlags> decodeStressFlags(const std::string& s) {
    if (s == "-") return std::nullopt;
    ElmE2EBase::StressFlags f;
    long long v[6] = {0, 0, 0, 0, 0, 0};
    std::sscanf(s.c_str(), "%lld,%lld,%lld,%lld,%lld,%lld", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
    f.numLoops = v[0];
    f.maxSize = v[1];
    f.timeoutMs = v[2];
    f.seed = v[3];
    f.startMs = v[4];
    f.verbose = v[5] != 0;
    return f;
}

namespace detail {

#if !defined(_WIN32)
/// The exit code that is set while the program has not started, for `redirectChildStdinDelayed` to recognise. It must
/// not be one that a program sets, and it is not 0, to which the runtime resets the code just before `main`.
inline constexpr int kStdinDelayExitSentinel = -0x5eed1e;

/// Makes stdin a pipe that is empty at first, and into which a new thread writes `text`, `delayMs` milliseconds after
/// the program starts. The thread then closes the pipe, so the program reads the text and then the end of the input.
/// Returns an empty string, or a message if a system call fails.
///
/// The delay is not counted from this call, because loading the program can take longer than the delay. The thread
/// recognises the start by the exit code, which this function sets to `kStdinDelayExitSentinel` and the runtime resets
/// to 0. So nothing else may set the exit code in between. The thread is detached and ends when the text is written.
inline std::string redirectChildStdinDelayed(std::string text, long long delayMs) {
    int p[2];
#if defined(__linux__)
    if (::pipe2(p, O_CLOEXEC) < 0) return std::string("pipe(stdin): ") + std::strerror(errno);
#else
    if (::pipe(p) < 0) return std::string("pipe(stdin): ") + std::strerror(errno);
    (void)::fcntl(p[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(p[1], F_SETFD, FD_CLOEXEC);
#endif
    if (p[0] != STDIN_FILENO) {
        if (::dup2(p[0], STDIN_FILENO) < 0) {
            int e = errno;
            ::close(p[0]);
            ::close(p[1]);
            return std::string("dup2(stdin): ") + std::strerror(e);
        }
        ::close(p[0]);
    } else {
        (void)::fcntl(STDIN_FILENO, F_SETFD, 0);
    }
    const int wfd = p[1];
    eco_set_exit_code(kStdinDelayExitSentinel);
    std::thread([wfd, text = std::move(text), delayMs] {
        // The limit, ten minutes or more, is longer than a child may run unless its time limit was raised.
        for (int i = 0; i < 600000 && eco_get_exit_code() == kStdinDelayExitSentinel; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        const char* data = text.data();
        size_t left = text.size();
        while (left > 0) {
            ssize_t n = ::write(wfd, data, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;   // Nobody reads the pipe any more. SIGPIPE is ignored, so the write just fails.
            data += n;
            left -= static_cast<size_t>(n);
        }
        ::close(wfd);
    }).detach();
    return "";
}
#endif

/// Carries out the lines of the Elm source `elmContent` that set up the child's process before the program runs:
/// `-- UNSETENV:`, `-- RLIMIT-FSIZE:`, `-- STDIN:` and `-- STDIN-DELAY-MS:`. The parent has carried out `-- ENV:` by
/// starting the process with those variables.
///
/// Except on Windows, stdin is always set in process mode, to the null device if no line asks for more. In test mode it
/// is changed only if a line asks for it. Throws `std::runtime_error` if a line is malformed or a system call fails,
/// and on Windows if there is any of the last three lines.
inline void applyChildDirectives(const std::string& elmContent, bool processMode) {
    for (const auto& name : eco_test::extractUnsetenvDirectives(elmContent)) {
#if defined(_WIN32)
        _putenv_s(name.c_str(), "");
#else
        ::unsetenv(name.c_str());
#endif
    }
    const auto fsize = eco_test::extractRlimitFsizeDirective(elmContent);
    const auto stdinText = eco_test::extractStdinDirective(elmContent);
    const auto delay = eco_test::extractStdinDelayMsDirective(elmContent);
#if defined(_WIN32)
    if (fsize) throw std::runtime_error("-- RLIMIT-FSIZE: is not supported on Windows");
    if (stdinText || delay) throw std::runtime_error("-- STDIN: is not supported on Windows yet");
    (void)processMode;
#else
    if (fsize) {
        std::signal(SIGXFSZ, SIG_IGN);
        struct rlimit rl;
        rl.rlim_cur = rl.rlim_max = static_cast<rlim_t>(*fsize);
        if (::setrlimit(RLIMIT_FSIZE, &rl) != 0)
            throw std::runtime_error(std::string("setrlimit(RLIMIT_FSIZE): ") + std::strerror(errno));
    }
    std::string err;
    if (delay) {
        err = redirectChildStdinDelayed(stdinText.value_or(std::string()), *delay);
    } else if (processMode || stdinText) {
        err = eco_test::redirectChildStdin(stdinText);
    }
    if (!err.empty()) throw std::runtime_error(err);
#endif
}

} // namespace detail

/// Runs one test in this process, a child that `runMlirTestsParallel` spawned, and returns the exit status the process
/// should end with. The binary's `main` must call it when it is started as such a child.
///
/// `args` holds `elm`, then `test` or `process` for the mode, the path of the MLIR, the path of the Elm file, and the
/// flags as `encodeStressFlags` writes them. The report goes to the file at `resultPath`, which must have the size of
/// an `ElmSharedTestResult`.
///
/// The status is 2 if there are too few arguments or the file cannot be mapped, and 1 if the test failed. Otherwise it
/// is 0 in test mode and the program's own exit code in process mode, where the parent still has checks to make.
inline int runElmChild(const std::string& resultPath, const std::vector<std::string>& args) {
    eco_test::childProcessSetup();
    if (args.size() < 5) {
        std::cerr << "elm child: expected <test|process> <mlir> <elm> <flags>" << std::endl;
        return 2;
    }
    const bool processMode = args[1] == "process";
    const std::string& mlirPath = args[2];
    const std::string& elmPath = args[3];
    const auto flags = decodeStressFlags(args[4]);
    auto* shared = static_cast<ElmSharedTestResult*>(
        eco_test::mapResultFile(resultPath, sizeof(ElmSharedTestResult)));
    if (!shared) {
        std::cerr << "elm child: cannot map result file " << resultPath << std::endl;
        return 2;
    }
    auto recordError = [&](const char* what) {
        shared->passed = false;
        shared->completed = true;
        std::strncpy(shared->error, what, sizeof(shared->error) - 1);
        shared->error[sizeof(shared->error) - 1] = '\0';
    };
    int status = 1;
    if (processMode) {
        int programExit = 1;
        try {
            detail::applyChildDirectives(readFile(elmPath), /*processMode=*/true);
            programExit = runElmProgramForProcessCheck(mlirPath, elmPath, shared, flags);
            shared->passed = true;
            shared->completed = true;
        } catch (const std::exception& e) {
            recordError(e.what());
        } catch (...) {
            recordError("Unknown exception");
        }
        copyStatsToShared(shared);
        detail::recordBoxCensus(shared);
        status = shared->passed ? programExit : 1;
    } else {
        try {
            detail::applyChildDirectives(readFile(elmPath), /*processMode=*/false);
            runElmTestFromMlir(mlirPath, elmPath, flags);
            shared->passed = true;
            shared->completed = true;
        } catch (const std::exception& e) {
            recordError(e.what());
        } catch (...) {
            recordError("Unknown exception");
        }
        copyStatsToShared(shared);
        detail::recordBoxCensus(shared);
        status = shared->passed ? 0 : 1;
    }
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    return status;
}

/// Runs each compiled test in a child process of its own, up to `IsolatedTestRunner::MAX_PARALLEL_TESTS` at a time,
/// prints each result as it comes, and returns the totals. Blocks until all have ended.
///
/// The first three arguments must have the same length; element `i` of each belongs to test `i`. A test runs in process
/// mode if `checkProcessOutput` or if it has a well-formed `-- EXIT:` line. Without `checkProcessOutput`, a malformed
/// one is ignored. `flags` are the flags of the programs without a `-- FLAGS:` line.
///
/// A child is killed, which counts as a failed run, after `ECO_TEST_TIMEOUT_SECONDS` seconds, or `TEST_TIMEOUT_SECONDS`
/// if that is not set to a positive number. The variable is for builds and heap settings that make the programs slow.
/// The time in `flags->timeoutMs` is added, because a stress program may loop for that long on purpose. Except on
/// Windows, a child finds a TCP port that was free a moment before in `ECO_TEST_PORT`, if one was found.
///
/// The file comment says when a test passes. A malformed line that the parent finds while it starts the child fails
/// the test even if it has an `-- XFAIL-NATIVE:` line, and so does a child that could not be started, or was
/// interrupted with Ctrl+C. The BOXES limit is checked only for a test that has otherwise passed. It is checked before
/// `-- XFAIL-NATIVE:` is applied, so without an `-- XFAIL-BOXES:` line, exceeding it counts as that expected failure
/// too.
///
/// If `ECO_TEST_BOX_CENSUS_DIR` is set, it names a directory, which must exist, for the box censuses of the tests
/// without a BOXES line. Their counts are not checked. The census of a test with a BOXES line goes beside its MLIR. A
/// child writes no census if it counted no boxes, if it crashes or is killed first, or on Windows.
///
/// Only GC statistics from complete reports are added to `getAccumulatedStats()`. A child whose program ended the
/// process itself is left out.
inline IsolatedTestRunner::ParallelTestSummary runMlirTestsParallel(
    const std::vector<std::string>& mlirPaths,
    const std::vector<std::string>& elmPaths,
    const std::vector<std::string>& testNames,
    const std::optional<ElmE2EBase::StressFlags>& flags = std::nullopt,
    bool checkProcessOutput = false)
{
    using namespace IsolatedTestRunner;

    const size_t numTests = mlirPaths.size();
    if (numTests == 0) {
        return {};
    }

    int64_t baseTimeoutSeconds = TEST_TIMEOUT_SECONDS;
    if (const char* env = std::getenv("ECO_TEST_TIMEOUT_SECONDS")) {
        long long v = std::atoll(env);
        if (v > 0) baseTimeoutSeconds = v;
    }
    const int childTimeoutSeconds = static_cast<int>(
        (flags.has_value() && flags->timeoutMs > 0)
            ? flags->timeoutMs / 1000 + baseTimeoutSeconds
            : baseTimeoutSeconds);

    std::vector<bool> processMode(numTests, checkProcessOutput);
    if (!checkProcessOutput) {
        for (size_t i = 0; i < numTests; i++) {
            try {
                processMode[i] = eco_test::extractExitDirective(readFile(elmPaths[i])).has_value();
            } catch (...) {
                processMode[i] = false;   // Malformed: in test mode the line has no effect.
            }
        }
    }
    // The reasons on the `-- XFAIL-NATIVE:` lines; no value for a test that is expected to pass.
    std::vector<std::optional<std::string>> xfail(numTests);
    for (size_t i = 0; i < numTests; i++) {
        try {
            xfail[i] = eco_test::xfailNativeReason(readFile(elmPaths[i]));
        } catch (...) {
            xfail[i] = std::nullopt;
        }
    }
    // Turns an expected failure into a pass with a note, and an unexpected pass into a failure.
    auto applyXfail = [&](size_t i, const eco_test::ChildOutcome& o, eco_test::ChildVerdict& v) {
        if (!xfail[i] || o.interrupted) return;
        if (!v.passed) {
            std::string first = v.error.substr(0, v.error.find('\n'));
            v.passed = true;
            v.note = "XFAIL: " + *xfail[i] + " -- " + first;
        } else {
            v.passed = false;
            v.error = "XPASS: the test passes natively; remove its -- XFAIL-NATIVE line";
        }
    };
    // The `-- BOXES:` limits, the reasons on the `-- XFAIL-BOXES:` lines, and what is wrong with either line.
    std::vector<std::optional<long long>> boxesLimit(numTests);
    std::vector<std::optional<std::string>> xfailBoxes(numTests);
    std::vector<std::string> boxesDirectiveError(numTests);
    for (size_t i = 0; i < numTests; i++) {
        try {
            const std::string content = readFile(elmPaths[i]);
            boxesLimit[i] = eco_test::extractBoxesDirective(content);
            xfailBoxes[i] = eco_test::xfailBoxesReason(content);
            if (xfailBoxes[i] && !boxesLimit[i]) boxesDirectiveError[i] = "-- XFAIL-BOXES: without -- BOXES:";
        } catch (const std::exception& e) {
            boxesDirectiveError[i] = e.what();
        }
    }
    const char* corpusBoxDir = std::getenv("ECO_TEST_BOX_CENSUS_DIR");
    // Returns the file for the census of test `i`. The test must have a limit, or `corpusBoxDir` must not be null.
    auto boxCensusPath = [&](size_t i) -> std::string {
        if (boxesLimit[i]) return mlirPaths[i] + ".boxes.tsv";
        std::string name = testNames[i];
        std::replace(name.begin(), name.end(), '/', '_');
        return std::string(corpusBoxDir) + "/" + name + ".tsv";
    };
    // Checks the BOXES limit of a test that has passed so far, and changes the verdict to a failure if it is exceeded
    // or there are no counts. If the limit is exceeded, the message names the census file and, where they can be read,
    // its first stack and up to 10 boxing operations in the MLIR. If the test has an `-- XFAIL-BOXES:` line, that
    // failure is a pass with a note, and keeping the limit fails.
    auto applyBoxes = [&](size_t i, const eco_test::ChildOutcome& o, eco_test::ChildVerdict& v) {
        if (!boxesLimit[i] || o.interrupted || o.timedOut || o.exit.signaled || !v.passed) return;
        const auto rec = eco_test::resultRecord<ElmSharedTestResult>(o);
        std::string err;
        if (!rec.boxesRecorded) {
            err = "BOXES: no census recorded";
        } else {
            const uint64_t total = rec.boxes[0] + rec.boxes[1] + rec.boxes[2];
            if (total > static_cast<uint64_t>(*boxesLimit[i])) {
                const std::string path = boxCensusPath(i);
                err = "BOXES: " + std::to_string(total) + " boxed (Int " + std::to_string(rec.boxes[0]) + ", Float " +
                      std::to_string(rec.boxes[1]) + ", Char " + std::to_string(rec.boxes[2]) + "), at most " +
                      std::to_string(*boxesLimit[i]) + " (-- BOXES:)\ncensus: " + path;
                std::ifstream census(path);
                std::string line;
                if (std::getline(census, line) && std::getline(census, line)) err += "\ntop: " + line.substr(0, 300);
                try {
                    std::istringstream mlir(readMlirAsText(mlirPaths[i]));
                    int shown = 0;
                    while (std::getline(mlir, line) && shown < 10) {
                        if (line.find("eco.box ") != std::string::npos && line.find(": i1 ->") == std::string::npos) {
                            err += "\nMLIR: " + line.substr(line.find_first_not_of(' '));
                            ++shown;
                        }
                    }
                } catch (...) {
                }
                err += "\nattribute with: scripts/box-census.py --binary test=<the test binary> " + path;
            }
        }
        if (err.empty()) {
            if (xfailBoxes[i]) {
                v.passed = false;
                v.error = "XPASS: the test is within its -- BOXES: limit; remove its -- XFAIL-BOXES line";
            }
            return;
        }
        if (xfailBoxes[i]) {
            v.note = "XFAIL: " + *xfailBoxes[i] + " -- " + err.substr(0, err.find('\n'));
            return;
        }
        v.passed = false;
        v.error = err;
    };
    const std::string flagsArg = encodeStressFlags(flags);
    // What is wrong with the lines that set up the child, found as it is started and reported when it has ended.
    std::vector<std::string> directiveError(numTests);

    auto run = eco_test::runSpawnedChildren(
        testNames, sizeof(ElmSharedTestResult),
        [&](size_t i) {
            eco_test::ChildJob job;
            job.args = {"elm", processMode[i] ? "process" : "test", mlirPaths[i], elmPaths[i], flagsArg};
#if !defined(_WIN32)
            const int testPort = eco_test::pickFreeTcpPort();
            if (testPort > 0) job.env.push_back({"ECO_TEST_PORT", std::to_string(testPort)});
#endif
            // The variables of `-- ENV:` lines are set as the child is spawned, so that they are there from its start.
            // A line may use the port above, or replace it.
            try {
                const std::string content = readFile(elmPaths[i]);
                std::vector<std::pair<std::string, std::string>> known(job.env.begin(), job.env.end());
                for (auto& kv : eco_test::resolveEnvDirectives(content, known)) {
                    bool replaced = false;
                    for (auto& e : job.env)
                        if (e.first == kv.first) { e.second = kv.second; replaced = true; }
                    if (!replaced) job.env.push_back(kv);
                }
                // The child carries these out. They are parsed here so that a malformed one is reported as such.
                (void)eco_test::extractRlimitFsizeDirective(content);
                (void)eco_test::extractStdinDelayMsDirective(content);
                if (!boxesDirectiveError[i].empty()) throw std::runtime_error(boxesDirectiveError[i]);
                if (boxesLimit[i] || corpusBoxDir) {
                    for (const auto& e : job.env)
                        if (e.first == "ECO_INLINE_ALLOC" || e.first == "ECO_BOX_CENSUS_OUT")
                            throw std::runtime_error("-- ENV: may not set " + e.first + " in a -- BOXES: test");
                    for (const auto& name : eco_test::extractUnsetenvDirectives(content))
                        if (name == "ECO_INLINE_ALLOC" || name == "ECO_BOX_CENSUS_OUT")
                            throw std::runtime_error("-- UNSETENV: may not name " + name + " in a -- BOXES: test");
                    const std::string path = boxCensusPath(i);
                    std::error_code ec;
                    std::filesystem::remove(path, ec);
                    // The census does not need `ECO_INLINE_ALLOC=0`: compiled code calls the runtime to box an Int,
                    // Float or Char with inline allocation on or off.
                    job.env.push_back({"ECO_INLINE_ALLOC", "0"});
                    job.env.push_back({"ECO_BOX_CENSUS_OUT", path});
                }
            } catch (const std::exception& e) {
                directiveError[i] = e.what();
            }
            job.timeoutSeconds = childTimeoutSeconds;
            return job;
        },
        [&](size_t i, const eco_test::ChildOutcome& o) {
            eco_test::ChildVerdict v;
            v.output = o.output;
            if (!directiveError[i].empty()) {
                v.passed = false;
                v.error = "bad test directive: " + directiveError[i];
                return v;
            }
            if (o.interrupted || o.timedOut || o.exit.signaled || !processMode[i]) {
                v = eco_test::defaultVerdict<ElmSharedTestResult>(o, childTimeoutSeconds);
                if (!o.interrupted && !o.timedOut && !o.exit.signaled) {
                    const auto rec = eco_test::resultRecord<ElmSharedTestResult>(o);
                    if (rec.completed) accumulateFromShared(&rec);
                }
                applyBoxes(i, o, v);
                applyXfail(i, o, v);
                return v;
            }
            const auto rec = eco_test::resultRecord<ElmSharedTestResult>(o);
            std::string combined;
            try {
                v.error = verifyProcessOutcome(elmPaths[i], &rec, o.output, o.exit.code, combined);
            } catch (const std::exception& e) {
                v.error = e.what();
            }
            v.passed = v.error.empty();
            if (rec.completed) accumulateFromShared(&rec);
            applyBoxes(i, o, v);
            applyXfail(i, o, v);
            return v;
        });

    ParallelTestSummary summary;
    summary.passCount = run.passCount;
    summary.failCount = run.failCount;
    summary.xfailCount = run.xfailCount;
    summary.failedTests = std::move(run.failedTests);
    return summary;
}

// ============================================================================
// Finding the tests
// ============================================================================

/// Returns whether the file at `elmFile` is a test: whether one of its lines starts with `main`, followed by a space, a
/// tab, `:` or `=`, or with `-- COMPILE-ERROR:`. Returns false if it cannot be opened.
///
/// A module without `main` that the tests import must not be compiled as a program, because the compiler would refuse
/// it.
inline bool hasTopLevelMain(const std::filesystem::path& elmFile) {
    std::ifstream f(elmFile);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("-- COMPILE-ERROR:", 0) == 0) {
            return true;
        }
        if (line.size() >= 4 && line.compare(0, 4, "main") == 0) {
            char next = line[4];
            if (next == ' ' || next == '\t' || next == ':' || next == '=') {
                return true;
            }
        }
    }
    return false;
}

/// Returns the paths of the tests directly in the `src` directory of the fixture directory `testDir`, sorted, or
/// nothing if there is no such directory.
inline std::vector<std::string> discoverTests(const std::string& testDir) {
    std::vector<std::string> tests;

    std::string srcDir = testDir + "/src";
    if (!std::filesystem::exists(srcDir) || !std::filesystem::is_directory(srcDir)) {
        return tests;
    }

    for (const auto& entry : std::filesystem::directory_iterator(srcDir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".elm" &&
            hasTopLevelMain(entry.path())) {
            tests.push_back(entry.path().string());
        }
    }

    std::sort(tests.begin(), tests.end());
    return tests;
}

// ============================================================================
// The suite
// ============================================================================

/// One test of an `ElmE2EParallelTestSuite`, by name and path, for listing and filtering.
///
/// It cannot run itself: `run` does nothing, and `runWithResult` reports a pass without running anything. The suite
/// runs the test.
class ElmE2ETestEntry : public Testing::Test {
public:
    /// Creates the entry for the test called `name` in the Elm file at `path`.
    ElmE2ETestEntry(std::string name, std::string path)
        : name_(std::move(name)), path_(std::move(path)) {}

    void run() const override {}
    bool runWithResult() const override { return true; }
    const std::string& getName() const override { return name_; }
    /// Returns the path of the Elm file. The reference is valid until the entry is destroyed.
    const std::string& getPath() const { return path_; }
    size_t countTests() const override { return 1; }

    void collectTests(std::vector<const Testing::Test*>& out,
                      const std::string& pattern = "") const override {
        if (pattern.empty() || name_.find(pattern) != std::string::npos) {
            out.push_back(this);
        }
    }

private:
    std::string name_;
    std::string path_;
};

/// A suite of end-to-end tests: the Elm programs of one fixture directory, compiled and run as the file comment
/// describes.
///
/// The tests are found once, when the suite is constructed. A run covers those whose names contain the current filter,
/// and prints their results. The counts and the failed names of the last run are kept until the next.
class ElmE2EParallelTestSuite : public Testing::Test {
public:
    /// Creates a suite called `suiteName` of the tests in the fixture directory `testDir`. It has no tests if the
    /// directory does not exist.
    ///
    /// The name of a test is `testPrefix` followed by the name of its file. `extraCompileFlags` is added to each
    /// compiler command as it is, and must start with a space unless it is empty. `stressFlags` are the flags of the
    /// programs that have no `-- FLAGS:` line. With `checkProcessOutput` the tests run in process mode.
    ElmE2EParallelTestSuite(const std::string& testDir,
                             const std::string& suiteName,
                             const std::string& testPrefix,
                             const std::string& extraCompileFlags = "",
                             std::optional<ElmE2EBase::StressFlags> stressFlags = std::nullopt,
                             bool checkProcessOutput = false)
        : name_(suiteName), testDir_(testDir), testPrefix_(testPrefix),
          extraCompileFlags_(extraCompileFlags),
          stressFlags_(stressFlags),
          checkProcessOutput_(checkProcessOutput) {
        auto testPaths = discoverTests(testDir);

        for (const auto& path : testPaths) {
            std::string filename = std::filesystem::path(path).filename().string();
            std::string testName = testPrefix + filename;
            testEntries_.push_back(std::make_unique<ElmE2ETestEntry>(testName, path));
        }
    }

    void run() const override {
        runWithResult();
    }

    bool runWithResult() const override {
        return runFiltered(Testing::CurrentFilter::get());
    }

    const std::string& getName() const override {
        return name_;
    }

    size_t countTests() const override {
        return testEntries_.size();
    }

    void collectTests(std::vector<const Testing::Test*>& out,
                      const std::string& pattern = "") const override {
        for (const auto& entry : testEntries_) {
            entry->collectTests(out, pattern);
        }
    }

    /// Runs the tests whose names contain `filter`, all of them if it is empty, and returns whether none failed. A run
    /// of no tests succeeds.
    ///
    /// The COMPILE-ERROR tests come first. Then the other tests are compiled, and those that compiled are run. A test
    /// that does not compile fails.
    bool runFiltered(const std::string& filter) const {
        std::vector<std::string> pathsToRun;
        std::vector<std::string> namesToRun;

        for (const auto& entry : testEntries_) {
            const std::string& name = entry->getName();
            if (filter.empty() || name.find(filter) != std::string::npos) {
                const std::string& path =
                    static_cast<const ElmE2ETestEntry*>(entry.get())->getPath();
                if (auto why = eco_test::hostSkipReason(readFile(path))) {
                    std::cout << "  SKIP " << name << "  (" << *why << ")" << std::endl;
                    continue;
                }
                pathsToRun.push_back(path);
                namesToRun.push_back(name);
            }
        }

        if (pathsToRun.empty()) {
            lastPassCount_ = 0;
            lastFailCount_ = 0;
            lastFailedTests_.clear();
            return true;
        }

        lastPassCount_ = 0;
        lastFailCount_ = 0;
        lastFailedTests_.clear();

        {
            std::vector<std::string> errorPaths, errorNames, runPaths, runNames;
            for (size_t i = 0; i < pathsToRun.size(); i++) {
                const bool isError = eco_test::compileErrorDirective(readFile(pathsToRun[i])).has_value();
                (isError ? errorPaths : runPaths).push_back(pathsToRun[i]);
                (isError ? errorNames : runNames).push_back(namesToRun[i]);
            }
            if (!errorPaths.empty()) {
                std::cout << "Compiling " << errorPaths.size() << " " << name_
                          << " COMPILE-ERROR tests (each must be rejected)..." << std::endl;
                auto errors = runCompileErrorTests(testDir_, errorPaths, extraCompileFlags_);
                for (size_t i = 0; i < errorPaths.size(); i++) {
                    IsolatedTestRunner::printTestResult(errorNames[i], "", errors[i].empty(), errors[i]);
                    if (errors[i].empty()) {
                        lastPassCount_++;
                    } else {
                        lastFailCount_++;
                        lastFailedTests_.push_back(errorNames[i]);
                    }
                }
            }
            pathsToRun = std::move(runPaths);
            namesToRun = std::move(runNames);
        }
        const size_t compileErrorPassed = lastPassCount_;
        const size_t compileErrorFailed = lastFailCount_;

        auto compileResults = compileAllElmTests(testDir_, name_, pathsToRun, extraCompileFlags_);

        std::vector<std::string> mlirPaths;
        std::vector<std::string> elmPaths;
        std::vector<std::string> testNames;
        size_t compileFailed = 0;

        for (size_t i = 0; i < compileResults.size(); i++) {
            const auto& result = compileResults[i];
            if (result.success) {
                mlirPaths.push_back(result.mlirPath);
                elmPaths.push_back(result.elmPath);
                testNames.push_back(namesToRun[i]);
            } else {
                IsolatedTestRunner::printTestResult(namesToRun[i], "",
                    false, result.errorMessage);
                lastFailedTests_.push_back(namesToRun[i]);
                compileFailed++;
            }
        }

        std::cout << "\nRunning " << mlirPaths.size() << " MLIR tests in parallel...\n";

        IsolatedTestRunner::ParallelTestSummary summary;
        if (!mlirPaths.empty()) {
            // Set for each run, because the programs measure their time limit from it.
            auto flagsPerRun = stressFlags_;
            if (flagsPerRun.has_value()) {
                flagsPerRun->startMs = static_cast<int64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
            }
            summary = runMlirTestsParallel(mlirPaths, elmPaths, testNames, flagsPerRun,
                                           checkProcessOutput_);
        }

        if (summary.xfailCount > 0) {
            std::cout << "\n" << summary.xfailCount << " of " << summary.passCount
                      << " passing tests are expected failures (XFAIL-NATIVE)\n";
        }
        lastPassCount_ = compileErrorPassed + summary.passCount;
        lastFailCount_ = compileErrorFailed + summary.failCount + compileFailed;
        lastFailedTests_.insert(lastFailedTests_.end(),
            summary.failedTests.begin(), summary.failedTests.end());

        return lastFailCount_ == 0;
    }

    bool hasDetailedResults() const override { return true; }
    size_t getLastPassCount() const override { return lastPassCount_; }
    size_t getLastFailCount() const override { return lastFailCount_; }
    const std::vector<std::string>& getLastFailedTests() const override { return lastFailedTests_; }

private:
    std::string name_;
    std::string testDir_;
    std::string testPrefix_;
    std::string extraCompileFlags_;
    std::optional<ElmE2EBase::StressFlags> stressFlags_;
    bool checkProcessOutput_ = false;
    std::vector<std::unique_ptr<ElmE2ETestEntry>> testEntries_;

    // The results of the last run. Mutable because the framework's functions that run tests are `const`.
    mutable size_t lastPassCount_ = 0;
    mutable size_t lastFailCount_ = 0;
    mutable std::vector<std::string> lastFailedTests_;
};

// ============================================================================
// Making a suite
// ============================================================================

#ifndef BUILD_DIR
/// The root of the build tree, which holds the fixture directories. The build normally defines it; this is the value
/// when it does not.
#define BUILD_DIR "/work/build"
#endif

/// Returns the fixture directory called `dirName`, which need not exist.
///
/// It is in the build tree and has an `elm.json` of its own, so that the compiler, which is run there, puts its caches
/// in the build tree too and not beside the sources.
inline std::string findTestDir(const std::string& dirName) {
    return std::string(BUILD_DIR) + "/test/" + dirName;
}

/// Creates the suite of the fixture directory called `dirName`. The other parameters are those of the constructor of
/// `ElmE2EParallelTestSuite`. If the directory does not exist, prints a warning to stderr, and the suite has no tests.
///
/// On Windows the suite has no tests, and its name says that it is skipped, so nothing is checked there.
inline std::unique_ptr<ElmE2EParallelTestSuite> buildTestSuite(
    const std::string& dirName,
    const std::string& suiteName,
    const std::string& testPrefix,
    const std::string& extraCompileFlags = "",
    std::optional<ElmE2EBase::StressFlags> stressFlags = std::nullopt,
    bool checkProcessOutput = false) {
#if defined(_WIN32)
    // Programs run through the JIT have failed on Windows, in `Allocator::resolve`. Because of that this names a
    // directory that does not exist, in which the suite finds no tests.
    (void)dirName;
    return std::make_unique<ElmE2EParallelTestSuite>(
        "win-skipped/" + dirName,
        suiteName + " (skipped on Windows v1)",
        testPrefix, extraCompileFlags, stressFlags, checkProcessOutput);
#else
    std::string testDir = findTestDir(dirName);

    if (!std::filesystem::exists(testDir) || !std::filesystem::is_directory(testDir)) {
        std::cerr << "Warning: Could not find test directory: " << testDir << std::endl;
    }

    return std::make_unique<ElmE2EParallelTestSuite>(
        testDir, suiteName, testPrefix, extraCompileFlags, stressFlags,
        checkProcessOutput);
#endif
}

}  // namespace ElmE2EBase
