#include "StackUnwindFpTest.hpp"

#include "../../runtime/src/allocator/StackUnwind.hpp"

#if ECO_FP_WALK && defined(__x86_64__)

#include "StackUnwindFpSupport.hpp"
#include "TestHelpers.hpp"
#include "../SpawnedChildren.hpp"
#include "../../runtime/src/allocator/Allocator.hpp"
#include "../../runtime/src/allocator/StackUnwindCapture.hpp"
#include "../../runtime/src/allocator/ThreadLocalHeap.hpp"
#include "../../runtime/src/platform/PlatformPaths.hpp"
#include "../../runtime/src/platform/Spawn.hpp"

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include <pthread.h>

#define UNW_LOCAL_ONLY
#include <libunwind.h>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace Elm::StackUnwind;

// The entry points of the private copy of libunwind, which the build makes from the same library with these names in
// place of the public ones. They are weak, so each is null in a program that does not link the copy.
extern "C" {
/// Does what `unw_init_local` does, in the private copy.
__attribute__((weak)) int ecopu_init_local(unw_cursor_t*, unw_context_t*);
/// Does what `unw_step` does, in the private copy.
__attribute__((weak)) int ecopu_step(unw_cursor_t*);
/// Does what `unw_get_reg` does, in the private copy.
__attribute__((weak)) int ecopu_get_reg(unw_cursor_t*, unw_regnum_t, unw_word_t*);
/// Does what `unw_set_reg` does, in the private copy.
__attribute__((weak)) int ecopu_set_reg(unw_cursor_t*, unw_regnum_t, unw_word_t);
}

