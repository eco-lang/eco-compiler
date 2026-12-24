#pragma once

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

// test/support/NoCfiThunk.cpp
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

// How many bytes of a failing test's output its failure message shows: ECO_TEST_OUTPUT_LIMIT when set
// to a positive number, else 500.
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

// Test-harness flags for stress-elm programs (`Program StressFlags ...`).
// Serialized to JSON and decoded by the program's compiler-generated flags
// decoder — PlatformRuntime has no knowledge of this shape (Phase 5,
// plans/native-ports-and-embedding.md).
struct StressFlags {
    int64_t numLoops = 0;
    int64_t maxSize = 0;
    int64_t timeoutMs = 0;
    int64_t seed = 0;
    int64_t startMs = 0;
    bool    verbose = false;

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
// Parallel Compilation Constants
// ============================================================================

inline size_t getMaxParallelCompilations() {
    unsigned int cores = std::thread::hardware_concurrency();
    return cores > 0 ? static_cast<size_t>(cores) : 4;
}

// ============================================================================
// Elm-Specific Shared Memory Extension
// ============================================================================

struct ElmSharedTestResult {
    bool completed;
    bool passed;
    char error[4096];
    char output[8192];

    // checkProcessOutput suites only (plans/eco-system-library.md Phase 1
    // step 8b). Written by the child when the Elm program ends, either
    // normally (eco_main returned; code = eco_get_exit_code()) or through
    // std::exit (atexit hook; the parent's WEXITSTATUS is authoritative).
    // `output` then holds the program's eco-thread output (Debug.log etc.).
    bool programExited;
    int  programExitCode;
    bool outputTruncated;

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

    // Old-gen page residency histogram. Cumulative across every major-GC
    // end snapshot in the child process; the parent merges it into the
    // run-wide accumulator so the final printout shows residency totals
    // for the entire test run. The garbage/free byte arrays carry the
    // four-way breakdown (live / free / garbage / unallocated-tail)
    // sampled before transitionToSweeping clears free lists.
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
    Elm::IncrMarkStats im;   // threaded-gc-05a (POD)
    Elm::ParMarkStats pm;    // threaded-gc-05b (POD)
    Elm::ConcMarkStats cm;   // threaded-gc-05c (POD)
    Elm::ParMinorStats pmin; // threaded-gc-06 (POD)
    Elm::RegionTenureCounters rg;   // threaded-gc-07 (POD)

    // Free-list size-class histogram. Cells parked on each per-class
    // free list at major-GC end, plus the aggregate `free_large_blocks_`
    // count/bytes; the parent merges these so the printout shows the
    // shape of unused old-gen bytes across the whole run.
    uint64_t freelist_cells_by_class[Elm::GCStats::FREELIST_CLASS_BUCKETS];
    uint64_t freelist_bytes_by_class[Elm::GCStats::FREELIST_CLASS_BUCKETS];
    uint64_t freelist_large_block_count;
    uint64_t freelist_large_block_bytes;
    uint64_t freelist_snapshots;

    // The box census's counters (`-- BOXES:`, plans/primitive-boxing-elimination.md step 0): Int, Float, Char.
    // Written by the child when the census is on (ECO_BOX_CENSUS_OUT in its environment).
    bool boxesRecorded;
    uint64_t boxes[3];
};

inline Elm::GCStats& getAccumulatedStats() {
    static Elm::GCStats accumulated;
    return accumulated;
}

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

inline std::string readFile(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open file: " + path);
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

inline void printCompilerDiagnostics(const std::string& output) {
    std::istringstream stream(output);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.rfind("Registry:", 0) == 0) {
            std::cout << "  " << line << std::endl;
        }
    }
}

// Gate A runs the JIT E2E suite through Stage 1's compiler:
// `compiler/bin/index.js` loads `guida.js` (the stock-Elm-compiled eco
// compiler, with eco's JS kernels linked in by
// compiler/scripts/post-process-stock-elm.js), so no Stage 2+ build is needed.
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

