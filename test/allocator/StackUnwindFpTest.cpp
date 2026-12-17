// See StackUnwindFpTest.hpp.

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

// The private libunwind copy's entry points (cmake/EcoPrivateUnwind.cmake), as StackUnwind.cpp declares them.
extern "C" {
__attribute__((weak)) int ecopu_init_local(unw_cursor_t*, unw_context_t*);
__attribute__((weak)) int ecopu_step(unw_cursor_t*);
__attribute__((weak)) int ecopu_get_reg(unw_cursor_t*, unw_regnum_t, unw_word_t*);
__attribute__((weak)) int ecopu_set_reg(unw_cursor_t*, unw_regnum_t, unw_word_t);
}

namespace {

struct Frame3 {
    uintptr_t ip, sp, fp;
    bool operator==(const Frame3& o) const { return ip == o.ip && sp == o.sp && fp == o.fp; }
};

// What one walk saw: the record frames (those in the ecoFpRec section), how it ended and where, its counters, and
// whether a Fast cursor's getRegister behaved at every record frame (F5).
struct WalkResult {
    std::vector<Frame3> frames;
    WalkEnd end = WalkEnd::Outermost;
    uintptr_t endIp = 0;
    Cursor::Counters counters;
    bool registersOk = true;
};

// What ecoTestWalkHere should do the next time it is called, and what it saw.
struct Request {
    WalkOptions fastOptions;
    bool unwinder = true;   // also walk with the unwinder alone
    bool probeCopies = false;   // step the innermost record frame directly with each libunwind (W6)
    WalkResult fast;
    WalkResult unw;
    int privateStep = 1;   // ecopu_step's result at that frame
    int publicStep = 0;    // unw_step's
    int calls = 0;
};

Request* gRequest = nullptr;

// When set, ecoTestWalkHere runs the heap's check walk instead (the W7 death test's child).
bool gCheckWalkHere = false;

WalkResult walkFrom(Context& ctx, Cursor::Walk mode, const WalkOptions& o) {
    Cursor c(ctx, mode);
    WalkResult r;
    r.end = walkFrames(c, o, [&](Cursor& cc) -> bool {
        const uintptr_t ip = cc.ip();
        if (!EcoFpFrames::isRecord(ip)) return false;
        r.frames.push_back(Frame3{ip, cc.sp(), cc.fp()});
        if (cc.fastMode()) {
            uintptr_t v = 0;
            if (cc.getRegister(3, v)) r.registersOk = false;   // rbx: unknown to a Fast cursor
            if (!cc.getRegister(Cursor::kDwarfSp, v) || v != cc.sp()) r.registersOk = false;
            if (!cc.getRegister(Cursor::kDwarfFp, v) || v != cc.fp()) r.registersOk = false;
        }
        return true;
    });
    r.endIp = c.ip();
    r.counters = c.counters();
    return r;
}

StackBounds bounds() {
    StackBounds b;
    if (!currentThreadStackBounds(b)) TEST_FAIL("cannot read the stack bounds");
    return b;
}

// Runs `call` with a request; ecoTestWalkHere fills it.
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

// Registers the stand-in frames for one case and removes them on every way out.
struct Registered {
    explicit Registered(size_t dummies) {
        if (!EcoFpFrames::registerFpFrames(dummies)) TEST_FAIL("cannot register the stand-in frames");
    }
    ~Registered() { EcoFpFrames::unregisterFpFrames(); }
    Registered(const Registered&) = delete;
    Registered& operator=(const Registered&) = delete;
};

std::string describe(const WalkResult& r) {
    char buf[200];
    std::snprintf(buf, sizeof buf, "%zu record frames, end %d at %#lx, fp steps %llu, reseeds %llu, lookups %llu (%llu failed)",
                  r.frames.size(), static_cast<int>(r.end), static_cast<unsigned long>(r.endIp),
                  (unsigned long long)r.counters.fpSteps, (unsigned long long)r.counters.reseeds,
                  (unsigned long long)r.counters.publicLookups, (unsigned long long)r.counters.publicFailures);
    return buf;
}

// The two walks saw the same record frames and ended the same way.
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

// F1: Fast equals unwinder over 201 record frames, with one frame-record step per record frame, one re-seed per
// host crossing plus the final one, and no public lookup.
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
        TEST_ASSERT(req.fast.registersOk);   // F5 rides along: sp and fp only
    }
}