namespace {

/// One frame as a walk saw it: its instruction, stack and frame pointers.
struct Frame3 {
    uintptr_t ip, sp, fp;
    /// Returns whether all three pointers are the same.
    bool operator==(const Frame3& o) const { return ip == o.ip && sp == o.sp && fp == o.fp; }
};

/// What one walk saw, and how it ended.
struct WalkResult {
    std::vector<Frame3> frames;   ///< The record frames only, innermost first.
    WalkEnd end = WalkEnd::Outermost;
    uintptr_t endIp = 0;          ///< The cursor's instruction pointer after the walk.
    Cursor::Counters counters;    ///< All 0 for an Unwinder cursor.
    /// Whether `getRegister` gave a Fast cursor's stack and frame pointers, and refused `rbx`, at every record frame.
    /// An Unwinder cursor is not checked, and leaves it true.
    bool registersOk = true;
};

/// What `ecoTestWalkHere` must do when it is called, and what it found.
struct Request {
    WalkOptions fastOptions;    ///< The options of the unwinder walk too.
    bool unwinder = true;       ///< Whether to walk with an Unwinder cursor as well.
    bool probeCopies = false;   ///< Whether to call `probeCopies` after the walks.
    WalkResult fast;
    WalkResult unw;
    // The results of `probeCopies`. Each starts as a value that fails the test, in case no step is made.
    int privateStep = 1;   ///< What `ecopu_step` returned.
    int publicStep = 0;    ///< What `unw_step` returned.
    int calls = 0;         ///< How many times `ecoTestWalkHere` was called with this request.
};

/// The request `ecoTestWalkHere` serves, or null for none. It is not owned, and must be cleared before the request is
/// destroyed.
Request* gRequest = nullptr;

/// Whether `ecoTestWalkHere` makes the heap's check walk. Only `runStackWalkFloorDeathChild` sets it.
bool gCheckWalkHere = false;

/// Walks the stack from `ctx` with a cursor of mode `mode` and options `o`, and returns what the walk saw. It tells the
/// walk that the frames of `ecoFpRec`, and no others, have a stack-map record.
WalkResult walkFrom(Context& ctx, Cursor::Walk mode, const WalkOptions& o) {
    Cursor c(ctx, mode);
    WalkResult r;
    r.end = walkFrames(c, o, [&](Cursor& cc) -> bool {
        const uintptr_t ip = cc.ip();
        if (!EcoFpFrames::isRecord(ip)) return false;
        r.frames.push_back(Frame3{ip, cc.sp(), cc.fp()});
        if (cc.fastMode()) {
            uintptr_t v = 0;
            if (cc.getRegister(3, v)) r.registersOk = false;   // 3 is rbx.
            if (!cc.getRegister(Cursor::kDwarfSp, v) || v != cc.sp()) r.registersOk = false;
            if (!cc.getRegister(Cursor::kDwarfFp, v) || v != cc.fp()) r.registersOk = false;
        }
        return true;
    });
    r.endIp = c.ip();
    r.counters = c.counters();
    return r;
}

/// Returns the calling thread's stack bounds, and fails the test if they cannot be read.
StackBounds bounds() {
    StackBounds b;
    if (!currentThreadStackBounds(b)) TEST_FAIL("cannot read the stack bounds");
    return b;
}

/// Calls `call` with a request in place for both walks, with the options `fastOptions`, and returns the request as
/// `ecoTestWalkHere` filled it.
///
/// `call` must take no arguments and must not throw, because the request would then stay in place after its end. The
/// test fails unless `call` reaches `ecoTestWalkHere` exactly once.
template <class Call>
Request walkDuring(const WalkOptions& fastOptions, Call&& call) {
    Request req;
    req.fastOptions = fastOptions;
    gRequest = &req;
    call();
    gRequest = nullptr;
    if (req.calls != 1) TEST_FAIL("the stand-in frames did not reach the walk exactly once");
    return req;
}

/// The registration of the stand-in frames, as JIT code and with the public libunwind, from construction until
/// destruction. It cannot be copied or moved, and only one may exist at a time.
struct Registered {
    /// Registers the frames behind `dummies` empty unwind entries, and fails the test if that cannot be done, as when
    /// they are registered already.
    explicit Registered(size_t dummies) {
        if (!EcoFpFrames::registerFpFrames(dummies)) TEST_FAIL("cannot register the stand-in frames");
    }
    ~Registered() { EcoFpFrames::unregisterFpFrames(); }
    Registered(const Registered&) = delete;
    Registered& operator=(const Registered&) = delete;
};

/// Returns a summary of `r` for a failure message. `end` in it is the number of the `WalkEnd`.
std::string describe(const WalkResult& r) {
    char buf[200];
    std::snprintf(buf, sizeof buf, "%zu record frames, end %d at %#lx, fp steps %llu, reseeds %llu, lookups %llu (%llu failed)",
                  r.frames.size(), static_cast<int>(r.end), static_cast<unsigned long>(r.endIp),
                  (unsigned long long)r.counters.fpSteps, (unsigned long long)r.counters.reseeds,
                  (unsigned long long)r.counters.publicLookups, (unsigned long long)r.counters.publicFailures);
    return buf;
}

/// Fails the test unless the two walks of `req` saw the same record frames, in instruction, stack and frame pointer,
/// and ended in the same way at the same instruction pointer.
void assertSameWalks(const Request& req) {
    if (!(req.fast.frames == req.unw.frames)) {
        size_t i = 0;
        while (i < req.fast.frames.size() && i < req.unw.frames.size() && req.fast.frames[i] == req.unw.frames[i]) ++i;
        TEST_FAIL("the walks differ at record frame " + std::to_string(i) + ": fast " + describe(req.fast) +
                  "; unwinder " + describe(req.unw));
    }
    if (req.fast.end != req.unw.end || req.fast.endIp != req.unw.endIp)
        TEST_FAIL("the walks end differently: fast " + describe(req.fast) + "; unwinder " + describe(req.unw));
}

/// Checks that the two walks are equal over 201 record frames, for three rates of host crossings, and that the Fast
/// walk made its steps in the expected way: one frame-record step for each record frame, one re-seed for each crossing
/// and one more where the walk leaves the recursion, and no public lookup. Also checks which registers the Fast cursor
/// gave.
void test_fast_walk_equals_unwinder_walk() {
    Registered reg(300);
    for (long cbEvery : {0L, 10L, 2L}) {
        WalkOptions o;
        o.bounds = bounds();
        const Request req = walkDuring(o, [&] { ecoFpRec(200, cbEvery, 0); });
        assertSameWalks(req);
        const uint64_t crossings = cbEvery == 0 ? 0 : static_cast<uint64_t>(200 / cbEvery);
        if (req.fast.frames.size() != 201)
            TEST_FAIL("expected 201 record frames: " + describe(req.fast));
        if (req.fast.counters.fpSteps != 201 || req.fast.counters.reseeds != crossings + 1 ||
            req.fast.counters.publicLookups != 0)
            TEST_FAIL("cbEvery " + std::to_string(cbEvery) + ": unexpected counters: " + describe(req.fast));
        TEST_ASSERT(req.fast.registersOk);
    }
}

/// Checks that this binary links the private copy of libunwind. Without it a Fast cursor would use the public one, so
/// the tests that make Fast walks would not test stepping host frames with the private copy.
void test_private_copy_linked() {
    TEST_ASSERT(privateUnwinderLinked());
}

/// Checks that the Fast walk leaves the wrapper's frame, JIT code without a stack-map record, by one successful public
/// lookup, and that the two walks are equal.
void test_recordless_jit_frame_public_lookup() {
    Registered reg(300);
    WalkOptions o;
    o.bounds = bounds();
    const Request req = walkDuring(o, [] { ecoFpWrapper(200, 10, 0); });
    assertSameWalks(req);
    if (req.fast.counters.publicLookups != 1 || req.fast.counters.publicFailures != 0)
        TEST_FAIL("expected one successful public lookup: " + describe(req.fast));
}

/// Checks that when the wrapper's unwind data is gone, but its code is still registered as JIT code, the Fast walk ends
/// as `WalkEnd::NoInfo` in the wrapper's code after one failed public lookup, and that the two walks are equal.
void test_unregistered_jit_frame_ends_noinfo() {
    Registered reg(300);
    EcoFpFrames::unregisterWrapperFde();
    WalkOptions o;
    o.bounds = bounds();
    const Request req = walkDuring(o, [] { ecoFpWrapper(50, 10, 0); });
    if (req.fast.end != WalkEnd::NoInfo || req.fast.counters.publicFailures != 1)
        TEST_FAIL("expected a NoInfo end with one failed lookup: " + describe(req.fast));
    if (req.fast.endIp < EcoFpFrames::wrapLo() || req.fast.endIp > EcoFpFrames::wrapHi())
        TEST_FAIL("the walk did not end at the wrapper: " + describe(req.fast));
    assertSameWalks(req);
}

/// Checks what `frameRecordPlausible` answers for seven pairs of frame and stack pointer.
void test_frame_record_plausible() {
    const StackBounds b{0x1000, 0x100000};
    TEST_ASSERT(!frameRecordPlausible(0x2000, 0x2010, b));    // fp below sp
    TEST_ASSERT(!frameRecordPlausible(0x2008, 0x2000, b));    // not 16-aligned
    TEST_ASSERT(!frameRecordPlausible(0x100000, 0x2000, b));  // the record ends above hi
    TEST_ASSERT(frameRecordPlausible(0x2010, 0x2000, b));
    TEST_ASSERT(frameRecordPlausible(0x2000, 0x2000, b));
    TEST_ASSERT(frameRecordPlausible(0xffff0, 0x2000, b));    // the record ends at hi
    TEST_ASSERT(frameRecordPlausible(0x800, 0x800, b));       // below lo: lo is not tested
}

/// Checks that a C++ exception thrown by the host code that a stand-in JIT frame calls reaches a handler above that
/// frame. The frame's only unwind data was given to `__register_frame`, so this needs `__register_frame` and the C++
/// runtime to use the same copy of libunwind, although the program also contains the private one.
///
/// The exception passes through one record frame, not 50: the first call of the recursion already calls out to
/// `ecoHostKernel`, which throws at once when its last argument is -1.
void test_exception_crosses_registered_frames() {
    Registered reg(300);
    std::string caught;
    try {
        ecoFpRec(50, 10, -1);
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    if (caught != "fp") TEST_FAIL("expected the exception \"fp\", got '" + caught + "'");
}

/// What `deepThread` did on its thread, for `test_deep_recursion` to check.
///
/// The deepest recursion is walked by a Fast cursor only, and the two walks are compared on a shallower one. The
/// unwinder walk is expected to be too slow for the deep one here: the stand-in frames lie inside the executable, and
/// the public libunwind is taken to search the whole of the executable's own unwind data for each of them. Code made by
/// the JIT lies outside the executable, so this is a cost of the stand-ins.
struct DeepResult {
    Request deep;           ///< A Fast walk 100,000 calls deep.
    Request compared;       ///< Both walks, 2,000 calls deep.
    StackBounds bounds;     ///< Meaningful only if `boundsOk`.
    bool boundsOk = false;
    uintptr_t local = 0;    ///< The address of a local variable of the thread.
};

/// Fills the `DeepResult` that `arg` points to, which must outlive the thread. This is the start routine of the thread
/// of `test_deep_recursion`, and leaves all checks to that test.
void* deepThread(void* arg) {
    auto* d = static_cast<DeepResult*>(arg);
    char local = 0;
    d->local = reinterpret_cast<uintptr_t>(&local);
    d->boundsOk = currentThreadStackBounds(d->bounds);
    WalkOptions o;
    o.bounds = d->bounds;
    Request deep;
    deep.fastOptions = o;
    deep.unwinder = false;
    gRequest = &deep;
    ecoFpRec(100000, 1000, 0);
    Request compared;
    compared.fastOptions = o;
    gRequest = &compared;
    ecoFpRec(2000, 1000, 0);
    gRequest = nullptr;
    d->deep = std::move(deep);
    d->compared = std::move(compared);
    return nullptr;
}

/// Checks the walks on a thread with a 64 MiB stack:
///
/// - The thread's bounds have that size, give or take 64 KiB, and contain a local variable of the thread.
/// - A Fast walk visits 100,001 record frames, each by a frame-record step, with one re-seed for each of the 100 host
///   crossings and one more, and no public lookup. It ends as `WalkEnd::Outermost`. Each frame is higher on the stack
///   than the one before, and has a frame pointer that is not below its stack pointer.
/// - The two walks are equal over 2,001 record frames.
void test_deep_recursion() {
    Registered reg(300);
    constexpr size_t kStack = 64u << 20;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kStack);
    pthread_t t;
    DeepResult d;
    const int rc = pthread_create(&t, &attr, deepThread, &d);
    pthread_attr_destroy(&attr);
    if (rc != 0) TEST_FAIL("pthread_create failed");
    pthread_join(t, nullptr);
    TEST_ASSERT(d.boundsOk);
    TEST_ASSERT(d.bounds.lo < d.local && d.local < d.bounds.hi);
    const uintptr_t size = d.bounds.hi - d.bounds.lo;
    if (size < kStack - (64u << 10) || size > kStack + (64u << 10))
        TEST_FAIL("the thread's stack bounds span " + std::to_string(size) + " bytes, not 64 MiB");
    if (d.deep.calls != 1 || d.compared.calls != 1) TEST_FAIL("the deep recursion did not reach the walk");
    const WalkResult& w = d.deep.fast;
    if (w.frames.size() != 100001 || w.counters.fpSteps != 100001 || w.counters.reseeds != 101 ||
        w.counters.publicLookups != 0 || w.end != WalkEnd::Outermost)
        TEST_FAIL("unexpected deep Fast walk: " + describe(w));
    for (size_t i = 1; i < w.frames.size(); ++i)
        if (w.frames[i].sp <= w.frames[i - 1].sp || w.frames[i].fp < w.frames[i].sp)
            TEST_FAIL("deep Fast walk: frame " + std::to_string(i) + " is not above frame " + std::to_string(i - 1));
    if (d.compared.fast.frames.size() != 2001) TEST_FAIL("expected 2001 record frames: " + describe(d.compared.fast));
    assertSameWalks(d.compared);
}

/// Writes to the `bool` that `arg` points to, which must outlive the thread, whether the thread's stack bounds could be
/// read and contain a local variable. This is the start routine of the thread of `test_stack_bounds`.
void* boundsThread(void* arg) {
    auto* ok = static_cast<bool*>(arg);
    char local = 0;
    StackBounds b;
    *ok = currentThreadStackBounds(b) && b.lo < reinterpret_cast<uintptr_t>(&local) &&
          reinterpret_cast<uintptr_t>(&local) < b.hi;
    return nullptr;
}

/// Checks that the stack bounds of the calling thread contain a local variable of it, and those of a new thread one of
/// its own.
void test_stack_bounds() {
    char local = 0;
    StackBounds b;
    TEST_ASSERT(currentThreadStackBounds(b));
    TEST_ASSERT(b.lo < reinterpret_cast<uintptr_t>(&local) && reinterpret_cast<uintptr_t>(&local) < b.hi);
    bool ok = false;
    pthread_t t;
    if (pthread_create(&t, nullptr, boundsThread, &ok) != 0) TEST_FAIL("pthread_create failed");
    pthread_join(t, nullptr);
    TEST_ASSERT(ok);
}

/// Checks how walks and `JitCode` treat stub and resolver code, by registering the wrapper's section a second time as
/// each.
///
/// - As resolver code, it ends a collection's Fast walk as `WalkEnd::Forbidden` in the wrapper's code. With `gcWalk`
///   false the two walks are equal, and the Fast one leaves the frame by one successful public lookup.
/// - As stub code, it ends the Fast walk as `WalkEnd::Forbidden` whatever `gcWalk` is. Where the walk ended is not
///   checked, and neither is the unwinder walk.
/// - `JitCode::kindAt` gives the more particular kind where two ranges overlap, `JitCode::Kind::None` for an address in
///   host code, and `JitCode::Kind::Code` again once the second range is removed.
/// - `JitCode::kindAt` tells the last byte of a range from the first byte of one that begins right after it.
void test_stub_and_resolver_ranges() {
    Registered reg(300);
    const uintptr_t inWrap = EcoFpFrames::wrapLo() + 4;
    const uintptr_t inFrames = EcoFpFrames::framesLo() + 4;
    {
        const uint64_t id = JitCode::add(EcoFpFrames::wrapLo(), EcoFpFrames::wrapHi(), JitCode::Kind::Resolver);
        TEST_ASSERT(JitCode::kindAt(inWrap) == JitCode::Kind::Resolver);
        TEST_ASSERT(JitCode::kindAt(inFrames) == JitCode::Kind::Code);
        TEST_ASSERT(JitCode::kindAt(reinterpret_cast<uintptr_t>(&ecoTestWalkHere)) == JitCode::Kind::None);
        TEST_ASSERT(JitCode::contains(inWrap) && JitCode::contains(inFrames));
        WalkOptions gc;
        gc.bounds = bounds();
        Request req = walkDuring(gc, [] { ecoFpWrapper(20, 10, 0); });
        if (req.fast.end != WalkEnd::Forbidden || req.fast.endIp < EcoFpFrames::wrapLo() ||
            req.fast.endIp > EcoFpFrames::wrapHi())
            TEST_FAIL("a GC walk did not end Forbidden at the resolver: " + describe(req.fast));
        WalkOptions check = gc;
        check.gcWalk = false;
        req = walkDuring(check, [] { ecoFpWrapper(20, 10, 0); });
        assertSameWalks(req);
        if (req.fast.counters.publicLookups != 1 || req.fast.counters.publicFailures != 0)
            TEST_FAIL("the check walk did not step the resolver frame publicly once: " + describe(req.fast));
        JitCode::remove(id);
    }
    {
        const uint64_t id = JitCode::add(EcoFpFrames::wrapLo(), EcoFpFrames::wrapHi(), JitCode::Kind::Stubs);
        TEST_ASSERT(JitCode::kindAt(inWrap) == JitCode::Kind::Stubs);
        for (bool gcWalk : {true, false}) {
            WalkOptions o;
            o.bounds = bounds();
            o.gcWalk = gcWalk;
            const Request req = walkDuring(o, [] { ecoFpWrapper(20, 10, 0); });
            if (req.fast.end != WalkEnd::Forbidden)
                TEST_FAIL(std::string("a walk through stub code did not end Forbidden (gcWalk ") +
                          (gcWalk ? "true" : "false") + "): " + describe(req.fast));
        }
        JitCode::remove(id);
    }
    {
        // When a call is the last instruction of a range, its return address is the first byte after the range, which
        // may lie in another. That is why a walk asks about the byte before a return address, and why these two
        // answers must differ. No walk is made here.
        const uintptr_t next = EcoFpFrames::framesHi();
        const uint64_t id = JitCode::add(next, next + 16, JitCode::Kind::Stubs);
        TEST_ASSERT(JitCode::kindAt(next - 1) == JitCode::Kind::Code);
        TEST_ASSERT(JitCode::kindAt(next) == JitCode::Kind::Stubs);
        JitCode::remove(id);
    }
    TEST_ASSERT(JitCode::kindAt(inWrap) == JitCode::Kind::Code);
}

/// Checks that the private copy of libunwind does not share the unwind data registered with the public one. From the
/// innermost record frame, whose unwind data only the public one was given, one step of the public copy must succeed
/// and one of the private copy must not. The public step is the control: it shows that the frame can be stepped from
/// the registers given.
///
/// A private copy that did share the data would be expected to give the right frames all the same, so comparing walks
/// is not enough to find it.
void test_private_copy_sees_no_jit_fde() {
    if (ecopu_init_local == nullptr) TEST_FAIL("the private libunwind copy is not linked");
    Registered reg(300);
    WalkOptions o;
    o.bounds = bounds();
    Request req;
    req.fastOptions = o;
    req.unwinder = false;
    req.probeCopies = true;
    gRequest = &req;
    ecoFpRec(20, 0, 0);
    gRequest = nullptr;
    if (req.calls != 1 || req.fast.frames.empty()) TEST_FAIL("the stand-in frames did not reach the walk");
    if (req.publicStep <= 0)
        TEST_FAIL("control: the public libunwind did not step the registered frame (" +
                  std::to_string(req.publicStep) + ")");
    if (req.privateStep > 0)
        TEST_FAIL("the private libunwind copy stepped a frame whose FDE only the public copy holds (" +
                  std::to_string(req.privateStep) + ")");
}

/// Checks that a floor in the middle of the recursion ends both walks as `WalkEnd::Floor`, with exactly the record
/// frames whose stack pointer is not above it. It is tried at three frames, with the floor equal to the frame's stack
/// pointer, which keeps the frame, and one byte below it, which leaves the frame out.
///
/// The frames expected are taken from an earlier walk without a floor, so the test needs every recursion to put its
/// frames at the same addresses.
void test_floor_mid_recursion() {
    Registered reg(300);
    WalkOptions o;
    o.bounds = bounds();
    const Request whole = walkDuring(o, [] { ecoFpRec(60, 10, 0); });
    if (whole.fast.frames.size() != 61) TEST_FAIL("expected 61 record frames: " + describe(whole.fast));
    for (size_t k : {size_t(0), size_t(25), size_t(59)}) {
        for (uintptr_t below : {uintptr_t(0), uintptr_t(1)}) {
            WalkOptions f = o;
            f.floor = whole.fast.frames[k].sp - below;
            const Request req = walkDuring(f, [] { ecoFpRec(60, 10, 0); });
            const size_t want = below == 0 ? k + 1 : k;
            const std::vector<Frame3> prefix(whole.fast.frames.begin(), whole.fast.frames.begin() + want);
            if (req.fast.end != WalkEnd::Floor || !(req.fast.frames == prefix))
                TEST_FAIL("floor at frame " + std::to_string(k) + " sp - " + std::to_string(below) + ": want " +
                          std::to_string(want) + " frames and a Floor end, got " + describe(req.fast));
            assertSameWalks(req);
        }
    }
}

/// Checks that a check walk that has a floor, and stops below it at a JIT frame without unwind data, aborts the
/// process.
///
/// The walk is made by `runStackWalkFloorDeathChild` in a spawned copy of this binary with check mode on. The child
/// must end by `SIGABRT`, and its output must contain "stack walk ended early". It is killed, and the test fails, if
/// it has not ended after 3,000 polls 10 ms apart. The output goes through a file in the temporary directory, which is
/// removed once the child has ended or been killed.
void test_noinfo_below_floor_aborts() {
    namespace ep = Elm::platform;
    ep::SpawnSpec spec;
    spec.program = eco::platform::currentExecutablePath();
    spec.args = {eco_test::kChildFlag, "-", "walk-floor-death"};
    spec.shellKind = ep::kShellNone;
    spec.envMode = ep::kEnvMerge;
    spec.env = {{"ECO_GC_WALK_CHECK", "1"}};
    spec.outputPath =
        (std::filesystem::temp_directory_path() / ("eco-walk-floor-death-" + std::to_string(::getpid()) + ".txt"))
            .string();
    ep::SpawnedChild child = ep::spawnChild(spec, ep::StdioMode::ToFile, false);
    TEST_ASSERT(child.err == 0);
    ep::ChildExit end;
    bool ended = false;
    for (int i = 0; i < 3000 && !ended; ++i) {
        const ep::ChildState st = ep::pollChild(child, end);
        TEST_ASSERT(st != ep::ChildState::Error);
        ended = st == ep::ChildState::Ended;
        if (!ended) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!ended) {
        ep::killChild(child);
        ep::waitChild(child);
    }
    ep::releaseChild(child);
    std::ifstream in(spec.outputPath);
    std::stringstream out;
    out << in.rdbuf();
    std::filesystem::remove(spec.outputPath);
    if (!ended) TEST_FAIL("the child did not end within 30 s: " + out.str());
    if (!end.signaled || end.signal != SIGABRT)
        TEST_FAIL("expected the child to abort; exited=" + std::to_string(end.exited) + " code=" +
                  std::to_string(end.code) + ": " + out.str());
    if (out.str().find("stack walk ended early") == std::string::npos)
        TEST_FAIL("the abort did not name an early end: " + out.str());
}

/// Steps once from the innermost record frame of `req.fast` with each copy of libunwind, and writes what the steps
/// returned to `req.privateStep` and `req.publicStep`. A result is left as it was if there is no such frame or the
/// copy's cursor cannot be initialised. The private copy must be linked.
///
/// Each cursor is set up as a Fast walk sets its host cursor: the instruction pointer is one less than the return
/// address, so that it lies in the call instruction, and the stack pointer is set after it, because setting the
/// instruction pointer may change the stack pointer.
void probeCopies(Request& req) {
    if (req.fast.frames.empty()) return;
    const Frame3 f = req.fast.frames.front();
    unw_context_t uc;
    unw_getcontext(&uc);
    unw_cursor_t c;
    if (ecopu_init_local(&c, &uc) == 0) {
        ecopu_set_reg(&c, UNW_REG_IP, static_cast<unw_word_t>(f.ip - 1));
        ecopu_set_reg(&c, UNW_REG_SP, static_cast<unw_word_t>(f.sp));
        ecopu_set_reg(&c, UNW_X86_64_RBP, static_cast<unw_word_t>(f.fp));
        req.privateStep = ecopu_step(&c);
    }
    unw_cursor_t p;
    if (unw_init_local(&p, &uc) == 0) {
        unw_set_reg(&p, UNW_REG_IP, static_cast<unw_word_t>(f.ip - 1));
        unw_set_reg(&p, UNW_REG_SP, static_cast<unw_word_t>(f.sp));
        unw_set_reg(&p, UNW_X86_64_RBP, static_cast<unw_word_t>(f.fp));
        req.publicStep = unw_step(&p);
    }
}

}  // namespace