// index.js loads `guida.js` from GUIDA_JS_PATH, or else from the `build/` preset's tree. Point it at
// this build tree's Stage 1 output, so a runner built in another directory tests its own compiler.
inline std::string getGuidaEnv() {
#ifdef BUILD_DIR
    return "GUIDA_JS_PATH=\"" + std::string(BUILD_DIR) + "/compiler/build-xhr/bin/guida.js\" ";
#else
    return "";
#endif
}

inline std::string extractExpectedOutput(const std::string& content) {
    std::regex pattern(R"(Expected output:\s*\"([^\"]+)\")");
    std::smatch match;
    if (std::regex_search(content, match, pattern)) {
        return match[1].str();
    }
    return "";
}

// CHECK / CHECK-NOT machinery lives in /work/test/CheckPatterns.hpp.
// Elm uses `--` as the line-comment marker, so directives are
// `-- CHECK:` and `-- CHECK-NOT:` — the shared `extractCheckPatterns`
// is parameterised on the prefix strings to handle this.
using eco_test::CheckPattern;
using eco_test::trimCheckPattern;
using eco_test::patternMatches;

// The Elm E2E fixtures were written against the order-insensitive matcher
// and have not been audited for output order, so they keep it
// (CheckOrder::Unordered); the codegen harnesses use FileCheck order.
inline std::string verifyE2EPatterns(const std::string& output,
                                     const std::vector<CheckPattern>& patterns) {
    return eco_test::verifyPatterns(output, patterns, eco_test::CheckOrder::Unordered);
}

inline std::vector<CheckPattern> extractCheckPatterns(const std::string& content) {
    return eco_test::extractCheckPatterns(content,
                                           "-- CHECK:",
                                           "-- CHECK-NOT:");
}

// `-- CHECK-MLIR:` / `-- CHECK-MLIR-NOT:` directives assert patterns
// against the textual MLIR produced by the compiler for the test's
// `.elm` source. Used by the bytes-fusion smoke tests to prove that
// specific `bf.*` / `scf.while` ops appear in the lowered MLIR — these
// are otherwise invisible to a JIT-output `-- CHECK:` directive
// because both the fused and the fall-back kernel path produce the
// same observable program output.
inline std::vector<CheckPattern> extractCheckMlirPatterns(const std::string& content) {
    return eco_test::extractCheckPatterns(content,
                                           "-- CHECK-MLIR:",
                                           "-- CHECK-MLIR-NOT:");
}

// Locate the `ecoc` MLIR-text dumper. The CHECK-MLIR machinery uses
// it to re-render the (bytecode) `.mlir` file as text so substring /
// regex CHECK directives can match. Mirrors `getGuidaPath`'s search
// strategy so the test binary works from any reasonable CWD inside
// the build tree.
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

    // Last-resort fallback: BUILD_DIR is a compile-time constant pointing at
    // CMAKE_BINARY_DIR. If the binary somehow got moved we still return a
    // best-effort absolute path so the error message is informative.
#ifdef BUILD_DIR
    return std::string(BUILD_DIR) + "/runtime/src/codegen/ecoc";
#else
    return "runtime/src/codegen/ecoc";
#endif
}

// Read the compiled `.mlir` (bytecode or text) back as a single text
// string for CHECK-MLIR matching. Bytecode is the default emit form,
// so we always pipe through `ecoc --emit=mlir` — text input is
// idempotent under that pass.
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
// Parameterized Two-Phase Compilation
// ============================================================================

struct CompileResult {
    std::string elmPath;
    std::string mlirPath;
    bool success;
    std::string errorMessage;
};

inline bool needsRecompile(const std::string& elmPath, const std::string& mlirPath) {
    if (!std::filesystem::exists(mlirPath)) {
        return true;
    }
    auto elmTime = std::filesystem::last_write_time(elmPath);
    auto mlirTime = std::filesystem::last_write_time(mlirPath);
    return elmTime > mlirTime;
}

inline std::string getMlirPath(const std::string& testDir, const std::string& elmPath) {
    std::string filename = std::filesystem::path(elmPath).stem().string();
    return testDir + "/eco-stuff/mlir/" + filename + ".mlir";
}

inline void ensureMlirDirExists(const std::string& testDir) {
    std::string mlirDir = testDir + "/eco-stuff/mlir";
    std::filesystem::create_directories(mlirDir);
}

