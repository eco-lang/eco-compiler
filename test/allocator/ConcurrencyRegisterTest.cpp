// Regression tests for faults in the garbage collector, most of them in its concurrent and parallel code. Most would
// corrupt or lose live objects, and only after a narrow order of events that other tests are unlikely to produce, so
// without these tests a fault could return unnoticed. The names carry ids such as "CR-014", one per fault, and
// `--filter CR-014` runs the tests of one.
//
// Most tests here build the order of events by hand. A scenario function lays out a heap with a small `HeapConfig`,
// checks each step of the layout through `OldGenSpaceTestAccess` and its kin, performs the dangerous step, and looks
// for the damage. It runs in a `fork`ed child, because the damage may corrupt the heap or abort, and answers with an
// exit code: `kCorrect`, `kDefect`, or `kNotReached` when a step of the layout did not come out as planned, which
// fails the test. Four guard runners turn the child's fate into a test result:
//
// - `runFixedGuard` passes only on `kCorrect`.
// - `runWontFixGuard` passes when the child shows a behaviour that is accepted though wrong: `kDefect` or SIGABRT.
// - `runDeathGuard` passes only on SIGABRT.
// - `runXfailGuard` expects a fault that is still there. No test here uses it.
//
// Most steps that involve several promotion workers are driven from one thread, by calling `allocatePromotion` for
// one worker and then another, so the interleaving is exact. A "control" is a companion run in which the danger is
// absent, or the protection is switched off by a test hook. The tests use boxed Ints as small objects to refer to,
// which compiled programs never make, so each opens a `G1SyntheticHeapScope`, which switches off the validate checks
// against them.
//
// Terms. An *old* object is in the old generation, a *young* one is not. The old generation is made of blocks: a
// *uniform* block holds cells of one size class, a *mixed* one can hold objects of many sizes, and a *large* one holds
// a single object. The *bag* is the pages waiting to be made into blocks. The *flip* turns an empty ordinary block into
// a large one. LOT is the large-object threshold. A *YLOS* is a young large object that holds references; a *large
// body* is the separately stored contents of a big String. Both live in *LOS* blocks (large-object space) when smaller
// than a page. In the region nursery, survivors stand in *extents*, and k, the tenure age, is how many minors after a
// survivor's first copy its extent is *handed over* to a tenure job, which copies its objects to the old generation.
// The next minor merges the job's result and *retires* the extent. *t0* is the minor at which a mark cycle starts and
// takes its snapshot. The *floor* is `initial_old_gen_size`, below which a shrink does not take the old generation.
//
// What the tests establish:
//
// - CR-011: the forward and BUSY words built by MinorWork.hpp decode through, and equal, Heap.hpp's bitfields.
// - CR-017 (k = 1, k = 2): the t0 walk of the nursery does not mark the cell of an old object that a stop-the-world
//   major freed, reached through a dead survivor. R2: nor does a mark bit land on a free cell of a page reused after
//   t0. The tripwire: in validate builds, re-rooting a survivor that a major found dead aborts the next minor.
// - CR-025: a mark-gang member counts as inside the pause; a plain thread does not.
// - CR-029: a size-classed request cut from a mixed block gets an object of exactly its size, black and counted.
// - CR-014, CR-001: a sweep that ends inside a parallel promotion does not release a block that a worker still uses
//   or holds a cell of, and the block's `live_bytes` is not 0 once the worker has taken that cell. Whether the count
//   is exact is not checked.
// - CR-016: the flip does not take a block that a worker holds through a claimed chunk or a stashed cell.
// - CR-028 (validate builds): the check that a swept block parses does not read a cell a worker is still filling.
// - CR-007: a page request that may not wait falls back to first fit when nothing else is left, and gets a usable
//   page.
// - CR-012: a second live heap aborts unless opted in to, and heaps one after another are allowed. (a) to (c) record
//   how two opted-in heaps disturb each other. (d): a new heap's region leaves the already populated pages resident.
// - CR-033: a page cut to 8 bytes short of its end still parses, and sweeping it leaves the next page alone.
// - CR-036: a block issued again with the same id, start and class has another generation; in validate builds the
//   check of the t0 blocks reports it.
// - CR-038, CR-039 (k = 2): t0 neither meets a dead YLOS's reference into a retired extent nor marks a freed YLOS
//   through one.
//
// Among what is not tested:
//
// - The scenarios of CR-018, CR-035, CR-037 and CR-017 R1 need a large object or body in the cell or block of another
//   kind of object. LOS blocks rule that out, so these scenarios stop at `routeRetired` and pass once they see the
//   object in an LOS block (for CR-037 and R1, the freed body's cell in a raw one). What follows that point is
//   reached only if large objects are placed otherwise.
// - On Windows the guard runners do nothing and pass. CR-012 (c) and (d) are skipped off Linux, and the validate-only
//   tests without `ECO_HEAP_VALIDATE`.
// - Real contention between promotion workers: only CR-007 runs an allocation on a gang thread, and there one worker
//   allocates.

#include "ConcurrencyRegisterTest.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#if !defined(_WIN32)
#include <pthread.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#include "Allocator.hpp"
#include "AllocatorCommon.hpp"
#include "GCHelperPool.hpp"
#include "Heap.hpp"
#include "HeapHelpers.hpp"
#include "MinorWork.hpp"
#include "NurserySpace.hpp"
#include "NurseryRegions.hpp"
#include "OldGenSpace.hpp"
#include "PageWork.hpp"
#include "TestHelpers.hpp"
#include "ThreadLocalHeap.hpp"

using namespace Elm;
using namespace Elm::TestHelpers;

namespace {

// The test access to `OldGenSpace`.
using OA = OldGenSpaceTestAccess;
namespace mw = minorwork;

// ---------------------------------------------------------------------------
// The guard harness.
// ---------------------------------------------------------------------------
/// The exit code of a child whose heap behaved correctly.
constexpr int kCorrect = 0;
/// The exit code of a child whose own check saw the fault.
constexpr int kDefect = 10;
/// The exit code of a child in which a precondition of the scenario did not hold, or that threw.
constexpr int kNotReached = 11;

/// Returns whether `ECO_TEST_XFAIL` is set to `strict`. Only `runXfailGuard` asks.
bool xfailStrict() {
    const char* e = std::getenv("ECO_TEST_XFAIL");
    return e != nullptr && std::strcmp(e, "strict") == 0;
}

/// Prints that the scenario `id` was not reached because of `why`, and returns `kNotReached`.
int notReached(const char* id, const char* why) {
    std::fprintf(stderr, "  %s child: scenario NOT reached: %s\n", id, why);
    return kNotReached;
}

/// Prints that the route of scenario `id` is closed because of `why`, and returns `kCorrect`.
///
/// For a scenario that finds the heap laid out so that the fault cannot arise. The test then passes without running
/// the rest of the scenario. `notReached`, which fails the test, is for a precondition that merely did not hold.
int routeRetired(const char* id, const char* why) {
    std::fprintf(stderr, "  %s child: route RETIRED: %s\n", id, why);
    return kCorrect;
}

#if !defined(_WIN32)
/// Runs `scenario` in a forked child and returns the child's wait status.
///
/// The child exits with the scenario's result, or with `kNotReached` if it throws. `id` labels the messages.
///
/// Throws if `waitpid` does not return the value that `fork` did. A failed `fork` is not detected when the process has
/// no other child: both values are then -1, and the status returned is 0, which reads as `kCorrect`.
int runScenarioInChild(const char* id, const std::function<int()>& scenario) {
    std::cout.flush();
    std::fflush(stdout);
    std::fflush(stderr);
    const pid_t pid = fork();
    if (pid == 0) {
        int rc = kNotReached;
        try {
            rc = scenario();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "  %s child: exception: %s\n", id, e.what());
        } catch (...) {
            std::fprintf(stderr, "  %s child: unknown exception\n", id);
        }
        std::fflush(stdout);
        std::fflush(stderr);
        _exit(rc);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) != pid) TEST_FAIL(std::string(id) + ": waitpid failed");
    return st;
}
#endif

/// Runs `scenario` in a child and expects a fault that has not been repaired: passes on `kDefect` or SIGABRT, and
/// fails on any other end. With `ECO_TEST_XFAIL=strict` it passes on `kCorrect` and fails on the fault instead.
///
/// No test in this file uses it. Does nothing on Windows.
void runXfailGuard(const char* id, const std::function<int()>& scenario) {
#if defined(_WIN32)
    (void)id;
    (void)scenario;   // needs fork
#else
    const int st = runScenarioInChild(id, scenario);
    bool defect = false;
    std::string how;
    if (WIFEXITED(st) && WEXITSTATUS(st) == kCorrect) {
        how = "the heap behaved correctly";
    } else if (WIFEXITED(st) && WEXITSTATUS(st) == kDefect) {
        defect = true;
        how = "the guard's check saw the defect";
    } else if (WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT) {
        defect = true;
        how = "the child aborted (a validator or assert saw the defect)";
    } else if (WIFEXITED(st) && WEXITSTATUS(st) == kNotReached) {
        TEST_FAIL(std::string(id) + ": the scenario did not reach the defect's precondition "
                  "(the child's message says which)");
    } else {
        TEST_FAIL(std::string(id) + ": the child died unexpectedly (wait status " +
                  std::to_string(st) + ")");
    }
    if (xfailStrict()) {
        if (defect) TEST_FAIL(std::string(id) + " reproduces: " + how);
        std::cout << "  " << id << " (strict): " << how << "\n";
        return;
    }
    if (!defect) {
        TEST_FAIL(std::string(id) + " XPASS: " + how +
                  " -- the defect looks fixed; turn this guard into a plain test");
    }
    std::cout << "  XFAIL " << id << ": " << how << " (ECO_TEST_XFAIL=strict makes it fail)\n";
#endif
}

/// Runs `scenario` in a child and passes only when it exits with `kCorrect`; an abort or any other end fails the
/// test.
///
/// Does nothing on Windows.
void runFixedGuard(const char* id, const std::function<int()>& scenario) {
#if defined(_WIN32)
    (void)id;
    (void)scenario;   // needs fork
#else
    const int st = runScenarioInChild(id, scenario);
    if (WIFEXITED(st) && WEXITSTATUS(st) == kCorrect) return;
    if (WIFEXITED(st) && WEXITSTATUS(st) == kDefect) {
        TEST_FAIL(std::string(id) + ": the guard's check failed (the child's message says which)");
    }
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT) {
        TEST_FAIL(std::string(id) + ": the child aborted (an assert or a validator fired)");
    }
    if (WIFEXITED(st) && WEXITSTATUS(st) == kNotReached) {
        TEST_FAIL(std::string(id) + ": the scenario did not reach its route "
                  "(the child's message says which precondition failed)");
    }
    TEST_FAIL(std::string(id) + ": the child died unexpectedly (wait status " +
              std::to_string(st) + ")");
#endif
}

/// Runs `scenario` in a child and passes when it shows a behaviour that is accepted although it is wrong: `kDefect`
/// or SIGABRT. `kCorrect` fails, because the behaviour has then changed, and so does any other end.
///
/// A scenario whose fault is not an abort should call `abortMeansNotReached`, or an unrelated abort passes.
/// `ECO_TEST_XFAIL` makes no difference. Does nothing on Windows.
[[maybe_unused]] void runWontFixGuard(const char* id, const std::function<int()>& scenario) {
#if defined(_WIN32)
    (void)id;
    (void)scenario;   // needs fork
#else
    const int st = runScenarioInChild(id, scenario);
    std::string how;
    if (WIFEXITED(st) && WEXITSTATUS(st) == kDefect) {
        how = "the guard's check saw the accepted behaviour";
    } else if (WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT) {
        how = "the child aborted (the accepted behaviour)";
    } else if (WIFEXITED(st) && WEXITSTATUS(st) == kCorrect) {
        TEST_FAIL(std::string(id) + " XPASS: the accepted behaviour changed "
                  "(the heap behaved correctly; re-open the won't-fix entry)");
    } else if (WIFEXITED(st) && WEXITSTATUS(st) == kNotReached) {
        TEST_FAIL(std::string(id) + ": the scenario did not reach its precondition "
                  "(the child's message says which)");
    } else {
        TEST_FAIL(std::string(id) + ": the child died unexpectedly (wait status " +
                  std::to_string(st) + ")");
    }
    std::cout << "  WONTFIX " << id << ": " << how << " (passes in both modes)\n";
#endif
}

/// Runs `scenario` in a child and passes only when the child dies by SIGABRT; any exit or other signal fails.
///
/// The cause of the abort is not checked, so an unrelated one passes too. The scenario must not call
/// `abortMeansNotReached`, which turns the abort into an exit. Does nothing on Windows.
[[maybe_unused]] void runDeathGuard(const char* id, const std::function<int()>& scenario) {
#if defined(_WIN32)
    (void)id;
    (void)scenario;   // needs fork
#else
    const int st = runScenarioInChild(id, scenario);
    if (WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT) return;
    if (WIFEXITED(st)) {
        TEST_FAIL(std::string(id) + ": the child exited with " + std::to_string(WEXITSTATUS(st)) +
                  " instead of aborting (the forbidden operation was allowed)");
    }
    TEST_FAIL(std::string(id) + ": the child died unexpectedly (wait status " +
              std::to_string(st) + "), not by SIGABRT");
#endif
}

/// Returns whether this is a Linux build, and prints that test `id` is skipped if it is not.
///
/// For CR-012 (c) and (d), which look at page residency: (c) relies on `MADV_DONTNEED` dropping pages at once, and
/// (d) on `MADV_POPULATE_WRITE`.
bool linuxOnlyGuard(const char* id) {
#if defined(__linux__)
    (void)id;
    return true;
#else
    std::cout << "  SKIP " << id << ": Linux-only (page discard / MADV_POPULATE_WRITE)\n";
    return false;
#endif
}

/// Allocates a Bytes object of `total` bytes, header included, through the mutator's `Allocator::allocate`, and fills
/// its contents with `fill`. `total` must be a multiple of 8. Throws if the allocation fails.
///
/// The object is not rooted, and the pointer is good only until the next collection, unless the object is large
/// enough not to move.
void* allocByteBuf(Allocator& a, size_t total, uint8_t fill) {
    void* obj = a.allocate(total, Tag_ByteBuffer);
    if (obj == nullptr) throw std::runtime_error("allocByteBuf: allocation failed");
    ByteBuffer* buf = static_cast<ByteBuffer*>(obj);
    buf->header.size = static_cast<u32>(total - sizeof(ByteBuffer));
    std::memset(buf->bytes, fill, total - sizeof(ByteBuffer));
    return obj;
}

}  // namespace

// ============================================================================
// CR-011: the parallel minor builds its forward and BUSY words from bit constants of its own, and everything else
// reads them through Heap.hpp's `Forward` and `Header` bitfields. A disagreement would send a reference to the wrong
// address. The test compares the two for addresses at both ends of the heap's range and with each address bit alone
// set or clear, in all four colours. It runs in the test process.
// ============================================================================

Testing::TestCase testForwardWordMatchesBitfields(
    "CR-011: minorwork forward/BUSY words agree with Heap.hpp's Forward and Header bitfields",
    []() { G1SyntheticHeapScope g1Synthetic;
        static_assert(sizeof(Forward) == sizeof(uint64_t), "Forward is one word");
        static_assert(sizeof(Header) == sizeof(uint64_t), "Header is one word");
        TEST_ASSERT(mw::kTagForward == static_cast<uint64_t>(Tag_Forward));
        // The forward field covers every address below the heap's limit, so no object's address masks to 0, which
        // would read as BUSY.
        TEST_ASSERT(((mw::kFwdMask + 1) << 3) == HPOINTER_ADDRESS_LIMIT);

        const uintptr_t top = HPOINTER_ADDRESS_LIMIT - 8;
        std::vector<uintptr_t> addrs = {8, 16, 24, 0x1000, 0x123456788ULL,
                                        HPOINTER_ADDRESS_LIMIT / 2 - 8,
                                        HPOINTER_ADDRESS_LIMIT / 2, top};
        for (unsigned b = 3; b < POINTER_BITS + 3; ++b) {
            addrs.push_back(uintptr_t{1} << b);
            addrs.push_back(top & ~(uintptr_t{1} << b));
        }
        const uint64_t colours[] = {static_cast<uint64_t>(Color::White),
                                    static_cast<uint64_t>(Color::Grey),
                                    static_cast<uint64_t>(Color::Black), 3};
        for (uintptr_t a : addrs) {
            for (uint64_t c : colours) {
                auto expect = [&](bool ok, const char* what) {
                    if (ok) return;
                    char msg[256];
                    std::snprintf(msg, sizeof msg, "CR-011: %s (addr 0x%llx, colour %llu)", what,
                                  static_cast<unsigned long long>(a),
                                  static_cast<unsigned long long>(c));
                    TEST_FAIL(msg);
                };
                const void* dst = reinterpret_cast<const void*>(a);
                const uint64_t w = mw::fwdWord(dst, c);
                // Decode through `Forward`, as readers outside MinorWork.hpp do.
                Forward f;
                std::memcpy(&f, &w, sizeof w);
                expect(f.header.tag == Tag_Forward, "Forward.tag != Tag_Forward");
                expect(f.header.color == c, "Forward.color != colour");
                expect(decodeForwardPtr(f.header.forward_ptr, nullptr) == reinterpret_cast<const char*>(a),
                       "decodeForwardPtr(Forward.forward_ptr) != address");
                expect(f.header.unused == 0, "Forward.unused != 0");
                // Decode the tag and colour through `Header`, as heap walks do.
                Header h;
                std::memcpy(&h, &w, sizeof w);
                expect(h.tag == Tag_Forward, "Header.tag != Tag_Forward");
                expect(h.color == c, "Header.color != colour");
                // Compose through the bitfields: the same word.
                Forward g;
                std::memset(&g, 0, sizeof g);
                g.header.tag = Tag_Forward;
                g.header.color = c;
                g.header.forward_ptr = encodeForwardPtr(const_cast<void*>(dst), nullptr);
                uint64_t gw = 0;
                std::memcpy(&gw, &g, sizeof gw);
                expect(gw == w, "bitfield-composed Forward word != mw::fwdWord");
                expect(mw::isForwardWord(w), "!mw::isForwardWord");
                expect(mw::colorOf(w) == c, "mw::colorOf != colour");
                expect(mw::fwdAddr(w) == reinterpret_cast<const char*>(a), "mw::fwdAddr != address");
                // A thread that finds BUSY waits for the address, so a published word must differ from it.
                expect(w != mw::kBusy, "fwdWord == kBusy");
            }
        }
        // BUSY is a forward word with address 0, where no object is.
        Forward b;
        std::memcpy(&b, &mw::kBusy, sizeof b);
        TEST_ASSERT(b.header.tag == Tag_Forward);
        TEST_ASSERT(b.header.color == 0);
        TEST_ASSERT(b.header.forward_ptr == 0);
        TEST_ASSERT(b.header.unused == 0);
        TEST_ASSERT(mw::isForwardWord(mw::kBusy));
    });

// ============================================================================
// CR-018: a mixed block found all dead by a major, and kept because of the floor, has `live_bytes` 0. If objects
// allocated into its free cells after the sweep were not counted, it would still read as empty, and the flip would
// lay a page-sized object over them.
//
// The scenario stops at `routeRetired` when the first object is in an LOS block, which is where a Bytes of 16 KiB
// goes under this configuration. The rest describes the fault for a heap that places it in a mixed block.
// ============================================================================

