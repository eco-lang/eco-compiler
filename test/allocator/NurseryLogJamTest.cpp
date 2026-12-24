// A minor collection copies the live objects of eden, where new objects go, and keeps those it leaves in the nursery
// young for a while. The space that eden has afterwards is at most the nursery's capacity less those survivors. If the
// nursery could fill almost completely before a minor, and nearly all of it were live, that space could be too small
// for the next object, and the program could abort out of memory although the old generation was almost empty. The
// nursery therefore becomes due for a minor early enough to hold back a reserve, the size of the largest object below
// the large-object threshold, or 4 KiB if that is larger. A configuration whose nursery starts with less than three
// reserves per side is rejected. These tests check both.
//
// The two scenario tests take their settings from `benchmarks/heap-config-gc-pressure.json`: 128 KiB of capacity, a
// minor threshold of 0.95 of it before the reserve is held back, and a large-object threshold of 8 KiB. An object below
// the large-object threshold must fit in the nursery, and the largest Array below it is 8,184 bytes. Without the
// reserve, survivors filling 0.95 of the capacity would leave eden about 6,550 bytes, too little for that Array.
//
// Each scenario runs in a forked child, so that an abort ends only the child and the parent can report it. The child
// initializes the allocator itself, with the settings above.
//
// What the tests check:
// - `testNurseryLogJamRegion` asks for the region nursery, fills eden with rooted Ints until one more would reach the
//   minor threshold, then allocates one Array of 8,184 bytes. The child must not abort, the Array must have the right
//   length, and every Int must read back. In builds with `ENABLE_GC_STATS`, no object may have been placed in the
//   young large-object space (YLOS), which is for objects at or above the large-object threshold.
// - `testNurseryLogJamLegacy` does the same with the semi-space nursery.
// - `testNurseryReserveRule` checks the size of the reserve for two thresholds, and that `HeapConfig::validate` accepts
//   32 KiB per side and rejects 16 KiB when the reserve is 8,184 bytes.
//
// The scenario tests need `fork`. On Windows they check nothing and pass.
//
// Among what is not tested: the Array's elements, that the Array's allocation ran a minor, and that the child got the
// kind of nursery asked for, which `ECO_NURSERY_REGIONS` can override. The child only prints the kind.

#include "NurseryLogJamTest.hpp"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#endif

#include "../ForkedChild.hpp"
#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "HeapConfigJson.hpp"
#include "HeapHelpers.hpp"
#include "NurserySpace.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

/// Short name for the class that reads the nursery's private state.
using NTA = NurserySpaceTestAccess;

// Exit codes of the scenario's child. A `std::exception` that escapes the scenario gives 99 instead.

/// The exit code for a scenario whose checks all passed.
constexpr int kCorrect = 0;
/// The exit code for a failed check: the Array's length, an Int, or an object placed in the YLOS.
constexpr int kDefect = 10;
/// The exit code for a scenario that could not be set up: the nursery was not empty at the start, or a minor ran while
/// eden was being filled.
constexpr int kNotReached = 11;

/// The nursery a scenario asks for. `Legacy` is the semi-space nursery.
enum class Mode { Region, Legacy };

/// Returns the settings of `benchmarks/heap-config-gc-pressure.json` with the nursery that `mode` asks for. `Region`
/// uses the automatic setting, 2, which selects the region nursery. Throws `std::invalid_argument` if the file cannot
/// be opened or parsed.
HeapConfig pressureConfig(Mode mode) {
    HeapConfig cfg;
    applyHeapConfigJsonFile(cfg, REPO_ROOT "/benchmarks/heap-config-gc-pressure.json");
    cfg.nursery_regions = mode == Mode::Region ? 2 : 0;
    return cfg;
}

/// Returns the value of the `i`th Int that the scenario allocates.
i64 intValue(size_t i) { return static_cast<i64>(i) * 7 + 1; }