int runStackWalkFloorDeathChild() {
    auto& alloc = Elm::Allocator::instance();
    alloc.initialize();
    alloc.initThread();
    if (!EcoFpFrames::registerFpFrames(0)) return 2;
    EcoFpFrames::unregisterWrapperFde();
    volatile char marker = 0;   // Its address is the floor, above every stand-in frame.
    alloc.getCurrentThreadHeap()->setStackWalkFloor(reinterpret_cast<uintptr_t>(&marker));
    gCheckWalkHere = true;
    ecoFpWrapper(20, 10, 0);
    std::fprintf(stderr, "walk-floor-death: the check walk returned\n");
    (void)marker;
    return 3;
}

// Serves `gRequest` if there is one, and makes the heap's check walk first if `gCheckWalkHere` is set. The registers
// are captured here, not in a helper, because the function that captures them must still be running during the walks.
extern "C" long ecoTestWalkHere(long x) {
    if (gCheckWalkHere) Elm::Allocator::instance().getCurrentThreadHeap()->checkStackWalkHere("walk-floor-death");
    if (gRequest != nullptr) {
        Request& req = *gRequest;
        ++req.calls;
        Context ctx{NoCapture{}};
        captureHere(ctx);
        req.fast = walkFrom(ctx, Cursor::Walk::Fast, req.fastOptions);
        if (req.unwinder) {
            WalkOptions u = req.fastOptions;
            req.unw = walkFrom(ctx, Cursor::Walk::Unwinder, u);
        }
        if (req.probeCopies) probeCopies(req);
    }
    __asm__ volatile("" ::: "memory");
    return x;
}