namespace {

/// Builds a configuration with 64 KiB pages: no helper threads and no incremental or concurrent marking.
HeapConfig cr018Config() {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 64 * 1024;
    cfg.nursery_block_count = 4;
    cfg.nursery_max_block_count = 4;   // the region nursery fits its reserved slot
    cfg.initial_old_gen_size = 256 * 1024;   // 4 pages: the floor that keeps the dead block
    cfg.max_heap_size = 64ULL * 1024 * 1024;
    cfg.large_object_threshold = 8 * 1024;   // 16, 32 and 64 KiB are classes of mixed blocks only
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode = 0;
    cfg.incremental_mark = false;
    cfg.conc_mark = 0;
    cfg.validate();
    return cfg;
}

/// Refills an all-dead mixed block P after its sweep, allocates a page-sized object, and checks that the refilled
/// objects are counted and are neither overwritten nor overlapped.
///
/// `idleUncounted` selects the control: a hook leaves allocations after the sweep uncounted, and the result is
/// `kCorrect` only if the flip then does take P. Both arms return early through `routeRetired` when the first object
/// is in an LOS block.
int cr018Scenario(bool idleUncounted) {
    const char* id = idleUncounted ? "CR-018 control (Idle uncounted hook)" : "CR-018";
    const HeapConfig cfg = cr018Config();
    auto& a = initAllocator(cfg);
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    const size_t page = cfg.alloc_buffer_size;
    const size_t mid = 16 * 1024;

    // (1) A mixed block P, holding one object that dies.
    void* first = allocByteBuf(a, mid, 0x11);
    const BlockId P = OA::blockOf(og, first);
    if (P.valid() && og.isLosBlock(P))
        return routeRetired(id, "objects >= large_object_threshold live in LOS blocks, which the "
                                "empty-block flip never takes (plans/large-object-space.md D2)");
    if (!P.valid() || OA::inUniformBlock(og, first)) return notReached(id, "the first object is not in a mixed block");

    // (2) A stop-the-world major finds P all dead, and the floor keeps it. Finish the sweep.
    a.majorGC();
    OA::driveSweepToCompletion(og);
    if (!OA::blockLive(og, P)) return notReached(id, "P was released (the min_heap floor did not keep it)");
    if (OA::gcPhase(og) != GCPhase::Idle) return notReached(id, "the sweep did not complete");
    if (!OA::metaOf(og, P).fully_swept || OA::metaOf(og, P).live_bytes != 0) {
        return notReached(id, "P is not fully_swept with live_bytes == 0 after the sweep");
    }

    // (3) Allocate into P's free cells, with no sweep or mark in progress.
    OA::setIdleUncounted(og, idleUncounted);
    std::vector<HPointer> small(3);
    for (size_t i = 0; i < small.size(); ++i) {
        void* o = allocByteBuf(a, mid, static_cast<uint8_t>(0xA0 + i));
        small[i] = AllocatorTestAccess::toPointer(o);
        a.getRootSet().addRoot(&small[i]);
        if (OA::blockOf(og, o) != P) return notReached(id, "a small object did not land in P");
    }
    const size_t lbP = static_cast<size_t>(OA::metaOf(og, P).live_bytes);
    std::fprintf(stderr, "  %s child: P holds %zu live bytes; its live_bytes reads %zu\n", id,
                 small.size() * mid, lbP);
    const bool counted = lbP == small.size() * mid;
    if (!idleUncounted && !counted) {
        std::fprintf(stderr, "  %s child: live_bytes != %zu: the Idle allocations were not counted\n", id,
                     small.size() * mid);
        for (auto& sp : small) a.getRootSet().removeRoot(&sp);
        return kDefect;
    }
    if (idleUncounted && lbP != 0) return notReached(id, "the hook did not leave P's live_bytes at 0");

    // (4) A page-sized object, which `allocateLargeBlock` may place by the flip.
    void* big = allocByteBuf(a, page, 0xEE);
    HPointer bigp = AllocatorTestAccess::toPointer(big);
    a.getRootSet().addRoot(&bigp);

    // (5) Every small object must be intact and apart from the big one.
    int rc = kCorrect;
    const char* blo = static_cast<const char*>(big);
    for (size_t i = 0; i < small.size(); ++i) {
        const ByteBuffer* b = static_cast<const ByteBuffer*>(AllocatorTestAccess::fromPointer(small[i]));
        const char* lo = reinterpret_cast<const char*>(b);
        bool ok = b->header.tag == Tag_ByteBuffer && b->header.size == mid - sizeof(ByteBuffer);
        for (size_t k = 0; ok && k < mid - sizeof(ByteBuffer); ++k) {
            ok = b->bytes[k] == static_cast<uint8_t>(0xA0 + i);
        }
        const bool overlap = lo < blo + page && blo < lo + mid;
        if (!ok || overlap) {
            std::fprintf(stderr, "  %s child: small object %zu at %p %s by the %zu-byte allocation at %p "
                         "(P flipped to large: %s)\n", id, i, static_cast<const void*>(lo),
                         ok ? "overlapped" : "overwritten", page, static_cast<const void*>(blo),
                         OA::blockLive(og, P) && OA::getBlockTable(og).info(P).is_large ? "yes" : "no");
            rc = kDefect;
        }
    }
    for (auto& s : small) a.getRootSet().removeRoot(&s);
    a.getRootSet().removeRoot(&bigp);
    if (idleUncounted) {   // the control: the flip must have done the damage
        if (rc == kDefect) {
            std::fprintf(stderr, "  %s child: with the pre-fix Idle gate the flip took P (the guard sees it)\n", id);
            return kCorrect;
        }
        std::fprintf(stderr, "  %s child: with the pre-fix Idle gate the flip did NOT take P\n", id);
        return kDefect;
    }
    return rc;
}

}  // namespace

Testing::TestCase testCR018EmptyBlockFlipKeepsLiveCells(
    "CR-018: the empty-block flip never takes a mixed block refilled after its sweep (live_bytes counts Idle allocations)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-018", [] { return cr018Scenario(false); }); });

Testing::TestCase testCR018Control(
    "CR-018: negative control, with the pre-fix Idle gate (test hook) the flip takes the refilled block",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-018 control (Idle uncounted hook)", [] { return cr018Scenario(true); }); });

// ============================================================================
// CR-017, in the region nursery: a young x refers to an old c. x dies, and an explicit stop-the-world major frees c,
// but x's image stays in its extent. The next minor starts a mark cycle, whose t0 walks the nursery extents. If it
// read x's reference it would mark the freed cell of c, which could then be allocated again while marked. The major
// prevents this by turning the survivors it found dead into `Tag_Free` fillers.
// ============================================================================

namespace {

/// Builds the configuration of the region-nursery scenarios, with tenure age `k`: serial minors, no helper threads,
/// and mark cycles that run the mark in the pause that starts them, not in later steps.
HeapConfig cr017Config(uint32_t k) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 32 * 1024;
    cfg.nursery_block_count = 64;
    cfg.nursery_max_block_count = 64;
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 512ULL * 1024 * 1024;
    cfg.large_object_threshold = 8 * 1024;
    cfg.large_ptr_nursery_max_size = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc = true;
    cfg.gc_thread_mode = 0;
    cfg.gc_minor_threads = 1;
    cfg.minor_lab_bytes = 4096;
    cfg.minor_parallel_min_bytes = 0;
    cfg.nursery_regions = 1;
    cfg.tenure_mode = 1;
    cfg.tenure_help_threads = 1;
    cfg.promotion_age = k;
    cfg.incremental_mark = true;
    cfg.incremental_mark_slices = 4;
    cfg.incremental_mark_min_slice_units = 64;
    cfg.conc_mark = 1;
    cfg.validate();
    return cfg;
}

/// Kills x and c as described above and checks that the t0 of the next minor leaves c's freed cell unmarked.
///
/// With `k` = 1, x's extent is the one that minor hands over; with 2 it is still ageing. The cycle is then run on, so
/// that the checks of a validate build see it through to its end; an abort there fails the test.
int cr017Scenario(uint32_t k) {
    const char* id = k == 1 ? "CR-017 (k=1)" : "CR-017 (k=2)";
    auto& a = initAllocator(cr017Config(k));
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    NurserySpace& ns = h->getNursery();
    OldGenSpace& og = h->getOldGen();
    if (!ns.regionMode()) return notReached(id, "the region nursery is not active");
    auto young = [&](HPointer p) {
        return NurserySpaceTestAccess::contains(ns, AllocatorTestAccess::fromPointer(p));
    };

    // (1) c: an old object.
    HPointer c = alloc::allocInt(0x5EED17);
    a.getRootSet().addRoot(&c);
    for (int g = 0; g < 8 && young(c); ++g) a.minorGC();
    if (young(c)) return notReached(id, "c was never tenured");
    void* c_addr = AllocatorTestAccess::fromPointer(c);

    // (2) x refers to c and is young: the next minor copies x into a survivor extent.
    HPointer x = alloc::tuple2(alloc::boxed(c), alloc::boxed(alloc::allocInt(1)), 0);
    a.getRootSet().addRoot(&x);
    a.getRootSet().removeRoot(&c);
    c = alloc::listNil();
    a.minorGC();
    if (!young(x)) return notReached(id, "x is not in a survivor extent");
    void* x_addr = AllocatorTestAccess::fromPointer(x);

    // (3) x dies; an explicit stop-the-world major frees c.
    a.getRootSet().removeRoot(&x);
    x = alloc::listNil();
    a.majorGC();
    OA::driveSweepToCompletion(og);
    if (og.cycleActive()) return notReached(id, "a mark cycle is active after the major");
    if (OA::isMarked(og, c_addr)) return notReached(id, "c's cell is still allocated after the major");

    // (4) Force a mark cycle to start at the next minor.
    h->test_force_major_trigger_ = true;
    a.minorGC();
    if (!og.cycleActive()) return notReached(id, "the forced trigger did not start a mark cycle");
    const bool greyed = OA::isMarked(og, c_addr);
    std::fprintf(stderr, "  %s child: the t0 walk %s the freed cell of c (%p) through the dead x (%p)\n",
                 id, greyed ? "GREYED" : "left unmarked", c_addr, x_addr);
    // Run the cycle to its end, for the checks a validate build makes on the way.
    for (int g = 0; g < 32 && og.cycleActive(); ++g) {
        for (int i = 0; i < 2000; ++i) (void)alloc::allocInt(i);
        a.minorGC();
    }
    return greyed ? kDefect : kCorrect;
}

}  // namespace

Testing::TestCase testCR017RegionT0WalkSkipsFreedCellK1(
    "CR-017: region k=1, the t0 walk does not grey a cell a STW major freed (hand-over extent)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 (k=1)", [] { return cr017Scenario(1); }); });

Testing::TestCase testCR017RegionT0WalkSkipsFreedCellK2(
    "CR-017: region k=2, the t0 walk does not grey a cell a STW major freed (ageing extent)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 (k=2)", [] { return cr017Scenario(2); }); });

// The fillers rest on nothing referring to a survivor that a major found dead. Only code that keeps an unrooted
// reference across `majorGC` and then roots it can break that, and validate builds abort at the next minor when it
// happens.
namespace {

/// Returns whether `p` lies inside a `Tag_Free` filler in the survivor part of extent `X`. One filler can cover
/// several dead objects, so `p` need not be its start.
bool insideFiller(const region::Extent& X, const void* p) {
    for (char* q = X.base; q < X.surv_top;) {
        const size_t sz = getObjectSize(q);
        if (sz == 0) return false;
        if (static_cast<const char*>(p) >= q && static_cast<const char*>(p) < q + sz)
            return getHeader(q)->tag == Tag_Free;
        q += sz;
    }
    return false;
}

/// Copies x into a survivor extent, unroots it but keeps its `HPointer` by value, runs a major that finds it dead,
/// and roots the kept value again. The next minor must abort, so `kCorrect` means that it did not.
///
/// With `control`, x stays rooted throughout, the kept value becomes a second root, and `kCorrect` is the right
/// result. Tenure age `k` decides whether that minor hands x's extent over (1) or ages it (2).
int cr017TripwireScenario(uint32_t k, bool control) {
    const char* id = control ? "HEAP_074 tripwire control" : "HEAP_074 tripwire";
    auto& a = initAllocator(cr017Config(k));
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    NurserySpace& ns = h->getNursery();
    RegionState* R = NurserySpaceTestAccess::region(ns);
    if (!ns.regionMode() || R == nullptr) return notReached(id, "no region nursery");
    HPointer x = alloc::tuple2(alloc::boxed(alloc::allocInt(0x74)), alloc::boxed(alloc::allocInt(0x75)), 0);
    a.getRootSet().addRoot(&x);
    a.minorGC();   // x goes to the extent this minor fills
    const int j = R->extentOf(a.resolve(x));
    if (j < 0 || R->x[j].state != region::XState::Young) return notReached(id, "x is not in a Young extent");
    HPointer raw = x;   // by value: unrooted once x's root is gone
    if (!control) {
        a.getRootSet().removeRoot(&x);
        x = alloc::listNil();
    }
    a.majorGC();
    const bool zapped = insideFiller(R->x[j], AllocatorTestAccess::fromPointer(raw));
    std::fprintf(stderr, "  %s child: after the major x %p is %s\n", id, AllocatorTestAccess::fromPointer(raw),
                 zapped ? "ZAPPED" : "intact");
    if (zapped == control) return notReached(id, control ? "the rooted x was zapped" : "the dead x was not zapped");
    a.getRootSet().addRoot(&raw);   // the forbidden step (control: a second root on the live x)
    a.minorGC();   // a validate build aborts here unless x is live
    a.getRootSet().removeRoot(&raw);
    if (control) a.getRootSet().removeRoot(&x);
    return kCorrect;
}

}  // namespace

Testing::TestCase testHeap074Tripwire(
    "CR-017: HEAP_074 tripwire, a reference to a zapped survivor aborts the next minor (validate builds)",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ECO_HEAP_VALIDATE
        runDeathGuard("HEAP_074 tripwire (k=1)", [] { return cr017TripwireScenario(1, false); });
        runDeathGuard("HEAP_074 tripwire (k=2)", [] { return cr017TripwireScenario(2, false); });
        runFixedGuard("HEAP_074 tripwire control", [] { return cr017TripwireScenario(1, true); });
#else
        (void)cr017TripwireScenario;
        std::cout << "  (skipped: needs ECO_HEAP_VALIDATE=ON)\n";
#endif
    });

// ============================================================================
// CR-025: a member of the mark gang (`GCMarkGang`) has no heap of its own, but gang runs belong to a pause, so a wait
// it makes for a helper job must be charged to the pause. `Allocator::callerInPause` decides that. The test checks
// its answer on a gang member, on worker 0 (the calling thread, whose heap is not in a pause here) and on a plain
// thread, in the test process. It prints a skip and checks nothing when the gang has a single member.
// ============================================================================

Testing::TestCase testCR025GangMemberStallInPause(
    "CR-025: a GCMarkGang member counts as inside the pause for helper-job stall accounting",
    []() { G1SyntheticHeapScope g1Synthetic;
        auto& a = initAllocator();
        gc::GCMarkGang& gang = gc::GCMarkGang::instance();
        if (!gang.configured()) gang.configure(2, 0);
        if (gang.members() < 2) {
            std::cout << "  (skipped: the mark gang has a single member)\n";
            return;
        }
        // What each worker saw: 1 for true, 0 for false, -1 if it did not run.
        struct Ctx {
            Allocator* a;
            int member = -1, member_flag = -1, caller = -1, caller_flag = -1;
        } ctx{&a};
        gang.run(
            [](void* p, unsigned m) {
                Ctx& c = *static_cast<Ctx*>(p);
                if (m == 1) {
                    c.member = AllocatorTestAccess::callerInPause(*c.a) ? 1 : 0;
                    c.member_flag = gc::GCMarkGang::onMemberRun() ? 1 : 0;
                } else {
                    c.caller = AllocatorTestAccess::callerInPause(*c.a) ? 1 : 0;
                    c.caller_flag = gc::GCMarkGang::onMemberRun() ? 1 : 0;
                }
            },
            &ctx, 2);
        TEST_ASSERT(ctx.member_flag == 1);
        TEST_ASSERT(ctx.member == 1);   // though it has no heap
        TEST_ASSERT(ctx.caller_flag == 0);   // worker 0 is the calling thread, so its heap decides
        TEST_ASSERT(ctx.caller == 0);   // this test's heap is not in a pause
        int other = -1;
        std::thread t([&] { other = AllocatorTestAccess::callerInPause(a) ? 1 : 0; });
        t.join();
        TEST_ASSERT(other == 0);   // neither a heap nor a gang member
    });

// ============================================================================
// CR-029: a request that fits a size class can still be served by `allocateFromBagPage`, the step that cuts from
// mixed blocks, when the steps before it fail. The object must then have the request's own size, not its class's.
//
// To get there, the old generation's address range is used up and the bag emptied, so no new block can be made, while
// a lazy sweep is under way in mixed block M. M's last object D, 16 KiB, is dead and is the third object ahead of the
// sweep. The sweep budgets are so small that a slice covers one object: the slice at the start of `allocate` and the
// one of the sweep-on-demand step each cover a live object, and the slice of `allocateFromBagPage` frees D, from
// which the request (6000 bytes, of the 8 KiB class) is cut. The sweep is still going, so the object must be black,
// and counted in M's `live_bytes`.
// ============================================================================

namespace {

/// Builds a configuration with 64 KiB pages, without helper threads or incremental marking, in which a sweep slice
/// covers one object. `bitmap` selects bitmap allocation in the old generation; without it the legacy free lists are
/// used.
HeapConfig cr029Config(bool bitmap) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 64 * 1024;
    cfg.nursery_block_count = 4;
    cfg.nursery_max_block_count = 4;   // the region nursery fits its reserved slot
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 64ULL * 1024 * 1024;
    // size classes up to 8 KiB; 16, 32 and 64 KiB for mixed blocks
    cfg.large_object_threshold = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc = bitmap;
    // The free-list old generation works only with the legacy nursery.
    if (!bitmap) cfg.nursery_regions = 0;
    cfg.gc_thread_mode = 0;
    cfg.gc_mark_threads = 1;
    cfg.incremental_mark = false;
    cfg.conc_mark = 0;
    // A slice stops once it has covered 8 bytes, so it covers one object.
    cfg.sweep_work_budget = 8;
    cfg.initial_sweep_budget = 8;
    cfg.max_sweep_bytes_per_alloc = 8;
    cfg.max_sweep_bytes_hard = 8;
    cfg.validate();
    return cfg;
}

/// Allocates a Bytes object of `total` bytes, header included, straight in the old generation with
/// `OldGenSpace::allocate`, and fills its contents with `fill`. `total` must be a multiple of 8. Throws if the
/// allocation fails.
///
/// The object is not rooted. Unlike `allocByteBuf`, this never puts an object below a page in an LOS block.
void* oldByteBuf(OldGenSpace& og, size_t total, uint8_t fill) {
    void* obj = og.allocate(total);
    if (obj == nullptr) throw std::runtime_error("oldByteBuf: allocation failed");
    ByteBuffer* buf = static_cast<ByteBuffer*>(obj);
    buf->header.tag = Tag_ByteBuffer;
    buf->header.size = static_cast<u32>(total - sizeof(ByteBuffer));
    std::memset(buf->bytes, fill, total - sizeof(ByteBuffer));
    return obj;
}

/// Returns whether `obj` still reads as a Bytes object of `total` bytes, header included, with every content byte
/// equal to `fill`.
bool byteBufIntact(const void* obj, size_t total, uint8_t fill) {
    const ByteBuffer* b = static_cast<const ByteBuffer*>(obj);
    if (b->header.tag != Tag_ByteBuffer || b->header.size != total - sizeof(ByteBuffer)) return false;
    for (size_t k = 0; k < total - sizeof(ByteBuffer); ++k) {
        if (b->bytes[k] != fill) return false;
    }
    return true;
}

/// Returns whether mixed block `id` can be walked by object size: every step is positive, `obj` is met as the start
/// of an object, and the walk ends exactly at `end_of_objects`.
bool mixedBlockParses(OldGenSpace& og, BlockId id, const void* obj) {
    const BlockInfo& b = OA::getBlockTable(og).info(id);
    bool hit = false;
    char* q = b.start;
    while (q < b.end_of_objects) {
        const size_t step = getObjectSize(q);
        if (step == 0 || q + step > b.end_of_objects) return false;
        if (q == obj) hit = true;
        q += step;
    }
    return hit && q == b.end_of_objects;
}

/// Drives a 6000-byte request to `allocateFromBagPage` with bitmap (`bitmap`) or free-list allocation, and checks the
/// object's place, colour, mark bit and accounting, that M parses around it, and that the next major counts exactly
/// the sizes of M's objects and leaves every live object intact.
///
/// With `ENABLE_GC_STATS` and `bitmap` it also checks that no earlier step served the request.
int cr029Scenario(bool bitmap) {
    const char* id = bitmap ? "CR-029 (bitmap rung 7)" : "CR-029 (legacy step 6)";
    auto& a = initAllocator(cr029Config(bitmap));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    constexpr size_t kObj = 16 * 1024;   // four fill a page
    constexpr size_t kReq = 6000;   // of the 8 KiB class, and well below it
    const size_t cls = OA::sizeClass(kReq);
    if (cls >= OA::numSizeClasses(og) || OA::classToSize(cls) <= kReq) {
        return notReached(id, "the request is not a size-classed one below its cell size");
    }

    // (1) Eight 16 KiB objects fill two mixed blocks. M is the first of them in sweep order.
    struct Obj { void* p; uint8_t fill; };
    std::vector<Obj> objs;
    std::vector<BlockId> blocks;
    for (int i = 0; i < 8; ++i) {
        const uint8_t fill = static_cast<uint8_t>(0x40 + i);
        void* p = oldByteBuf(og, kObj, fill);
        const BlockId b = OA::blockOf(og, p);
        if (!b.valid() || OA::inUniformBlock(og, p)) return notReached(id, "an object is not in a mixed block");
        if (std::find(blocks.begin(), blocks.end(), b) == blocks.end()) blocks.push_back(b);
        objs.push_back({p, fill});
    }
    if (blocks.size() != 2) return notReached(id, "the eight objects are not in two blocks");
    BlockId M = NO_BLOCK_ID;
    for (size_t pos = 0; pos < OA::blockCount(og) && !M.valid(); ++pos) {
        const BlockId b = OA::blockIdAt(og, pos);
        if (b == blocks[0] || b == blocks[1]) M = b;
    }
    std::vector<char*> m;   // M's objects by address
    for (const Obj& o : objs) {
        if (OA::blockOf(og, o.p) == M) m.push_back(static_cast<char*>(o.p));
    }
    std::sort(m.begin(), m.end());
    const BlockInfo& mi = OA::getBlockTable(og).info(M);
    if (m.size() != 4 || m[0] != mi.start || m[1] != m[0] + kObj || m[2] != m[1] + kObj ||
        m[3] != m[2] + kObj || mi.end_of_objects != m[3] + kObj) {
        return notReached(id, "M is not four contiguous 16 KiB objects from its start");
    }
    char* const D = m[3];

    // (2) D dies; everything else stays rooted, and the other block keeps the sweep going after M. A stop-the-world
    // major.
    std::vector<HPointer> roots;
    std::vector<Obj> live;
    roots.reserve(objs.size());
    for (const Obj& o : objs) {
        if (o.p == D) continue;
        live.push_back(o);
        roots.push_back(AllocatorTestAccess::toPointer(o.p));
    }
    for (auto& r : roots) a.getRootSet().addRoot(&r);
    a.majorGC();
    if (OA::gcPhase(og) != GCPhase::Sweeping || OA::metaOf(og, M).fully_swept) {
        return notReached(id, "the major left no pending sweep of M");
    }

    // (3) Stop the sweep at M's second object: the next three slices cover `m[1]`, `m[2]` and D.
    for (int g = 0; OA::getSweepCursor(og) != m[1]; ++g) {
        if (g > 100000 || OA::metaOf(og, M).fully_swept || !OA::hasPendingSweepWork(og)) {
            return notReached(id, "the sweep could not be stopped at M's second object");
        }
        OA::lazySweep(og, NUM_SIZE_CLASSES, 8);
    }

    // (4) Make growth impossible: take every page the address range has left, and empty the bag.
    AllocatorTestAccess::ensureOldGenCapacityFor(a, og, SIZE_MAX);
    OA::drainUnassignedBlocksForTest(og);
    AllocatorTestAccess::ensureOldGenCapacityFor(a, og, SIZE_MAX);
    if (!OA::getUnassignedBlocks(og).empty()) return notReached(id, "acquireOldGenBlock still grants pages");
    for (size_t c = cls; c < NUM_SIZE_CLASSES; ++c) {
        if (OA::getFreeList(og, c) != nullptr) return notReached(id, "a free cell of the class or larger exists");
    }
    if (bitmap && (OA::cursorBlock(og, cls).valid() || OA::partialQueueLength(og, cls) != 0)) {
        return notReached(id, "a uniform block of the class has free cells");
    }

    // (5) The request.
#if ENABLE_GC_STATS
    const BitmapAllocStats bm0 = OA::bitmapStats(og);
#endif
    const uint64_t live0 = OA::metaOf(og, M).live_bytes;
    const size_t alloc0 = OA::allocatedBytes(og);
    void* r = og.allocate(kReq);
    if (r == nullptr) {
        std::fprintf(stderr, "  %s child: the request failed (nullptr)\n", id);
        return kDefect;
    }
    if (OA::gcPhase(og) != GCPhase::Sweeping) return notReached(id, "the sweep completed inside the request");
    int rc = kCorrect;
    auto check = [&](bool ok, const char* what) {
        if (ok) return;
        std::fprintf(stderr, "  %s child: %s\n", id, what);
        rc = kDefect;
    };
    check(r == D, "the object is not carved from D's cell (the bag rung's step 2)");
    check(OA::blockOf(og, r) == M && !OA::inUniformBlock(og, r), "the object is not in mixed block M");
    check(getHeader(r)->color == static_cast<u32>(Color::Black), "the mid-sweep object is not black");
    check(OA::isMarked(og, r), "the mid-sweep object's mark bit is clear");
    check(OA::metaOf(og, M).live_bytes - live0 == kReq,
          "M's live_bytes did not grow by exactly the request (an exact-size carve)");
    check(OA::allocatedBytes(og) - alloc0 == kReq, "allocated_bytes did not grow by exactly the request");
#if ENABLE_GC_STATS
    if (bitmap) {
        const BitmapAllocStats& bm = OA::bitmapStats(og);
        check(bm.split_allocs == bm0.split_allocs && bm.sweep_on_demand_hits == bm0.sweep_on_demand_hits &&
              bm.virgin_blocks == bm0.virgin_blocks && bm.list_pops == bm0.list_pops,
              "a rung above the bag rung served the request");
    }
#endif

    // (6) Make it a Bytes object of exactly `kReq` bytes, and parse M around it.
    ByteBuffer* rb = static_cast<ByteBuffer*>(r);
    rb->header.tag = Tag_ByteBuffer;
    rb->header.size = static_cast<u32>(kReq - sizeof(ByteBuffer));
    std::memset(rb->bytes, 0xC9, kReq - sizeof(ByteBuffer));
    check(getObjectSize(r) == kReq, "the object does not report the requested size");
    check(mixedBlockParses(og, M, r), "M does not parse by object size around the object");
    roots.push_back(AllocatorTestAccess::toPointer(r));   // within the reserved capacity, so the roots do not move
    a.getRootSet().addRoot(&roots.back());
    live.push_back({r, 0xC9});

    // (7) Finish the sweep, then run a major and check what it counts and keeps.
    OA::driveSweepToCompletion(og);
    a.majorGC();
    OA::driveSweepToCompletion(og);
    check(OA::metaOf(og, M).live_bytes == 3 * kObj + kReq,
          "the next major did not attribute exactly M's objects' own sizes");
    for (size_t i = 0; i < live.size(); ++i) {
        void* p = AllocatorTestAccess::fromPointer(roots[i]);
        const size_t total = (live[i].p == r) ? kReq : kObj;
        check(byteBufIntact(p, total, live[i].fill), "an object did not survive intact");
    }
    for (auto& h : roots) a.getRootSet().removeRoot(&h);
    return rc;
}

}  // namespace