/// Fills eden with rooted Ints to just below the minor threshold, allocates the largest Array below the large-object
/// threshold, and returns one of the exit codes above.
///
/// It must run in a process that has not initialized the allocator, since otherwise `cfg` is ignored. Environment
/// variables that configure the heap override `cfg`. If the Array cannot be placed, the allocator aborts the process.
/// Progress and the reason for a failure go to stderr, except that a wrong Array length gives no message.
int logJamScenario(const HeapConfig& cfg) {
    Allocator& a = Allocator::instance();
    a.initialize(cfg);
    a.initThread();
    NurserySpace& ns = AllocatorTestAccess::getThreadHeap(a)->getNursery();
    const size_t F = (a.getLargeObjectThreshold() - 1 - sizeof(ElmArray)) / sizeof(Unboxable);
    const size_t big = sizeof(ElmArray) + F * sizeof(Unboxable);
    const size_t capacity = ns.capacityBytes();
    const size_t threshold = ns.minorThresholdBytes();
    std::fprintf(stderr, "  region=%d capacity=%zu threshold=%zu array=%zu\n", (int)ns.regionMode(),
                 capacity, threshold, big);

    // The scenario has rooted nothing yet, so these should leave the nursery empty.
    a.minorGC();
    a.minorGC();
    if (NTA::bytesAllocated(ns) != 0) {
        std::fprintf(stderr, "  the nursery is not empty after two minors: %zu bytes\n",
                     NTA::bytesAllocated(ns));
        return kNotReached;
    }

    std::vector<HPointer> ints(capacity / sizeof(ElmInt), alloc::listNil());
    StackRootRangeGuard ig(ints.data(), ints.size(), ~uint64_t{0});
    const uint64_t seq = ns.minorSeq();
    size_t n = 0;
    while (n < ints.size() && NTA::bytesAllocated(ns) + sizeof(ElmInt) < threshold) {
        ints[n] = alloc::allocInt(intValue(n));
        ++n;
    }
    const size_t filled = NTA::bytesAllocated(ns);
    if (ns.minorSeq() != seq) {
        std::fprintf(stderr, "  a minor ran during the fill\n");
        return kNotReached;
    }
    std::fprintf(stderr, "  filled %zu bytes with %zu live Ints; eden after a minor: %zu\n", filled, n,
                 capacity - filled);

    std::vector<HPointer> slots(F, alloc::listNil());
    HPointer arr = alloc::arrayFromPointers(slots);
    StackRootRangeGuard ag(&arr, 1, ~uint64_t{0});
    auto* placed = static_cast<ElmArray*>(a.resolve(arr));
    if (placed->length != F) return kDefect;
    for (size_t i = 0; i < n; ++i) {
        auto* v = static_cast<ElmInt*>(a.resolve(ints[i]));
        if (getHeader(v)->tag != Tag_Int || v->value != intValue(i)) {
            std::fprintf(stderr, "  Int %zu of %zu lost\n", i, n);
            return kDefect;
        }
    }
#if ENABLE_GC_STATS
    // Every object the scenario allocates is below the large-object threshold, so none belongs in the YLOS.
    if (a.getCombinedStats().lp.ylos_allocs != 0) {
        std::fprintf(stderr, "  a sub-threshold object was placed in the YLOS\n");
        return kDefect;
    }
#endif
    return kCorrect;
}

/// Runs the scenario for `mode` in a forked child and copies the child's stderr to stdout. Throws `std::runtime_error`
/// if the child ends in any way other than exiting with `kCorrect`, and whatever `pressureConfig` throws if the
/// settings cannot be read. Does nothing on Windows.
void runLogJam(Mode mode) {
#if !defined(_WIN32)
    const HeapConfig cfg = pressureConfig(mode);
    const ForkedChild::ChildResult r = ForkedChild::runInChild([&] { return logJamScenario(cfg); });
    std::fputs(r.stderrText.c_str(), stdout);
    if (WIFEXITED(r.status) && WEXITSTATUS(r.status) == kCorrect) return;
    if (WIFEXITED(r.status) && WEXITSTATUS(r.status) == kDefect) {
        TEST_FAIL("the scenario's check failed: " + r.stderrText);
    }
    if (WIFEXITED(r.status) && WEXITSTATUS(r.status) == kNotReached) {
        TEST_FAIL("the scenario did not reach its starting state: " + r.stderrText);
    }
    TEST_FAIL("the child died (wait status " + std::to_string(r.status) + "): " +
              r.stderrText.substr(0, 600));
#else
    (void)mode;   // Windows has no `fork`.
#endif
}

/// Checks the size of the nursery reserve, and that `HeapConfig::validate` accepts one nursery above the smallest size
/// it allows and rejects one below it.
///
/// With a large-object threshold of 8 KiB the reserve must be 8,184 bytes, and 32 KiB per side must validate. 16 KiB
/// per side, less than three reserves, must throw an `std::invalid_argument` that names the rule. With a threshold of
/// 1 KiB the reserve must be 4 KiB, its minimum.
void checkReserveRule() {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 16 * 1024;
    cfg.large_object_threshold = 8 * 1024;
    cfg.initial_old_gen_size = 1024 * 1024;
    cfg.nursery_block_count = 4;
    cfg.nursery_max_block_count = 4;
    TEST_ASSERT(cfg.nurseryReserveBytes() == 8184);
    cfg.validate();   // 32 KiB per side, at least 3 x 8,184 bytes.

    HeapConfig small = cfg;
    // 16 KiB per side. Fewer blocks rather than smaller ones, because a block must be a multiple of the page size,
    // which is 16 KiB on Apple Silicon.
    small.nursery_block_count = 2;
    bool rejected = false;
    try {
        small.validate();
    } catch (const std::invalid_argument& e) {
        rejected = std::string(e.what()).find("HEAP_087") != std::string::npos;
    }
    TEST_ASSERT(rejected);

    HeapConfig tiny_threshold = cfg;
    tiny_threshold.large_object_threshold = 1024;   // Below the 4 KiB that compiled code may allocate inline.
    TEST_ASSERT(tiny_threshold.nurseryReserveBytes() == 4096);
}

}  // namespace

Testing::TestCase testNurseryLogJamRegion(
    "Nursery log jam (region): survivors at the threshold leave eden room for the largest nursery object",
    [] { runLogJam(Mode::Region); });

Testing::TestCase testNurseryLogJamLegacy(
    "Nursery log jam (legacy): survivors at the threshold leave eden room for the largest nursery object",
    [] { runLogJam(Mode::Legacy); });

Testing::TestCase testNurseryReserveRule(
    "HEAP_087: validate requires a per-side nursery of three reserves; the reserve's size",
    [] { checkReserveRule(); });
