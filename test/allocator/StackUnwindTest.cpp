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

/// Walks the stack from `ctx`, which must be filled, and returns the instruction pointer of each frame, innermost
/// first. It stops after `limit` frames, or when the cursor cannot step further. The first frame is always included.
std::vector<uintptr_t> walk(Context& ctx, int limit = 64) {
    std::vector<uintptr_t> ips;
    Cursor cur(ctx);
    do {
        ips.push_back(cur.ip());
    } while (static_cast<int>(ips.size()) < limit && cur.step());
    return ips;
}

/// Captures the registers of its own frame into `*ctx`, writes its return address to `*returnsTo`, and returns, so the
/// frame that the snapshot describes is gone when the caller gets it. Neither pointer may be null.
///
/// The return address is read before any call because on arm64 it arrives in the link register, which a call
/// overwrites. The empty `asm` after the capture keeps the capture from being a tail call, which would give up this
/// frame first.
__attribute__((noinline)) void captureInReturningHelper(Context* ctx, uintptr_t* returnsTo) {
    *returnsTo = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    captureHere(*ctx);
    asm volatile("" ::: "memory");
}

/// Overwrites 8 KiB of the stack below its caller's frame, where the frames of calls that have returned were.
__attribute__((noinline)) void scribble() {
    volatile unsigned char junk[8192];
    for (size_t i = 0; i < sizeof junk; ++i) junk[i] = 0x41;
    asm volatile("" ::: "memory");
}

/// Walks from the snapshot of a helper that has returned, and returns whether the walk's second instruction pointer is
/// the helper's return address.
///
/// The helper's frame has been reused by then, by `scribble` and by the walk itself. Where the slot that held the
/// return address now holds that of a later call made from here, the walk finds this function at the wrong call site.
__attribute__((noinline)) bool walkFromDeadFrameFindsCallSite() {
    Context ctx{NoCapture{}};
    uintptr_t helperReturn = 0;
    captureInReturningHelper(&ctx, &helperReturn);
    scribble();
    const std::vector<uintptr_t> ips = walk(ctx);
    asm volatile("" ::: "memory");
    return ips.size() > 1 && ips[1] == helperReturn;
}

/// Checks that a walk from a returned helper's snapshot does not have the helper's return address second. It does not
/// check what the walk finds instead, so a walk that ends after one frame passes too.
///
/// The walk reads stack memory that is no longer the helper's, so the result depends on how the compiler lays out the
/// frames.
void test_dead_frame_walk_goes_wrong() {
    TEST_ASSERT(!walkFromDeadFrameFindsCallSite());
}

/// What the live-frame test records: the walk, and the return addresses it is compared with.
///
/// `outer` calls `middle`, which captures, and `middle` calls `inner`, which walks.
struct Seen {
    std::vector<uintptr_t> ips;
    uintptr_t middleReturn = 0;   ///< Where `middle` returns to, in `outer`.
    uintptr_t outerReturn = 0;    ///< Where `outer` returns to, in the test function.
};

/// Overwrites stack below its own frame, then walks from `ctx` into `seen.ips`. The function that filled `ctx` must
/// still be running.
__attribute__((noinline)) void inner(Context& ctx, Seen& seen) {
    scribble();
    seen.ips = walk(ctx);
    asm volatile("" ::: "memory");
}

/// Records its return address, captures its own registers with `captureHere`, and calls `inner` to walk from them while
/// this frame is live.
///
/// It reads the return address from its frame record, the saved frame pointer and return address that the frame pointer
/// points to on arm64 and x86-64, and not with `__builtin_return_address`, which on arm64 may take it from the link
/// register. The `Context` makes this frame larger than 4 KiB, and a compiler may make the prologue of so large a frame
/// call a stack probe, such as `___chkstk_darwin` on Apple arm64. On arm64 that call would overwrite the link register
/// before any statement here runs.
__attribute__((noinline)) void middle(Seen& seen) {
    void* const* frame = static_cast<void* const*>(__builtin_frame_address(0));
    seen.middleReturn = reinterpret_cast<uintptr_t>(frame[1]);
    Context ctx{NoCapture{}};
    captureHere(ctx);
    inner(ctx, seen);
    asm volatile("" ::: "memory");
}

/// Records its return address and calls `middle`. It is the caller that the walk must find after `middle`, so the empty
/// `asm` keeps the call from being a tail call, which would remove this frame.
__attribute__((noinline)) void outer(Seen& seen) {
    seen.outerReturn = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    middle(seen);
    asm volatile("" ::: "memory");
}

// Declared early because `describe` takes its address.
void test_live_frame_walk();

/// Prints one line to stderr that says where the code address `a` lies, labelled `what`, which must not be null, to
/// help explain a failed walk.
///
/// The address is placed in two ways. The first is an offset from the nearest entry at or below it among `inner`,
/// `middle`, `outer` and the test function, which is a guess that holds only for an address inside one of them. The
/// second is the symbol and offset that `dladdr` gives, with the offset into the loaded image, which can be looked up
/// in the binary with a tool such as `atos`, `lldb` or `objdump`. A name that is not found is printed as `?`, and its
/// offset as 0.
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

/// Checks that a walk from a `captureHere` snapshot in `middle` has at least four frames, with `middle`'s return
/// address second and `outer`'s third. If not, it first prints the return addresses and up to six frames of the walk to
/// stderr.
void test_live_frame_walk() {
    Seen seen;
    outer(seen);
    if (seen.ips.size() < 4 || seen.ips[1] != seen.middleReturn || seen.ips[2] != seen.outerReturn) {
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
    // Frame 0 should be `middle` itself, so its caller `outer` is frame 1 and the test function is frame 2.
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