Testing::TestCase testCR029BagRungSizeClassedBitmap(
    "CR-029: a size-classed request at the bag rung gets an exact-size black object (bitmap ladder, rung 7)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-029 (bitmap rung 7)", [] { return cr029Scenario(true); }); });

Testing::TestCase testCR029BagRungSizeClassedLegacy(
    "CR-029: a size-classed request at the bag rung gets an exact-size black object (legacy ladder, step 6)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-029 (legacy step 6)", [] { return cr029Scenario(false); }); });

// ============================================================================
// Faults between promotion workers. In a parallel minor, several workers copy survivors into the old generation at
// once. The scenarios of CR-014, CR-001, CR-016 and CR-028 drive the workers' contexts, `ctx.w[i]`, from one thread.
//
// A worker allocates small cells from a *chunk*, a run of cells it claims in the class's shared (*Current*) block,
// and takes other cells from the free lists in a batch, keeping the spare ones in its *stash*. Bytes a worker has
// allocated in its chunk are added to the block's `live_bytes` later, and stashed cells are not counted at all, so a
// block can read as empty while a worker still holds part of it. In the comments W1 is the worker that holds part of
// a block, and W2 the one whose allocation finishes the sweep.
// ============================================================================

namespace {

/// A size in bytes that is both a 1600-element array (16 + 8 * 1600) and the body of a 6404-unit String (8 + 2 *
/// 6404).
constexpr size_t kEq = 12816;

/// Makes the `sz` bytes at `p` a Bytes object with zeroed contents, so that a cell allocated outside a collection
/// parses.
void formatAsBytes(void* p, size_t sz) {
    std::memset(p, 0, sz);
    Header* h = getHeader(p);
    h->tag = Tag_ByteBuffer;
    h->size = static_cast<u32>(sz - sizeof(ByteBuffer));
}

/// Allocates `sz` bytes for promotion worker `w` and makes them a Bytes object filled with `fill`. A promotion must
/// have begun. Throws if the allocation fails.
void* promo(OldGenSpace& og, OldGenSpace::PromoWorker& w, size_t sz, uint8_t fill = 0) {
    void* p = og.allocatePromotion(w, sz, false);
    if (p == nullptr) throw std::runtime_error("promo: nullptr");
    formatAsBytes(p, sz);
    std::memset(static_cast<ByteBuffer*>(p)->bytes, fill, sz - sizeof(ByteBuffer));
    return p;
}

/// Builds the configuration of the CR-014, CR-001 and CR-028 scenarios: 64 KiB pages, no helper threads or
/// incremental marking, LOT `lot`, `sweep` bytes for every sweep budget, and `demote` as `demote_live_fraction`, the
/// live fraction at or below which a major demotes a uniform block to a mixed one (0 turns that off).
HeapConfig tailConfig(size_t lot, size_t sweep, double demote) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 64 * 1024;
    cfg.nursery_block_count = 4;
    cfg.nursery_max_block_count = 4;   // the region nursery fits its reserved slot
    cfg.initial_old_gen_size = 256 * 1024;   // the floor keeps all-dead blocks at the major
    cfg.max_heap_size = 64ULL << 20;
    cfg.large_object_threshold = lot;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc = true;
    cfg.gc_thread_mode = 0;
    cfg.commit_ahead_bytes = 0;
    cfg.gc_mark_threads = 1;
    cfg.incremental_mark = false;
    cfg.conc_mark = 0;
    cfg.small_class_heap_budget_bytes = 0;   // small classes do not take a bag page first
    cfg.demote_live_fraction = demote;
    cfg.minor_sweep_divisor = 0;
    cfg.sweep_work_budget = cfg.initial_sweep_budget = sweep;
    cfg.max_sweep_bytes_per_alloc = cfg.max_sweep_bytes_hard = sweep;
    cfg.validate();
    return cfg;
}

/// Returns whether the free lists of the classes that only mixed blocks use are all empty, so that a request cannot
/// be served by splitting a larger cell.
bool noMixedOnlyCells(const OldGenSpace& og) {
    for (size_t c = OA::numSizeClasses(og); c < NUM_SIZE_CLASSES; ++c)
        if (OA::getFreeList(og, c) != nullptr) return false;
    return true;
}

/// Sweeps in minimal slices until the sweep stands at `at`, and returns whether it got there.
bool sweepTo(OldGenSpace& og, const char* at) {
    for (int g = 0; OA::getSweepCursor(og) != at; ++g) {
        if (g > 1000 || !OA::hasPendingSweepWork(og)) return false;
        OA::lazySweep(og, NUM_SIZE_CLASSES, 8);
    }
    return true;
}

/// Grows the old generation to 512 KiB and returns whether that added at least four pages to the bag. The surplus
/// lets the light shrink at the end of a sweep release blocks. Call it after the major, whose own shrink would take
/// the pages.
bool grewBag(Allocator& a, OldGenSpace& og) {
    const size_t n0 = OA::getUnassignedBlocks(og).size();
    AllocatorTestAccess::ensureOldGenCapacityFor(a, og, 512 * 1024);
    return OA::getUnassignedBlocks(og).size() >= n0 + 4;
}

/// Makes an abort in this process exit with `kNotReached` instead, for scenarios whose fault shows as a wrong value
/// and not as an abort. Call it only in a guard's child.
#if defined(_WIN32)
void abortMeansNotReached() {}   // the scenarios do not run on Windows
#else
/// Handles SIGABRT for `abortMeansNotReached`, using only calls that are safe in a signal handler.
void valueGuardOnAbort(int) {
    static const char msg[] = "  child: unexpected abort (not this guard's defect): scenario NOT reached\n";
    (void)!write(2, msg, sizeof msg - 1);
    _exit(kNotReached);
}
/// Installs `valueGuardOnAbort` as the SIGABRT handler. The contract stands above the `#if`.
void abortMeansNotReached() {
    struct sigaction sa{};
    sa.sa_handler = valueGuardOnAbort;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGABRT, &sa, nullptr);
}
#endif

/// Prints the sweep position and every block of `og` to stderr, for a layout that did not come out as planned.
void dumpBlocks(const char* id, OldGenSpace& og) {
    std::fprintf(stderr, "  %s child: phase %d cursor %p idx %zu/%zu bag %zu\n", id,
                 static_cast<int>(OA::gcPhase(og)), static_cast<const void*>(OA::getSweepCursor(og)),
                 OA::getSweepBufferIndex(og), OA::blockCount(og), OA::getUnassignedBlocks(og).size());
    for (size_t pos = 0; pos < OA::blockCount(og); ++pos) {
        const BlockId b = OA::blockIdAt(og, pos);
        const BlockInfo& i = OA::getBlockTable(og).info(b);
        const BufferMetadata& m = OA::metaOf(og, b);
        std::fprintf(stderr, "    pos %zu id %u start %p len %zu eoo %zu cls %zu large %d st %u live %zu swept %d demoted %d\n",
                     pos, b.v, static_cast<void*>(i.start), i.totalBytes(),
                     static_cast<size_t>(i.end_of_objects - i.start), i.size_class, (int)i.is_large,
                     (unsigned)i.alloc_state, m.live_bytes, (int)m.fully_swept, (int)OA::demoted(og, b));
    }
}

/// Returns whether exactly one sweep has ended, since the count was `before`, on the tail path inside a promotion.
///
/// A sweep ends in one of two places in `lazySweep`: inside its loop, on finding no block left, or after it, when the
/// last slice used up its budget as it finished the last block. The second is the *tail* path. The count exists only
/// with `ENABLE_GC_STATS`; without it the result is always true.
bool tailWitness(const OldGenSpace& og, uint64_t before) {
#if ENABLE_GC_STATS
    return OA::sweepTailInPromotion(og) == before + 1;
#else
    (void)og;
    (void)before;
    return true;
#endif
}

}  // namespace

// ----------------------------------------------------------------------------
// CR-014 A: W1 has a Current block V whose `live_bytes` still reads 0, and W2's allocation finishes the sweep. If the
// shrink at the end of a sweep then ran, it could release V under W1. With two workers it must wait for the end of
// the promotion; with one, the worker's cursors and counts are handed back before it runs.
// ----------------------------------------------------------------------------

namespace {

/// Finishes the sweep on its tail path while worker 0 holds V, and checks that V survives, also after the promotion
/// ends, and that the allocation states are consistent.
///
/// `n` is the number of workers. With 1, W1 and W2 are the same worker. That the tail path was taken is checked only
/// with `ENABLE_GC_STATS`.
int cr014A(unsigned n) {
    const char* id = n == 1 ? "CR-014 A (N=1)" : "CR-014 A (N=2)";
    auto& a = initAllocator(tailConfig(8 * 1024, 8, 0.0));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    void* v = og.allocate(32);   // V: a block of 32-byte cells, unrooted
    formatAsBytes(v, 32);
    const BlockId V = OA::blockOf(og, v);
    std::vector<char*> m;
    for (int i = 0; i < 4; ++i) m.push_back(static_cast<char*>(oldByteBuf(og, 16 * 1024, static_cast<uint8_t>(0x40 + i))));
    std::sort(m.begin(), m.end());
    std::vector<HPointer> roots;
    for (char* p : m) roots.push_back(AllocatorTestAccess::toPointer(p));
    for (auto& r : roots) a.getRootSet().addRoot(&r);
    const BlockId M = OA::blockOf(og, m[0]);
    const BlockInfo& mi = OA::getBlockTable(og).info(M);
    if (!OA::inUniformBlock(og, v) || OA::blockCount(og) != 2 || OA::blockIdAt(og, 1) != M ||
        m[0] != mi.start || m[3] != m[0] + 3 * 16384 || mi.end_of_objects != m[3] + 16384) {
        dumpBlocks(id, og);
        return notReached(id, "layout is not [V][M = four packed 16 KiB objects]");
    }
    a.majorGC();
    if (!OA::blockLive(og, V) || OA::allocState(og, V) != 1 ||
        OA::partialFront(og, OA::sizeClass(32)) != V || OA::blockIdAt(og, OA::blockCount(og) - 1) != M) {
        dumpBlocks(id, og);
        return notReached(id, "V is not live and Queued, or M is not last");
    }
    if (!sweepTo(og, m[3])) { dumpBlocks(id, og); return notReached(id, "could not stop the sweep at m[3]"); }
    if (!grewBag(a, og)) return notReached(id, "the bag did not grow (the light gate stays shut)");
    if (OA::getFreeList(og, OA::sizeClass(64)) != nullptr || !noMixedOnlyCells(og))
        return notReached(id, "W2 would be served before sweep-on-demand");
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, n);
    void* p1 = promo(og, ctx.w[0], 32);   // W1 makes V Current and takes a cell
    if (OA::blockOf(og, p1) != V || OA::allocState(og, V) != 2 || OA::metaOf(og, V).live_bytes != 0 ||
        OA::blockCount(og) != 2) {
        dumpBlocks(id, og);
        return notReached(id, "V is not Current with live_bytes 0, or a block was created");
    }
    std::fprintf(stderr, "  %s child: V (block %u) is w[0]'s Current block; w[%u] promotes 64 B "
                 "(the sweep's last slice: the tail completion)\n", id, V.v, n - 1);
    const uint64_t tail0 = OA::sweepTailInPromotion(og);
    promo(og, ctx.w[n - 1], 64);   // W2 finishes the sweep
    if (OA::gcPhase(og) != GCPhase::Idle) { dumpBlocks(id, og); return notReached(id, "W2 did not complete the sweep"); }
    if (!tailWitness(og, tail0)) return notReached(id, "the completion was not the tail path inside the promotion");
    int rc = OA::blockLive(og, V) && OA::blockOf(og, p1) == V ? kCorrect : kDefect;
    og.endParallelPromotion(ctx);
    if (!OA::blockLive(og, V) || !OA::allocStateConsistent(og)) rc = kDefect;
    for (auto& r : roots) a.getRootSet().removeRoot(&r);
    return rc;
}

}  // namespace

Testing::TestCase testCR014TailShrinkN2(
    "CR-014: the tail completion never shrinks under a worker's Current block (A, N=2)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-014 A (N=2)", [] { return cr014A(2); }); });

Testing::TestCase testCR014TailShrinkN1(
    "CR-014: the tail completion never shrinks under a worker's Current block (A, N=1)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-014 A (N=1)", [] { return cr014A(1); }); });

// ----------------------------------------------------------------------------
// CR-014 B, CR-014 C and CR-001 share a layout of blocks, [D][D'][M]. D and D' held 24-byte and 40-byte cells, are
// all dead and have been demoted, so their space was swept into larger cells, one of 8 KiB each. M is a mixed block
// with a live 40 KiB object and a dead 24 KiB tail. W1 asks for 8 KiB: it gets the cell in D' and stashes the one in
// D. W2's allocation then finishes the sweep, over M's tail, while D reads as empty.
// ----------------------------------------------------------------------------

namespace {

/// The layout: the ids of its blocks, the start of D, and the 8 KiB cells of D and D'. The pointers stay valid while
/// their blocks are not released. `buildDPair` registers `roots[0]`, the 40 KiB object, as a root, so the `DPair`
/// must outlive any further collection.
struct DPair {
    // `Lg` is set only with `leadLarge`.
    BlockId D, Dp, M, Lg;
    char *Dstart, *Dcell, *Dpcell;
    std::vector<HPointer> roots;
};

/// Builds the layout in `L`, sweeps D, D' and M's object, and leaves the sweep at M's tail and the bag grown, so that
/// the shrink at the end of the sweep could release blocks. Returns `kCorrect`, or `kNotReached` when a step did not
/// come out as planned.
///
/// `leadLarge`, for CR-014 C, puts a dead 64 KiB large block Lg first and empties the bag before the major, so that
/// the heap is exactly the floor (256 KiB) and the major keeps every block.
int buildDPair(Allocator& a, OldGenSpace& og, const char* id, DPair& L, bool leadLarge = false) {
    const size_t base = leadLarge ? 1 : 0;
    if (leadLarge) {
        char* lg = static_cast<char*>(oldByteBuf(og, 64 * 1024, 0x16));   // goes to `allocateLargeBlock`
        L.Lg = OA::blockOf(og, lg);
        if (!L.Lg.valid() || !OA::getBlockTable(og).info(L.Lg).is_large || OA::blockCount(og) != 1 ||
            OA::getBlockTable(og).info(L.Lg).totalBytes() != 64 * 1024) {
            dumpBlocks(id, og);
            return notReached(id, "the leading 64 KiB object is not alone in an is_large block");
        }
    }
    void* d = og.allocate(24);   // D: dies
    formatAsBytes(d, 24);
    void* dp = og.allocate(40);   // D': dies
    formatAsBytes(dp, 40);
    char* mo = static_cast<char*>(oldByteBuf(og, 40 * 1024, 0x4D));   // M: [40K object][24K gap]
    L.D = OA::blockOf(og, d);
    L.Dp = OA::blockOf(og, dp);
    L.M = OA::blockOf(og, mo);
    if (OA::blockCount(og) != 3 + base || OA::blockIdAt(og, base) != L.D || OA::blockIdAt(og, base + 1) != L.Dp ||
        OA::blockIdAt(og, base + 2) != L.M || mo != OA::getBlockTable(og).info(L.M).start) {
        dumpBlocks(id, og);
        return notReached(id, leadLarge ? "layout is not [Lg][D][D'][M]" : "layout is not [D][D'][M]");
    }
    if (leadLarge) OA::drainUnassignedBlocksForTest(og);   // the floor must see exactly Lg + D + D' + M
    L.roots.reserve(4);
    L.roots.push_back(AllocatorTestAccess::toPointer(mo));
    a.getRootSet().addRoot(&L.roots[0]);
    a.majorGC();   // the initial slice sweeps all of D
    if (!OA::blockLive(og, L.D) || !OA::blockLive(og, L.Dp) || !OA::demoted(og, L.D) ||
        !OA::demoted(og, L.Dp) || OA::metaOf(og, L.D).live_bytes != 0 || !OA::metaOf(og, L.D).fully_swept) {
        dumpBlocks(id, og);
        return notReached(id, "D/D' not kept by the floor, demoted, D swept and all-dead");
    }
    OA::lazySweep(og, NUM_SIZE_CLASSES, 8);   // D' (one whole gap)
    OA::lazySweep(og, NUM_SIZE_CLASSES, 8);   // M's object
    if (OA::getSweepCursor(og) != mo + 40 * 1024) {
        dumpBlocks(id, og);
        return notReached(id, "the sweep cursor is not at M's tail gap");
    }
    L.Dstart = OA::getBlockTable(og).info(L.D).start;
    L.Dcell = L.Dstart + 48 * 1024;
    L.Dpcell = OA::getBlockTable(og).info(L.Dp).start + 48 * 1024;
    FreeCell* h = OA::getFreeList(og, OA::sizeClass(8192));
    if (reinterpret_cast<char*>(h) != L.Dpcell || h->next_in_class == nullptr ||
        reinterpret_cast<char*>(h->next_in_class) != L.Dcell || h->next_in_class->next_in_class != nullptr) {
        std::fprintf(stderr, "  %s child: 8K list head %p next %p (D' cell %p, D cell %p)\n", id,
                     static_cast<void*>(h), h ? static_cast<void*>(h->next_in_class) : nullptr,
                     static_cast<void*>(L.Dpcell), static_cast<void*>(L.Dcell));
        return notReached(id, "free_lists_[8K] is not [D'-cell, D-cell]");
    }
    if (OA::getFreeList(og, OA::sizeClass(64)) != nullptr || !noMixedOnlyCells(og))
        return notReached(id, "W2 would not reach sweep-on-demand");
    if (leadLarge) {   // the region is [4 initial pages][Lg]: grow it by four pages
        const size_t n0 = OA::getUnassignedBlocks(og).size();
        AllocatorTestAccess::ensureOldGenCapacityFor(a, og, 9 * 64 * 1024);
        if (OA::getUnassignedBlocks(og).size() < n0 + 4) return notReached(id, "the bag did not grow");
    } else if (!grewBag(a, og)) {
        return notReached(id, "the bag did not grow");
    }
    return kCorrect;
}

/// Finishes the sweep on its tail path while W1 has D's cell stashed, and checks that D is not released during the
/// promotion, that the end-of-sweep work was put off, and that the allocation states are consistent once the
/// promotion ends.
int cr014B() {
    const char* id = "CR-014 B";
    auto& a = initAllocator(tailConfig(32 * 1024, 8, 0.5));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    DPair L;
    if (int rc = buildDPair(a, og, id, L)) return rc;
    const size_t c8 = OA::sizeClass(8192);
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);
    auto &w1 = ctx.w[1], &w2 = ctx.w[0];
    void* p1 = promo(og, w1, 8192, 0xD1);   // takes the D'-cell, stashes the D-cell
    if (p1 != L.Dpcell || w1.stash_n[c8] != 1 || reinterpret_cast<char*>(w1.stash[c8][0]) != L.Dcell ||
        OA::metaOf(og, L.D).live_bytes != 0 || OA::gcPhase(og) != GCPhase::Sweeping)
        return notReached(id, "W1's batch pop did not stash D's cell");
    const uint64_t tail0 = OA::sweepTailInPromotion(og);
    void* p2 = promo(og, w2, 64);   // one slice covers M's gap: the tail path
    if (OA::gcPhase(og) != GCPhase::Idle) { dumpBlocks(id, og); return notReached(id, "W2 did not complete the sweep"); }
    if (!tailWitness(og, tail0)) return notReached(id, "the completion was not the tail path inside the promotion");
    const bool dOk = OA::blockLive(og, L.D) && OA::getBlockTable(og).info(L.D).start == L.Dstart;
    if (!dOk) {
        std::fprintf(stderr, "  %s child: D released inside the minor; W1's stash still holds %p; "
                     "D's id now names %s (p2 %p)\n", id, static_cast<void*>(L.Dcell),
                     OA::blockLive(og, L.D) ? "another block" : "nothing", p2);
        return kDefect;   // do not pop the stash: it would write released memory
    }
    if (!OA::sweepCompleteDeferred(og)) return kDefect;
    og.endParallelPromotion(ctx);
    return OA::allocStateConsistent(og) ? kCorrect : kDefect;
}

