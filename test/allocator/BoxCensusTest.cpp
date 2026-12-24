// A heap object made just to hold one Int, Float or Char is called a *box*. The box census, while it is on, counts the
// boxes that the runtime's boxing functions report to it. A boxing function that forgot to report its box, or reported
// it twice, would make the census wrong while programs still ran correctly. The first test below guards against that
// for the boxing functions it calls.
//
// Each test resets the allocator and turns the census on with `eco_box_census_start`. Nothing turns it off again, which
// is why each test needs a process of its own. In a default build, making a box aborts the process unless
// `eco_primitive_boxes_permitted` is set (`BoxPolicy.hpp`), so the tests rely on the test program setting it.
//
// What the tests establish:
// - `box-census/every-helper-counts-once`: `alloc::allocInt`, `allocFloat` and `allocChar`, `alloc::boxElement` for
//   each of the three types, and `eco_alloc_int`, `eco_alloc_float` and `eco_alloc_char` with their `_slow` and `_fast`
//   forms add one box each to the counts. The first three are checked one call at a time, the others in groups of one
//   call per type. Consing a raw Int onto the empty list, making a raw Int slot value and getting the constant True
//   count nothing.
// - `box-census/write-adds-up`: after ten Int boxes and one Float box, `eco_box_census_write` returns 0, the file
//   starts with the expected header line, and each count column adds up to the total from `eco_box_census_totals`.
//   Where the C library has no `<execinfo.h>`, as with musl, the test makes and removes a temporary file and checks
//   nothing about the census.
//
// On Windows neither test is compiled or registered.
//
// Among what is not tested: `SnapshotStore::box`, which also reports boxes; the stacks in the file, and the order of
// its rows; the totals in the second test against the numbers of boxes made; the census while it is off; and turning it
// on through `ECO_BOX_CENSUS_OUT`, with the write at exit.

#include "BoxCensusTest.hpp"

#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "TestHelpers.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

// For `mkstemp` and `close`, which are POSIX functions.
#if !defined(_WIN32)
#include <cstdlib>
#include <unistd.h>
#endif

using namespace Elm;

#if !defined(_WIN32)

namespace {

/// The numbers of boxes the census has counted.
struct Totals {
    uint64_t v[3];  ///< Int, Float and Char, in that order.
};

/// Returns the counts so far, which are all 0 while the census is off.
Totals totals() {
    Totals t{};
    eco_box_census_totals(t.v);
    return t;
}

/// Calls `f` and fails the test unless the census counted exactly `i` Int, `fl` Float and `c` Char boxes during the
/// call. On a mismatch it first prints `what` and both sets of counts to stderr.
template <class F>
void expectBoxes(const char* what, uint64_t i, uint64_t fl, uint64_t c, F&& f) {
    const Totals before = totals();
    f();
    const Totals after = totals();
    const bool ok = after.v[0] - before.v[0] == i && after.v[1] - before.v[1] == fl && after.v[2] - before.v[2] == c;
    if (!ok) {
        std::fprintf(stderr, "%s: counted Int %llu Float %llu Char %llu, expected %llu %llu %llu\n", what,
                     (unsigned long long)(after.v[0] - before.v[0]), (unsigned long long)(after.v[1] - before.v[1]),
                     (unsigned long long)(after.v[2] - before.v[2]), (unsigned long long)i, (unsigned long long)fl,
                     (unsigned long long)c);
    }
    TEST_ASSERT(ok);
}

/// Checks how many boxes of each type the census counts for each group of calls. A group that makes
/// a box of each type is checked by its totals, so counts swapped between two of its calls would not be noticed.
void testEveryHelperCounts() {
    initAllocator();
    eco_box_census_start();
    expectBoxes("allocInt", 1, 0, 0, [] { (void)alloc::allocInt(7); });
    expectBoxes("allocFloat", 0, 1, 0, [] { (void)alloc::allocFloat(1.5); });
    expectBoxes("allocChar", 0, 0, 1, [] { (void)alloc::allocChar('x'); });
    expectBoxes("boxElement", 1, 1, 1, [] {
        (void)alloc::boxElement(alloc::unboxedInt(1), 1);
        (void)alloc::boxElement(alloc::unboxedFloat(2.0), 2);
        (void)alloc::boxElement(alloc::unboxedChar('c'), 3);
    });
    expectBoxes("eco_alloc_*", 1, 1, 1, [] {
        (void)eco_alloc_int(1);
        (void)eco_alloc_float(2.0);
        (void)eco_alloc_char('z');
    });
    expectBoxes("eco_alloc_*_slow", 1, 1, 1, [] {
        (void)eco_alloc_int_slow(1);
        (void)eco_alloc_float_slow(2.0);
        (void)eco_alloc_char_slow('z');
    });
    expectBoxes("eco_alloc_*_fast", 1, 1, 1, [] {
        // These return the null word and count nothing when the nursery has no room. The test began by resetting the
        // heap and has allocated little since, so there is room.
        TEST_ASSERT(eco_alloc_int_fast(1).toBits() != 0);
        TEST_ASSERT(eco_alloc_float_fast(2.0).toBits() != 0);
        TEST_ASSERT(eco_alloc_char_fast('z').toBits() != 0);
    });
    // The last argument of `eco_alloc_cons`, 1, says that the head is a raw Int.
    expectBoxes("non-boxes", 0, 0, 0, [] {
        (void)eco_alloc_cons(7, HPtr::fromHPointer(alloc::listNil()), 1);
        (void)alloc::unboxedInt(5);
        (void)alloc::elmTrue();
    });
}

/// Checks the header line of the file that `eco_box_census_write` writes, and that its count columns add up to the
/// totals. If an assertion fails once the temporary file exists, the file is left behind.
void testWriteAddsUp() {
    initAllocator();
    eco_box_census_start();
    for (int i = 0; i < 10; ++i) (void)alloc::allocInt(i);
    (void)alloc::allocFloat(0.5);
    const Totals t = totals();
    char path[] = "/tmp/eco-box-census-XXXXXX";
    const int fd = mkstemp(path);
    TEST_ASSERT(fd >= 0);
    close(fd);
#if defined(__has_include) && __has_include(<execinfo.h>)
    TEST_ASSERT(eco_box_census_write(path) == 0);
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    TEST_ASSERT(line == "int\tfloat\tchar\tstack");
    uint64_t sum[3] = {0, 0, 0};
    while (std::getline(in, line)) {
        std::istringstream row(line);
        uint64_t a, b, c;
        row >> a >> b >> c;
        sum[0] += a;
        sum[1] += b;
        sum[2] += c;
    }
    TEST_ASSERT(sum[0] == t.v[0] && sum[1] == t.v[1] && sum[2] == t.v[2]);
#endif
    std::remove(path);
}

}  // namespace

#endif  // !_WIN32

void registerBoxCensusTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("box-census/every-helper-counts-once", testEveryHelperCounts));
    suite.add(Testing::TestCase("box-census/write-adds-up", testWriteAddsUp));
#else
    (void)suite;
#endif
}