// Returns whether `ECO_E2E_DEV_MODE` asks for dev mode: set, not empty and not `0`.
inline bool e2eDevMode() {
    const char* e = std::getenv("ECO_E2E_DEV_MODE");
    return e && *e && !(e[0] == '0' && e[1] == '\0');
}

// Returns the build-mode flags of every E2E compile. By default optimized mode, with Debug
// allowed, since the test programs print through Debug.log: the suites test the compiler as
// standard builds use it, so a change to dev mode's defaults cannot change what they compile
// (plans/dev-and-optimized-modes.md, phase 2). With `ECO_E2E_DEV_MODE` set, dev mode instead (no
// flag; Debug is allowed there), which is dev mode's own coverage (phase 3). The MLIR caches under
// build/test do not record the mode: wipe them when switching.
inline const char* e2eModeFlags() {
    return e2eDevMode() ? "" : " --optimize --debug";
}

// Returns whether the CHECK-MLIR lines of the test with source `content` apply in this run: always,
// except for a test marked `-- CHECK-MODE: optimized` when dev mode is asked for (CheckPatterns.hpp).
inline bool mlirChecksApply(const std::string& content) {
    return !(e2eDevMode() && eco_test::checkModeOptimizedDirective(content));
}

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
    // `-- TEXT-MLIR:` (CheckPatterns.hpp): this test is compiled to MLIR text whatever ECO_TEXT_MLIR says.
    std::string textMlirFlag = getTextMlirFlag();
    if (textMlirFlag.empty() && eco_test::textMlirDirective(readFile(elmPath))) textMlirFlag = " --text-mlir";

    // `-- CONFIG:` (CheckPatterns.hpp): this test is compiled with a config file of its own.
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

    // Big stack (NodeBigStack.hpp): the Stage-1 JS compiler recurses deeply on very wide
    // programs and otherwise overflows, writing a truncated .mlir while still exiting 0.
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

// The compiler command a `-- COMPILE-ERROR:` test runs: Stage 1 (`compiler/bin/index.js` under node,
// as every other E2E compile) by default, or the executable that `ECO_E2E_COMPILER` names, such as the
// bootstrapped native `eco` (target `native-compile-errors`). The run tests' compiles always use Stage 1:
// their MLIR cache is keyed on mtimes only and would mix the two compilers' output.
inline std::string compileErrorCompilerCommand() {
    if (const char* c = std::getenv("ECO_E2E_COMPILER"); c && *c) {
        return "\"" + std::string(c) + "\"";
    }
    return getGuidaEnv() + "sh -c '" + kNodeBigStackScript + "' sh \"" + getGuidaPath() + "\"";
}

// A `-- COMPILE-ERROR:` test (CheckPatterns.hpp): compile it, expecting the compiler to reject
// it, and match its CHECK lines against the compiler's output (order-insensitive, as the other
// fixtures and the JS runners; CHECK-NEXT pins adjacent lines). Returns the failure
// message, empty on a pass. Nothing is cached: the compile is the test.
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

// Runs the given COMPILE-ERROR tests: the first alone (it may fill the package caches), the rest
// getMaxParallelCompilations() at a time. Returns one failure message per test, empty on a pass.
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
// EcoRunner-based Test Execution
// ============================================================================

inline eco::EcoRunner& getRunner() {
    static thread_local eco::EcoRunner runner;
    return runner;
}

// Generic port-bounce for E2E port tests: payloads sent through the outgoing `echoOut` port are fed straight back
// into the incoming `echoIn` port (a send queues; the scheduler drains on the eco thread). Subscribing to a port
// that a given test never declares is harmless: the subscription sits on a placeholder registry entry, made before
// any program registers its ports.
//
// When the two ports have the same payload type the value is kept and sent back as it is. When they differ, as in
// tests of what a wrong value does, the value goes through the JSON a JS host would see (the test JSON driver,
// test/support/EcoJsonDriver.hpp), and a value `echoIn` refuses ends the program as the JS backend's port does: the
// message on stderr and exit status 1.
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