/// Has W1 take its stashed cell of D after the sweep has ended, when nothing marks new objects any more, and checks
/// that D is not taken for empty.
///
/// With `releaseArm` it ends the promotion, which runs the shrink, and checks that D was not released and the
/// promoted object is intact; otherwise it checks that D's `live_bytes` is not 0. `tail` makes the sweep end on its
/// tail path instead of inside the loop; which path was taken is checked only with `ENABLE_GC_STATS`.
int cr001(bool releaseArm, bool tail = false) {
    const char* id = releaseArm ? (tail ? "CR-001 (b, tail)" : "CR-001 (b)")
                                : (tail ? "CR-001 (a, tail)" : "CR-001 (a)");
    auto& a = initAllocator(tailConfig(32 * 1024, tail ? 8 : 32 * 1024, 0.5));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    DPair L;
    if (int rc = buildDPair(a, og, id, L)) return rc;
    const size_t c8 = OA::sizeClass(8192);
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);
    auto &w1 = ctx.w[1], &w2 = ctx.w[0];
    void* p1 = promo(og, w1, 8192, 0xD1);
    if (p1 != L.Dpcell || w1.stash_n[c8] != 1 || OA::metaOf(og, L.D).live_bytes != 0)
        return notReached(id, "W1 did not stash D's cell");
    const uint64_t tail0 = OA::sweepTailInPromotion(og);
    promo(og, w2, 64);   // finishes the sweep; the end-of-sweep work is put off
    if (OA::gcPhase(og) != GCPhase::Idle || !OA::sweepCompleteDeferred(og))
        return notReached(id, "the completion was not deferred (budgets?)");
    if (tail ? !tailWitness(og, tail0) : OA::sweepTailInPromotion(og) != tail0)
        return notReached(id, tail ? "the completion was not the tail path" : "the completion was not in-loop");
    if (!OA::blockLive(og, L.D) || OA::getBlockTable(og).info(L.D).start != L.Dstart)
        return notReached(id, "D was released before W1's finalize");
    void* p3 = promo(og, w1, 8192, 0xC1);   // from the stash, with the sweep over
    if (p3 != L.Dcell) return notReached(id, "W1 did not take its stashed D cell");
    if (!releaseArm) {
        const uint64_t lb = OA::metaOf(og, L.D).live_bytes;
        std::fprintf(stderr, "  %s child: D holds an 8 KiB promotion; live_bytes reads %llu\n", id,
                     static_cast<unsigned long long>(lb));
        return lb == 0 ? kDefect : kCorrect;
    }
    og.endParallelPromotion(ctx);   // runs the shrink that was put off
    if (!OA::blockLive(og, L.D) || OA::getBlockTable(og).info(L.D).start != L.Dstart) {
        std::fprintf(stderr, "  %s child: D released with the promoted object %p in it\n", id, p3);
        return kDefect;
    }
    return byteBufIntact(p3, 8192, 0xC1) ? kCorrect : kDefect;
}

/// Checks that a cell W1 has stashed is not handed out a second time.
///
/// As in CR-014 B, the sweep ends while W1 holds the stashed cell of D. If D were released there, its address range
/// could become a new block, whose allocation would return the same cell. The scenario checks that D is still in
/// place, has W1 take the cell, ends the promotion, and checks that D is live, both objects are intact and the
/// allocation states are consistent.
///
/// The part after that runs only if D was released inside the promotion, and shows the double allocation. The new
/// block must get D's id as well as D's start, which Lg arranges: the shrink releases D and then Lg, so Lg's id is
/// the next to be reused and D's range the first. W2's own new block takes Lg's id at a bag page, and once the bag is
/// emptied the next one takes D's range and D's id.
int cr014C() {
    const char* id = "CR-014 C";
    abortMeansNotReached();   // up to the stash pop the fault is a value, not an abort
    auto& a = initAllocator(tailConfig(32 * 1024, 8, 0.5));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    DPair L;
    if (int rc = buildDPair(a, og, id, L, /*leadLarge=*/true)) return rc;
    const BlockTable& bt = OA::getBlockTable(og);
    if (!OA::blockLive(og, L.Lg) || !bt.info(L.Lg).is_large || OA::metaOf(og, L.Lg).live_bytes != 0 ||
        !OA::metaOf(og, L.Lg).fully_swept) {
        dumpBlocks(id, og);
        return notReached(id, "Lg is not a live, fully swept, all-dead is_large block after the major");
    }
    char* const heapBase = AllocatorTestAccess::getHeapBase(a);
    if (L.Dstart == heapBase) return notReached(id, "D sits at heap_base (never reused for a page)");
    if (!AllocatorTestAccess::freeBlocks(a).empty()) return notReached(id, "the released-extent list is not empty");
    const size_t c8 = OA::sizeClass(8192);
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);
    auto &w1 = ctx.w[1], &w2 = ctx.w[0];
    void* p1 = promo(og, w1, 8192, 0xD1);   // takes the D'-cell, stashes the D-cell
    if (p1 != L.Dpcell || w1.stash_n[c8] != 1 || reinterpret_cast<char*>(w1.stash[c8][0]) != L.Dcell ||
        OA::metaOf(og, L.D).live_bytes != 0 || OA::gcPhase(og) != GCPhase::Sweeping)
        return notReached(id, "W1's batch pop did not stash D's cell");
    const uint64_t tail0 = OA::sweepTailInPromotion(og);
    void* p2 = promo(og, w2, 64, 0xB2);   // one slice covers M's gap: the tail path
    if (OA::gcPhase(og) != GCPhase::Idle) { dumpBlocks(id, og); return notReached(id, "W2 did not complete the sweep"); }
    if (!tailWitness(og, tail0)) return notReached(id, "the completion was not the tail path inside the promotion");
    // D was not released, so W1's cell is safe to take. From here on an abort is a check that has found the fault.
    if (OA::blockLive(og, L.D) && bt.info(L.D).start == L.Dstart) {
        std::signal(SIGABRT, SIG_DFL);
        if (!OA::sweepCompleteDeferred(og)) return kDefect;
        void* p3 = promo(og, w1, 8192, 0xC1);
        if (p3 != L.Dcell) return notReached(id, "W1 did not take its stashed D cell");
        og.endParallelPromotion(ctx);
        const bool intact = byteBufIntact(p3, 8192, 0xC1) && byteBufIntact(p2, 64, 0xB2);
        const bool dLive = OA::blockLive(og, L.D) && bt.info(L.D).start == L.Dstart;
        std::fprintf(stderr, "  %s child: D not released inside the minor; W1 took its stashed cell %p; "
                     "after the merge D %s, objects %s, alloc state %s\n", id, p3,
                     dLive ? "live" : "RELEASED", intact ? "intact" : "OVERWRITTEN",
                     OA::allocStateConsistent(og) ? "consistent" : "INCONSISTENT");
        return (intact && dLive && OA::allocStateConsistent(og)) ? kCorrect : kDefect;
    }
    // D was released. Check the order that the reuse of its id depends on.
    const auto& fb = AllocatorTestAccess::freeBlocks(a);
    const char* firstFit = nullptr;
    for (const auto& e : fb) {
        if (e.first != heapBase && e.second >= 64 * 1024 && e.second % OS_PAGE_SIZE == 0) { firstFit = e.first; break; }
    }
    const bool lgTookId = OA::blockLive(og, L.Lg) && OA::blockOf(og, p2) == L.Lg;
    std::fprintf(stderr, "  %s child: D (id %u, %p) released inside the minor; W1's stash holds %p; "
                 "W2's own virgin block took id %u at %p; first-fit extent now %p\n", id, L.D.v,
                 static_cast<void*>(L.Dstart), static_cast<void*>(L.Dcell), OA::blockOf(og, p2).v,
                 static_cast<void*>(bt.info(OA::blockOf(og, p2)).start), static_cast<const void*>(firstFit));
    if (!lgTookId || firstFit != L.Dstart || OA::blockLive(og, L.D))
        return notReached(id, "W2's virgin did not take Lg's id, D's id is live, or D's extent is not first-fit");
    // Empty the bag the shrink left, so that the next new block must acquire a page.
    OA::drainUnassignedBlocksForTest(og);
    // W2 promotes 8 KiB objects: the first takes the cell in M's gap, and the next finds no cell and nothing to
    // sweep, so it gets a new block, at D's old place.
    std::vector<void*> w2objs;
    BlockId N = NO_BLOCK_ID;
    void* dup = nullptr;
    for (int i = 0; i < 16 && dup == nullptr; ++i) {
        void* q = promo(og, w2, 8192, static_cast<uint8_t>(0x80 + i));
        w2objs.push_back(q);
        const BlockId b = OA::blockOf(og, q);
        if (!N.valid() && b.valid() && bt.info(b).start == L.Dstart) {
            N = b;
            std::fprintf(stderr, "  %s child: the virgin rung re-issued block id %u at %p (D was id %u at %p), "
                         "class %zu\n", id, N.v, static_cast<void*>(bt.info(N).start), L.D.v,
                         static_cast<void*>(L.Dstart), bt.info(N).size_class);
        }
        if (q == L.Dcell) dup = q;
    }
    if (!N.valid()) return notReached(id, "no block was re-issued at D's start");
    if (N != L.D) return notReached(id, "the block at D's start did not get D's id (not the same-id re-issue)");
    if (dup == nullptr) return notReached(id, "W2 never reached the cell at W1's stashed address");
    const uint8_t w2fill = static_cast<uint8_t>(0x80 + (w2objs.size() - 1));
    if (!byteBufIntact(dup, 8192, w2fill)) return notReached(id, "W2's object at the stashed address is not intact");
    if (w1.stash_n[c8] != 1 || w1.cur[c8].block.valid())
        return notReached(id, "W1 no longer holds its stashed cell, or has a cursor");
    // W1's next 8 KiB promotion takes its stashed cell, which W2 now owns. From here on an abort is a check that has
    // found the double allocation.
    std::signal(SIGABRT, SIG_DFL);
    std::fprintf(stderr, "  %s child: W2 holds a promoted object at %p in re-issued block %u; W1 pops its stash\n",
                 id, dup, N.v);
    void* p3 = promo(og, w1, 8192, 0xC1);
    const bool same = p3 == dup;
    const bool w2Intact = byteBufIntact(dup, 8192, w2fill);
    std::fprintf(stderr, "  %s child: W1 got %p%s; W2's object %s\n", id, p3,
                 same ? " -- the SAME address: two promoted objects share one cell" : "",
                 w2Intact ? "intact" : "OVERWRITTEN");
    return (same || !w2Intact) ? kDefect : kCorrect;
}

}  // namespace

Testing::TestCase testCR014TailReleasesStashedBlock(
    "CR-014: the tail completion never releases a block whose cell is in a worker's stash (B)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-014 B", cr014B); });

Testing::TestCase testCR014TailReissueDoubleAlloc(
    "CR-014: a stashed cell is never handed out twice after the tail shrink's block is re-issued at the same id and start (C)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-014 C", cr014C); });

Testing::TestCase testCR001Recount(
    "CR-001: a cell popped while Sweeping is counted although the sweep completed before its finalize (a: recount)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-001 (a)", [] { return cr001(false); }); });

Testing::TestCase testCR001Release(
    "CR-001: the deferred shrink never releases a block holding a promoted object (b)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-001 (b)", [] { return cr001(true); }); });

Testing::TestCase testCR001RecountTail(
    "CR-001: a cell popped while Sweeping is counted although the sweep completed before its finalize (a, tail completion)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-001 (a, tail)", [] { return cr001(false, true); }); });

Testing::TestCase testCR001ReleaseTail(
    "CR-001: the deferred shrink never releases a block holding a promoted object (b, tail completion)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-001 (b, tail)", [] { return cr001(true, true); }); });

// ----------------------------------------------------------------------------
// CR-016: a block of which a worker holds a claimed chunk (the shared block having moved on) or a stashed cell is not
// Current, is fully swept, and reads `live_bytes` 0. A page-sized promotion by another worker must not flip it. With
// more than one worker `allocateFromEmptyRegularBlocks` refuses to flip any block, so what the tests see is that
// refusal.
// ----------------------------------------------------------------------------

namespace {

/// The start of every block before a page-sized promotion, and the count of refused flips. The addresses are only
/// compared.
struct BlockStarts {
    std::vector<char*> starts;
    // Stays 0 without `ENABLE_GC_STATS`.
    uint64_t skipped = 0;
};
/// Records the starts of the blocks of `og` and its count of refused flips.
BlockStarts snapshotStarts(OldGenSpace& og) {
    BlockStarts b;
    for (size_t pos = 0; pos < OA::blockCount(og); ++pos)
        b.starts.push_back(OA::getBlockTable(og).info(OA::blockIdAt(og, pos)).start);
#if ENABLE_GC_STATS
    b.skipped = OA::bitmapStats(og).flip_skipped_parallel;
#endif
    return b;
}
/// Returns whether `big` is the start of a large block that was not there at `before`, and prints what it found. With
/// `ENABLE_GC_STATS` the flip must also have been refused exactly once since then.
bool inNewLargeBlock(const char* id, OldGenSpace& og, const BlockStarts& before, char* big) {
    const BlockId b = OA::blockOf(og, big);
    const bool isNew = b.valid() && OA::getBlockTable(og).info(b).is_large &&
                       OA::getBlockTable(og).info(b).start == big &&
                       std::find(before.starts.begin(), before.starts.end(), big) == before.starts.end();
    bool skippedOnce = true;
#if ENABLE_GC_STATS
    skippedOnce = OA::bitmapStats(og).flip_skipped_parallel == before.skipped + 1;
#endif
    std::fprintf(stderr, "  %s child: the exact-page promotion landed at %p: %s; flip refused (stats) %s\n", id,
                 static_cast<void*>(big), isNew ? "a NEW large block" : "NOT a new large block",
                 skippedOnce ? "once" : "NOT once");
    return isNew && skippedOnce;
}

/// Builds a configuration with 32 KiB pages and no helper threads or incremental marking. `demote` is
/// `demote_live_fraction`.
HeapConfig cr016Config(double demote) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 32 * 1024;
    cfg.nursery_block_count = 8;
    cfg.nursery_max_block_count = 8;
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 512ULL * 1024 * 1024;
    cfg.large_object_threshold = 8 * 1024;
    cfg.decommit_on_oldgen_release = false;
    cfg.old_gen_bitmap_alloc = true;
    cfg.gc_minor_threads = 1;
    cfg.minor_lab_bytes = 4096;
    cfg.gc_thread_mode = 0;
    cfg.commit_ahead_bytes = 0;
    cfg.incremental_mark = false;
    cfg.conc_mark = 0;
    cfg.demote_live_fraction = demote;
    cfg.validate();
    return cfg;
}

/// Has w0 claim a chunk that is all of block V, w1 move the shared block on, and w1 promote a page-sized object.
/// Checks that the object is in a new large block, that w0's next cell lies outside it and it is intact, and that the
/// allocation states are consistent at the end.
int cr016Chunk() {
    const char* id = "CR-016 (chunk)";
    auto& a = initAllocator(cr016Config(0.0));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    if (OA::blockCount(og) != 0) return notReached(id, "the heap is not fresh");
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);
    auto &w0 = ctx.w[0], &w1 = ctx.w[1];
    // w0 claims unit 0, which is all 64 cells of the new block V
    void* p0 = promo(og, w0, 512);
    const BlockId V = OA::blockOf(og, p0);
    char* Vs = OA::getBlockTable(og).info(V).start;
    if (p0 != Vs || OA::cellsIn(og, V) != 64 || OA::metaOf(og, V).live_bytes != 0 ||
        !OA::metaOf(og, V).fully_swept || OA::allocState(og, V) != 2 || OA::blockIdAt(og, 0) != V) {
        dumpBlocks(id, og);
        return notReached(id, "V is not a fully claimed 64-cell block with live_bytes 0 at position 0");
    }
    void* p1 = promo(og, w1, 512);   // retires V and starts a new block
    if (OA::allocState(og, V) != 0 || OA::blockOf(og, p1) == V || !OA::getFreeLargeBlocks(og).empty()) {
        dumpBlocks(id, og);
        return notReached(id, "V was not retired while w0's chunk is open");
    }
    const auto& c0 = w0.cur[OA::sizeClass(512)];
    if (c0.block != V || c0.next_cell >= c0.num_cells || c0.pending_live == 0)
        return notReached(id, "w0's cursor does not hold an open chunk of V with pending bytes");
    // Exactly a page: goes to `allocateLargeBlock`, which tries the flip.
    const BlockStarts before = snapshotStarts(og);
    char* big = static_cast<char*>(promo(og, w1, 32 * 1024, 0xEE));
    if (big == Vs) {
        std::fprintf(stderr, "  %s child: V flipped to large at %p under w0's open chunk (63 cells left)\n", id,
                     static_cast<void*>(big));
        return kDefect;
    }
    if (!inNewLargeBlock(id, og, before, big)) return kDefect;
    char* p2 = static_cast<char*>(og.allocatePromotion(w0, 512, false));   // from the chunk of V
    if ((p2 >= big && p2 < big + 32 * 1024) || !byteBufIntact(big, 32 * 1024, 0xEE)) return kDefect;
    formatAsBytes(p2, 512);
    og.endParallelPromotion(ctx);
    return OA::allocStateConsistent(og) ? kCorrect : kDefect;
}

/// Has w1 stash the 8 KiB cell of an empty mixed block D, and w0 promote a page-sized object. Checks that the object
/// is in a new large block and that w1's next 8 KiB object does not lie in it.
int cr016Stash() {
    const char* id = "CR-016 (stash)";
    auto& a = initAllocator(cr016Config(0.5));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    void* d = og.allocate(24);   // D: a block of 24-byte cells, all dead
    formatAsBytes(d, 24);
    // D': bag page, tail cells 8K@20K and 4K@28K
    char* lv = static_cast<char*>(oldByteBuf(og, 20 * 1024, 0x21));
    void* dead8 = oldByteBuf(og, 8192, 0x22);   // takes D'+20K, dies
    const BlockId D = OA::blockOf(og, d), Dp = OA::blockOf(og, lv);
    if (OA::blockCount(og) != 2 || OA::blockIdAt(og, 0) != D || OA::blockIdAt(og, 1) != Dp ||
        dead8 != lv + 20 * 1024) {
        dumpBlocks(id, og);
        std::fprintf(stderr, "  %s child: lv %p dead8 %p\n", id, static_cast<void*>(lv), dead8);
        return notReached(id, "layout is not [D][D' = live 20K, dead 8K]");
    }
    HPointer r = AllocatorTestAccess::toPointer(lv);
    a.getRootSet().addRoot(&r);
    a.majorGC();
    OA::driveSweepToCompletion(og);
    char* Ds = OA::getBlockTable(og).info(D).start;
    char* Dcell = Ds + 16 * 1024;   // 32760 bytes of cells become 16K@0, 8K@16K, ...
    char* Dpcell = lv + 20 * 1024;
    const size_t c8 = OA::sizeClass(8192);
    FreeCell* h = OA::getFreeList(og, c8);
    if (OA::gcPhase(og) != GCPhase::Idle || !OA::blockLive(og, D) || !OA::demoted(og, D) ||
        !OA::metaOf(og, D).fully_swept || OA::metaOf(og, D).live_bytes != 0 ||
        reinterpret_cast<char*>(h) != Dpcell || h->next_in_class == nullptr ||
        reinterpret_cast<char*>(h->next_in_class) != Dcell || !OA::getFreeLargeBlocks(og).empty()) {
        dumpBlocks(id, og);
        std::fprintf(stderr, "  %s child: 8K list head %p next %p (D' cell %p, D cell %p)\n", id,
                     static_cast<void*>(h), h ? static_cast<void*>(h->next_in_class) : nullptr,
                     static_cast<void*>(Dpcell), static_cast<void*>(Dcell));
        return notReached(id, "D is not an all-dead swept mixed block under [D'-cell, D-cell]");
    }
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);
    auto &w0 = ctx.w[0], &w1 = ctx.w[1];
    void* p1 = promo(og, w1, 8192);   // takes the D'-cell, stashes the D-cell
    if (p1 != Dpcell || w1.stash_n[c8] != 1 || reinterpret_cast<char*>(w1.stash[c8][0]) != Dcell ||
        OA::metaOf(og, D).live_bytes != 0 || OA::allocState(og, D) != 0)
        return notReached(id, "D's cell is not (only) in w1's stash");
    const BlockStarts before = snapshotStarts(og);
    char* big = static_cast<char*>(promo(og, w0, 32 * 1024, 0xEE));
    if (big == Ds) {
        std::fprintf(stderr, "  %s child: D flipped to large at %p; w1's stashed cell %p is inside it\n", id,
                     static_cast<void*>(big), static_cast<void*>(Dcell));
        return kDefect;
    }
    if (!inNewLargeBlock(id, og, before, big)) return kDefect;
    char* p3 = static_cast<char*>(promo(og, w1, 8192));
    if (p3 >= big && p3 < big + 32 * 1024) return kDefect;
    og.endParallelPromotion(ctx);
    a.getRootSet().removeRoot(&r);
    return kCorrect;
}

}  // namespace