extern "C" void ecoTestThrow(void) { throw std::runtime_error("fp"); }

void registerStackUnwindFpTests(Testing::TestSuite& suite) {
    suite.add(Testing::TestCase("StackUnwind: the frame-record walk equals the unwinder walk (F1, F5)",
                                test_fast_walk_equals_unwinder_walk));
    suite.add(Testing::TestCase("StackUnwind: the private unwinder copy is linked (F2)", test_private_copy_linked));
    suite.add(Testing::TestCase("StackUnwind: a JIT frame without a record takes one public lookup (F3)",
                                test_recordless_jit_frame_public_lookup));
    suite.add(Testing::TestCase("StackUnwind: a JIT frame without unwind data ends the walk as NoInfo (F4)",
                                test_unregistered_jit_frame_ends_noinfo));
    suite.add(Testing::TestCase("StackUnwind: frameRecordPlausible (F6)", test_frame_record_plausible));
    suite.add(Testing::TestCase("StackUnwind: C++ exceptions cross registered JIT frames (F7)",
                                test_exception_crosses_registered_frames));
    suite.add(Testing::TestCase("StackUnwind: a deep recursion on a 64 MiB thread (F8)", test_deep_recursion));
    suite.add(Testing::TestCase("StackUnwind: stack bounds of this thread and a new one (F9)", test_stack_bounds));
    suite.add(Testing::TestCase("StackUnwind: stub and resolver ranges end a GC walk (F10)",
                                test_stub_and_resolver_ranges));
    suite.add(Testing::TestCase("StackUnwind: the private copy finds no unwind info in registered JIT code (W6)",
                                test_private_copy_sees_no_jit_fde));
    suite.add(Testing::TestCase("StackUnwind: a floor mid-recursion ends the walk with the frames below it (W7)",
                                test_floor_mid_recursion));
    suite.add(Testing::TestCase("StackUnwind: a JIT frame without unwind data below the floor aborts (W7)",
                                test_noinfo_below_floor_aborts));
}

#else

void registerStackUnwindFpTests(Testing::TestSuite& suite) { (void)suite; }

int runStackWalkFloorDeathChild() { return 2; }

#endif