// The flags producer of the JIT harness (PlatformRuntime::setFlagsProducer): the flags text of this run, built
// by the test JSON driver once the program has registered its flags type. A refusal ends the run as the JS
// backend's init does, with the message on stderr and exit status 1.
inline std::string& pendingFlagsText() {
    static std::string text;
    return text;
}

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

// Gives this run's flags, JSON text (empty for none), to the program through the flags producer.
inline void setRunFlags(const std::string& text) {
    pendingFlagsText() = text;
    auto& platform = Elm::Platform::PlatformRuntime::instance();
    platform.clearPendingFlags();
    platform.setFlagsProducer(&produceFlags, nullptr);
}

// The emit harness of PortBytesEmitTest (plans/native-bytes-ports-2.md §4 step 5), written against the C++ layer
// so that the layer is tested in-process. Each `emitOut` payload is `[op] ++ body`; the harness answers with a
// result on `emitIn` and a verdict on `emitVerdict`: 1 if the emit took the path the op expects, read from the
// runtime's emit counters, and 0 if not. The test's doc comment lists the ops.
namespace emit_harness {

// The thread of the last op 5 or 6, joined by the next request.
inline std::thread& worker() {
    static std::thread t;
    return t;
}

inline void joinWorker() {
    if (worker().joinable()) worker().join();
}

inline const eco::Port& emitIn() {
    static const eco::Port port{"emitIn"};
    return port;
}

inline const eco::Port& emitVerdict() {
    static const eco::Port port{"emitVerdict"};
    return port;
}

// Emits `body` reversed into `emitIn` with the given capacity.
inline eco::EmitResult emitReversed(std::span<const std::byte> body, std::size_t capacity) {
    return emitIn().emit(capacity, [body](std::span<std::byte> out) {
        const std::size_t n = body.size();
        for (std::size_t i = 0; i < n; ++i) out[i] = body[n - 1 - i];
        return n;
    });
}

inline void emitByte(const eco::Port& port, std::uint8_t b) {
    port.emit(1, [b](std::span<std::byte> out) {
        out[0] = std::byte{b};
        return std::size_t{1};
    });
}

struct Counts {
    std::uint64_t direct, offHeap, fallback, shrunk;
};

inline Counts counts() {
    const auto& s = Elm::Platform::PortRuntime::instance().emitStats();
    return Counts{s.direct.load(), s.offHeap.load(), s.fallback.load(), s.shrunk.load()};
}

// The paths an emit can take, for `tookPath`.
enum Path { Direct, OffHeap, Fallback, DirectOrFallback };

// Whether exactly one emit, by `path`, was made since `before`. An emit inside a callback goes direct unless the
// nursery happens to be at its limit, when it falls back, which is correct too: the ops that only need an emit
// made inside a callback accept either (`DirectOrFallback`), and op 8, whose drain check needs a heap value,
// insists on `Direct`.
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
            // A large body kept, shrunk in place, when the emit went direct (PORT_010).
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
            // The thread emits the result and the verdict itself, after this callback has returned, from a
            // retained copy of the request.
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
            returned.store(true);  // The last statement of the callback that touches its own state.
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

inline void installPortEchoBounce() {
    static bool installed = false;
    if (!installed) {
        installed = true;
        eco_port_subscribe_value(eco_port_get("echoOut"), portEchoBounce, nullptr, nullptr);
        // The direct-builder hosts (plans/native-port-values.md step 8), and one reached through a frame with no
        // unwind information (test/support/NoCfiThunk.cpp).
        directharness::install();
        ecoTestInstallNoCfiHost();
        // Made before any program registers its ports, which exercises the unregistered handles.
        static const eco::Port emitOut{"emitOut"};
        static eco::Subscription emitSub = emitOut.subscribe(&emit_harness::onRequest);
        (void)emitSub;
    }
}

// Extract a `-- FLAGS: {...}` directive from a test's Elm source: the JSON
// passed to the program's flags decoder for this run.
inline std::string extractFlagsDirective(const std::string& elmContent) {
    // The marker must start a line so prose mentioning the directive
    // (e.g. in a module doc comment) is not picked up.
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
    // trim
    size_t b = json.find_first_not_of(" \t\r");
    size_t e = json.find_last_not_of(" \t\r");
    if (b == std::string::npos) return std::string();
    return json.substr(b, e - b + 1);
}

// The runner options of every program the suite runs: `main` on the program's 64 MiB thread, as a
// native executable runs it (EcoRunner::Options::programThread, plans/eco-run-jit-02-program-start.md),
// and eager lowering when ECO_JIT_EAGER=1 asks for it. 05's loader reads ECO_JIT_EAGER as well; the
// harness sets the same value so the mode it runs in is stated here (plans/eco-run-jit-10-parity-gate.md,
// step 7, Design 9a).
inline eco::EcoRunner::Options programRunOptions(eco::EcoRunner::Options opts) {
    opts.programThread = true;
    if (const char* e = std::getenv("ECO_JIT_EAGER"); e && std::string(e) == "1")
        opts.eager = true;
    return opts;
}

inline void runElmTestFromMlir(const std::string& mlirPath,
                               const std::string& elmPath,
                               const std::optional<ElmE2EBase::StressFlags>& flags = std::nullopt) {
    std::string elmContent = readFile(elmPath);
    auto checkPatterns = extractCheckPatterns(elmContent);
    auto checkMlirPatterns = extractCheckMlirPatterns(elmContent);
    std::string expectedOutput = extractExpectedOutput(elmContent);

    if (checkPatterns.empty() && !expectedOutput.empty()) {
        // Synthesise a positive CHECK from the legacy `expected output`
        // block so `verifyPatterns` can consume it uniformly.
        checkPatterns.push_back({expectedOutput, /*negated=*/false});
    }

    if (!std::filesystem::exists(mlirPath)) {
        throw std::runtime_error("MLIR file not found: " + mlirPath +
                                 " (should have been compiled in Phase 1)");
    }

    // CHECK-MLIR runs before JIT execution so an MLIR-shape regression
    // surfaces with a precise diagnostic instead of being lost behind
    // a runtime crash or a wrong-output failure.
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

    // Flags reach the program as JSON text built into a value of its flags type by the test JSON driver
    // (setRunFlags). Sources, in priority order: a `-- FLAGS: {...}` directive in the test source, then the
    // suite-level stress flags, else none.
    {
        std::string flagsDirective = extractFlagsDirective(elmContent);
        setRunFlags(!flagsDirective.empty() ? flagsDirective : flags.has_value() ? flags->toJson() : std::string());
    }

    // Wire the generic echo bounce for port E2E tests (echoOut -> echoIn).
    installPortEchoBounce();

    // The reset comes after the host data above: setting the flags and the port hooks gives this thread a heap
    // (PlatformRuntime and PortRuntime register their root scanners), which the reset destroys, so the program's
    // thread is the process's only mutator (HEAP_007). The flags, the hooks and the subscriptions are host data
    // and survive it; both runtimes register their scanners again on the program's heap (heap generation).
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
// Process-output mode (checkProcessOutput suites, Phase 1 step 8b)
// ============================================================================
//
// The child does not verify CHECK patterns. It records the program's
// eco-thread output and exit into the shared block (both at a normal end and,
// through an atexit hook, when the program calls std::exit), and the parent
// verifies CHECK / CHECK-NOT / EXIT against shared->output + the child's raw
// stdout/stderr text (its output file) after the child ends.

namespace detail {

struct ProcessOutputState {
    ElmSharedTestResult* shared = nullptr;
    // Leaked on purpose: std::exit destroys thread_locals (the runner's own
    // capture buffer included) before atexit handlers run.
    std::ostringstream* stream = nullptr;
};

inline ProcessOutputState& processOutputState() {
    static ProcessOutputState* st = new ProcessOutputState();
    return *st;
}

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

// Copies the box census's counters into `shared` and writes its stack table to ECO_BOX_CENSUS_OUT, when the census
// is on: a test child ends with std::_Exit, which runs no exit handler, so the child does it itself.
inline void recordBoxCensus(ElmSharedTestResult* shared) {
    if (!shared || !eco_box_census_on) return;
    eco_box_census_totals(shared->boxes);
    shared->boxesRecorded = true;
    (void)eco_box_census_write(std::getenv("ECO_BOX_CENSUS_OUT"));
}

inline void processOutputAtExit() {
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    publishProcessOutput(eco_get_exit_code());
    recordBoxCensus(processOutputState().shared);
}

} // namespace detail

// Runs one program in the current (spawned child) process for a
// checkProcessOutput suite. Throws on harness errors (missing MLIR,
// CHECK-MLIR mismatch, JIT failure); returns the program's exit code on a
// normal end. A program that calls std::exit never returns here.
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

    // Flags reach the program as JSON text built into a value of its flags type by the test JSON driver
    // (setRunFlags). Sources, in priority order: a `-- FLAGS: {...}` directive in the test source, then the
    // suite-level stress flags, else none.
    {
        std::string flagsDirective = extractFlagsDirective(elmContent);
        setRunFlags(!flagsDirective.empty() ? flagsDirective : flags.has_value() ? flags->toJson() : std::string());
    }
    installPortEchoBounce();

    // After the host data, as in runElmTestFromMlir: the program's thread is the only mutator (HEAP_007).
    auto& runner = getRunner();
    runner.reset();
    eco_test::requireRegionNursery();
    // Capture into our own leaked stream instead of the runner's thread-local
    // buffer, so the atexit hook can still read it.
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

// Parent-side verdict for a checkProcessOutput child that exited (not
// signalled). Returns "" on pass, else the failure message. `combinedOut`
// receives shared->output + the child's raw output text.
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
// Parallel Test Execution with GCStats
// ============================================================================

// StressFlags across the child's command line ("-" = none).
inline std::string encodeStressFlags(const std::optional<ElmE2EBase::StressFlags>& flags) {
    if (!flags.has_value()) return "-";
    const auto& f = *flags;
    return std::to_string(f.numLoops) + "," + std::to_string(f.maxSize) + "," +
           std::to_string(f.timeoutMs) + "," + std::to_string(f.seed) + "," +
           std::to_string(f.startMs) + "," + (f.verbose ? "1" : "0");
}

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

// Child side of the `-- UNSETENV:` / `-- RLIMIT-FSIZE:` / `-- STDIN:` /
// `-- STDIN-DELAY-MS:` directives (CheckPatterns.hpp), applied in the spawned
// child before it runs the program. (`-- ENV:` is applied by the parent, in
// the spawn environment.) Throws std::runtime_error on a malformed directive
// or a failed call.
namespace detail {

#if !defined(_WIN32)
// stdin becomes the read end of a pipe whose writer, a detached thread, waits
// until the program starts, then `delayMs`, writes `text` and closes it. "The
// program starts" is EcoRunner resetting the exit code to 0 just before it
// calls `main` (after the JIT compile, which can take longer than the delay):
// the exit code is set to a sentinel here and the thread polls for the reset.
inline constexpr int kStdinDelayExitSentinel = -0x5eed1e;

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
        // At most 10 min for the compile; the child's watchdog is shorter.
        for (int i = 0; i < 600000 && eco_get_exit_code() == kStdinDelayExitSentinel; i++)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        const char* data = text.data();
        size_t left = text.size();
        while (left > 0) {
            ssize_t n = ::write(wfd, data, left);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;   // reader gone (EPIPE; SIGPIPE is ignored)
            data += n;
            left -= static_cast<size_t>(n);
        }
        ::close(wfd);
    }).detach();
    return "";
}
#endif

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
    // stdin: the null device, the `-- STDIN:` text, or the delayed pipe. In
    // test mode it stays the spawn's null device unless a directive asks.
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