Testing::TestCase testCR016FlipChunk(
    "CR-016: the empty-block flip never takes a block whose chunk a worker holds (chunk)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-016 (chunk)", cr016Chunk); });

Testing::TestCase testCR016FlipStash(
    "CR-016: the empty-block flip never takes a block whose cell is in a worker's stash (stash)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-016 (stash)", cr016Stash); });

// ----------------------------------------------------------------------------
// CR-028 (validate builds): when a sweep finishes a block, a validate build walks the block by object headers to
// check that it parses. A worker copies an object's body before its header, so a cell it took from that block may not
// have its header yet. With several workers the walk must wait until the promotion ends.
// ----------------------------------------------------------------------------

namespace {

/// Has W1 take a cell of M and fill in only the body, with bytes that would misread as a huge object, while W2
/// finishes the sweep of M. Then writes the headers and ends the promotion, which runs the walk.
///
/// The scenario has no check of its own beyond its preconditions: a walk that reads the unfinished cell aborts the
/// child, which fails the test.
int cr028Scenario() {
    const char* id = "CR-028";
    auto& a = initAllocator(tailConfig(8 * 1024, 8, 0.0));
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    char* av = static_cast<char*>(oldByteBuf(og, 12 * 1024, 0xA1));   // M: [a dead][32K@12K][16K@44K][4K@60K]
    char* b = static_cast<char*>(oldByteBuf(og, 32 * 1024, 0xB2));   // split off: the 32K cell
    char* c = static_cast<char*>(oldByteBuf(og, 16 * 1024, 0xC3));   // the 16K cell
    char* d = static_cast<char*>(oldByteBuf(og, 4096, 0xD4));   // the 4K cell
    void* t = oldByteBuf(og, 24, 0x7E);   // T: a uniform block after M
    const BlockId M = OA::blockOf(og, av);
    if (b != av + 12 * 1024 || c != av + 44 * 1024 || d != av + 60 * 1024 || OA::blockIdAt(og, 0) != M ||
        OA::blockCount(og) != 2 || OA::blockIdAt(og, 1) != OA::blockOf(og, t) ||
        av != OA::getBlockTable(og).info(M).start) {
        dumpBlocks(id, og);
        std::fprintf(stderr, "  %s child: a %p b %p c %p d %p t %p\n", id, static_cast<void*>(av),
                     static_cast<void*>(b), static_cast<void*>(c), static_cast<void*>(d), t);
        return notReached(id, "layout is not [M = a b c d][T]");
    }
    std::vector<HPointer> roots;
    for (void* p : {static_cast<void*>(b), static_cast<void*>(c), static_cast<void*>(d), t})
        roots.push_back(AllocatorTestAccess::toPointer(p));
    for (auto& r : roots) a.getRootSet().addRoot(&r);
    a.majorGC();   // its slice covers a (now 8K@0 + 4K@8K) and b
    OA::lazySweep(og, NUM_SIZE_CLASSES, 8);   // c
    if (OA::getSweepCursor(og) != d ||
        reinterpret_cast<char*>(OA::getFreeList(og, OA::sizeClass(8192))) != av ||
        OA::getFreeList(og, OA::sizeClass(64)) != nullptr || !noMixedOnlyCells(og)) {
        dumpBlocks(id, og);
        std::fprintf(stderr, "  %s child: cursor %p (d %p), 8K head %p\n", id,
                     static_cast<const void*>(OA::getSweepCursor(og)), static_cast<void*>(d),
                     static_cast<void*>(OA::getFreeList(og, OA::sizeClass(8192))));
        return notReached(id, "the sweep is not at d with M's gap cell listed");
    }
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);
    char* p1 = static_cast<char*>(og.allocatePromotion(ctx.w[1], 8192, false));
    if (p1 != av) return notReached(id, "W1 did not pop M's first gap cell");
    // The order in which a minor copies an object: the body first. The header is still the allocator's, with tag 0
    // and so 16 bytes long, and a walk would step from it into the body, where the bytes can read as any header.
    std::memset(p1 + sizeof(Header), 0xAB, 8192 - sizeof(Header));
    Header fake{};
    fake.tag = Tag_String;
    fake.size = 0x7FFFFFFFu;
    std::memcpy(p1 + 16, &fake, sizeof fake);
    std::fprintf(stderr, "  %s child: W1 holds M's gap cell %p mid-copy (header tag %u); W2 sweeps d to M's end\n",
                 id, static_cast<void*>(p1), static_cast<unsigned>(getHeader(p1)->tag));
    void* p2 = og.allocatePromotion(ctx.w[0], 64, false);   // sweeps d, to M's end
    if (OA::metaOf(og, M).fully_swept == false) {
        dumpBlocks(id, og);
        return notReached(id, "W2 did not sweep M to its end");
    }
    formatAsBytes(p1, 8192);
    if (p2 != nullptr) formatAsBytes(p2, 64);
    og.endParallelPromotion(ctx);   // the walk of M that was put off runs here
    std::fprintf(stderr, "  %s child: M completed inside the minor; V11 ran after the join and parsed M\n", id);
    for (auto& r : roots) a.getRootSet().removeRoot(&r);
    return kCorrect;
}

}  // namespace

Testing::TestCase testCR028V11ParsesPoppedCell(
    "CR-028: the V11 walk never parses a cell a worker popped from the block (validate builds)",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ECO_HEAP_VALIDATE
        runFixedGuard("CR-028", cr028Scenario);
#else
        (void)cr028Scenario;
        std::cout << "  (skipped: needs ECO_HEAP_VALIDATE=ON)\n";
#endif
    });

// ----------------------------------------------------------------------------
// CR-037: the header of a large String is copied into a survivor extent F, whose list `lb_bodies` then names the body
// X. The String dies, a stop-the-world major frees X, and `lb_bodies` still names it. If a new YLOS B took X's cell,
// the next minor, which marks the bodies on that list as reached, could take B for one already reached: B would not
// be aged, and its references would keep pointing into eden.
//
// Bodies and YLOSs do not share LOS blocks, so the scenario stops at `routeRetired` once it finds X's cell in a raw
// block, one that holds bodies without object headers.
// ----------------------------------------------------------------------------

namespace {

/// Returns the 64 bits of `p`.
uint64_t bits(HPointer p) {
    uint64_t r;
    std::memcpy(&r, &p, 8);
    return r;
}

/// Returns whether the `lb_bodies` list of extent `X` names `body`.
bool lbHas(const region::Extent& X, void* body) {
    for (const HPointer& b : X.lb_bodies)
        if (AllocatorTestAccess::fromPointer(b) == body) return true;
    return false;
}

/// Makes a large String whose header a minor copies into a survivor extent, lets it die, and frees its body with an
/// explicit major. Returns the address of the freed body, which must not be dereferenced as one.
///
/// On success `*ext` is the index of the header's extent and `*hdr_out`, unless null, the address of the dead header
/// copy, which the major has overwritten with a filler. If a step does not come out as planned it returns null and
/// points `*why` at a string literal that says which.
void* deadBodyAfterMajor(Allocator& a, int* ext, const char** why, void** hdr_out = nullptr) {
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    OldGenSpace& og = h->getOldGen();
    RegionState* R = NurserySpaceTestAccess::region(h->getNursery());
    HPointer s = alloc::allocString(std::u16string(6404, u'q'));
    a.getRootSet().addRoot(&s);
    if (getHeader(a.resolve(s))->tag != Tag_LargeStringHeader) {
        *why = "the string is not a split large string";
        return nullptr;
    }
    void* X = AllocatorTestAccess::fromPointer(static_cast<LargeStringHeader*>(a.resolve(s))->body);
    a.minorGC();   // minor 1: the header goes to extent F, and X joins its `lb_bodies`
    const int j = R->extentOf(a.resolve(s));
    if (j < 0 || !lbHas(R->x[j], X) || R->x[j].state != region::XState::Young || R->x[j].age != 1) {
        *why = "X is not in a Young age-1 extent's lb_bodies";
        return nullptr;
    }
    if (hdr_out != nullptr) *hdr_out = a.resolve(s);
    a.getRootSet().removeRoot(&s);
    s = alloc::listNil();
    a.majorGC();   // frees X and drops its index entry
    OA::driveSweepToCompletion(og);
    if (og.largeBodyIndexed(X) || !lbHas(R->x[j], X) || og.cycleActive()) {
        *why = "X still indexed, dropped from lb_bodies, or a cycle is active";
        return nullptr;
    }
    *ext = j;
    return X;
}

/// Puts a YLOS B at a freed body's address and checks that the next minor ages B and updates the reference in its
/// first element. Returns early through `routeRetired` when the body's cell is in a raw LOS block.
///
/// Tenure age `k` decides whether that minor hands F over (1) or ages it (2). `control` switches off, by a hook, the
/// marking of the bodies on `lb_bodies`.
int cr037Scenario(uint32_t k, bool control) {
    const char* id = control ? "CR-037 control" : (k == 1 ? "CR-037 (k=1)" : "CR-037 (k=2)");
    auto& a = initAllocator(cr017Config(k));
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    NurserySpace& ns = h->getNursery();
    OldGenSpace& og = h->getOldGen();
    RegionState* R = NurserySpaceTestAccess::region(ns);
    if (!ns.regionMode() || R == nullptr) return notReached(id, "no region nursery");
    int j = -1;
    const char* why = "";
    void* X = deadBodyAfterMajor(a, &j, &why);
    if (X == nullptr) return notReached(id, why);
    if (og.isRawBody(X))
        return routeRetired(id, "bodies (raw LOS pool) and YLOS objects (object pool) never share a block, so a "
                                "YLOS never reuses a freed body's cell (plans/large-object-space.md D2/D4)");
    const uint64_t seq = R->minor_seq;
    HPointer e = alloc::allocInt(0xE37);
    a.getRootSet().addRoot(&e);
    HPointer B = alloc::arrayFromPointers(std::vector<HPointer>(1600, e));
    a.getRootSet().addRoot(&B);
    a.getRootSet().removeRoot(&e);
    if (R->minor_seq != seq) return notReached(id, "a minor ran before B existed");
    if (a.resolve(B) != X) return notReached(id, "B did not reuse X's cell");
    if (!og.isYoungLarge(X)) return notReached(id, "B is not a YLOS");
    auto* arr = static_cast<ElmArray*>(X);
    if (!NurserySpaceTestAccess::contains(ns, AllocatorTestAccess::fromPointer(arr->elements[0].p)))
        return notReached(id, "B's slot does not point into the nursery");
    const uint64_t e_bits = bits(arr->elements[0].p);
    if (control) ns.test_no_body_remark_ = true;   // the hook
    a.minorGC();   // minor 2
    ns.test_no_body_remark_ = false;
    const bool unaged = getHeader(X)->age == 0;   // a reached YLOS is aged
    const bool unhealed = bits(arr->elements[0].p) == e_bits;
    std::fprintf(stderr, "  %s child: B (YLOS at freed body %p, extent %d) age %u, slot %s\n", id, X, j,
                 static_cast<unsigned>(getHeader(X)->age), unhealed ? "UNHEALED (still into eden)" : "healed");
    a.getRootSet().removeRoot(&B);
    return (unaged || unhealed) ? kDefect : kCorrect;
}

}  // namespace

Testing::TestCase testCR037ReusedYlosK1(
    "CR-037: region k=1, a new YLOS at a freed lb_bodies address is reached at the hand-over minor",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-037 (k=1)", [] { return cr037Scenario(1, false); }); });

Testing::TestCase testCR037ReusedYlosK2(
    "CR-037: region k=2, a new YLOS at a freed lb_bodies address is reached (ageing extent)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-037 (k=2)", [] { return cr037Scenario(2, false); }); });

Testing::TestCase testCR037Control(
    "CR-037: negative control, no body re-mark: the reused-address YLOS is reached and aged",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-037 control", [] { return cr037Scenario(1, true); }); });

// ----------------------------------------------------------------------------
// CR-017 R1: as in CR-017, but the freed cell is that of a large body X, referred to by a dead String header in a
// survivor extent. If t0 marked X, a YLOS B allocated in its cell would be a marked object that a background marker
// goes on to scan, though it is young.
//
// Bodies and YLOSs do not share LOS blocks, so this scenario too stops at `routeRetired`.
// ----------------------------------------------------------------------------

namespace {

/// Builds `cr017Config(k)` with one background marker thread, so that a cycle marks beside the running test, and an
/// old generation of `initial_old` bytes to begin with.
HeapConfig cr017ConcConfig(uint32_t k, size_t initial_old = 256 * 1024) {
    HeapConfig cfg = cr017Config(k);
    cfg.conc_mark = 2;
    cfg.gc_mark_threads = 1;
    cfg.conc_mark_threads = 1;
    cfg.conc_mark_priority = 0;
    cfg.initial_old_gen_size = initial_old;
    cfg.validate();
    return cfg;
}

/// Runs minors until no mark cycle is active (256 at most), then sets the hook that holds the next background marker
/// before it marks. Clear `test_bg_hold_` to release it.
void holdNext(Allocator& a, OldGenSpace& og) {
    for (int g = 0; g < 256 && og.cycleActive(); ++g) a.minorGC();
    og.test_bg_hold_.store(true);
}

/// Waits until no background episode is still marking, and returns whether that happened. It polls about once a
/// millisecond, `ms` times at most.
bool waitBg(OldGenSpace& og, int ms = 20000) {
    for (int i = 0; i < ms; ++i) {
        if (OA::bgEpisode(og) != OldGenSpace::BgEpisode::Running || OA::bgFinishedApprox(og)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

/// Frees a large body X, starts a mark cycle with its background marker held, checks that t0 left X unmarked, puts a
/// YLOS B in X's cell, and lets the marker run and the cycle end. Returns early through `routeRetired` when X's cell
/// is in a raw LOS block.
///
/// After t0 there is no check but that nothing aborts. At t0 the header's extent is the one being handed over (`k` =
/// 1) or an ageing one (2). `control` makes t0 skip its walk of the nursery.
int cr017R1Scenario(bool control, uint32_t k = 1) {
    const char* id = k == 1 ? (control ? "CR-017 R1 control" : "CR-017 R1")
                            : (control ? "CR-017 R1 control (k=2)" : "CR-017 R1 (k=2)");
    auto& a = initAllocator(cr017ConcConfig(k));
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    OldGenSpace& og = h->getOldGen();
    RegionState* R = NurserySpaceTestAccess::region(h->getNursery());
    if (R == nullptr) return notReached(id, "no region nursery");
    int j = -1;
    const char* why = "";
    void* hdr = nullptr;
    void* X = deadBodyAfterMajor(a, &j, &why, &hdr);
    if (X == nullptr) return notReached(id, why);
    if (og.isRawBody(X))
        return routeRetired(id, "bodies (raw LOS pool) and YLOS objects (object pool) never share a block, so a "
                                "YLOS never reuses a freed body's cell (plans/large-object-space.md D2/D4)");
    if (!insideFiller(R->x[j], hdr)) return notReached(id, "the major did not zap the dead header copy");
    std::fprintf(stderr, "  %s child: the major zapped the dead header copy %p (extent %d)\n", id, hdr, j);
    const BlockId bx = OA::blockOf(og, X);
    if (!bx.valid() || !OA::blockLive(og, bx)) return notReached(id, "X's page was released (floor)");
    if (OA::isMarked(og, X)) return notReached(id, "X marked before t0");
    holdNext(a, og);
    if (og.cycleActive()) return notReached(id, "a cycle is still active before the trigger");
    h->test_snapshot_skip_young_walk_ = control;
    h->test_force_major_trigger_ = true;
    a.minorGC();   // minor 2 starts the cycle; its t0 walks the header's extent
    h->test_snapshot_skip_young_walk_ = false;
    if (!og.cycleActive() || OA::bgEpisode(og) != OldGenSpace::BgEpisode::Running || !og.test_bg_hold_.load())
        return notReached(id, "no held background episode");
    {   // where the dead header sits at t0
        const region::Extent& Xj = R->x[j];
        const bool where = k == 1 ? Xj.state == region::XState::Tenuring
                                  : (Xj.state == region::XState::Young && Xj.age == 2);
        std::fprintf(stderr, "  %s child: at t0 the dead header's extent %d is %s, age %u\n", id, j,
                     Xj.state == region::XState::Tenuring ? "Tenuring" :
                     Xj.state == region::XState::Young ? "Young" : "Free", Xj.age);
        if (!where) {
            og.test_bg_hold_.store(false);
            waitBg(og);
            return notReached(id, k == 1 ? "the header's extent is not the hand-over extent at t0"
                                         : "the header's extent is not an ageing (Young, age 2) extent at t0");
        }
    }
    const bool greyed = OA::isMarked(og, X);
    std::fprintf(stderr, "  %s child: t0 %s the freed body cell X %p (mark stack %s)\n", id,
                 greyed ? "GREYED" : "left unmarked", X, OA::markStackEmpty(og) ? "empty" : "non-empty");
    if (control && greyed) return notReached(id, "the control's t0 greyed X");
    if (!control && greyed) {   // t0 marked a cell that the major freed
        og.test_bg_hold_.store(false);
        waitBg(og);
        return kDefect;
    }
    const uint64_t seq = R->minor_seq;
    HPointer e = alloc::allocInt(0xE17);
    a.getRootSet().addRoot(&e);
    // a validate build aborts here if X is marked
    HPointer B = alloc::arrayFromPointers(std::vector<HPointer>(1600, e));
    a.getRootSet().addRoot(&B);
    a.getRootSet().removeRoot(&e);
    if (R->minor_seq != seq || a.resolve(B) != X) {
        og.test_bg_hold_.store(false);
        waitBg(og);
        return notReached(id, "B not at X, or a minor ran");
    }
    std::fprintf(stderr, "  %s child: YLOS B allocated at X; releasing the background marker\n", id);
    // With k = 2 the next minor hands F over, with X still in its `lb_bodies`. That must not mark B as reached.
    og.test_bg_hold_.store(false);
    if (!waitBg(og)) return notReached(id, "the background episode never finished");
    for (int g = 0; g < 64 && og.cycleActive(); ++g) a.minorGC();
    a.getRootSet().removeRoot(&B);
    return kCorrect;
}

}  // namespace

Testing::TestCase testCR017R1YlosIntoGreyedCell(
    "CR-017: region k=1, a YLOS allocated into a body cell the t0 walk greyed (R1)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 R1", [] { return cr017R1Scenario(false); }); });

Testing::TestCase testCR017R1Control(
    "CR-017: R1 negative control, no t0 young walk",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 R1 control", [] { return cr017R1Scenario(true); }); });

Testing::TestCase testCR017R1YlosIntoGreyedCellK2(
    "CR-017: region k=2, a YLOS allocated into a body cell the t0 walk greyed through an ageing extent (R1)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 R1 (k=2)", [] { return cr017R1Scenario(false, 2); }); });

Testing::TestCase testCR017R1ControlK2(
    "CR-017: R1 negative control at k=2, no t0 young walk",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 R1 control (k=2)", [] { return cr017R1Scenario(true, 2); }); });

// ----------------------------------------------------------------------------
// CR-017 R2: as in CR-017, with one more reference: c refers to d, which lies in a bag page P that the same major
// releases. If t0 marked c's freed cell and P were then reused, the marker would follow c's old image and set a mark
// bit for d, now part of a free cell of a block made after t0.
// ----------------------------------------------------------------------------

namespace {

/// Frees c and releases P with one major, starts a cycle with its background marker held, checks that t0 left c
/// unmarked, reuses P, lets the marker finish, and checks that no mark bit stands at d.
///
/// `control` makes t0 skip its walk of the nursery. Neither arm brings the fault about: both expect c to be unmarked.
/// With the environment variable `CR017_DEBUG` set, the released extents are printed along the way.
int cr017R2Scenario(bool control) {
    const char* id = control ? "CR-017 R2 control" : "CR-017 R2";
    // With no demotion c's block stays uniform, so the sweep writes no free-cell header over c's image.
    HeapConfig cfg = cr017ConcConfig(1, 32 * 1024);
    cfg.demote_live_fraction = 0.0;
    cfg.validate();
    auto& a = initAllocator(cfg);
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    NurserySpace& ns = h->getNursery();
    OldGenSpace& og = h->getOldGen();
    auto young = [&](HPointer p) { return NurserySpaceTestAccess::contains(ns, AllocatorTestAccess::fromPointer(p)); };
    // (0) A live object z holds the first page: a page request is never given the page at the heap's base, so P must
    // be another.
    HPointer z = AllocatorTestAccess::toPointer(oldByteBuf(og, 24 * 1024, 0x2A));
    a.getRootSet().addRoot(&z);
    // Pages of dead objects, to be released together with P: the reorder below needs them.
    for (int i = 0; i < 3; ++i) (void)oldByteBuf(og, 24 * 1024, static_cast<uint8_t>(0x60 + i));
    // (1) f and d in one bag page P, with d not at its start.
    char* f = static_cast<char*>(oldByteBuf(og, kEq, 0xF1));
    char* d = static_cast<char*>(oldByteBuf(og, kEq, 0xD1));
    const BlockId Pb = OA::blockOf(og, d);
    if (OA::blockOf(og, f) != Pb || OA::inUniformBlock(og, d) || d == OA::getBlockTable(og).info(Pb).start ||
        OA::getBlockTable(og).info(Pb).start == AllocatorTestAccess::getHeapBase(a)) {
        dumpBlocks(id, og);
        return notReached(id, "f and d are not in one mixed block with d past its start");
    }
    char* const P = OA::getBlockTable(og).info(Pb).start;
    for (int i = 0; i < 3; ++i) (void)oldByteBuf(og, 24 * 1024, static_cast<uint8_t>(0x70 + i));
    // (2) c refers to d and is tenured, with live objects in c's block to keep it.
    std::vector<HPointer> keep;
    keep.reserve(80);
    for (int i = 0; i < 32; ++i) keep.push_back(alloc::tuple2(alloc::boxed(alloc::allocInt(i)), alloc::boxed(alloc::allocInt(i)), 0));
    for (auto& k : keep) a.getRootSet().addRoot(&k);
    HPointer c = alloc::tuple2(alloc::boxed(AllocatorTestAccess::toPointer(d)), alloc::boxed(alloc::allocInt(1)), 0);
    a.getRootSet().addRoot(&c);
    for (int i = 0; i < 32; ++i) {
        keep.push_back(alloc::tuple2(alloc::boxed(alloc::allocInt(100 + i)), alloc::boxed(alloc::allocInt(i)), 0));
        a.getRootSet().addRoot(&keep.back());
    }
    auto anyYoung = [&] {
        if (young(c)) return true;
        for (auto& k : keep) if (young(k)) return true;
        return false;
    };
    for (int g = 0; g < 8 && anyYoung(); ++g) a.minorGC();
    if (anyYoung()) return notReached(id, "c or a keeper was never tenured");
    char* const cA = static_cast<char*>(AllocatorTestAccess::fromPointer(c));
    const BlockId cb = OA::blockOf(og, cA);
    bool shares = false;
    for (auto& k : keep) shares |= OA::blockOf(og, AllocatorTestAccess::fromPointer(k)) == cb;
    if (!shares) return notReached(id, "no keeper shares c's block");
    // (3) x refers to c and is young.
    HPointer x = alloc::tuple2(alloc::boxed(c), alloc::boxed(alloc::allocInt(4)), 0);
    a.getRootSet().addRoot(&x);
    a.getRootSet().removeRoot(&c);
    c = alloc::listNil();
    a.minorGC();
    if (!young(x)) return notReached(id, "x is not in a survivor extent");
    // (4) x dies; a stop-the-world major frees c and releases P.
    a.getRootSet().removeRoot(&x);
    x = alloc::listNil();
    a.majorGC();
    OA::driveSweepToCompletion(og);
    const Tuple2* ct = reinterpret_cast<const Tuple2*>(cA);
    auto cIntact = [&] { return getHeader(cA)->tag == Tag_Tuple2 && bits(ct->a.p) == bits(AllocatorTestAccess::toPointer(d)); };
    if (OA::isMarked(og, cA) || !OA::blockLive(og, cb) || !cIntact() || OA::blockOf(og, d).valid()) {
        dumpBlocks(id, og);
        std::fprintf(stderr, "  %s child: c marked %d, c's block live %d, c intact %d, P valid %d\n", id,
                     (int)OA::isMarked(og, cA), (int)OA::blockLive(og, cb), (int)cIntact(),
                     (int)OA::blockOf(og, d).valid());
        return notReached(id, "after the major: c not free-but-intact in a live block, or P not released");
    }
    auto dumpFree = [&](const char* when) {
        if (!std::getenv("CR017_DEBUG")) return;
        std::fprintf(stderr, "  %s child: free extents %s:", id, when);
        for (const auto& e : AllocatorTestAccess::freeBlocks(a)) std::fprintf(stderr, " %p+%zu", static_cast<void*>(e.first), e.second);
        std::fprintf(stderr, " | bag %zu\n", OA::getUnassignedBlocks(og).size());
    };
    dumpFree("after the major");
    // Reorder the released extents so that P is second on the list. `acquireOldGenBlock` takes the first that fits
    // and moves the last into its place, so the pages that the next minor's tenure job is granted come from the
    // others, and P stays released until after t0.
    {
        const size_t page = 32 * 1024;
        std::vector<char*> ext;
        const size_t n = AllocatorTestAccess::freeBlocks(a).size();
        for (size_t i = 0; i < n; ++i) ext.push_back(AllocatorTestAccess::acquireOldGenBlock(a, page));
        std::vector<char*> order;
        for (char* e : ext) if (e != P) order.push_back(e);
        if (order.size() + 1 != ext.size() || order.size() < 4) {
            for (char* e : ext) AllocatorTestAccess::releaseOldGenBlock(a, e, page);
            return notReached(id, "the released extents are not P plus at least four others");
        }
        order.insert(order.begin() + 1, P);
        for (char* e : order) AllocatorTestAccess::releaseOldGenBlock(a, e, page);
        dumpFree("after the reorder");
    }
    // (5) Start the cycle, with its marker held.
    holdNext(a, og);
    dumpFree("after holdNext");
    if (og.cycleActive()) return notReached(id, "a cycle is still active before the trigger");
    h->test_snapshot_skip_young_walk_ = control;
    h->test_force_major_trigger_ = true;
    a.minorGC();
    h->test_snapshot_skip_young_walk_ = false;
    dumpFree("after the trigger minor");
    auto release = [&] { og.test_bg_hold_.store(false); waitBg(og); };
    if (!og.cycleActive() || OA::bgEpisode(og) != OldGenSpace::BgEpisode::Running || !og.test_bg_hold_.load()) {
        release();
        return notReached(id, "no held background episode");
    }
    const bool greyed = OA::isMarked(og, cA);
    std::fprintf(stderr, "  %s child: t0 %s c's freed cell %p (-> d %p in released page %p)\n", id,
                 greyed ? "GREYED" : "left unmarked", static_cast<void*>(cA), static_cast<void*>(d),
                 static_cast<void*>(P));
    if (control && greyed) { release(); return notReached(id, "the control's t0 greyed c"); }
    if (!control && greyed) { release(); return kDefect; }   // t0 marked c's freed cell
    if (!cIntact()) { release(); return notReached(id, "c's image changed"); }
    std::vector<char*> t0starts;
    for (size_t pos = 0; pos < OA::blockCount(og); ++pos)
        t0starts.push_back(OA::getBlockTable(og).info(OA::blockIdAt(og, pos)).start);
    // (6) Reuse P after t0.
    bool found = false;
    std::vector<HPointer> fill;
    fill.reserve(64);
    for (int i = 0; i < 64 && !found; ++i) {
        char* q = static_cast<char*>(oldByteBuf(og, kEq, 0x66));
        fill.push_back(AllocatorTestAccess::toPointer(q));
        a.getRootSet().addRoot(&fill.back());
        found = q == P;
    }
    const bool postT0 = std::find(t0starts.begin(), t0starts.end(), P) == t0starts.end();
    if (!found || !postT0 || getHeader(d)->tag != Tag_Free || OA::isMarked(og, d) || !cIntact()) {
        std::fprintf(stderr, "  %s child: P found %d, post-t0 %d, d tag %u, d marked %d, c intact %d\n", id, (int)found,
                     (int)postT0, static_cast<unsigned>(getHeader(d)->tag), (int)OA::isMarked(og, d), (int)cIntact());
        dumpBlocks(id, og);
        release();
        return notReached(id, "P was not rematerialised post-t0 with a clear free cell at d");
    }
    // (7) Release the marker.
    og.test_bg_hold_.store(false);
    if (!waitBg(og)) return notReached(id, "the background episode never finished");
    // (8) Look for a mark bit at d.
    const bool bad = OA::isMarked(og, d) && getHeader(d)->tag == Tag_Free;
    std::fprintf(stderr, "  %s child: after the marker: d %s, tag %u%s\n", id, OA::isMarked(og, d) ? "MARKED" : "unmarked",
                 static_cast<unsigned>(getHeader(d)->tag), bad ? " -- a mark bit on a FREE cell of a post-t0 block" : "");
    for (auto& k : keep) a.getRootSet().removeRoot(&k);
    for (auto& q : fill) a.getRootSet().removeRoot(&q);
    a.getRootSet().removeRoot(&z);
    return bad ? kDefect : kCorrect;
}

}  // namespace

Testing::TestCase testCR017R2MarkOnFreeCell(
    "CR-017: region k=1, no mark bit lands on a free cell of a post-t0 block at a freed page (R2)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 R2", [] { return cr017R2Scenario(false); }); });

