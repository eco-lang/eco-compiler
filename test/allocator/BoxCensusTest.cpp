/**
 * The box census (plans/primitive-boxing-elimination.md step 0): `eco_box_census_note` is reached from every
 * helper that boxes an Int, Float or Char, once per box, and from nothing else; `eco_box_census_write`'s rows add
 * up to `eco_box_census_totals`.
 */

#include "BoxCensusTest.hpp"

#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/HeapHelpers.hpp"
#include "../../runtime/src/allocator/RuntimeExports.h"
#include "TestHelpers.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

using namespace Elm;

namespace {

struct Totals {
    uint64_t v[3];
};

Totals totals() {
    Totals t{};
    eco_box_census_totals(t.v);
    return t;
}

// Asserts that `f` counts exactly (int, flt, chr) new boxes.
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
        // A full nursery would return null and count nothing; a fresh heap has room.
        TEST_ASSERT(eco_alloc_int_fast(1).toBits() != 0);
        TEST_ASSERT(eco_alloc_float_fast(2.0).toBits() != 0);
        TEST_ASSERT(eco_alloc_char_fast('z').toBits() != 0);
    });
    expectBoxes("eco_init_*_at", 1, 1, 1, [] {
        void* region = eco_gc_alloc_region_fast(3 * sizeof(ElmInt));
        TEST_ASSERT(region != nullptr);
        char* p = static_cast<char*>(region);
        (void)eco_init_int_at(p, 1);
        (void)eco_init_float_at(p + sizeof(ElmInt), 2.0);
        (void)eco_init_char_at(p + 2 * sizeof(ElmInt), 'q');
    });
    // Not boxes: a Bool, a list cell with a raw head, an unboxed slot.
    expectBoxes("non-boxes", 0, 0, 0, [] {
        (void)eco_alloc_cons(7, HPtr::fromHPointer(alloc::listNil()), 1);
        (void)alloc::unboxedInt(5);
        (void)alloc::elmTrue();
    });
}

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

void registerBoxCensusTests(IsolatedTestRunner::IsolatedTestCaseSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("box-census/every-helper-counts-once", testEveryHelperCounts));
    suite.add(Testing::TestCase("box-census/write-adds-up", testWriteAddsUp));
#else
    (void)suite;
#endif
}