// Child side of runMlirTestsParallel (plans/spawn-not-fork.md Phase 3):
// `--isolated-child <result> elm <test|process> <mlir> <elm> <flags>`, in a
// freshly spawned process. Returns the child's exit status.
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
        // stdin: the null device, or the `-- STDIN:` text (step 8c). The
        // program's exit status becomes the child's.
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

// Runs each compiled Elm program in its own spawned child (up to
// MAX_PARALLEL_TESTS at once), verifies it, and accumulates the children's
// GCStats into the suite banner.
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

    // The child watchdog: TEST_TIMEOUT_SECONDS, or ECO_TEST_TIMEOUT_SECONDS
    // when set (slow trees such as ECO_HEAP_VALIDATE with gc-pressure configs
    // need more). A stress run given `--timeout T` lets its programs loop for
    // up to T (StressFlags.timeoutMs), so the watchdog allows T on top; a fixed
    // 60 s would kill every long-running scenario before its own deadline.
    int64_t baseTimeoutSeconds = TEST_TIMEOUT_SECONDS;
    if (const char* env = std::getenv("ECO_TEST_TIMEOUT_SECONDS")) {
        long long v = std::atoll(env);
        if (v > 0) baseTimeoutSeconds = v;
    }
    const int childTimeoutSeconds = static_cast<int>(
        (flags.has_value() && flags->timeoutMs > 0)
            ? flags->timeoutMs / 1000 + baseTimeoutSeconds
            : baseTimeoutSeconds);

    // Process-output mode for each test: the suite's mode, or a test with an
    // `-- EXIT:` directive in any suite (an EcoSystem* stress program that
    // must end with System.exit because a listening server keeps it alive;
    // plans/eco-system-library.md Phase 7).
    std::vector<bool> processMode(numTests, checkProcessOutput);
    if (!checkProcessOutput) {
        for (size_t i = 0; i < numTests; i++) {
            try {
                processMode[i] = eco_test::extractExitDirective(readFile(elmPaths[i])).has_value();
            } catch (...) {
                processMode[i] = false;   // reported when the test runs
            }
        }
    }
    // `-- XFAIL-NATIVE: <reason>` (CheckPatterns.hpp): the run is expected to fail.
    std::vector<std::optional<std::string>> xfail(numTests);
    for (size_t i = 0; i < numTests; i++) {
        try {
            xfail[i] = eco_test::xfailNativeReason(readFile(elmPaths[i]));
        } catch (...) {
            xfail[i] = std::nullopt;
        }
    }
    // An expected failure becomes a pass with a note; an unexpected pass, a failure.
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
    // `-- BOXES: <n>` and `-- XFAIL-BOXES:` (CheckPatterns.hpp): the box census's limit and its expected failure.
    // With ECO_TEST_BOX_CENSUS_DIR set every child runs with the census (corpus mode, no check).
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
    auto boxCensusPath = [&](size_t i) -> std::string {
        if (boxesLimit[i]) return mlirPaths[i] + ".boxes.tsv";
        std::string name = testNames[i];
        std::replace(name.begin(), name.end(), '/', '_');
        return std::string(corpusBoxDir) + "/" + name + ".tsv";
    };
    // A BOXES failure (the limit exceeded, or no census recorded), with the census file and the test MLIR's boxes;
    // an expected one (XFAIL-BOXES) becomes a pass with a note, an unexpected pass a failure.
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
    // A malformed child-environment directive (`-- ENV:` and friends,
    // CheckPatterns.hpp): found in makeJob, reported by the verdict.
    std::vector<std::string> directiveError(numTests);

    auto run = eco_test::runSpawnedChildren(
        testNames, sizeof(ElmSharedTestResult),
        [&](size_t i) {
            eco_test::ChildJob job;
            job.args = {"elm", processMode[i] ? "process" : "test", mlirPaths[i], elmPaths[i], flagsArg};
            // A free port for the child, as ECO_TEST_PORT (TestPort.hpp,
            // plans/eco-system-library.md Phase 7 step 7.4).
#if !defined(_WIN32)
            const int testPort = eco_test::pickFreeTcpPort();
            if (testPort > 0) job.env.push_back({"ECO_TEST_PORT", std::to_string(testPort)});
#endif
            // `-- ENV:` lines, set at spawn so the child sees them from its
            // start; `${VAR}` from the port above or our environment.
            try {
                const std::string content = readFile(elmPaths[i]);
                std::vector<std::pair<std::string, std::string>> known(job.env.begin(), job.env.end());
                for (auto& kv : eco_test::resolveEnvDirectives(content, known)) {
                    bool replaced = false;
                    for (auto& e : job.env)
                        if (e.first == kv.first) { e.second = kv.second; replaced = true; }
                    if (!replaced) job.env.push_back(kv);
                }
                // Parsed here too so a malformed one is reported precisely.
                (void)eco_test::extractRlimitFsizeDirective(content);
                (void)eco_test::extractStdinDelayMsDirective(content);
                // The box census: the variables the child lowers and counts under (BOXES, or corpus mode).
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
// Test Discovery
// ============================================================================

// A runnable test file declares a top-level `main`. Library/helper modules
// imported by tests (e.g. stress-elm/Gen.elm, stress-elm/Xorshift32.elm) have
// no `main` and must be skipped — otherwise the Elm compiler's "NO MAIN" error
// surfaces as a spurious test failure. A `-- COMPILE-ERROR:` test is a test
// with or without one.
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
// Parameterized Test Suite
// ============================================================================

class ElmE2ETestEntry : public Testing::Test {
public:
    ElmE2ETestEntry(std::string name, std::string path)
        : name_(std::move(name)), path_(std::move(path)) {}

    void run() const override {}
    bool runWithResult() const override { return true; }
    const std::string& getName() const override { return name_; }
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

class ElmE2EParallelTestSuite : public Testing::Test {
public:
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

    bool runFiltered(const std::string& filter) const {
        std::vector<std::string> pathsToRun;
        std::vector<std::string> namesToRun;

        for (const auto& entry : testEntries_) {
            const std::string& name = entry->getName();
            if (filter.empty() || name.find(filter) != std::string::npos) {
                const std::string& path =
                    static_cast<const ElmE2ETestEntry*>(entry.get())->getPath();
                // `-- LINUX-ONLY:` on another host: listed, neither run nor counted.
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

        // PHASE 0: `-- COMPILE-ERROR:` tests, which only compile (and must fail to).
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

        // PHASE 1: Compile all Elm files to MLIR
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

        // PHASE 2: Run MLIR tests in parallel
        std::cout << "\nRunning " << mlirPaths.size() << " MLIR tests in parallel...\n";

        IsolatedTestRunner::ParallelTestSummary summary;
        if (!mlirPaths.empty()) {
            // Refresh startMs per-run so each child sees a near-current zero
            // point for wall-clock timeouts.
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
    // Phase 1 step 8b: CHECK sees eco-thread output + raw fd 1/2 output and is
    // verified by the parent; EXIT is enforced; stdin is /dev/null or STDIN.
    bool checkProcessOutput_ = false;
    std::vector<std::unique_ptr<ElmE2ETestEntry>> testEntries_;

    mutable size_t lastPassCount_ = 0;
    mutable size_t lastFailCount_ = 0;
    mutable std::vector<std::string> lastFailedTests_;
};

// ============================================================================
// Factory Function
// ============================================================================

// BUILD_DIR is plumbed in via target_compile_definitions in test/CMakeLists.txt
// and resolves to ${CMAKE_BINARY_DIR}. The per-package shadow under
// ${BUILD_DIR}/test/<dirName>/ holds the elm.json the compiler walks up to
// find, so eco-stuff/ and elm-stuff/ land inside the build tree.
#ifndef BUILD_DIR
#define BUILD_DIR "/work/build"
#endif

inline std::string findTestDir(const std::string& dirName) {
    return std::string(BUILD_DIR) + "/test/" + dirName;
}

inline std::unique_ptr<ElmE2EParallelTestSuite> buildTestSuite(
    const std::string& dirName,
    const std::string& suiteName,
    const std::string& testPrefix,
    const std::string& extraCompileFlags = "",
    std::optional<ElmE2EBase::StressFlags> stressFlags = std::nullopt,
    bool checkProcessOutput = false) {
#if defined(_WIN32)
    // Windows v1: the Elm → MLIR → JIT pipeline trips the same
    // Allocator::resolve "Pointer above heap end" assertion the codegen
    // suite hits (see test/main.cpp's `_WIN32` gate). The Elm suites all
    // share that JIT path, so point them at a non-existent directory; the
    // parallel suite finds zero .mlir files and reports a zero-test pass.
    // Re-enabling these once the Win64 HPtr-return ABI issue is fixed is
    // W5 follow-up.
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