Testing::TestCase testCR017R2Control(
    "CR-017: R2 negative control, no t0 young walk",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-017 R2 control", [] { return cr017R2Scenario(true); }); });

// ----------------------------------------------------------------------------
// CR-007: a promotion worker that needs a page asks for it while holding the promotion lock. If the page it is given
// has a discard job posted to the helper pool, it must wait for the job, and every other worker that needs the lock
// waits too. A request made while several workers are running therefore avoids such pages, unless nothing else is
// left.
// ----------------------------------------------------------------------------

namespace {

/// A helper-pool job that calls a function on the helper thread. It must stay alive until the pool has run it and the
/// caller has waited for it.
struct FnJob : gc::HelperJob {
    std::function<void()> fn;
    /// Runs the job `j`, which must be an `FnJob`.
    static void call(gc::HelperJob* j) { static_cast<FnJob*>(j)->fn(); }
    /// Makes the job that will call `f`. It is not posted.
    explicit FnJob(std::function<void()> f) : fn(std::move(f)) {
        run = &FnJob::call;
        client = gc::HelperClient::Test;
    }
};

/// Builds a configuration with two promotion workers and one concurrent helper thread, in which a released page has
/// its discard posted at the next pause end.
HeapConfig cr007Config() {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 32 * 1024;
    cfg.nursery_block_count = 8;
    cfg.nursery_max_block_count = 8;
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 512ULL * 1024 * 1024;
    cfg.large_object_threshold = 8 * 1024;
    cfg.old_gen_bitmap_alloc = true;
    cfg.gc_minor_threads = 2;
    cfg.minor_lab_bytes = 4096;
    cfg.incremental_mark = false;
    cfg.conc_mark = 0;
    cfg.gc_thread_mode = 2;
    cfg.gc_helper_threads = 1;
    cfg.gc_helper_cpu = -1;
    cfg.decommit_on_oldgen_release = true;
    cfg.decommit_delay_syncs = 0;
    cfg.decommit_delay_majors = 0;
    cfg.decommit_pending_max_bytes = 0;
    cfg.commit_ahead_bytes = 0;   // no populate jobs in the pool
    cfg.validate();
    return cfg;
}

/// Leaves a page b, whose discard job has been posted, as the only page to be had, and has worker 1 of two promote an
/// object on a gang thread. Checks that the object lies in b and that exactly one request was counted as having
/// fallen back to first fit.
///
/// How long the request waits is not checked, nor whether it had to: the job may be done by then.
int cr007CapFallbackScenario() {
    const char* id = "CR-007 cap fallback";
    abortMeansNotReached();
    auto& pool = gc::GCHelperPool::instance();
    {
        HeapConfig q = cr007Config();
        q.gc_thread_mode = 0;
        initAllocator(q);   // finish page work an earlier test left
    }
    if (pool.configured()) {
        pool.drain();
        pool.shutdownForTesting();   // also zeroes its statistics
    }
    HeapConfig cfg = cr007Config();
    cfg.max_heap_size = 64ULL * 1024 * 1024;
    cfg.validate();
    auto& a = initAllocator(cfg);
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    OldGenSpace& og = h->getOldGen();
    gc::PageWork* pw = a.pageWork();
    if (pw == nullptr || !pool.configured() || pool.mode() != gc::HelperMode::Concurrent || pool.threads() != 1)
        return notReached(id, "no concurrent one-thread helper pool with page work");
    const size_t sz = 40, cls = OA::sizeClass(sz), page = cfg.alloc_buffer_size;
    if (OA::cursorBlock(og, cls).valid() || OA::partialQueueLength(og, cls) != 0)
        return notReached(id, "the class is in use");
    for (size_t c = cls; c < NUM_SIZE_CLASSES; ++c)
        if (OA::getFreeList(og, c) != nullptr) return notReached(id, "a free cell exists");
    gc::GCMarkGang& gang = og.ensureGang();
    if (gang.members() < 2) return notReached(id, "the gang has fewer than 2 members");
    OA::drainUnassignedBlocksForTest(og);   // (1) an empty bag
    char* b = AllocatorTestAccess::acquireOldGenBlock(a, page);   // (2) a new page
    if (b == nullptr) return notReached(id, "no page for b");
    size_t spent = 0;   // use up the address range
    while (AllocatorTestAccess::acquireOldGenBlock(a, page) != nullptr) ++spent;
    if (a.getOldGenCommitHighWaterBytes() + page <= a.getOldGenMaxBytes())
        return notReached(id, "the old-gen reservation is not spent");
    AllocatorTestAccess::releaseOldGenBlock(a, b, page);   // b's discard is pending
    const auto& fl = AllocatorTestAccess::freeBlocks(a);
    if (fl.size() != 1 || fl[0].first != b) return notReached(id, "the free-extent list is not {b}");
    FnJob blocker([] {});
    pool.post(blocker);   // (3) a job ahead of the discard
    a.onGCPauseEnd(*h, false);   // (4) posts b's discard
    int st = 0;
    pw->forEachTracked([&](char* p, size_t, int s) { if (p == b) st = s; });
    if (st != gc::PageWork::kPostedDiscard) {
        pool.wait(blocker, false);
        return notReached(id, "b's Discard was not posted");
    }
    const gc::PageWorkCounters c0 = pw->counters();
    auto& ctx = og.promoCtx();
    og.beginParallelPromotion(ctx, 2);   // (5)
    // What the gang run is given, and worker 1's object in `p1`, which stays null if the promotion fails.
    struct Run {
        OldGenSpace* og;
        OldGenSpace::PromoCtx* ctx;
        size_t sz;
        void* p1 = nullptr;
    } r{&og, &ctx, sz};
    gang.run(
        [](void* v, unsigned m) {
            Run& r = *static_cast<Run*>(v);
            if (m != 1) return;   // worker 1 alone needs a page
            r.p1 = r.og->allocatePromotion(r.ctx->w[1], r.sz, false);
        },
        &r, 2);
    pool.wait(blocker, false);
    if (r.p1 != nullptr) formatAsBytes(r.p1, sz);
    og.endParallelPromotion(ctx);
    const gc::PageWorkCounters& c1 = pw->counters();
    const uint64_t fallbacks = c1.nowait_fallback_waits - c0.nowait_fallback_waits;
    const bool in_b = r.p1 != nullptr && static_cast<char*>(r.p1) >= b && static_cast<char*>(r.p1) < b + page;
    std::fprintf(stderr, "  %s child: its object is %s b; fallbacks %llu (reservation spent: %zu more pages)\n",
                 id, r.p1 == nullptr ? "MISSING, not in" : in_b ? "IN" : "not in",
                 static_cast<unsigned long long>(fallbacks), spent);
    if (r.p1 == nullptr) return notReached(id, "member 1's promotion failed");
    return (fallbacks == 1 && in_b) ? kCorrect : kDefect;
}

}  // namespace

Testing::TestCase testCR007CapFallback(
    "CR-007 cap fallback: with no bump room the no-wait acquire falls back to first fit and works",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-007 cap fallback", cr007CapFallbackScenario); });


// ----------------------------------------------------------------------------
// CR-012: two live heaps, A and B, share state in the `Allocator` that each treats as its own: (a) the committed
// bytes that decide whether a mark cycle must finish early; (b) the list of released extents; (c) the clock of pause
// ends by which released pages come due to be discarded; (d) the window of pages that a helper populates ahead of the
// old generation's end, over which a new heap's first region is laid.
// ----------------------------------------------------------------------------

namespace {

/// A second heap: a thread with a `ThreadLocalHeap` of its own, on which `run` executes one function at a time.
///
/// The constructor starts the thread and waits until its heap exists; the allocator must allow several mutators, or
/// the thread aborts the process. The destructor has the thread destroy its heap and joins it. The object keeps a
/// reference to the allocator, which must outlive it. `run` is for one calling thread.
class HeapB {
public:
    /// Starts the thread and waits until its heap exists. `a` must outlive this object.
    explicit HeapB(Allocator& a) : a_(a), t_([this] { loop(); }) {
        run([this] { og_ = &AllocatorTestAccess::getThreadHeap(a_)->getOldGen(); });
    }
    ~HeapB() {
        {
            std::lock_guard<std::mutex> lk(m_);
            quit_ = true;
        }
        cv_.notify_all();
        t_.join();
    }
    /// Runs `f` on this heap's thread and returns when it has finished. `f` must not throw.
    void run(std::function<void()> f) {
        std::unique_lock<std::mutex> lk(m_);
        task_ = std::move(f);
        done_ = false;
        cv_.notify_all();
        cv_.wait(lk, [this] { return done_; });
    }
    /// Returns this heap's old generation, valid until this object is destroyed.
    OldGenSpace& og() { return *og_; }

private:
    /// Creates the heap, runs functions as they arrive until told to quit, and destroys the heap.
    void loop() {
        a_.initThread();
        std::unique_lock<std::mutex> lk(m_);
        for (;;) {
            cv_.wait(lk, [this] { return quit_ || (task_ && !done_); });
            if (task_ && !done_) {
                auto f = std::move(task_);
                task_ = nullptr;
                lk.unlock();
                f();
                lk.lock();
                done_ = true;
                cv_.notify_all();
                continue;
            }
            if (quit_) break;
        }
        lk.unlock();
        a_.cleanupThread();
    }
    // Not owned.
    Allocator& a_;
    // Guards `task_`, `done_` and `quit_`.
    std::mutex m_;
    std::condition_variable cv_;
    std::function<void()> task_;
    bool done_ = true, quit_ = false;
    // The heap's old generation, owned by the heap. Set by the constructor.
    OldGenSpace* og_ = nullptr;
    std::thread t_;
};

/// Builds the configuration of the CR-012 scenarios, with 64 KiB pages and nursery room for two heaps. `mode` is
/// `gc_thread_mode`: 0 for no helper threads, 2 for a concurrent helper thread. The caller must validate it.
HeapConfig cr012Config(uint32_t mode) {
    HeapConfig cfg;
    cfg.alloc_buffer_size = 64 * 1024;
    cfg.nursery_block_count = 4;
    cfg.nursery_max_block_count = 8;   // both heaps' nurseries must fit the region
    cfg.initial_old_gen_size = 256 * 1024;
    cfg.max_heap_size = 64ULL * 1024 * 1024;
    cfg.large_object_threshold = 8 * 1024;
    cfg.old_gen_bitmap_alloc = true;
    cfg.incremental_mark = false;
    cfg.conc_mark = 0;
    cfg.commit_ahead_bytes = 0;
    cfg.decommit_on_oldgen_release = false;
    cfg.gc_thread_mode = mode;
    if (mode != 0) {
        cfg.gc_helper_threads = 1;
        cfg.gc_helper_cpu = -1;
    }
    return cfg;
}

/// Returns how many 4 KiB units of [`p`, `p` + `n`) are resident in memory, or `SIZE_MAX` if the system cannot tell.
/// `p` must be aligned to the system page. The unit is 4 KiB whatever the page size.
///
/// On Windows it always returns `SIZE_MAX`.
size_t residentPages(char* p, size_t n) {
#if defined(_WIN32)
    (void)p;
    (void)n;
    return SIZE_MAX;   // only scenarios that need fork call this
#else
    const size_t pg = static_cast<size_t>(sysconf(_SC_PAGESIZE));
#if defined(__APPLE__)
    std::vector<char> v((n + pg - 1) / pg);   // macOS declares mincore's vector as char*
#else
    std::vector<unsigned char> v((n + pg - 1) / pg);
#endif
    if (mincore(p, n, v.data()) != 0) return SIZE_MAX;
    size_t r = 0;
    for (auto c : v) r += c & 1;
    return r * (pg / 4096);
#endif
}

/// Starts the allocator with `cfg` and allows several live heaps, and returns it. An abort counts as not reached from
/// here on.
///
/// Page work left by an earlier test is finished first and the helper pool shut down, so that `cfg` can set the pool
/// up anew.
Allocator& cr012Init(const HeapConfig& cfg) {
    abortMeansNotReached();
    HeapConfig q = cfg;
    q.gc_thread_mode = 0;
    q.validate();
    initAllocator(q);
    auto& pool = gc::GCHelperPool::instance();
    if (pool.configured()) {
        pool.drain();
        pool.shutdownForTesting();
    }
    HeapConfig c = cfg;
    c.validate();
    Allocator& a = initAllocator(c);
    a.allowMultipleMutators(true);   // the scenarios need two live heaps
    return a;
}

/// Records that A's page acquisitions alone make B's test for finishing a cycle early come true. Returns `kDefect` if
/// they do.
int cr012a() {
    const char* id = "CR-012(a)";
    auto& a = cr012Init(cr012Config(0));
    HeapB B(a);
    bool d0 = true;
    B.run([&] { d0 = OA::cyclePressureFinishDue(B.og()); });
    if (d0) return notReached(id, "B's finish trigger is already due");
    const size_t page = 64 * 1024;
    bool due = false;
    size_t n = 0;
    std::vector<char*> got;
    while (n < 2000 && a.getOldGenCommittedBytes() + page <= a.getOldGenMaxBytes()) {
        got.push_back(AllocatorTestAccess::acquireOldGenBlock(a, page));   // on heap A's thread
        ++n;
        B.run([&] { due = OA::cyclePressureFinishDue(B.og()); });
        if (due) break;
    }
    std::fprintf(stderr, "  %s child: after A committed %zu pages (%zu of %zu bytes), B's finish trigger is %s "
                 "although B allocated nothing\n", id, n, a.getOldGenCommittedBytes(), a.getOldGenMaxBytes(),
                 due ? "DUE" : "not due");
    for (char* p : got) AllocatorTestAccess::releaseOldGenBlock(a, p, page);
    return due ? kDefect : kCorrect;
}

/// Records that A makes a block from the extent that B released. Returns `kDefect` if it does.
int cr012b() {
    const char* id = "CR-012(b)";
    auto& a = cr012Init(cr012Config(0));
    OldGenSpace& ogA = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    HeapB B(a);
    const size_t page = 64 * 1024;
    char* X = nullptr;
    B.run([&] {
        X = AllocatorTestAccess::acquireOldGenBlock(a, page);
        AllocatorTestAccess::releaseOldGenBlock(a, X, page);
    });
    OA::drainUnassignedBlocksForTest(ogA);
    const auto& fl = AllocatorTestAccess::freeBlocks(a);
    if (fl.size() != 1 || fl[0].first != X) return notReached(id, "the free-extent list is not {X}");
    void* p = ogA.allocate(24);
    if (p == nullptr) return notReached(id, "A's allocation failed");
    formatAsBytes(p, 24);
    const BlockId pb = OA::blockOf(ogA, p);
    if (!pb.valid()) return notReached(id, "A's object is not in a valid block");
    char* start = OA::getBlockTable(ogA).info(pb).start;
    std::fprintf(stderr, "  %s child: heap A's new block starts at %p; B released %p\n", id,
                 static_cast<void*>(start), static_cast<void*>(X));
    return start == X ? kDefect : kCorrect;
}

/// Records that B's pauses alone get a page that A released discarded. Returns `kDefect` if, after five pauses of B,
/// one extent has been posted, A's page is no longer tracked, and none of it is resident.
int cr012c() {
    const char* id = "CR-012(c)";
    HeapConfig cfg = cr012Config(2);
    cfg.decommit_on_oldgen_release = true;
    cfg.decommit_delay_syncs = 4;
    auto& a = cr012Init(cfg);
    gc::PageWork* pw = a.pageWork();
    if (pw == nullptr) return notReached(id, "no page work in mode 2");
    HeapB B(a);
    const size_t page = 64 * 1024;
    a.drainHelperWork();
    char* E = AllocatorTestAccess::acquireOldGenBlock(a, page);   // on heap A's thread
    std::memset(E, 1, page);
    AllocatorTestAccess::releaseOldGenBlock(a, E, page);
    auto stateOf = [&] {
        int st = 0;
        pw->forEachTracked([&](char* p, size_t, int s) { if (p == E) st = s; });
        return st;
    };
    if (stateOf() != gc::PageWork::kPending) return notReached(id, "E is not Pending after A's release");
    const uint64_t posted0 = pw->counters().discard_posted_extents;
    for (int i = 0; i < 4; ++i) B.run([&] { a.minorGC(); });
    if (stateOf() != gc::PageWork::kPending) return notReached(id, "E is not Pending after B's 4th pause");
    B.run([&] { a.minorGC(); });
    a.drainHelperWork();
    const bool posted = pw->counters().discard_posted_extents == posted0 + 1 && stateOf() == 0;
    const size_t res = residentPages(E, page);
    std::fprintf(stderr, "  %s child: after 5 pauses of heap B (none of A), A's released extent %p is %s, "
                 "%zu of %zu pages resident\n", id, static_cast<void*>(E),
                 posted ? "DISCARDED" : "still tracked", res, page / 4096);
    return (posted && res == 0) ? kDefect : kCorrect;
}

/// Checks that pages A's helper has populated ahead of the old generation's end are still resident after B, whose
/// first region starts there, has been created.
///
/// If the kernel has no `MADV_POPULATE_WRITE` this returns `kNotReached`, which fails the test.
int cr012d() {
    const char* id = "CR-012(d)";
    HeapConfig cfg = cr012Config(2);
    cfg.commit_ahead_bytes = 2ULL << 20;
    auto& a = cr012Init(cfg);
    gc::PageWork* pw = a.pageWork();
    if (pw == nullptr) return notReached(id, "no page work in mode 2");
    a.minorGC();
    a.drainHelperWork();
    const size_t win = 256 * 1024;
    char* bump = AllocatorTestAccess::getHeapBase(a) + a.getOldGenCommitHighWaterBytes();
    const auto& c = pw->counters();
    if (!c.populate_supported) return notReached(id, "MADV_POPULATE_WRITE is not supported");
    if (c.populate_jobs < 1 || pw->windowEnd() < bump + win)
        return notReached(id, "no populate window past the bump");
    const size_t before = residentPages(bump, win);
    if (before != win / 4096) return notReached(id, "the window past the bump is not resident");
    HeapB B(a);   // B's first region is laid at the bump
    char* regionB = B.og().regionBase();
    if (regionB != bump) {
        std::fprintf(stderr, "  %s child: B's region %p, bump %p\n", id, static_cast<void*>(regionB), static_cast<void*>(bump));
        return notReached(id, "B's initial region is not at the bump");
    }
    const size_t after = residentPages(bump, win);
    std::fprintf(stderr, "  %s child: A's helper populated [%p, +256K): %zu pages resident before heap B's "
                 "initThread, %zu after (a MAP_FIXED recommit drops them)\n", id, static_cast<void*>(bump), before, after);
    return after < before ? kDefect : kCorrect;
}

}  // namespace

// A second live heap aborts unless `Allocator::allowMultipleMutators(true)` is in force, as for benchmarks and tests.
// (a) to (c) record behaviour that is accepted, though wrong, under that opt-in: these tests pass while it lasts and
// fail if it changes. (d) must not happen, with two live heaps or with one after another.
Testing::TestCase testCR012aFinishTrigger(
    "CR-012(a) [won't-fix CR-012: opt-in only]: a heap's finish trigger reads another heap's committed bytes",
    []() { G1SyntheticHeapScope g1Synthetic; runWontFixGuard("CR-012(a)", cr012a); });

Testing::TestCase testCR012bFreeList(
    "CR-012(b) [won't-fix CR-012: opt-in only]: a heap reuses an extent another heap released",
    []() { G1SyntheticHeapScope g1Synthetic; runWontFixGuard("CR-012(b)", cr012b); });

Testing::TestCase testCR012cDecommitClock(
    "CR-012(c) [won't-fix CR-012: opt-in only]: another heap's pauses age a heap's pending discard",
    []() { G1SyntheticHeapScope g1Synthetic; if (linuxOnlyGuard("CR-012(c)")) runWontFixGuard("CR-012(c)", cr012c); });

Testing::TestCase testCR012dPopulateWindow(
    "CR-012(d): a new heap's initial region never drops the populate window (two heaps, opt-in)",
    []() { G1SyntheticHeapScope g1Synthetic; if (linuxOnlyGuard("CR-012(d)")) runFixedGuard("CR-012(d)", cr012d); });

namespace {

/// Starts a heap on another thread and allocates in it. `kind` says under which conditions: 0, while the main heap is
/// live and without the opt-in, which must abort; 1, the same with the opt-in; 2, after the main heap is gone, on two
/// threads one after the other.
///
/// Returns `kDefect` if kind 0 comes through or the allocation fails.
int cr012Forbid(int kind) {
    const char* id = kind == 0 ? "CR-012 forbid" : kind == 1 ? "CR-012 opt-in" : "CR-012 sequential";
    // `abortMeansNotReached` is not called: in kind 0 the abort is the pass.
    HeapConfig cfg = cr012Config(0);
    cfg.validate();
    auto& a = initAllocator(cfg);
    ThreadLocalHeap* const mainHeap = AllocatorTestAccess::getThreadHeap(a);
    if (mainHeap == nullptr) return notReached(id, "no main heap");
    if (kind == 1) a.allowMultipleMutators(true);
    if (kind == 2) a.cleanupThread();
    const int rounds = kind == 2 ? 2 : 1;
    for (int r = 0; r < rounds; ++r) {
        ThreadLocalHeap* other = nullptr;
        bool allocated = false;
        std::thread t([&] {
            a.initThread();   // kind 0 aborts here
            other = AllocatorTestAccess::getThreadHeap(a);
            allocated = other != nullptr && a.allocate(32, Tag_Int) != nullptr;
            a.cleanupThread();
        });
        t.join();
        std::fprintf(stderr, "  %s child: thread %d initThread returned (heap %p, main heap %s), allocation %s\n",
                     id, r + 1, static_cast<void*>(other), kind == 2 ? "cleaned up" : "live",
                     allocated ? "ok" : "FAILED");
        if (other == nullptr || !allocated) return kDefect;
    }
    return kind == 0 ? kDefect /* allowed: the death guard fails on any exit */ : kCorrect;
}

/// Checks the same as `cr012d` for heaps one after another, without the opt-in: A populates pages past the bump (the
/// end of the old generation's committed range) and is destroyed, and the next thread's first region is laid there.
///
/// Without `MADV_POPULATE_WRITE` it returns `kNotReached`, which fails the test.
int cr012dSequential() {
    const char* id = "CR-012 (d) sequential";
    HeapConfig cfg = cr012Config(2);
    cfg.commit_ahead_bytes = 2ULL << 20;
    auto& a = cr012Init(cfg);
    a.allowMultipleMutators(false);   // one heap at a time needs no opt-in
    gc::PageWork* pw = a.pageWork();
    if (pw == nullptr) return notReached(id, "no page work in mode 2");
    a.minorGC();
    a.drainHelperWork();
    const size_t win = 256 * 1024;
    char* bump = AllocatorTestAccess::getHeapBase(a) + a.getOldGenCommitHighWaterBytes();
    const auto& c = pw->counters();
    if (!c.populate_supported) return notReached(id, "MADV_POPULATE_WRITE is not supported");
    if (c.populate_jobs < 1 || pw->windowEnd() < bump + win)
        return notReached(id, "no populate window past the bump");
    const size_t before = residentPages(bump, win);
    if (before != win / 4096) return notReached(id, "the window past the bump is not resident");
    a.cleanupThread();
    a.drainHelperWork();
    char* const bump2 = AllocatorTestAccess::getHeapBase(a) + a.getOldGenCommitHighWaterBytes();
    if (bump2 != bump) return notReached(id, "A's cleanup moved the bump");
    char* regionB = nullptr;
    size_t after = 0;
    std::thread t([&] {
        a.initThread();   // the new heap's first region is laid at the bump
        regionB = AllocatorTestAccess::getThreadHeap(a)->getOldGen().regionBase();
        after = residentPages(bump, win);
        a.cleanupThread();
    });
    t.join();
    if (regionB != bump) {
        std::fprintf(stderr, "  %s child: B's region %p, bump %p\n", id, static_cast<void*>(regionB),
                     static_cast<void*>(bump));
        return notReached(id, "B's initial region is not at the bump");
    }
    std::fprintf(stderr, "  %s child: A's helper populated [%p, +256K): %zu pages resident before the next "
                 "mutator's initThread, %zu after\n", id, static_cast<void*>(bump), before, after);
    return after < before ? kDefect : kCorrect;
}

}  // namespace

Testing::TestCase testCR012Forbid(
    "CR-012 forbid: a second live mutator's initThread aborts (HEAP_007)",
    []() { G1SyntheticHeapScope g1Synthetic; runDeathGuard("CR-012 forbid", [] { return cr012Forbid(0); }); });

Testing::TestCase testCR012OptIn(
    "CR-012 opt-in: allowMultipleMutators(true) permits a second live mutator (benchmark/test only)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-012 opt-in", [] { return cr012Forbid(1); }); });