// F2: the test binary links the private copy (through EcoRunner's INTERFACE item), so the Fast walk uses it.
void test_private_copy_linked() {
    TEST_ASSERT(privateUnwinderLinked());
}

// F3: a JIT frame without a record (the wrapper) takes one counted, successful public lookup.
void test_recordless_jit_frame_public_lookup() {
    Registered reg(300);
    WalkOptions o;
    o.bounds = bounds();
    const Request req = walkDuring(o, [] { ecoFpWrapper(200, 10, 0); });
    assertSameWalks(req);
    if (req.fast.counters.publicLookups != 1 || req.fast.counters.publicFailures != 0)
        TEST_FAIL("expected one successful public lookup: " + describe(req.fast));
}

// F4: with the wrapper's FDE gone (its JitCode range kept), the walk ends there as NoInfo, one failed lookup.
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

// F6: frameRecordPlausible.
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

// F7: a C++ exception crosses the registered frames: __register_frame and the raise still bind to the public
// libunwind with the private copy linked.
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

// F8: depth 100,000 on a 64 MiB thread. The Fast walk alone at that depth (every frame a frame-record step, one
// re-seed per host crossing, no public lookup), and both walks compared at depth 2,000 on the same thread: in the
// test binary the stand-in frames lie inside the executable, whose 9 MB .eh_frame the public libunwind scans in
// full after its eh_frame_hdr search misses (about 1.6 ms per frame); real JIT code lies in the slab, outside every
// object, and never pays that.
struct DeepResult {
    Request deep;
    Request compared;
    StackBounds bounds;
    bool boundsOk = false;
    uintptr_t local = 0;
};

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

// F9: the bounds of this thread and of a new one hold a local of each.
void* boundsThread(void* arg) {
    auto* ok = static_cast<bool*>(arg);
    char local = 0;
    StackBounds b;
    *ok = currentThreadStackBounds(b) && b.lo < reinterpret_cast<uintptr_t>(&local) &&
          reinterpret_cast<uintptr_t>(&local) < b.hi;
    return nullptr;
}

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

// F10: stub and resolver ranges. The wrapper's section registered again, as Resolver or as Stubs, ends a GC walk as
// Forbidden at the wrapper's frame; a resolver range is stepped (by the public libunwind, as JIT memory) by a check
// walk; kindAt and contains name each range; a return address one past a range is classified through ip - 1.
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
        // A range right after the record section: a return address equal to its first byte belongs, through
        // ip - 1, to the section before it.
        const uintptr_t next = EcoFpFrames::framesHi();
        const uint64_t id = JitCode::add(next, next + 16, JitCode::Kind::Stubs);
        TEST_ASSERT(JitCode::kindAt(next - 1) == JitCode::Kind::Code);
        TEST_ASSERT(JitCode::kindAt(next) == JitCode::Kind::Stubs);
        JitCode::remove(id);
    }
    TEST_ASSERT(JitCode::kindAt(inWrap) == JitCode::Kind::Code);
}

// W6 (08 review): the private copy cannot see the FDEs registered for JIT code. At the innermost record frame
// (ecoFpRec, registered with the public copy only), set the registers as the walk's re-seed does and step once with
// each copy: the public one finds the FDE (> 0); the private one finds no unwind information (<= 0). Without this a
// private copy that shared the public FDE cache would pass every other case.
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

// W7 (08 review): a floor set mid-recursion ends the walk as Floor with exactly the frames at or below it: a frame
// whose sp equals the floor is still walked, the next one up is not.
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

// W7 (08 review), death test: in a spawned child with ECO_GC_WALK_CHECK=1, a check walk that meets a JIT frame
// without unwind data (F4's shape) below the walk floor aborts with HEAP_101's "ended early" message.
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

// Steps the innermost record frame of `r` once with each libunwind copy, set up as the walk's re-seed sets a host
// cursor (IP = return address - 1, then SP, then FP), into `req` (W6).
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
    volatile char marker = 0;
    alloc.getCurrentThreadHeap()->setStackWalkFloor(reinterpret_cast<uintptr_t>(&marker));
    gCheckWalkHere = true;
    ecoFpWrapper(20, 10, 0);
    std::fprintf(stderr, "walk-floor-death: the check walk returned\n");
    (void)marker;
    return 3;
}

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
