/**
 * Tests for the stack walker's captured context (plans/native-port-values.md step 8.1).
 *
 * The collector used to walk from a `Context` captured inside the context's own out-of-line constructor, a frame
 * that had returned by the time the walk started: the walk then read that frame's return address and saved
 * registers from stack memory the next calls had overwritten. It worked only because those calls happened to sit
 * at the same depth and return into the same function. The first test shows the hazard: a context captured in a
 * helper that returns, then later calls, gives a walk whose next frame is at the wrong call site. The second shows the fix:
 * `captureHere`, inlined into a frame that is still running, gives a walk that visits that frame, then its callers
 * in order, while a deeper frame runs and has written over the stack below.
 */

#include "StackUnwindTest.hpp"
#include "TestHelpers.hpp"
#include "../../runtime/src/allocator/StackUnwind.hpp"
#include "../../runtime/src/allocator/StackUnwindCapture.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

using namespace Elm::StackUnwind;

namespace {

#if !defined(_WIN32)

// The instruction pointers of the walk from `ctx`, at most `limit` of them.
std::vector<uintptr_t> walk(Context& ctx, int limit = 64) {
    std::vector<uintptr_t> ips;
    Cursor cur(ctx);
    do {
        ips.push_back(cur.ip());
    } while (static_cast<int>(ips.size()) < limit && cur.step());
    return ips;
}

// Captures the registers of its own frame into `*ctx` and records where it returns to in its caller, then returns:
// the frame the snapshot describes is gone.
// The return address is read before any call: on arm64 it is the link register, which a call overwrites.
__attribute__((noinline)) void captureInReturningHelper(Context* ctx, uintptr_t* returnsTo) {
    *returnsTo = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    captureHere(*ctx);
    asm volatile("" ::: "memory");
}

// Writes a pattern over 8 KiB of the stack below its caller's frame.
__attribute__((noinline)) void scribble() {
    volatile unsigned char junk[8192];
    for (size_t i = 0; i < sizeof junk; ++i) junk[i] = 0x41;
    asm volatile("" ::: "memory");
}

// The hazard: walking from a dead frame's snapshot. The helper's return-address slot has since been reused by the
// later calls from this function, so the walk's second frame is this function at the wrong call site, the last
// call's, not the helper's: the collector would look up the stack map record of the wrong safepoint, and with it
// the wrong root slots. Returns whether the walk got the helper's call site right.
__attribute__((noinline)) bool walkFromDeadFrameFindsCallSite() {
    Context ctx{NoCapture{}};
    uintptr_t helperReturn = 0;
    captureInReturningHelper(&ctx, &helperReturn);
    scribble();
    const std::vector<uintptr_t> ips = walk(ctx);
    asm volatile("" ::: "memory");
    return ips.size() > 1 && ips[1] == helperReturn;
}

void test_dead_frame_walk_goes_wrong() {
    TEST_ASSERT(!walkFromDeadFrameFindsCallSite());
}

// The fix: three frames deep, the middle one captures with captureHere and the inner one, still running, writes
// over the stack below and walks. The walk visits the middle frame first (never the inner one), then the outer
// frame, then the test function, and so on out to the C library.
struct Seen {
    std::vector<uintptr_t> ips;
    uintptr_t middleReturn = 0;   // into outer
    uintptr_t outerReturn = 0;    // into the test function
};

__attribute__((noinline)) void inner(Context& ctx, Seen& seen) {
    scribble();
    seen.ips = walk(ctx);
    asm volatile("" ::: "memory");
}

// Reads its return address from its frame record ([fp, fp + 8] on arm64 and x86-64), where the unwinder reads it,
// not with __builtin_return_address: the Context makes this frame 4 KiB or more, so on Apple arm64 the prologue
// calls ___chkstk_darwin, which overwrites the link register before any statement here runs.
__attribute__((noinline)) void middle(Seen& seen) {
    void* const* frame = static_cast<void* const*>(__builtin_frame_address(0));
    seen.middleReturn = reinterpret_cast<uintptr_t>(frame[1]);
    Context ctx{NoCapture{}};
    captureHere(ctx);
    inner(ctx, seen);
    asm volatile("" ::: "memory");
}

__attribute__((noinline)) void outer(Seen& seen) {
    seen.outerReturn = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    middle(seen);
    asm volatile("" ::: "memory");
}

void test_live_frame_walk();

// Prints `what` = `a`, placed two ways: as an offset into whichever of inner, middle, outer and the test function
// has the nearest entry at or below it (a guess that holds for an address in one of them), and as dladdr's symbol
// and offset plus the offset into the loaded image, which `atos`, `lldb` or `objdump` can look up in the binary.
void describe(const char* what, uintptr_t a) {
    const struct {
        const char* name;
        uintptr_t entry;
    } fns[] = {
        {"inner", reinterpret_cast<uintptr_t>(&inner)},
        {"middle", reinterpret_cast<uintptr_t>(&middle)},
        {"outer", reinterpret_cast<uintptr_t>(&outer)},
        {"test_live_frame_walk", reinterpret_cast<uintptr_t>(&test_live_frame_walk)},
    };
    const char* near = "?";
    uintptr_t nearEntry = 0;
    for (const auto& f : fns) {
        if (f.entry <= a && f.entry > nearEntry) {
            near = f.name;
            nearEntry = f.entry;
        }
    }
    Dl_info info{};
    const bool found = dladdr(reinterpret_cast<void*>(a), &info) != 0;
    const uintptr_t sym = found ? reinterpret_cast<uintptr_t>(info.dli_saddr) : 0;
    const uintptr_t base = found ? reinterpret_cast<uintptr_t>(info.dli_fbase) : 0;
    std::fprintf(stderr, "  %-12s %#lx  nearest %s+%#lx  dladdr %s+%#lx  image+%#lx\n", what,
                 static_cast<unsigned long>(a), near, static_cast<unsigned long>(nearEntry ? a - nearEntry : 0),
                 found && info.dli_sname ? info.dli_sname : "?", static_cast<unsigned long>(sym ? a - sym : 0),
                 static_cast<unsigned long>(base ? a - base : 0));
}

void test_live_frame_walk() {
    Seen seen;
    outer(seen);
    if (seen.ips.size() < 4 || seen.ips[1] != seen.middleReturn || seen.ips[2] != seen.outerReturn) {
        // Print the walk, so a failure shows which frame it skipped, repeated or misplaced, and where each
        // address falls.
        std::fprintf(stderr, "live-frame walk, %zu frames; entries inner=%#lx middle=%#lx outer=%#lx:\n",
                     seen.ips.size(), static_cast<unsigned long>(reinterpret_cast<uintptr_t>(&inner)),
                     static_cast<unsigned long>(reinterpret_cast<uintptr_t>(&middle)),
                     static_cast<unsigned long>(reinterpret_cast<uintptr_t>(&outer)));
        describe("middleReturn", seen.middleReturn);
        describe("outerReturn", seen.outerReturn);
        char label[16];
        for (size_t i = 0; i < seen.ips.size() && i < 6; ++i) {
            std::snprintf(label, sizeof label, "ips[%zu]", i);
            describe(label, seen.ips[i]);
        }
    }
    TEST_ASSERT(seen.ips.size() >= 4);
    // Frame 0 is middle (its ip is where captureHere returned to); frame 1 is outer, at middle's return address;
    // frame 2 is the test function, at outer's return address; the walk goes on from there.
    TEST_ASSERT(seen.ips[1] == seen.middleReturn);
    TEST_ASSERT(seen.ips[2] == seen.outerReturn);
}

#endif

}  // namespace

void registerStackUnwindTests(Testing::TestSuite& suite) {
#if !defined(_WIN32)
    suite.add(Testing::TestCase("StackUnwind: a walk from a returned frame's context reads the wrong call site",
                                test_dead_frame_walk_goes_wrong));
    suite.add(Testing::TestCase("StackUnwind: captureHere in a live frame walks it, then its callers",
                                test_live_frame_walk));
#else
    (void)suite;
#endif
}