Testing::TestCase testCR012Sequential(
    "CR-012 sequential: mutators one after another need no opt-in",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-012 sequential", [] { return cr012Forbid(2); }); });

Testing::TestCase testCR012dSequential(
    "CR-012 (d) sequential: the next mutator's initial region keeps the populate window resident",
    []() { G1SyntheticHeapScope g1Synthetic;
        if (linuxOnlyGuard("CR-012 (d) sequential")) runFixedGuard("CR-012 (d) sequential", cr012dSequential);
    });

// ============================================================================
// Faults that need no second thread.
// ============================================================================

// ----------------------------------------------------------------------------
// CR-033: a request 8 bytes short of a page leaves an 8-byte tail, too small to hold a free-list cell (16 bytes).
// Without a header of its own the tail reads as a 16-byte object, so the page does not parse. A sweep that walks
// headers, as with the legacy free lists, would then make a free cell there that overlaps the next page's first
// object. A sweep by mark bits, as with bitmap allocation, does not read the tail.
// ----------------------------------------------------------------------------

namespace {

/// Builds `cr018Config` with bitmap allocation in the old generation, or without it the legacy free lists.
HeapConfig cr033Config(bool bitmap) {
    HeapConfig cfg = cr018Config();
    cfg.old_gen_bitmap_alloc = bitmap;
    // The free-list old generation works only with the legacy nursery.
    if (!bitmap) cfg.nursery_regions = 0;
    cfg.gc_mark_threads = 1;
    cfg.commit_ahead_bytes = 0;
    cfg.validate();
    return cfg;
}

/// Checks that a new page from which all but `tail` bytes were cut for one object parses by object size. A `tail` of
/// 8 is the case of interest; the control uses 64.
int cr033Parse(size_t tail) {
    const char* id = tail == 8 ? "CR-033" : "CR-033 control";
    abortMeansNotReached();
    const HeapConfig cfg = cr033Config(true);
    auto& a = initAllocator(cfg);
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    (void)a;
    const size_t page = cfg.alloc_buffer_size;
    const size_t req = page - tail;
    if (req < cfg.large_object_threshold || (req & 7) != 0) return notReached(id, "the request is not in the bag band");
    char* x = static_cast<char*>(oldByteBuf(og, req, 0x33));
    const BlockId b = OA::blockOf(og, x);
    if (!b.valid() || OA::inUniformBlock(og, x)) return notReached(id, "the object is not in a mixed block");
    const BlockInfo& bi = OA::getBlockTable(og).info(b);
    if (x != bi.start || bi.totalBytes() != page || bi.end_of_objects != bi.start + page)
        return notReached(id, "the object is not the carve at the start of a fresh page (Path 4, step 3)");
    uint64_t tailWord = 0;
    std::memcpy(&tailWord, x + req, 8);
    const bool parses = mixedBlockParses(og, b, x);
    std::fprintf(stderr, "  %s child: %zu-byte carve at %p leaves a %zu-byte tail (MIN_FREE_CELL_SIZE %zu), "
                 "first tail word %#llx (tag %u, reads as %zu bytes); the page %s\n", id, req,
                 static_cast<void*>(x), tail, MIN_FREE_CELL_SIZE, static_cast<unsigned long long>(tailWord),
                 static_cast<unsigned>(getHeader(x + req)->tag), getObjectSize(x + req),
                 parses ? "parses to end_of_objects" : "does NOT parse by object size (the walk overruns the page)");
    return parses ? kCorrect : kDefect;
}

/// Puts an object X that leaves an 8-byte tail just below a page that starts with a live object A, runs a major and
/// its sweep, and checks that A and X are intact.
///
/// `bitmap` selects the control, whose sweep goes by mark bits.
int cr033S1(bool bitmap) {
    const char* id = bitmap ? "CR-033 S1 control (bitmap)" : "CR-033 S1 (legacy)";
    abortMeansNotReached();
    const HeapConfig cfg = cr033Config(bitmap);
    auto& a = initAllocator(cfg);
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    const size_t page = cfg.alloc_buffer_size;
    constexpr size_t kA = 16 * 1024;
    // A at the start of one bag page; X at the start of the page just below, so that its tail abuts A's header.
    char* A = static_cast<char*>(oldByteBuf(og, kA, 0xA1));
    char* X = static_cast<char*>(oldByteBuf(og, page - 8, 0x58));
    const BlockId ba = OA::blockOf(og, A), bx = OA::blockOf(og, X);
    if (!ba.valid() || !bx.valid() || ba == bx || OA::inUniformBlock(og, A) || OA::inUniformBlock(og, X) ||
        OA::getBlockTable(og).info(ba).start != A || OA::getBlockTable(og).info(bx).start != X) {
        dumpBlocks(id, og);
        return notReached(id, "A and X are not each at the start of their own mixed bag page");
    }
    if (X + page != A) {
        dumpBlocks(id, og);
        return notReached(id, "X's page does not end where A's page starts");
    }
    // The tail holds either an unlinked 8-byte `Tag_Free` header or, without one, the new page's zeros. Anything else
    // means another route.
    uint64_t tailWord = 0;
    std::memcpy(&tailWord, X + page - 8, 8);
    const Header* th = getHeader(X + page - 8);
    const bool tailHeadered = tailWord != 0 && th->tag == Tag_Free && th->size == 8;
    if (tailWord != 0 && !tailHeadered)
        return notReached(id, "the tail word is neither the fresh page's zero nor an 8-byte Tag_Free header");
    std::fprintf(stderr, "  %s child: X's 8-byte tail %s\n", id,
                 tailHeadered ? "has a Tag_Free header (CR-033 fixed)" : "is headerless (zero word)");
    std::vector<HPointer> roots = {AllocatorTestAccess::toPointer(A), AllocatorTestAccess::toPointer(X)};
    for (auto& r : roots) a.getRootSet().addRoot(&r);
    a.majorGC();
    OA::driveSweepToCompletion(og);
    if (OA::gcPhase(og) != GCPhase::Idle) return notReached(id, "the sweep did not complete");
    if (!OA::blockLive(og, ba) || !OA::blockLive(og, bx)) return notReached(id, "a page was released");
    char* const a2 = static_cast<char*>(AllocatorTestAccess::fromPointer(roots[0]));
    char* const x2 = static_cast<char*>(AllocatorTestAccess::fromPointer(roots[1]));
    if (a2 != A || x2 != X) return notReached(id, "an object moved");
    const bool aOk = byteBufIntact(A, kA, 0xA1);
    const bool xOk = byteBufIntact(X, page - 8, 0x58);
    uint64_t aHdr = 0;
    std::memcpy(&aHdr, A, 8);
    std::fprintf(stderr, "  %s child: after the sweep A's header word is %#llx (tag %u): A %s, X %s\n", id,
                 static_cast<unsigned long long>(aHdr), static_cast<unsigned>(getHeader(A)->tag),
                 aOk ? "intact" : "OVERWRITTEN (the sweep's free cell at X's tail overlaps A's header)",
                 xOk ? "intact" : "overwritten");
    for (auto& r : roots) a.getRootSet().removeRoot(&r);
    return (aOk && xOk) ? kCorrect : kDefect;
}

}  // namespace

Testing::TestCase testCR033FreshPageTailParses(
    "CR-033: a fresh bag page carved at alloc_buffer_size - 8 parses by object size (bitmap mode)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-033", [] { return cr033Parse(8); }); });

Testing::TestCase testCR033Control(
    "CR-033: negative control, a 64-byte remainder gets a Tag_Free header and the page parses",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-033 control", [] { return cr033Parse(64); }); });

Testing::TestCase testCR033LegacySweepS1(
    "CR-033: legacy old gen, the header sweep of the carve's tail never overwrites the next page's object (S1)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-033 S1 (legacy)", [] { return cr033S1(false); }); });

Testing::TestCase testCR033S1Control(
    "CR-033: S1 negative control, the bitmap gap sweep leaves the next page's object intact",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-033 S1 control (bitmap)", [] { return cr033S1(true); }); });

// ----------------------------------------------------------------------------
// CR-035: a dead YLOS Y stands at the start X of a mixed page P that reads as empty. A page-sized YLOS Z then takes P
// by the flip and is entered in the large-object index under X, where Y is still entered. If the flip left Y's entry
// behind, freeing Y at the next minor would remove Z's, and the minor after that would free Z while it is live.
//
// A YLOS smaller than a page lives in an LOS block, which the flip does not take, so the scenario stops at
// `routeRetired` once it sees Y in one.
// ----------------------------------------------------------------------------

namespace {

/// Has a page-sized YLOS Z take, by the flip, a page with a dead YLOS Y at its start. Returns early through
/// `routeRetired` when Y is in an LOS block.
///
/// The rest checks that no more than one entry of a nursery-owned YLOS names the address after the flip or, with
/// `lostArm`, that Z is intact and its block not free after two minors. `idleUncounted` uses the hook of CR-018 to make
/// the page read as empty; without it the check is that the page's `live_bytes` is not 0 once Y is there.
int cr035Scenario(bool lostArm, bool idleUncounted = true) {
    const char* id = !idleUncounted ? "CR-035 (CR-018 precondition gone)"
                                    : lostArm ? "CR-035 (lost object)" : "CR-035 (stale index)";
    abortMeansNotReached();
    HeapConfig cfg = cr018Config();
    // every object of LOT or more that holds references is a YLOS
    cfg.large_ptr_nursery_divisor = 0;
    cfg.gc_mark_threads = 1;
    cfg.commit_ahead_bytes = 0;
    cfg.validate();
    auto& a = initAllocator(cfg);
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    const size_t page = cfg.alloc_buffer_size;
    // (1) P: a bag page whose only object dies at a stop-the-world major; the floor keeps P.
    char* p0 = static_cast<char*>(oldByteBuf(og, 16 * 1024, 0x35));
    const BlockId P = OA::blockOf(og, p0);

    char* const X = OA::getBlockTable(og).info(P).start;
    if (!P.valid() || OA::inUniformBlock(og, p0) || p0 != X) return notReached(id, "the first object is not at a mixed page's start");
    a.majorGC();
    OA::driveSweepToCompletion(og);
    if (!OA::blockLive(og, P) || OA::gcPhase(og) != GCPhase::Idle || !OA::metaOf(og, P).fully_swept ||
        OA::metaOf(og, P).live_bytes != 0)
        return notReached(id, "P is not kept, fully swept and all-dead after the major");
    // (2) Y: a YLOS allocated after the sweep, and dead at once.
    OA::setIdleUncounted(og, idleUncounted);
    const HPointer nil = alloc::listNil();
    HPointer Yp = alloc::arrayFromPointers(std::vector<HPointer>(1600, nil));
    void* Y = AllocatorTestAccess::fromPointer(Yp);
    if (og.isLosBlock(OA::blockOf(og, Y)))
        return routeRetired(id, "a YLOS lives in an LOS block, never carved into a mixed page, and the "
                                "empty-block flip never takes an LOS block (plans/large-object-space.md D2)");
    if (Y != X || !og.isYoungLarge(Y)) return notReached(id, "Y is not a YLOS at P's start");
    if (!idleUncounted) {
        const uint64_t lb = OA::metaOf(og, P).live_bytes;
        std::fprintf(stderr, "  %s child: after Y's Idle carve P's live_bytes reads %llu\n", id,
                     static_cast<unsigned long long>(lb));
        return lb > 0 ? kCorrect : kDefect;
    }
    if (!OA::metaOf(og, P).fully_swept || OA::metaOf(og, P).live_bytes != 0 || OA::getBlockTable(og).info(P).is_large)
        return notReached(id, "P's live_bytes counts Y (CR-018's precondition is gone)");
    // (3) Z: a page-sized YLOS, which the flip places at X.
    const size_t nz = (page - sizeof(ElmArray)) / sizeof(HPointer);
    HPointer Zp = alloc::arrayFromPointers(std::vector<HPointer>(nz, nil));
    a.getRootSet().addRoot(&Zp);
    void* Z = AllocatorTestAccess::fromPointer(Zp);
    if (Z != X || !OA::getBlockTable(og).info(P).is_large || OA::blockOf(og, Z) != P)
        return notReached(id, "Z did not flip P to large at X");
    if (!og.isYoungLarge(Z)) return notReached(id, "Z is not a YLOS");
    const auto& lbs = OA::getLargeBodies(og);
    size_t claim = 0;
    for (OldGenSpace::LargeBodyId b : OA::getNurseryOwnedBodies(og)) {
        if (b < lbs.size() && lbs[b].body_base == X && lbs[b].kind == 1) ++claim;
    }
    std::fprintf(stderr, "  %s child: after the flip, %zu nursery-owned YLOS entries name X %p (more than one: Y's dead one and Z's)\n",
                 id, claim, static_cast<void*>(X));
    if (!lostArm) {
        a.getRootSet().removeRoot(&Zp);
        return claim > 1 ? kDefect : kCorrect;
    }
    // (4) Two minors, with Z rooted throughout.
    const Header z0 = *getHeader(Z);
    auto zIntact = [&] {
        const Header* hz = getHeader(Z);
        if (hz->tag != z0.tag || hz->size != z0.size) return false;
        const ElmArray* arr = static_cast<const ElmArray*>(Z);
        for (size_t i = 0; i < nz; ++i) if (bits(arr->elements[i].p) != bits(nil)) return false;
        return true;
    };
    a.minorGC();   // minor 1 frees Y's entry
    if (AllocatorTestAccess::fromPointer(Zp) != Z || !zIntact()) return notReached(id, "Z moved or changed at minor 1");
    const bool indexed1 = og.largeBodyIndexed(X);
    std::fprintf(stderr, "  %s child: after minor 1 key X is %s\n", id, indexed1 ? "indexed" : "GONE (Y's free erased Z's key)");
    a.minorGC();   // minor 2 frees Z if its entry is gone
    bool onFreeLarge = false;
    for (BlockId fb : OA::getFreeLargeBlocks(og)) onFreeLarge |= fb == P;
    const bool ok = AllocatorTestAccess::fromPointer(Zp) == Z && zIntact() && !onFreeLarge;
    std::fprintf(stderr, "  %s child: after minor 2 the live Z at %p: header tag %u, %s; P %s free_large_blocks_\n", id, Z,
                 static_cast<unsigned>(getHeader(Z)->tag), ok ? "intact" : "FREED while live",
                 onFreeLarge ? "ON" : "not on");
    a.getRootSet().removeRoot(&Zp);
    return ok ? kCorrect : kDefect;
}

}  // namespace

Testing::TestCase testCR035StaleIndexAtFlip(
    "CR-035: the empty-block flip leaves no stale large-body entry naming the new object's address (CR-018's precondition by test hook)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-035 (stale index)", [] { return cr035Scenario(false); }); });

Testing::TestCase testCR035LostObject(
    "CR-035: a live YLOS placed by the empty-block flip survives the next two minors (CR-018's precondition by test hook)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-035 (lost object)", [] { return cr035Scenario(true); }); });

Testing::TestCase testCR035PreconditionGone(
    "CR-035: without the test hook, CR-018's fix counts the Idle carve of a YLOS, so its page is not empty (live_bytes > 0)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-035 (CR-018 precondition gone)", [] { return cr035Scenario(false, false); }); });

// ----------------------------------------------------------------------------
// CR-036: validate builds check that the blocks present at t0 are still the same at the end of the cycle. A block
// that was released and issued again can have the same id (the last one freed is reused first), the same start and
// the same class, so the check also compares a generation number that each reuse of an id changes. IM5, in the names
// below, is that check.
// ----------------------------------------------------------------------------

namespace {

/// Releases a block D at a major, makes the next block E, which must get D's id, start and class, and compares the
/// two.
///
/// `mode` 0 checks that their generations differ. The others need a validate build, and give `kNotReached` without
/// one: 1 checks that the t0-block check, set up before the release, reports a change; 2 is the control, in which a
/// hook has it ignore the generation and it must report none. No mark cycle runs in any mode.
int cr036Scenario(int mode) {
    const char* id = mode == 0 ? "CR-036 witness" : mode == 1 ? "CR-036 IM5" : "CR-036 IM5 control (no generation)";
    abortMeansNotReached();
    HeapConfig cfg = cr018Config();
    cfg.initial_old_gen_size = 64 * 1024;   // a floor of one page, so the major may release D
    cfg.gc_mark_threads = 1;
    cfg.commit_ahead_bytes = 0;
    cfg.validate();
    auto& a = initAllocator(cfg);
    OldGenSpace& og = AllocatorTestAccess::getThreadHeap(a)->getOldGen();
    char* const heapBase = AllocatorTestAccess::getHeapBase(a);
    // K (live) takes the first page, at the heap's base, which is never reused for a page.
    HPointer k = AllocatorTestAccess::toPointer(oldByteBuf(og, 16 * 1024, 0x4B));
    a.getRootSet().addRoot(&k);
    // D: a uniform block of 24-byte cells on a new page; its only object dies.
    void* d = og.allocate(24);
    formatAsBytes(d, 24);
    const BlockId D = OA::blockOf(og, d);
    const BlockInfo di = OA::getBlockTable(og).info(D);
    if (!D.valid() || !OA::inUniformBlock(og, d) || di.start == heapBase || !OA::getUnassignedBlocks(og).empty())
        return notReached(id, "D is not a uniform block off heap_base with the bag empty");
    const uint32_t genD = OA::blockGeneration(og, D);
#if ECO_HEAP_VALIDATE
    if (mode != 0) {   // record the blocks while D is live
        OA::setIm5IgnoreGeneration(og, mode == 2);
        OA::captureT0Blocks(og);
        if (OA::t0BlocksChangedWhy(og) != nullptr) return notReached(id, "IM5 reports a change right after the capture");
    }
#else
    if (mode != 0) return notReached(id, "needs ECO_HEAP_VALIDATE");
#endif
    a.majorGC();   // releases D, which is above the floor
    OA::driveSweepToCompletion(og);
    const bool released = !OA::blockLive(og, D) || OA::getBlockTable(og).info(D).start != di.start;
    const auto& fb = AllocatorTestAccess::freeBlocks(a);
    if (!released || fb.empty() || fb.front().first != di.start || !OA::getUnassignedBlocks(og).empty())
        return notReached(id, "D was not released to the front of the free-extent list with the bag empty");
    // E: the next allocation of that class makes a new block.
    void* e = og.allocate(24);
    formatAsBytes(e, 24);
    const BlockId E = OA::blockOf(og, e);
    const BlockInfo& ei = OA::getBlockTable(og).info(E);
    const bool reissue = E == D && ei.start == di.start && ei.size_class == di.size_class && ei.is_large == di.is_large;
    const uint32_t genE = OA::blockGeneration(og, E);
    const bool sameKey = reissue && genE == genD;
    std::fprintf(stderr, "  %s child: D (id %u gen %u, start %p, class %zu) released at the major; the next virgin block "
                 "is id %u gen %u, start %p, class %zu%s\n", id, D.v, genD, static_cast<void*>(di.start), di.size_class,
                 E.v, genE, static_cast<void*>(ei.start), ei.size_class,
                 sameKey ? " -- IM5's key {id, gen, start, class, is_large} cannot tell the two apart"
                 : reissue ? " -- a same-id, same-start re-issue; the generation tells them apart" : "");
    if (!reissue) return notReached(id, "no same-id, same-start, same-class re-issue happened");
    a.getRootSet().removeRoot(&k);
    if (mode == 0) return sameKey ? kDefect : kCorrect;
#if ECO_HEAP_VALIDATE
    const char* why = OA::t0BlocksChangedWhy(og);
    std::fprintf(stderr, "  %s child: IM5 (t0BlocksChangedWhy) says: %s\n", id, why ? why : "unchanged");
    OA::clearT0Blocks(og);
    OA::setIm5IgnoreGeneration(og, false);
    if (mode == 1) return why != nullptr ? kCorrect : kDefect;
    return why == nullptr ? kCorrect : kDefect;   // the control: blind without the generation
#else
    return kNotReached;
#endif
}

}  // namespace

Testing::TestCase testCR036ReissueWitness(
    "CR-036: witness, a released block re-issued with the same id, start and class differs in IM5's key (the generation)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-036 witness", [] { return cr036Scenario(0); }); });

Testing::TestCase testCR036Im5SeesReissue(
    "CR-036: IM5's t0-block check reports a same-id, same-start re-issue (validate builds)",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ECO_HEAP_VALIDATE
        runFixedGuard("CR-036 IM5", [] { return cr036Scenario(1); });
#else
        std::cout << "  (skipped: needs ECO_HEAP_VALIDATE=ON)\n";
#endif
    });

Testing::TestCase testCR036Im5Control(
    "CR-036: negative control, IM5 without the generation compare (test hook) reports the re-issue unchanged (validate builds)",
    []() { G1SyntheticHeapScope g1Synthetic;
#if ECO_HEAP_VALIDATE
        runFixedGuard("CR-036 IM5 control (no generation)", [] { return cr036Scenario(2); });
#else
        std::cout << "  (skipped: needs ECO_HEAP_VALIDATE=ON)\n";
#endif
    });

// ----------------------------------------------------------------------------
// CR-038, at tenure age 2: o is copied into extent X1 at minor 1. A YLOS Y that refers to o is first reached at minor
// 2, so it belongs to the generation of the next extent, X2, and then dies. Minor 3 hands X1 over, and minor 4
// retires it. Nothing scans the dead Y, so its reference into X1 is not updated, yet the t0 at minor 4 still walks Y,
// as it does every young YLOS. That marks nothing, because the snapshot skips references into the nursery, but Y would
// hold a reference into an extent that no longer holds o. The merge at the start of minor 4 therefore clears the
// references of a dead Y.
// ----------------------------------------------------------------------------

namespace {

/// Builds the case above, forces a mark cycle to start at minor 4, and checks that its t0 walked Y, and that Y's
/// first element is then the Empty constant.
///
/// With `control`, Y stays rooted, and the check is only that the element does not point into X1.
int cr038Scenario(bool control) {
    const char* id = control ? "CR-038 control (live Y)" : "CR-038";
    abortMeansNotReached();
    auto& a = initAllocator(cr017Config(2));
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    NurserySpace& ns = h->getNursery();
    OldGenSpace& og = h->getOldGen();
    RegionState* R = NurserySpaceTestAccess::region(ns);
    if (!ns.regionMode() || R == nullptr || R->tenure_age != 2) return notReached(id, "no region nursery at k = 2");
    auto inX = [&](int j, const void* p) {
        const char* c = static_cast<const char*>(p);
        return c >= R->x[j].base && c < R->x[j].base + R->set.capacity;
    };
    // Minor 1: o goes to X1.
    HPointer o = alloc::allocInt(0x38);
    a.getRootSet().addRoot(&o);
    a.minorGC();
    const int j1 = R->extentOf(a.resolve(o));
    if (j1 < 0 || R->x[j1].state != region::XState::Young || R->x[j1].age != 1)
        return notReached(id, "o is not in a Young age-1 extent X1");
    void* const oX1 = a.resolve(o);
    // Y refers to o, and minor 2 reaches it first.
    HPointer Yp = alloc::arrayFromPointers(std::vector<HPointer>(1600, o));
    a.getRootSet().addRoot(&Yp);
    void* const Y = AllocatorTestAccess::fromPointer(Yp);
    if (!og.isYoungLarge(Y)) return notReached(id, "Y is not a YLOS");
    auto* arr = static_cast<ElmArray*>(Y);
    const uint64_t slot0 = bits(arr->elements[0].p);
    if (AllocatorTestAccess::fromPointer(arr->elements[0].p) != oX1) return notReached(id, "Y's slot does not name o in X1");
    const uint64_t seq0 = R->minor_seq;
    a.minorGC();   // minor 2: Y joins X2's generation; X1 ages
    int j2 = -1;
    for (unsigned u = 0; u < R->n_surv; ++u) {
        const region::Extent& Ex = R->x[u];
        if (Ex.state == region::XState::Young && Ex.age == 1 &&
            std::find(Ex.ylos_gen.begin(), Ex.ylos_gen.end(), Y) != Ex.ylos_gen.end()) j2 = static_cast<int>(u);
    }
    if (j2 < 0 || j2 == j1 || R->x[j1].state != region::XState::Young || R->x[j1].age != 2 || !og.isYoungLarge(Y))
        return notReached(id, "Y did not join X2's generation with X1 ageing");
    if (!control) a.getRootSet().removeRoot(&Yp);   // Y dies
    a.minorGC();   // minor 3: hands X1 over; X2 ages
    if (R->x[j1].state != region::XState::Tenuring || R->x[j2].state != region::XState::Young || R->x[j2].age != 2)
        return notReached(id, "X1 is not Tenuring with X2 ageing after minor 3");
    if (!og.isYoungLarge(Y)) return notReached(id, "Y is no longer a young YLOS after minor 3");
    // The hand-over's tenure job copies o, but X1 stays until minor 4 retires it, so Y's reference is unchanged.
    if (!control && bits(arr->elements[0].p) != slot0) return notReached(id, "the dead Y's slot changed at minor 3");
    // Minor 4: X1 retires, and the t0 of a forced cycle walks every young YLOS.
    if (og.cycleActive() || OA::isMarked(og, Y)) return notReached(id, "a cycle is active, or Y is marked, before minor 4");
    h->test_force_major_trigger_ = true;
    a.minorGC();
    if (R->minor_seq != seq0 + 3) return notReached(id, "an extra minor ran");
    if (!og.cycleActive()) return notReached(id, "the forced trigger did not start a mark cycle");
    const bool walked = OA::isMarked(og, Y);   // `snapshotYoungLarge` marks each YLOS it walks
    const region::Extent& X1 = R->x[j1];
    const bool retired = X1.state == region::XState::Free ||
                         (X1.state == region::XState::Young && X1.gen_minor > seq0);
    const uint64_t s = bits(arr->elements[0].p);
    const bool cleared = isEmptyBits(s);
    const bool intoX1 = arr->elements[0].p.ptr_ind == 0 && inX(j1, AllocatorTestAccess::fromPointer(arr->elements[0].p));
    std::fprintf(stderr, "  %s child: at minor 4's t0 the snapshot %s Y %p; X1 (extent %d) is %s; Y's slot %#llx %s\n",
                 id, walked ? "walked" : "did NOT walk", Y, j1,
                 X1.state == region::XState::Free ? "Free (retired)" :
                 X1.state == region::XState::Tenuring ? "Tenuring" : "Young", static_cast<unsigned long long>(s),
                 intoX1 ? "points into the RETIRED X1 (never healed)" :
                 cleared ? "is Empty (cleared at the merge: CR-038 fix)" : "does not point into X1");
    if (!walked) return notReached(id, "the t0 snapshot did not walk Y");
    if (!retired) return notReached(id, "X1 is not retired at minor 4");
    for (int g = 0; g < 64 && og.cycleActive(); ++g) a.minorGC();
    if (control) a.getRootSet().removeRoot(&Yp);
    a.getRootSet().removeRoot(&o);
    if (intoX1) return kDefect;
    if (!control && !cleared) return kDefect;
    return kCorrect;
}

}  // namespace

Testing::TestCase testCR038DeadYlosSlotIntoRetired(
    "CR-038: k=2, no young YLOS the t0 snapshot walks holds a slot into a retired extent (the dead Y's slot is Empty)",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-038", [] { return cr038Scenario(false); }); });

Testing::TestCase testCR038Control(
    "CR-038: negative control, a live ageing-generation YLOS's slot is healed before its target's extent retires",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-038 control (live Y)", [] { return cr038Scenario(true); }); });

// ----------------------------------------------------------------------------
// CR-039, at tenure age 2: like CR-038, but the dead YLOS Y refers to another YLOS, Z, of the generation before. Both
// die after minor 2. Minor 4 retires X1's generation and frees Z, while the dead Y is still in the index. Z is then
// no longer young, so a t0 that followed Y's reference would mark a freed cell.
// ----------------------------------------------------------------------------

namespace {

/// Builds the case above, forces a mark cycle to start at minor 4, and checks that its t0 walked Y and did not mark
/// Z's freed cell. The cycle is then run to its end, for the checks of a validate build; an abort there fails the
/// test.
///
/// With `control`, Z stays rooted and a hook keeps the merge from clearing Y's references. The checks are then that Y
/// still refers to Z and that Z was not freed; whether t0 marked Z is only printed.
int cr038ZScenario(bool control) {
    const char* id = control ? "CR-039 control (Z live)" : "CR-039";
    auto& a = initAllocator(cr017Config(2));
    ThreadLocalHeap* h = AllocatorTestAccess::getThreadHeap(a);
    NurserySpace& ns = h->getNursery();
    OldGenSpace& og = h->getOldGen();
    RegionState* R = NurserySpaceTestAccess::region(ns);
    if (!ns.regionMode() || R == nullptr || R->tenure_age != 2) return notReached(id, "no region nursery at k = 2");
    auto genOf = [&](void* y) {
        for (unsigned u = 0; u < R->n_surv; ++u) {
            const region::Extent& Ex = R->x[u];
            if (Ex.state == region::XState::Young &&
                std::find(Ex.ylos_gen.begin(), Ex.ylos_gen.end(), y) != Ex.ylos_gen.end()) return static_cast<int>(u);
        }
        return -1;
    };
    // Z: a YLOS that refers to no object. Minor 1 reaches it first, so it belongs to X1's generation.
    HPointer Zp = alloc::arrayFromPointers(std::vector<HPointer>(1600, alloc::listNil()));
    a.getRootSet().addRoot(&Zp);
    void* const Z = AllocatorTestAccess::fromPointer(Zp);
    if (!og.isYoungLarge(Z)) return notReached(id, "Z is not a YLOS");
    const uint64_t seq0 = R->minor_seq;
    a.minorGC();   // minor 1
    const int j1 = genOf(Z);
    if (j1 < 0 || R->x[j1].age != 1) return notReached(id, "Z did not join a Young age-1 extent's generation (X1)");
    // Y refers to Z, and minor 2 reaches it first (X2's generation). Without `control` only Y holds Z.
    HPointer Yp = alloc::arrayFromPointers(std::vector<HPointer>(1600, Zp));
    a.getRootSet().addRoot(&Yp);
    void* const Y = AllocatorTestAccess::fromPointer(Yp);
    if (!og.isYoungLarge(Y)) return notReached(id, "Y is not a YLOS");
    if (!control) a.getRootSet().removeRoot(&Zp);
    a.minorGC();   // minor 2: Y joins X2's generation; X1 ages
    const int j2 = genOf(Y);
    if (j2 < 0 || j2 == j1 || R->x[j2].age != 1 || R->x[j1].state != region::XState::Young || R->x[j1].age != 2 ||
        genOf(Z) != j1)
        return notReached(id, "Y did not join X2's generation with Z's X1 ageing");
    a.getRootSet().removeRoot(&Yp);   // Y dies and, without `control`, Z
    a.minorGC();   // minor 3: hands X1 over
    if (R->x[j1].state != region::XState::Tenuring || R->x[j2].state != region::XState::Young || R->x[j2].age != 2)
        return notReached(id, "X1 is not Tenuring with X2 ageing after minor 3");
    if (!og.isYoungLarge(Y)) return notReached(id, "Y is no longer a young YLOS after minor 3");
    // Minor 4: X1's generation retires, and the t0 of a forced cycle walks Y.
    if (og.cycleActive() || OA::isMarked(og, Z) || OA::isMarked(og, Y))
        return notReached(id, "a cycle is active, or Y or Z is marked, before minor 4");
    h->test_force_major_trigger_ = true;
    ns.test_skip_zap_ = control;   // the control keeps Y's references
    a.minorGC();
    ns.test_skip_zap_ = false;
    if (R->minor_seq != seq0 + 4) return notReached(id, "an extra minor ran");
    if (!og.cycleActive()) return notReached(id, "the forced trigger did not start a mark cycle");
    const bool walked = OA::isMarked(og, Y);   // `snapshotYoungLarge` marks each YLOS it walks
    // A freed LOS cell has no `Tag_Free` header; the LOS records which cells are allocated.
    const BlockId zb = OA::blockOf(og, Z);
    const bool zCellFree = (zb.valid() && og.isLosBlock(zb))
        ? !og.largeObjectSpace().isAllocated(zb.v, Z)
        : getHeader(Z)->tag == Tag_Free;
    const bool zFreed = og.youngLargeMeta(Z) == nullptr && zCellFree;
    const bool zGreyed = OA::isMarked(og, Z);
    const HPointer y0 = static_cast<ElmArray*>(Y)->elements[0].p;
    const bool slotZ = y0.ptr_ind == 0 && AllocatorTestAccess::fromPointer(y0) == Z;
    const bool slotEmpty = isEmptyBits(bits(static_cast<ElmArray*>(Y)->elements[0].p));
    std::fprintf(stderr, "  %s child: at minor 4's t0 the snapshot %s the dead Y %p (slot %s Z); Z %p is %s and %s\n",
                 id, walked ? "walked" : "did NOT walk", Y,
                 slotZ ? "names" : slotEmpty ? "is Empty: cleared, does not name" : "does not name", Z,
                 zFreed ? "FREED (Tag_Free, unindexed)" : "allocated",
                 zGreyed ? "MARKED by t0" : "unmarked");
    if (!walked) return notReached(id, "the t0 snapshot did not walk Y");
    if (control && !slotZ) return notReached(id, "control: Y's slot does not name Z at minor 4's t0");
    if (!control && !slotZ && !slotEmpty) return notReached(id, "Y's slot names neither Z nor Empty at minor 4's t0");
    if (control && zFreed) return notReached(id, "control: the rooted Z was freed");
    if (!control && !zFreed) return notReached(id, "Z's cell was not freed by minor 4");
    // Run the cycle to its end, for the checks a validate build makes on the way.
    for (int g = 0; g < 64 && og.cycleActive(); ++g) a.minorGC();
    if (control) a.getRootSet().removeRoot(&Zp);
    return (zFreed && zGreyed) ? kDefect : kCorrect;
}

}  // namespace

Testing::TestCase testCR039DeadYlosGreysFreedYlos(
    "CR-039: region k=2, the t0 snapshot never greys a YLOS cell freed at its generation's retirement through a dead younger YLOS",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-039", [] { return cr038ZScenario(false); }); });

Testing::TestCase testCR039Control(
    "CR-039: negative control, a rooted Z greyed through the dead Y is allocated",
    []() { G1SyntheticHeapScope g1Synthetic; runFixedGuard("CR-039 control (Z live)", [] { return cr038ZScenario(true); }); });
